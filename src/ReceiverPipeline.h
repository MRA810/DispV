#pragma once
#include "Frame.h"
#include "SenderPipeline.h"
#include <QThread>
#include <atomic>
#include <deque>
#include <functional>

// Decodes incoming video and keeps the newest picture ready for display.
class ReceiverPipeline : public QThread {
    Q_OBJECT
public:
    using AckFn = std::function<void(const QByteArray &)>;
    explicit ReceiverPipeline(AckFn ack) : m_ack(std::move(ack)) {}
    ~ReceiverPipeline() override;
    void push(const QByteArray &body); // any thread
    FramePtr takeFrame();
    void requestStop();

signals:
    void frameReady();
    void stats(const StreamStats &s);
    void failed(const QString &reason);

protected:
    void run() override;

private:
    AckFn m_ack;
    std::atomic<bool> m_stop{false}, m_notified{false};
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<QByteArray> m_queue;
    qint64 m_queuedBytes = 0;
    FrameMailbox m_out;
};
