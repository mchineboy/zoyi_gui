#include "rigolwindow.h"
#include "theme.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QThread>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace {
const std::array<QColor, 4> colors = { QColor("#facc15"), QColor("#38bdf8"),
                                      QColor("#e879f9"), QColor("#4ade80") };

QString engineering(double value, const QString &unit)
{
    if (!std::isfinite(value)) return QStringLiteral("--");
    static const char *prefix[] = {"p", "n", "µ", "m", "", "k", "M", "G"};
    int e = 4;
    double scaled = value;
    if (value != 0) {
        while (std::abs(scaled) < 1.0 && e > 0) { scaled *= 1000; --e; }
        while (std::abs(scaled) >= 1000 && e < 7) { scaled /= 1000; ++e; }
    }
    return QStringLiteral("%1 %2%3").arg(scaled, 0, 'g', 5).arg(QString::fromUtf8(prefix[e]), unit);
}

QString number(double value) { return QString::number(value, 'g', 14); }

void selectNumber(QComboBox *box, double value, const QString &unit)
{
    const QSignalBlocker block(box);
    for (int i = 0; i < box->count(); ++i) {
        if (std::abs(box->itemData(i).toDouble() - value) <= std::max(1e-15, std::abs(value) * 1e-7)) {
            box->setCurrentIndex(i);
            return;
        }
    }
    // Non-standard values set from the front panel are displayed verbatim.
    box->addItem(engineering(value, unit), value);
    box->setCurrentIndex(box->count() - 1);
}

QDoubleSpinBox *spin(double low, double high, int decimals, const QString &suffix)
{
    auto *box = new QDoubleSpinBox;
    box->setDecimals(decimals);
    box->setRange(low, high);
    box->setSuffix(suffix);
    box->setKeyboardTracking(false);
    return box;
}

QComboBox *choices(const QStringList &values)
{
    auto *box = new QComboBox;
    box->addItems(values);
    return box;
}
}

class RigolPlot : public QWidget {
public:
    RigolPlot() { setMinimumSize(600, 300); setMouseTracking(true); }
    void setFrame(const RigolFrame &frame) { m_frame = frame; m_valid = true; update(); }
    void reset() { m_zoom = 1; m_pan = 0; m_cursorA = m_cursorB = false; update(); }
protected:
    QRectF area() const { return QRectF(rect()).adjusted(65, 30, -20, -55); }
    double span() const { return 12 * m_frame.timeScale / m_zoom; }
    double left() const { return m_frame.timeOffset + m_pan - span() / 2; }
    double at(double px) const { return left() + (px - area().left()) / area().width() * span(); }
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor("#080f1b"));
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF a = area();
        p.setPen(QColor("#26364c"));
        for (int i = 0; i <= 12; ++i) {
            const double x = a.left() + a.width() * i / 12;
            p.drawLine(QPointF(x, a.top()), QPointF(x, a.bottom()));
        }
        for (int i = 0; i <= 8; ++i) {
            const double y = a.top() + a.height() * i / 8;
            p.drawLine(QPointF(a.left(), y), QPointF(a.right(), y));
        }
        p.setPen(QColor("#94a3b8"));
        p.drawText(QRectF(5, a.top(), 55, a.height()), Qt::AlignTop | Qt::AlignHCenter, "+4 div");
        p.drawText(QRectF(5, a.center().y() - 10, 55, 25), Qt::AlignHCenter, "0 div");
        p.drawText(QRectF(5, a.bottom() - 25, 55, 25), Qt::AlignHCenter, "-4 div");
        if (!m_valid) {
            p.drawText(a, Qt::AlignCenter, "Connect a Rigol DS1000Z over Ethernet to view its waveforms");
            return;
        }
        p.drawText(QRectF(a.left(), a.bottom() + 5, a.width(), 22), Qt::AlignLeft,
                   engineering(left(), "s"));
        p.drawText(QRectF(a.left(), a.bottom() + 5, a.width(), 22), Qt::AlignRight,
                   engineering(left() + span(), "s"));
        p.drawText(QRectF(a.left(), 3, a.width(), 22), Qt::AlignLeft,
                   engineering(span() / 12, "s/div") + " • screen samples • wheel: zoom, Shift+wheel: pan, click: time cursors");
        p.save();
        p.setClipRect(a);
        for (int c = 0; c < 4; ++c) {
            const auto &ch = m_frame.channels[c];
            if (!ch.enabled || ch.scale <= 0) continue;
            QPainterPath path;
            for (int i = 0; i < ch.volts.size(); ++i) {
                const QPointF point(a.left() + (ch.time(i) - left()) / span() * a.width(),
                                    a.center().y() - (ch.volts[i] + ch.offset) / ch.scale * a.height() / 8);
                if (i == 0) path.moveTo(point); else path.lineTo(point);
            }
            p.setPen(QPen(colors[c], 1.6));
            p.drawPath(path);
        }
        p.setPen(QPen(QColor("#e2e8f0"), 1, Qt::DashLine));
        for (const auto &cursor : { std::make_pair(m_cursorA, m_a), std::make_pair(m_cursorB, m_b) }) {
            if (!cursor.first) continue;
            const double x = a.left() + (cursor.second - left()) / span() * a.width();
            p.drawLine(QPointF(x, a.top()), QPointF(x, a.bottom()));
        }
        p.restore();
        if (m_cursorA && m_cursorB) {
            const double dt = std::abs(m_a - m_b);
            p.setPen(QColor("#e2e8f0"));
            p.drawText(QRectF(a.left(), a.bottom() + 28, a.width(), 22), Qt::AlignCenter,
                       "Δt " + engineering(dt, "s") + "  •  1/Δt " + (dt > 0 ? engineering(1 / dt, "Hz") : "--"));
        }
    }
    void wheelEvent(QWheelEvent *event) override
    {
        if (!m_valid) return;
        const double steps = event->angleDelta().y() / 120.0;
        if (event->modifiers() & Qt::ShiftModifier) m_pan += steps * span() / 12;
        else {
            const double before = at(event->position().x());
            m_zoom = std::clamp(m_zoom * std::pow(1.3, steps), 1.0, 1000.0);
            m_pan += before - at(event->position().x());
        }
        update();
        event->accept();
    }
    void mousePressEvent(QMouseEvent *event) override
    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QPointF position = event->position();
