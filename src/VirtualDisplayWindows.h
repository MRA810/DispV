#pragma once
#include <QObject>
#include <QSize>
#include <QString>
#include <QTimer>

// Windows only lets a driver add a monitor. We use the signed open-source
// "Virtual Display Driver". Switching it on needs administrator rights, so a
// small elevated copy of this app does only that, and switches it off again
// when sharing ends or this app exits for any reason.
class VirtualDisplayWindows : public QObject {
    Q_OBJECT
public:
    ~VirtualDisplayWindows() override { stop(); }
    void start(QSize size, int fps);
    void stop();

    static bool driverInstalled();
    static bool removeDriver(); // asks for administrator rights
    // Entry point for the elevated copy. Returns the process exit code.
    static int helperMain(const QStringList &args);

signals:
    void ready(const QString &deviceName); // \\.\DISPLAYn
    void failed(const QString &reason);

private:
    void poll();
    QTimer m_poll;
    QSize m_size;
    int m_fps = 60;
    int m_ticks = 0;
    void *m_process = nullptr;
    void *m_stopEvent = nullptr;
};
