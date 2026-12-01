#include "rigolclient.h"

#include <QElapsedTimer>
#include <QRegularExpression>
#include <QTextStream>
#include <QLocale>
#include <QDebug>
#include <cmath>
#include <stdexcept>

namespace {
[[noreturn]] void error(const QString &message)
{
    throw std::runtime_error(message.toStdString());
}

double finiteNumber(const QByteArray &value, const QString &context)
{
    bool ok = false;
    const double n = value.trimmed().toDouble(&ok);
    if (!ok || !std::isfinite(n))
        error(QStringLiteral("Invalid numeric reply to %1").arg(context));
    return n;
}
}

QByteArray RigolFrame::csv() const
{
    QString text;
    QTextStream out(&text);
    out.setLocale(QLocale::c());
    out.setRealNumberPrecision(17);
    out << "# Rigol DS1000Z screen waveform; channels transferred sequentially\n"
        << "# Instrument: " << identity << '\n'
        << "# Captured UTC: " << captured.toUTC().toString(Qt::ISODateWithMs) << '\n'
        << "# Trigger status: " << status << '\n'
        << "channel,time_s,voltage_v\n";
    for (int c = 0; c < 4; ++c) {
        const auto &ch = channels[c];
        if (!ch.enabled) continue;
        for (int i = 0; i < ch.volts.size(); ++i)
            out << c + 1 << ',' << ch.time(i) << ',' << ch.volts[i] << '\n';
    }
    out.flush();
    return text.toUtf8();
}

RigolClient::RigolClient(QObject *parent)
    : QObject(parent), m_socket(this), m_poll(this)
{
    m_poll.setSingleShot(true);
    connect(&m_poll, &QTimer::timeout, this, &RigolClient::poll);
}

void RigolClient::write(const QString &command)
{
    m_pending = command;
    if (qEnvironmentVariableIsSet("ZOYI_GUI_RIGOL_TRACE")) qInfo().noquote() << "Rigol ->" << command;
    m_replyClock.start();
    const QByteArray wire = command.toLatin1() + '\n';
    if (m_socket.state() != QAbstractSocket::ConnectedState ||
        m_socket.write(wire) != wire.size())
        error(QStringLiteral("Scope connection lost while sending %1").arg(command));
    // waitForReadyRead below also flushes pending output. Set-only traffic
    // must be flushed before returning to the worker's event loop.
    m_socket.flush();
}

QByteArray RigolClient::exact(int size)
{
    while (m_rx.size() < size) {
        m_rx += m_socket.readAll();
        if (m_rx.size() >= size) break;
        const int remaining = 4000 - int(m_replyClock.elapsed());
        if (remaining <= 0 || m_socket.state() != QAbstractSocket::ConnectedState ||
            !m_socket.waitForReadyRead(remaining))
            error(QStringLiteral("Scope reply timed out or the connection closed (%1)").arg(m_pending));
    }
    const QByteArray result = m_rx.left(size);
    m_rx.remove(0, size);
    return result;
}

QByteArray RigolClient::line()
{
    QByteArray value;
    // A binary block may or may not have a trailing LF (firmware varies).
    // Consume that delimiter here, never by reading beyond the block body.
    while (true) {
        const char c = exact(1)[0];
        if (c == '\n') {
            if (!value.isEmpty()) return value.trimmed();
        } else if (c != '\r') {
            value += c;
            if (value.size() > 8192) error(QStringLiteral("Scope text reply is too large"));
        }
    }
}

QByteArray RigolClient::part()
{
    QByteArray value;
    while (true) {
        const char c = exact(1)[0];
        if (c == ';' || c == '\n') {
            if (!value.isEmpty()) return value.trimmed();
        } else if (c != '\r') {
            value += c;
            if (value.size() > 8192) error(QStringLiteral("Scope response part is too large"));
        }
    }
}

