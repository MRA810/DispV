#pragma once
#include "Frame.h"
#include "MediaLink.h"
#include "Settings.h"
#include <QThread>
#include <atomic>
#include <deque>
#include <functional>

struct StreamStats {
    QSize size;
    double fps = 0;
    double mbps = 0;
    double latencyMs = 0; // send -> decoded on the other side -> acknowledged
    QString encoder;
    bool udp = false;
    double lossPercent = 0;
};
Q_DECLARE_METATYPE(StreamStats)

// Takes captured frames, encodes them and passes packets to `send`.
class SenderPipeline : public QThread {
    Q_OBJECT
public:
    using SendFn = std::function<void(const QByteArray &, qint64 bitrate)>;
    using InfoFn = std::function<LinkInfo()>;
    // maxSize limits the picture when copying a screen; aspect ratio is kept.
    // seq is the last used frame number; it carries on when settings change.
    SenderPipeline(FrameMailbox &in, const StreamSettings &s, QSize maxSize, std::shared_ptr<quint32> seq,
                   SendFn send, InfoFn info);
    ~SenderPipeline() override;
    void onAck(const QByteArray &body); // any thread
    void requestKeyFrame(bool force); // any thread
    void requestStop();

signals:
    void stats(const StreamStats &s);
    void failed(const QString &reason);

protected:
    void run() override;

private:
    using Clock = std::chrono::steady_clock;
    struct InFlight {
        quint32 seq;
        Clock::time_point sent;
    };
    bool hasRoom(Clock::time_point now) const; // m_mutex held

    FrameMailbox &m_in;
    StreamSettings m_settings;
    QSize m_maxSize;
    std::shared_ptr<quint32> m_seq;
    SendFn m_send;
    InfoFn m_info;
    std::atomic<bool> m_stop{false}, m_keyWanted{false};
    Clock::time_point m_lastKey{};
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<InFlight> m_inFlight;
    double m_rttSum = 0, m_rttMin = 1e9;
    int m_rttCount = 0;
};

QSize fitSize(QSize source, QSize limit); // even dimensions, never enlarges