#else
        const QPointF position = event->localPos();
#endif
        if (!m_valid || !area().contains(position) || event->button() != Qt::LeftButton) return;
        if (!m_cursorA || m_cursorB) {
            m_a = at(position.x()); m_cursorA = true; m_cursorB = false;
        } else { m_b = at(position.x()); m_cursorB = true; }
        update();
    }
private:
    RigolFrame m_frame;
    bool m_valid = false, m_cursorA = false, m_cursorB = false;
    double m_zoom = 1, m_pan = 0, m_a = 0, m_b = 0;
};

RigolWindow::RigolWindow(const QString &host, quint16 port)
    : m_client(new RigolClient), m_thread(new QThread(this))
{
    setWindowTitle(tr("ZOYI GUI — Rigol DS1000Z (workbench extension)"));
    resize(1400, 980);
    qRegisterMetaType<RigolFrame>();
    auto *central = new QWidget;
    auto *layout = new QVBoxLayout(central);
    auto *toolbar = new QHBoxLayout;
    toolbar->addWidget(new QLabel("Rigol Ethernet"));
    m_host = new QLineEdit(host.isEmpty() ? QSettings().value("rigol/host").toString() : host);
    m_host->setPlaceholderText("Scope IP address or hostname");
    toolbar->addWidget(m_host);
    m_port = new QSpinBox;
    m_port->setRange(1, 65535); m_port->setValue(port);
    toolbar->addWidget(m_port);
    m_connect = new QPushButton("Connect");
    toolbar->addWidget(m_connect);
    m_identity = new QLabel("Offline");
    m_identity->setTextInteractionFlags(Qt::TextSelectableByMouse);
    toolbar->addWidget(m_identity, 1);
    layout->addLayout(toolbar);

    auto *actions = new QHBoxLayout;
    const auto button = [actions](const QString &text) { auto *b = new QPushButton(text); actions->addWidget(b); return b; };
    m_run = button("Run"); m_stop = button("Stop"); m_single = button("Single");
    m_force = button("Force"); m_auto = button("Autoscale");
    m_shot = button("Scope screenshot…"); m_csv = button("Export CSV…");
    auto *reset = button("Reset view");
    layout->addLayout(actions);
    m_plot = new RigolPlot;
    layout->addWidget(m_plot, 1);
    connect(reset, &QPushButton::clicked, this, [this] { m_plot->reset(); });
    m_measurements = new QLabel("Screen measurements appear after the first acquisition.");
    m_measurements->setWordWrap(true);
    layout->addWidget(m_measurements);

    m_controls = new QWidget;
    auto *controls = new QGridLayout(m_controls);
    controls->setContentsMargins(0, 0, 0, 0);
    const auto bindSpin = [this](QDoubleSpinBox *box, const QString &command) {
        connect(box, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [box](double) { box->setProperty("edited", true); });
        connect(box, &QDoubleSpinBox::editingFinished, this, [this, box, command] {
            if (!box->property("edited").toBool()) return;
            box->setProperty("edited", false);
            emit wantCommand(command + number(box->value()));
        });
    };
    for (int c = 0; c < 4; ++c) {
        auto *group = new QGroupBox(QStringLiteral("CH%1").arg(c + 1));
        group->setStyleSheet(QStringLiteral("QGroupBox { color: %1; }").arg(colors[c].name()));
        auto *g = new QGridLayout(group);
        m_enabled[c] = new QCheckBox("Displayed");
        g->addWidget(m_enabled[c], 0, 0, 1, 2);
        m_scale[c] = new QComboBox;
        m_scale[c]->setMinimumWidth(105);
        g->addWidget(new QLabel("V/div"), 1, 0); g->addWidget(m_scale[c], 1, 1);
        m_offset[c] = spin(-10000, 10000, 6, " V");
        g->addWidget(new QLabel("Offset"), 2, 0); g->addWidget(m_offset[c], 2, 1);
        m_probe[c] = choices({"1", "10", "100", "1000"});
        g->addWidget(new QLabel("Probe ×"), 3, 0); g->addWidget(m_probe[c], 3, 1);
        m_coupling[c] = choices({"DC", "AC", "GND"});
        g->addWidget(new QLabel("Coupling"), 4, 0); g->addWidget(m_coupling[c], 4, 1);
        controls->addWidget(group, 0, c);
        const QString pre = QStringLiteral(":CHAN%1:").arg(c + 1);
        connect(m_enabled[c], &QCheckBox::clicked, this, [this, pre](bool on) { emit wantCommand(pre + "DISP " + (on ? "1" : "0")); });
        connect(m_scale[c], QOverload<int>::of(&QComboBox::activated), this, [this, c, pre](int i) { emit wantCommand(pre + "SCAL " + number(m_scale[c]->itemData(i).toDouble())); });
        bindSpin(m_offset[c], pre + "OFFS ");
        connect(m_probe[c], QOverload<int>::of(&QComboBox::activated), this, [this, c, pre](int) { emit wantCommand(pre + "PROB " + m_probe[c]->currentText()); });
        connect(m_coupling[c], QOverload<int>::of(&QComboBox::activated), this, [this, c, pre](int) { emit wantCommand(pre + "COUP " + m_coupling[c]->currentText()); });
    }
    auto *horiz = new QGroupBox("Horizontal / Trigger");
    auto *g = new QGridLayout(horiz);
    m_timeScale = new QComboBox;
    for (int exp = -9; exp <= 1; ++exp) for (double step : {1., 2., 5.}) {
        const double value = step * std::pow(10., exp);
        if (value >= 5e-9 && value <= 50.) m_timeScale->addItem(engineering(value, "s/div"), value);
    }
    m_timeOffset = spin(-1000, 1000, 9, " s");
    g->addWidget(m_timeScale, 0, 0); g->addWidget(m_timeOffset, 1, 0);
    m_triggerSweep = choices({"AUTO", "NORM", "SING"});
    g->addWidget(m_triggerSweep, 2, 0);
    m_edgeControls = new QWidget;
    auto *edge = new QGridLayout(m_edgeControls);
    edge->setContentsMargins(0, 0, 0, 0);
    m_triggerSource = choices({"CHAN1", "CHAN2", "CHAN3", "CHAN4", "AC"});
    m_triggerSlope = choices({"POS", "NEG", "RFAL"});
    m_triggerLevel = spin(-10000, 10000, 6, " V");
    edge->addWidget(m_triggerSource, 0, 0); edge->addWidget(m_triggerSlope, 1, 0); edge->addWidget(m_triggerLevel, 2, 0);
    g->addWidget(m_edgeControls, 0, 1, 3, 1);
    controls->addWidget(horiz, 0, 4);
    layout->addWidget(m_controls);
    m_status = new QLabel("Ready. Use the scope's LAN IP and port 5555. Connection does not apply acquisition presets.");
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    auto *note = new QLabel("DS1000Z screen-mode capture • four analog channels • running channels read sequentially; Stop for a held acquisition • OpenOSC DMM/GEN/FFT/MCP features are not active in Rigol mode.");
    note->setWordWrap(true);
    layout->addWidget(note);
    setCentralWidget(central);

    connect(m_timeScale, QOverload<int>::of(&QComboBox::activated), this, [this](int i) { emit wantCommand(":TIM:MAIN:SCAL " + number(m_timeScale->itemData(i).toDouble())); });
    bindSpin(m_timeOffset, ":TIM:MAIN:OFFS ");
    connect(m_triggerSweep, QOverload<int>::of(&QComboBox::activated), this, [this](int) { emit wantCommand(":TRIG:SWE " + m_triggerSweep->currentText()); });
    connect(m_triggerSource, QOverload<int>::of(&QComboBox::activated), this, [this](int) { emit wantCommand(":TRIG:EDGE:SOUR " + m_triggerSource->currentText()); });
    connect(m_triggerSlope, QOverload<int>::of(&QComboBox::activated), this, [this](int) { emit wantCommand(":TRIG:EDGE:SLOP " + m_triggerSlope->currentText()); });
    bindSpin(m_triggerLevel, ":TRIG:EDGE:LEV ");
    for (const auto &entry : { std::make_pair(m_run, ":RUN"), std::make_pair(m_stop, ":STOP"),
                              std::make_pair(m_single, ":SING"), std::make_pair(m_force, ":TFOR"),
                              std::make_pair(m_auto, ":AUT") })
        connect(entry.first, &QPushButton::clicked, this, [this, entry] { emit wantCommand(QString::fromLatin1(entry.second)); });
    connect(m_csv, &QPushButton::clicked, this, &RigolWindow::saveCsv);
    connect(m_shot, &QPushButton::clicked, this, &RigolWindow::wantScreenshot);
    connect(m_connect, &QPushButton::clicked, this, [this] {
        if (m_online) { emit wantClose(); return; }
        m_busy = true; m_connect->setEnabled(false); m_host->setEnabled(false); m_port->setEnabled(false);
        m_haveFrame = false; m_csv->setEnabled(false);
        m_status->setText("Connecting…");
        emit wantOpen(m_host->text().trimmed(), quint16(m_port->value()));
    });

    m_client->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_client, &QObject::deleteLater);
    connect(this, &RigolWindow::wantOpen, m_client, &RigolClient::openScope);
    connect(this, &RigolWindow::wantClose, m_client, &RigolClient::closeScope);
    connect(this, &RigolWindow::wantCommand, m_client, &RigolClient::command);
    connect(this, &RigolWindow::wantCommand, this, [this] { m_notice.clear(); });
    connect(this, &RigolWindow::wantScreenshot, m_client, &RigolClient::captureScreen);
    connect(m_client, &RigolClient::connected, this, [this](const QString &id) {
        m_notice.clear(); m_plot->reset();
        m_frameTimes.clear(); m_frameClock.start();
        m_identity->setText(id); m_status->setText("Connected. Reading screen waveforms…"); linkState(true);
        QSettings().setValue("rigol/host", m_host->text().trimmed());
    });
    connect(m_client, &RigolClient::disconnected, this, [this] {
        // openScope closes an old link before attempting a new one.
        if (!m_busy) { linkState(false); m_status->setText("Disconnected. Any remaining plot is the last capture."); }
    });
    connect(m_client, &RigolClient::failed, this, [this](const QString &error) { linkState(false); m_status->setText(error); });
    connect(m_client, &RigolClient::notice, this, [this](const QString &text) { m_notice = text; m_status->setText(text); });
    connect(m_client, &RigolClient::frame, this, &RigolWindow::applyFrame);
    connect(m_client, &RigolClient::screenshot, this, &RigolWindow::savePng);
    m_thread->start();
    linkState(false);
    if (!host.isEmpty()) QTimer::singleShot(0, m_connect, &QPushButton::click);
}

