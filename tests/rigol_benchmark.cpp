#include "core/rigolclient.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <cstdio>
#include <cmath>

// Same worker-thread driver as the desktop, with no screenshots or control
// writes during the timed window. Reports completed frames, not requests.
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc != 5) return 2;
    const int seconds = QString::fromLocal8Bit(argv[3]).toInt();
    const auto port = QString::fromLocal8Bit(argv[2]).toUInt();
    if (port == 0 || port > 65535) return 2;
    if (seconds < 5 || seconds > 120) return 2;
    qRegisterMetaType<RigolFrame>();
    QThread worker;
    auto *client = new RigolClient;
    client->moveToThread(&worker);
    QObject::connect(&worker, &QThread::finished, client, &QObject::deleteLater);
    QElapsedTimer clock;
    clock.start();
    QVector<double> times;
    QJsonObject first, last;
    QString problem;
    bool finished = false;
    int result = 1;
    auto finish = [&] {
        if (finished) return;
        finished = true;
        QMetaObject::invokeMethod(client, &RigolClient::closeScope, Qt::BlockingQueuedConnection);
        worker.quit(); worker.wait();
        QJsonObject report{{"first_frame", first}, {"last_frame", last}, {"frames", times.size()},
                           {"error", problem}, {"requested_window_s", seconds}};
        if (times.size() > 2) {
            QVector<double> intervals;
            for (int i = 1; i < times.size(); ++i) intervals << times[i] - times[i-1];
            std::sort(intervals.begin(), intervals.end());
            const double elapsed = times.last() - times.first();
            report["elapsed_s"] = elapsed;
            report["updates_per_second"] = (times.size() - 1) / elapsed;
            report["mean_frame_ms"] = 1000 * elapsed / (times.size() - 1);
            report["median_frame_ms"] = 1000 * intervals[intervals.size()/2];
            report["p95_frame_ms"] = 1000 * intervals[int((intervals.size()-1)*.95)];
            result = problem.isEmpty() ? 0 : 1;
        }
        const auto data = QJsonDocument(report).toJson(QJsonDocument::Indented);
        QFile file(QString::fromLocal8Bit(argv[4]));
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) result = 1;
        std::fwrite(data.constData(), 1, size_t(data.size()), stdout);
        app.quit();
    };
    QObject::connect(client, &RigolClient::failed, &app, [&](const QString &error) { problem = error; finish(); });
    QObject::connect(client, &RigolClient::frame, &app, [&](const RigolFrame &f) {
        if (finished) return;
        QJsonArray channels;
        for (int c = 0; c < 4; ++c) {
            const auto &ch = f.channels[c];
            if (!ch.enabled) continue;
            if (ch.volts.size() != 1200 || ch.scale <= 0 || ch.xinc <= 0) { problem = "Invalid waveform"; finish(); return; }
            for (double v : ch.volts) if (!std::isfinite(v)) { problem = "Non-finite waveform"; finish(); return; }
            const auto bounds = std::minmax_element(ch.volts.begin(), ch.volts.end());
            channels.append(QJsonObject{{"channel", c+1}, {"points", ch.volts.size()}, {"scale_v", ch.scale},
                                        {"offset_v", ch.offset}, {"probe", ch.probe}, {"coupling", ch.coupling},
                                        {"xinc_s", ch.xinc}, {"xorigin_s", ch.xorigin},
                                        {"vpp_v", *bounds.second - *bounds.first}});
        }
        last = {{"identity", f.identity}, {"status", f.status}, {"time_scale_s", f.timeScale},
                {"time_offset_s", f.timeOffset}, {"trigger_source", f.triggerSource},
                {"trigger_slope", f.triggerSlope}, {"trigger_sweep", f.triggerSweep},
                {"trigger_level_v", f.triggerLevel}, {"channels", channels}};
        times << clock.nsecsElapsed() / 1e9;
        if (times.size() == 1) { first = last; QTimer::singleShot(seconds*1000, &app, finish); }
    });
    worker.start();
    QMetaObject::invokeMethod(client, [=] { client->openScope(QString::fromLocal8Bit(argv[1]), quint16(port)); }, Qt::QueuedConnection);
    QTimer::singleShot((seconds+15)*1000, &app, [&] { problem = "Overall benchmark timeout"; finish(); });
    app.exec();
    return result;
}
