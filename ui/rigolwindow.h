#pragma once

#include <QMainWindow>
#include "core/rigolclient.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QThread;
class RigolPlot;

// Independent instrument window: the original OpenOSC path is unchanged.
// Four analog channels, DS1000Z controls and screen-mode exports only.
class RigolWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit RigolWindow(const QString &host = QString(), quint16 port = 5555);
    ~RigolWindow() override;
signals:
    void wantOpen(const QString &host, quint16 port);
    void wantClose();
    void wantCommand(const QString &command);
    void wantScreenshot();
private:
    void applyFrame(const RigolFrame &frame);
    void linkState(bool online);
    void saveCsv();
    void savePng(const QByteArray &png);
    void saveBytes(const QByteArray &data, const QString &suffix, const QString &filter);
    RigolClient *m_client;
    QThread *m_thread;
    RigolPlot *m_plot;
    QLineEdit *m_host;
    QSpinBox *m_port;
    QPushButton *m_connect;
    QLabel *m_identity, *m_status, *m_measurements;
    QWidget *m_controls;
    QComboBox *m_timeScale, *m_triggerSource, *m_triggerSlope, *m_triggerSweep;
    QDoubleSpinBox *m_timeOffset, *m_triggerLevel;
    QWidget *m_edgeControls;
    QPushButton *m_run, *m_stop, *m_single, *m_force, *m_auto, *m_shot, *m_csv;
    std::array<QCheckBox *, 4> m_enabled;
    std::array<QComboBox *, 4> m_scale, m_probe, m_coupling;
    std::array<QDoubleSpinBox *, 4> m_offset;
    RigolFrame m_last;
    QString m_notice;
    QElapsedTimer m_frameClock;
    QVector<qint64> m_frameTimes;
    bool m_online = false, m_busy = false, m_haveFrame = false;
};
