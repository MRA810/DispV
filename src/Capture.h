#pragma once
#include "Frame.h"
#include <QList>
#include <QObject>
#include <QSize>
#include <QString>

struct MonitorInfo {
    QString id;    // connector on Linux, \\.\DISPLAYn on Windows
    QString label;
    QSize size;    // real pixels
    double hz = 60;
};

struct CaptureRequest {
    bool extend = true; // create a new display; otherwise copy `monitor`
    QString monitor;
    QSize size;         // size of the new display
    int fps = 60;
    bool cursor = true;
};

// Delivers screen contents into a mailbox from its own thread.
class Capture : public QObject {
    Q_OBJECT
public:
    explicit Capture(FrameMailbox &out) : m_out(out) {}
    virtual void start(const CaptureRequest &req) = 0;
    virtual void stop() = 0;

    static Capture *create(FrameMailbox &out);
    static QList<MonitorInfo> monitors();

signals:
    void failed(const QString &reason);

protected:
    FrameMailbox &m_out;
};
