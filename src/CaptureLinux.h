#pragma once
#include "Capture.h"
#include "CursorOverlay.h"
#include <QDBusConnection>
#include <QTimer>
#include <memory>
#include <spa/utils/hook.h>

struct pw_thread_loop;
struct pw_context;
struct pw_core;
struct pw_stream;
struct spa_buffer;

// Uses GNOME's screen-cast service. For a second display it asks GNOME for a
// virtual monitor, which behaves like one that is plugged in and disappears
// when the session ends (or if the app crashes).
class CaptureLinux : public Capture {
    Q_OBJECT
public:
    explicit CaptureLinux(FrameMailbox &out);
    ~CaptureLinux() override;
    void start(const CaptureRequest &req) override;
    void stop() override;

    // PipeWire callbacks
    void onFormat(uint32_t id, const void *param);
    void onProcess();
    void onState(int state, const char *error);

private slots:
    void onNode(uint node);
    void onSessionClosed();

private:
    bool openStream(uint32_t node);
    void closeStream();
    bool readCursor(const spa_buffer *buffer);

    QDBusConnection m_bus;
    QString m_session;
    CaptureRequest m_req;
    QTimer m_timeout;
    pw_thread_loop *m_loop = nullptr;
    pw_context *m_context = nullptr;
    pw_core *m_core = nullptr;
    pw_stream *m_stream = nullptr;
    std::unique_ptr<spa_hook> m_listener;
    int m_width = 0, m_height = 0;
    // Only used on the PipeWire thread:
    CursorOverlay m_cursor;
    FramePtr m_shown; // the last published picture, pointer included
};
