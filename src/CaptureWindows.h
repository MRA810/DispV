#pragma once
#include "Capture.h"
#include "VirtualDisplayWindows.h"
#include <atomic>
#include <thread>

// Copies a monitor with DXGI Desktop Duplication, drawing the pointer on top.
class CaptureWindows : public Capture {
    Q_OBJECT
public:
    explicit CaptureWindows(FrameMailbox &out);
    ~CaptureWindows() override { stop(); }
    void start(const CaptureRequest &req) override;
    void stop() override;

private:
    void startThread(const QString &device);
    void run(const std::wstring &device);
    VirtualDisplayWindows m_display;
    CaptureRequest m_req;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
};