RigolWindow::~RigolWindow()
{
    QMetaObject::invokeMethod(m_client, &RigolClient::closeScope, Qt::BlockingQueuedConnection);
    m_thread->quit();
    m_thread->wait();
}

void RigolWindow::linkState(bool online)
{
    m_online = online; m_busy = false;
    m_connect->setText(online ? "Disconnect" : "Connect"); m_connect->setEnabled(true);
    m_host->setEnabled(!online); m_port->setEnabled(!online);
    m_controls->setEnabled(online);
    for (auto *b : {m_run, m_stop, m_single, m_force, m_auto, m_shot}) b->setEnabled(online);
    m_csv->setEnabled(m_haveFrame);
    if (!online) m_identity->setText("Offline");
}

void RigolWindow::applyFrame(const RigolFrame &f)
{
    m_frameTimes.append(m_frameClock.elapsed());
    if (m_frameTimes.size() > 30) m_frameTimes.removeFirst();
    const qint64 duration = m_frameTimes.last() - m_frameTimes.first();
    const QString rate = duration > 0 ? QStringLiteral("%1 updates/s • ").arg(1000.0 * (m_frameTimes.size()-1) / duration, 0, 'f', 1) : QString();
    if (m_haveFrame && (f.timeScale != m_last.timeScale || f.timeOffset != m_last.timeOffset)) m_plot->reset();
    m_last = f; m_haveFrame = true;
    m_csv->setEnabled(true);
    m_plot->setFrame(f);
    selectNumber(m_timeScale, f.timeScale, "s/div");
    if (!m_timeOffset->hasFocus()) { const QSignalBlocker b(m_timeOffset); m_timeOffset->setValue(f.timeOffset); }
    { const QSignalBlocker b(m_triggerSweep); m_triggerSweep->setCurrentText(f.triggerSweep); }
    m_edgeControls->setEnabled(!f.triggerSource.isEmpty());
    if (!f.triggerSource.isEmpty()) {
        const QSignalBlocker b1(m_triggerSource), b2(m_triggerSlope), b3(m_triggerLevel);
        if (m_triggerSource->findText(f.triggerSource) < 0) m_triggerSource->addItem(f.triggerSource);
        m_triggerSource->setCurrentText(f.triggerSource);
        m_triggerSlope->setCurrentText(f.triggerSlope);
        if (!m_triggerLevel->hasFocus()) m_triggerLevel->setValue(f.triggerLevel);
    }
    QStringList measures;
    for (int c = 0; c < 4; ++c) {
        const auto &ch = f.channels[c];
        const QSignalBlocker b1(m_enabled[c]), b2(m_offset[c]), b3(m_probe[c]), b4(m_coupling[c]);
        m_enabled[c]->setChecked(ch.enabled);
        for (QWidget *w : std::array<QWidget *, 4>{m_scale[c], m_offset[c], m_probe[c], m_coupling[c]}) w->setEnabled(ch.enabled);
        if (!ch.enabled) continue;
        // DS1000Z 1/2/5 hardware steps; values include the probe factor.
        if (m_scale[c]->property("probe").toDouble() != ch.probe) {
            const QSignalBlocker b(m_scale[c]); m_scale[c]->clear();
            for (int e = -3; e <= 1; ++e) for (double step : {1., 2., 5.}) {
                const double value = step * std::pow(10., e);
                if (value <= 10) m_scale[c]->addItem(engineering(value * ch.probe, "V"), value * ch.probe);
            }
            m_scale[c]->setProperty("probe", ch.probe);
        }
        selectNumber(m_scale[c], ch.scale, "V");
        if (!m_offset[c]->hasFocus()) m_offset[c]->setValue(ch.offset);
        const QString probe = number(ch.probe);
        if (m_probe[c]->findText(probe) < 0) m_probe[c]->addItem(probe);
        m_probe[c]->setCurrentText(probe); m_coupling[c]->setCurrentText(ch.coupling);
        if (!ch.volts.isEmpty()) {
            const auto bounds = std::minmax_element(ch.volts.begin(), ch.volts.end());
            double sum = 0;
            for (double v : ch.volts) sum += v * v;
            measures << QStringLiteral("CH%1: Vpp %2 · RMS %3").arg(c + 1)
                            .arg(engineering(*bounds.second - *bounds.first, "V"), engineering(std::sqrt(sum / ch.volts.size()), "V"));
        }
    }
    m_measurements->setText(measures.isEmpty() ? "All channels are disabled on the scope." : "Screen samples — " + measures.join("     "));
    m_status->setText(QStringLiteral("%1 • %2last capture %3 • %4")
                         .arg(f.status, rate, f.captured.toLocalTime().toString("HH:mm:ss"),
                              f.running() ? "Channels read sequentially while running" : "Held acquisition") +
                      (m_notice.isEmpty() ? QString() : " • " + m_notice));
}

void RigolWindow::saveBytes(const QByteArray &data, const QString &suffix, const QString &filter)
{
    const QString folder = QSettings().value("rigol/exportDir", QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).toString();
    const QString path = QFileDialog::getSaveFileName(this, "Save Rigol capture", folder + "/Rigol_" +
                                                     QDateTime::currentDateTime().toString("yyyy-MM-dd_HHmmss") + suffix, filter);
    if (path.isEmpty()) return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        m_status->setText("Could not save capture: " + file.errorString());
        return;
    }
    QSettings().setValue("rigol/exportDir", QFileInfo(path).absolutePath());
    m_status->setText("Saved " + path);
}

void RigolWindow::saveCsv()
{
    if (m_haveFrame) saveBytes(m_last.csv(), ".csv", "CSV files (*.csv)");
}

void RigolWindow::savePng(const QByteArray &png)
{
    if (QImage::fromData(png, "PNG").isNull()) { m_status->setText("Scope returned an invalid PNG image"); return; }
    saveBytes(png, ".png", "PNG images (*.png)");
}