QByteArray RigolClient::block()
{
    QByteArray first;
    do { first = exact(1); } while (first == "\n" || first == "\r");
    if (first != "#") error(QStringLiteral("Invalid IEEE-488.2 block header"));
    const char digits = exact(1)[0];
    if (digits < '1' || digits > '9') error(QStringLiteral("Invalid block length header"));
    const QByteArray length = exact(digits - '0');
    for (char c : length)
        if (c < '0' || c > '9') error(QStringLiteral("Non-numeric block length"));
    bool ok = false;
    const int size = length.toInt(&ok);
    if (!ok || size <= 0 || size > 8 * 1024 * 1024)
        error(QStringLiteral("Scope binary reply exceeds the size limit"));
    return exact(size);
}

QByteArray RigolClient::query(const QString &command)
{
    write(command);
    return line();
}

QList<QByteArray> RigolClient::queryMany(const QStringList &commands)
{
    // Root-qualified SCPI queries in one program message. DS1000Z sends
    // semicolon-separated replies. Also accept firmware that uses a line
    // per query, without ever allowing replies to spill into the next task.
    write(commands.join(QLatin1Char(';')));
    QList<QByteArray> values;
    while (values.size() < commands.size()) {
        const auto fields = line().split(';');
        for (const auto &field : fields) {
            if (field.trimmed().isEmpty()) error(QStringLiteral("Empty batched SCPI response"));
            values.append(field.trimmed());
        }
        if (values.size() > commands.size()) error(QStringLiteral("Unexpected batched SCPI response count"));
    }
    return values;
}

void RigolClient::refreshSettings()
{
    QStringList commands{":TIM:MAIN:SCAL?", ":TIM:MAIN:OFFS?", ":TRIG:MODE?", ":TRIG:SWE?"};
    for (int c = 1; c <= 4; ++c)
        commands << QStringLiteral(":CHAN%1:PROB?").arg(c) << QStringLiteral(":CHAN%1:COUP?").arg(c);
    const auto fields = queryMany(commands);
    RigolFrame settings;
    settings.identity = m_identity;
    settings.timeScale = finiteNumber(fields[0], commands[0]);
    settings.timeOffset = finiteNumber(fields[1], commands[1]);
    settings.triggerSweep = QString::fromLatin1(fields[3]);
    if (settings.timeScale <= 0) error(QStringLiteral("Invalid time scale"));
    for (int c = 0; c < 4; ++c) {
        settings.channels[c].probe = finiteNumber(fields[4+c*2], commands[4+c*2]);
        settings.channels[c].coupling = QString::fromLatin1(fields[5+c*2]);
        if (settings.channels[c].probe <= 0) error(QStringLiteral("Invalid probe ratio"));
    }
    if (fields[2] == "EDGE") {
        const auto edge = queryMany({":TRIG:EDGE:SOUR?", ":TRIG:EDGE:SLOP?", ":TRIG:EDGE:LEV?"});
        settings.triggerSource = QString::fromLatin1(edge[0]);
        settings.triggerSlope = QString::fromLatin1(edge[1]);
        settings.triggerLevel = finiteNumber(edge[2], QStringLiteral("TRIG:EDGE:LEV?"));
    }
    m_settings = settings;
    m_settingsAge.start();
    m_needSettings = false;
}

double RigolClient::number(const QString &command)
{
    return finiteNumber(query(command), command);
}

void RigolClient::openScope(const QString &host, quint16 port)
{
    closeScope();
    try {
        if (host.trimmed().isEmpty() || port == 0)
            error(QStringLiteral("Enter the Rigol hostname/IP and TCP port"));
        m_socket.connectToHost(host.trimmed(), port);
        if (!m_socket.waitForConnected(4000))
            error(QStringLiteral("Cannot connect to %1:%2: %3")
                      .arg(host).arg(port).arg(m_socket.errorString()));
        m_socket.setSocketOption(QAbstractSocket::LowDelayOption, 1);
        m_identity = QString::fromLatin1(query(QStringLiteral("*IDN?")));
        const QStringList id = m_identity.split(QLatin1Char(','));
        // Only DS1000Z-family scopes are supported. Do not send this
        // family's waveform settings to an arbitrary instrument.
        static const QRegularExpression model(QStringLiteral("^(?:DS|MSO)1[0-9]{2}4Z(?:-?[A-Z]+)?$"));
        if (id.size() < 4 || !id[0].contains(QStringLiteral("RIGOL"), Qt::CaseInsensitive) ||
            !model.match(id[1].trimmed()).hasMatch())
            error(QStringLiteral("Not a supported Rigol DS1000Z/MSO1000Z: %1").arg(m_identity));
        m_online = true;
        emit connected(m_identity);
        m_poll.start(0);
    } catch (const std::exception &e) { die(QString::fromUtf8(e.what())); }
}

