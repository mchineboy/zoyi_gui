#include "ui/rigolwindow.h"
#include "ui/theme.h"
#include <QApplication>
#include <QGroupBox>
#include <QLabel>
#include <QPalette>
#include <QPushButton>
#include <QTimer>
#include <cstdio>

// Exercise real queued worker-thread signals and widget controls, render a
// four-channel view, then close cleanly. The SCPI endpoint is a localhost
// simulator; this test never sends acquisition controls to the real scope.
int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    if (argc < 3) return 2;
    app.setFont(theme::sansFont());
    auto palette = app.palette();
    palette.setColor(QPalette::WindowText, QColor("#e2e8f0"));
    palette.setColor(QPalette::Text, QColor("#e2e8f0"));
    app.setPalette(palette);
    app.setStyleSheet(theme::stylesheet());
    RigolWindow window(QString::fromLocal8Bit(argv[1]), quint16(QString::fromLocal8Bit(argv[2]).toUInt()));
    window.show();
    int stage = 0, result = 1;
    auto button = [&](const QString &name) -> QPushButton * {
        for (auto *b : window.findChildren<QPushButton *>()) if (b->text() == name) return b;
        return nullptr;
    };
    QTimer check;
    check.setInterval(100);
    QObject::connect(&check, &QTimer::timeout, &window, [&] {
        QString status;
        for (auto *label : window.findChildren<QLabel *>())
            if (label->text().contains("last capture")) status = label->text();
        if (status.isEmpty()) return;
        if (stage == 0) {
            int channels = 0;
            for (auto *group : window.findChildren<QGroupBox *>()) if (group->title().startsWith("CH")) ++channels;
            if (channels != 4 || !button("Export CSV…")->isEnabled()) { app.exit(1); return; }
            if (argc > 3 && !window.grab().save(QString::fromLocal8Bit(argv[3]))) { app.exit(1); return; }
            button("Stop")->click(); stage = 1;
        } else if (stage == 1 && status.startsWith("STOP")) {
            button("Run")->click(); stage = 2;
        } else if (stage == 2 && status.startsWith("RUN")) {
            result = 0; check.stop(); window.close(); app.quit();
        }
    });
    QTimer::singleShot(15000, &window, [&] { app.exit(1); });
    check.start();
    app.exec();
    if (result == 0) std::puts("PASS: Rigol GUI worker thread, four-channel rendering, Run/Stop controls, CSV availability and clean shutdown");
    return result;
}
