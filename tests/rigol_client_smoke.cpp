#include "core/rigolclient.h"
#include <QCoreApplication>
#include <QFile>
#include <QTimer>
#include <cmath>
#include <cstdio>

// Actual network driver, not a mock of it. The Python fixture fragments
// binary blocks and includes CR/LF/# bytes inside unsigned ADC payloads.
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc < 4) return 2;
    const QString mode = QString::fromLocal8Bit(argv[3]);
    const bool fixture = mode.startsWith("fixture");
    const bool stream = mode == "live-stream";
    const bool dynamic = mode == "fixture-dynamic";
    const bool expectFailure = mode.startsWith("bad") || mode == "timeout";
    RigolClient client;
    int result = 1, frames = 0, stage = 0;
    bool gotPng = false, refused = false;
    auto fail = [&](const char *message) { std::fprintf(stderr, "FAIL: %s\n", message); app.exit(1); };
    QObject::connect(&client, &RigolClient::notice, &app, [&](const QString &text) {
        if (text.contains("Refused")) refused = true;
        else std::fprintf(stderr, "notice: %s\n", text.toUtf8().constData());
    });
    QObject::connect(&client, &RigolClient::failed, &app, [&](const QString &text) {
        std::fprintf(stderr, "driver: %s\n", text.toUtf8().constData());
        if (!expectFailure || frames) { fail("unexpected failure or frame emitted after malformed input"); return; }
        result = 0; app.quit();
    });
    QObject::connect(&client, &RigolClient::screenshot, &app, [&](const QByteArray &png) {
        if (!png.startsWith(QByteArray::fromHex("89504e470d0a1a0a"))) { fail("invalid PNG"); return; }
        gotPng = true;
        if (argc > 4) { QFile f(QString::fromLocal8Bit(argv[4]) + ".png"); if (!f.open(QIODevice::WriteOnly) || f.write(png) != png.size()) { fail("PNG save"); return; } }
    });
    QObject::connect(&client, &RigolClient::frame, &app, [&](const RigolFrame &f) {
        ++frames;
        if (expectFailure) { fail("malformed instrument produced a frame"); return; }
        int enabled = 0;
        for (int c = 0; c < 4; ++c) {
            const auto &ch = f.channels[c];
            if (!ch.enabled) continue;
            ++enabled;
            if (ch.volts.isEmpty() || ch.xinc <= 0 || ch.scale <= 0 || !std::isfinite(ch.volts[0])) { fail("invalid waveform"); return; }
            const bool changed = dynamic && frames >= 2;
            const double v0 = changed ? -2.74 : -1.27;
            const double v1 = changed ? -2.68 : -1.24;
            const double x0 = changed ? -.01204 : -.00602;
            if (fixture && (ch.volts.size() != 1200 || std::abs(ch.volts[0] - (v0 * (c + 1))) > 1e-9 ||
                            std::abs(ch.volts[1] - (v1 * (c + 1))) > 1e-9 || std::abs(ch.time(0) - x0) > 1e-12 ||
                            std::abs(ch.scale - (changed ? .5 : .25) * (c+1)) > 1e-9 ||
                            std::abs(ch.offset - (changed ? .4 : .1) * (c+1)) > 1e-9)) {
                fail("unsigned ADC scaling or preamble time-reference conversion"); return;
            }
        }
        const int expectedChannels = mode == "fixture-single" ? 1 : mode == "fixture-enable" && frames == 1 ? 3 : 4;
        if (fixture && enabled != expectedChannels) { fail("live channel enable/disable state"); return; }
        if (fixture && (std::abs(f.timeScale - (dynamic && frames >= 2 ? .002 : .001)) > 1e-12 ||
                        std::abs(f.timeOffset - (dynamic && frames >= 2 ? -.00004 : -.00002)) > 1e-12)) {
            fail("frame-derived horizontal settings are stale"); return;
        }
        if (frames == 1) {
            const auto csv = f.csv();
            int rows = 0;
            for (const auto &line : csv.split('\n')) {
                if (line.isEmpty() || line.startsWith('#') || line.startsWith("channel")) continue;
                const auto fields = line.split(',');
                if (fields.size() != 3) { fail("CSV schema"); return; }
                bool t = false, v = false;
                fields[1].toDouble(&t); fields[2].toDouble(&v);
                if (!t || !v) { fail("CSV numeric encoding"); return; }
                ++rows;
            }
            if (fixture && rows != expectedChannels*1200) { fail("CSV lost channels or samples"); return; }
            if (argc > 4) { QFile file(QString::fromLocal8Bit(argv[4]) + ".csv"); if (!file.open(QIODevice::WriteOnly) || file.write(csv) != csv.size()) { fail("CSV save"); return; } }
            client.command(":CHAN1:DISP 1;*RST");
            if (!refused) { fail("unsafe command was not refused"); return; }
            client.captureScreen();
            if (!fixture) {
                if (!gotPng) { fail("no screenshot returned"); return; }
                if (!stream) {
                    std::printf("PASS: live Rigol identity, %d enabled channel(s), scaled waveform/CSV and PNG; no acquisition controls sent\n", enabled);
                    client.closeScope(); result = 0; app.quit();
                }
                return;
            }
            if (dynamic) return; // next frame must use new PRE with old cached controls
            client.command(":STOP"); stage = 1;
        } else if (dynamic) {
            client.closeScope(); result = 0; app.quit();
        } else if (stream && frames >= 20) {
            std::printf("PASS: 20 consecutive live Rigol frames, %d enabled channel(s), scaled waveform/CSV and PNG; no acquisition controls sent\n", enabled);
            client.closeScope(); result = 0; app.quit();
        } else if (stage == 1) {
            if (f.status != "STOP") { fail("STOP control/readback"); return; }
            client.command(":RUN"); stage = 2;
        } else if (stage == 2) {
            if (f.status == "STOP" || !gotPng) { fail("RUN control or screenshot"); return; }
            client.closeScope(); result = 0; app.quit();
        }
    });
    QTimer::singleShot(stream ? 60000 : 20000, &app, [&] { fail("overall test timeout"); });
    QTimer::singleShot(0, &app, [&] { client.openScope(QString::fromLocal8Bit(argv[1]), quint16(QString::fromLocal8Bit(argv[2]).toUInt())); });
    app.exec();
    if (result == 0 && fixture) std::puts("PASS: calibrated frames, live channel state, CSV/PNG and protocol/control validation");
    else if (result == 0 && expectFailure) std::puts("PASS: malformed/unsupported/timed-out instrument rejected without stale frames");
    return result;
}