void RigolClient::closeScope()
{
    m_poll.stop();
    m_online = false;
    m_needSettings = true;
    m_transferReady = false;
    m_settingsAge.invalidate();
    if (m_socket.state() == QAbstractSocket::ConnectedState) {
        // Consume optional block terminators before a normal TCP close.
        // Closing with unread response bytes can reset a fragile embedded
        // server's connection rather than completing an orderly shutdown.
        m_socket.readAll();
        if (m_socket.waitForReadyRead(40)) m_socket.readAll();
        m_socket.disconnectFromHost();
        if (m_socket.state() != QAbstractSocket::UnconnectedState)
            m_socket.waitForDisconnected(250);
    }
    m_socket.abort();
    m_rx.clear();
    m_identity.clear();
    emit disconnected();
}

void RigolClient::die(const QString &message)
{
    closeScope();
    emit failed(message);
}

void RigolClient::poll()
{
    if (!m_online) return;
    try {
        QElapsedTimer cycle;
        cycle.start();
        // Channel enable flags and Run/Stop are never cached: a front-panel
        // change must not fetch a hidden channel or leave a stale status.
        const auto state = queryMany({":CHAN1:DISP?", ":CHAN2:DISP?", ":CHAN3:DISP?",
                                      ":CHAN4:DISP?", ":TRIG:STAT?", ":TIM:MODE?", ":WAV:SOUR?"});
        if (state[5] != "MAIN") {
            emit notice(QStringLiteral("Select MAIN timebase on the Rigol for waveform viewing (current: %1)").arg(QString::fromLatin1(state[5])));
            m_needSettings = true;
            m_poll.start(1500);
            return;
        }
        // Slow controls follow front-panel changes at 1 Hz; a GUI control
        // write invalidates them immediately. Calibration itself is read
        // from every frame's preamble below, never from this cache.
        if (m_needSettings || !m_settingsAge.isValid() || m_settingsAge.elapsed() >= 1000)
            refreshSettings();
        if (!m_transferReady) {
            write(QStringLiteral(":WAV:MODE NORM;:WAV:FORM BYTE;:WAV:STAR 1;:WAV:STOP 1200"));
            m_transferReady = true;
        }
        RigolFrame f = m_settings;
        f.status = QString::fromLatin1(state[4]);
        for (int c = 0; c < 4; ++c) {
            const double enabled = finiteNumber(state[c], QStringLiteral("CHAN:DISP?"));
            if (enabled != 0 && enabled != 1) error(QStringLiteral("Invalid channel display flag"));
            f.channels[c].enabled = enabled != 0;
        }
        // A DS1000Z source-selection command costs ~50 ms even when it
        // repeats the same source. Start with the source the scope reports
        // now, then wrap around the enabled channels. This removes one
        // selection per complete cycle without caching any waveform or
        // assuming that another controller left the source untouched.
        int selected = -1;
        for (int c = 0; c < 4; ++c)
            if (state[6] == QStringLiteral("CHAN%1").arg(c + 1).toLatin1()) selected = c;
        const int start = selected >= 0 ? selected : 0;
        bool firstChannel = true;
        for (int step = 0; step < 4; ++step) {
            const int c = (start + step) % 4;
            auto &ch = f.channels[c];
            if (!ch.enabled) continue;
            // One round trip for channel identity, fresh calibration and
            // binary data. Verify the actual source on every read so a
            // changed source can never silently mislabel a channel.
            // ASCII and block responses are delimited by ';', not by LF:
            // ADC samples can contain any byte, including CR/LF/semicolon.
            const QString expected = QStringLiteral("CHAN%1").arg(c + 1);
            const QString select = selected == c ? QString() : QStringLiteral(":WAV:SOUR %1;").arg(expected);
            write(select + QStringLiteral(":WAV:SOUR?;:WAV:PRE?;:WAV:DATA?"));
            if (part() != expected.toLatin1()) error(QStringLiteral("Waveform source changed: expected %1").arg(expected));
            const QList<QByteArray> pre = part().split(',');
            if (pre.size() != 10) error(QStringLiteral("Expected a 10-field Rigol waveform preamble"));
            std::array<double, 10> p;
            for (int i = 0; i < 10; ++i) p[i] = finiteNumber(pre[i], QStringLiteral("WAV:PRE?"));
            if (p[0] != 0 || p[1] != 0 || p[2] < 1 || p[2] > 1200 ||
                p[2] != std::floor(p[2]) || p[4] <= 0 || p[7] <= 0)
                error(QStringLiteral("Unexpected waveform format, point count or scaling"));
            ch.xinc = p[4];
            ch.xorigin = p[5];
            ch.xreference = p[6];
            // Documented DS1000Z NORM units: XINC = s/div / 100;
            // YINC = V/div / 25 and YORIGIN = offset / YINC. Deriving
            // these per frame prevents cached knobs misplacing traces.
            ch.scale = p[7] * 25;
            ch.offset = p[8] * p[7];
            if (firstChannel && p[2] == 1200) {
                f.timeScale = p[4] * 100;
                f.timeOffset = p[5] + (600 - p[6]) * p[4];
                firstChannel = false;
            }
            const QByteArray raw = block();
            if (raw.size() != int(p[2])) error(QStringLiteral("Waveform length does not match the preamble"));
            ch.volts.reserve(raw.size());
            for (unsigned char value : raw)
                ch.volts.append((double(value) - p[8] - p[9]) * p[7]);
            selected = c;
        }
        f.captured = QDateTime::currentDateTimeUtc();
        emit frame(f);
        // Bound request/render load to 20 completed cycles/s; I/O time
        // counts toward the cap instead of adding a fixed 250 ms pause.
        m_poll.start(qMax(0, 50 - int(cycle.elapsed())));
    } catch (const std::exception &e) { die(QString::fromUtf8(e.what())); }
}

