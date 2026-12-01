#pragma once

#include <QObject>
#include <QTcpSocket>
#include <QTimer>
#include <QDateTime>
#include <QElapsedTimer>
#include <QVector>
#include <QStringList>
#include <array>

// DS1000Z screen data. Unlike OpenOSC, each channel has its own transfer
// and preamble; running channels must not be described as an atomic frame.
struct RigolChannel {
    bool enabled = false;
    double scale = 1.0, offset = 0.0, probe = 1.0;
    QString coupling;
    double xinc = 0.0, xorigin = 0.0, xreference = 0.0;
    QVector<double> volts;
    double time(int i) const { return xorigin + (i - xreference) * xinc; }
};

struct RigolFrame {
    std::array<RigolChannel, 4> channels;
    QString identity, status, triggerSource, triggerSlope, triggerSweep;
    double timeScale = 1e-3, timeOffset = 0.0, triggerLevel = 0.0;
    QDateTime captured;
    bool running() const { return status != QLatin1String("STOP"); }
    QByteArray csv() const;
};
Q_DECLARE_METATYPE(RigolFrame)

// Blocking socket I/O runs ONLY on a dedicated worker thread. One request
// at a time, with bounded reads and no retry after framing loss. No OpenOSC
// probes, presets, *RST, autoscale, RUN or STOP are sent on connect/poll.
class RigolClient : public QObject {
    Q_OBJECT
public:
    explicit RigolClient(QObject *parent = nullptr);
signals:
    void connected(const QString &identity);
    void disconnected();
    void failed(const QString &message);
    void notice(const QString &message);
    void frame(const RigolFrame &frame);
    void screenshot(const QByteArray &png);
public slots:
    void openScope(const QString &host, quint16 port);
    void closeScope();
    void command(const QString &command);
    void captureScreen();
private slots:
    void poll();
private:
    void write(const QString &command);
    QByteArray exact(int size);
    QByteArray line();
    QByteArray part(); // ASCII query response before ';' or LF (may precede a block)
    QByteArray block();
    QByteArray query(const QString &command);
    QList<QByteArray> queryMany(const QStringList &commands);
    void refreshSettings();
    double number(const QString &command);
    void die(const QString &message);
    QTcpSocket m_socket;
    QTimer m_poll;
    QByteArray m_rx;
    QString m_identity;
    QString m_pending;
    QElapsedTimer m_replyClock;
    QElapsedTimer m_settingsAge;
    RigolFrame m_settings;
    bool m_needSettings = true;
    bool m_transferReady = false;
    bool m_online = false;
};