void RigolClient::command(const QString &value)
{
    if (!m_online) return;
    // This mode deliberately has no arbitrary OpenOSC console or MCP
    // passthrough. Only controls offered by the Rigol window are accepted.
    static const QRegularExpression allowed(QStringLiteral(
        "^:(?:RUN|STOP|SING|TFOR|AUT|TIM:MAIN:(?:SCAL|OFFS) [-+0-9.eE]+|"
        "CHAN[1-4]:(?:DISP [01]|SCAL [-+0-9.eE]+|OFFS [-+0-9.eE]+|"
        "PROB [-+0-9.eE]+|COUP (?:AC|DC|GND))|"
        "TRIG:(?:SWE (?:AUTO|NORM|SING)|EDGE:(?:SOUR (?:CHAN[1-4]|AC)|"
        "SLOP (?:POS|NEG|RFAL)|LEV [-+0-9.eE]+)))$"));
    if (!allowed.match(value).hasMatch()) {
        emit notice(QStringLiteral("Refused unsupported Rigol control: %1").arg(value));
        return;
    }
    try {
        write(value);
        const QString err = QString::fromLatin1(query(QStringLiteral(":SYST:ERR?")));
        if (err.section(QLatin1Char(','), 0, 0).trimmed().toInt() != 0)
            emit notice(QStringLiteral("Scope error queue: %1").arg(err));
        // Re-read controls next cycle, including changes made on the scope.
        m_needSettings = true;
        m_transferReady = false;
        m_poll.start(0);
    } catch (const std::exception &e) { die(QString::fromUtf8(e.what())); }
}

void RigolClient::captureScreen()
{
    if (!m_online) return;
    try {
        write(QStringLiteral(":DISP:DATA? ON,OFF,PNG"));
        const QByteArray png = block();
        if (!png.startsWith(QByteArray::fromHex("89504e470d0a1a0a")))
            error(QStringLiteral("Rigol screenshot was not PNG data"));
        emit screenshot(png);
    } catch (const std::exception &e) { die(QString::fromUtf8(e.what())); }
}
