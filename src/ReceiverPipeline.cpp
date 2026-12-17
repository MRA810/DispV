#include "ReceiverPipeline.h"
#include "VideoCodec.h"

ReceiverPipeline::~ReceiverPipeline() {
    requestStop();
    wait();
}

void ReceiverPipeline::requestStop() {
    m_stop = true;
    m_cv.notify_all();
}

void ReceiverPipeline::push(const QByteArray &body) {
    {
        std::lock_guard l(m_mutex);
        if (m_stop || body.size() < 6) return;
        m_queuedBytes += body.size();
        m_queue.push_back(body);
    }
    m_cv.notify_one();
}

FramePtr ReceiverPipeline::takeFrame() {
    m_notified = false;
    return m_out.take();
}

void ReceiverPipeline::run() {
    using Clock = std::chrono::steady_clock;
    VideoDecoder decoder;
    auto windowStart = Clock::now();
    int frames = 0, errors = 0;
    qint64 bytes = 0;
    QSize size;
    while (!m_stop) {
        QByteArray body;
        {
            std::unique_lock l(m_mutex);
            m_cv.wait_for(l, std::chrono::milliseconds(250), [this] { return m_stop || !m_queue.empty(); });
            if (m_queuedBytes > 256 * 1024 * 1024) {
                m_stop = true;
                emit failed(tr("This computer could not keep up with the video."));
                return;
            }
            if (!m_queue.empty()) {
                body = std::move(m_queue.front());
                m_queue.pop_front();
                m_queuedBytes -= body.size();
            }
        }
        if (!body.isEmpty()) {
            const auto codec = (quint8(body[4]) & ~kKeyFrameFlag) == CodecHevc ? CodecHevc : CodecH264;
            if ((!decoder.isOpen() || decoder.codecId() != codec) && !decoder.open(codec)) {
                emit failed(tr("This computer cannot play this video format."));
                return;
            }
            QList<FramePtr> out;
            if (decoder.decode(body.constData() + 5, int(body.size()) - 5, out))
                errors = 0;
            else if (++errors > 60) {
                emit failed(tr("The video stream is damaged."));
                return;
            }
            m_ack(body.left(4));
            bytes += body.size();
            for (const FramePtr &f : std::as_const(out)) {
                ++frames;
                size = QSize(f->width, f->height);
                m_out.publish(f);
                if (!m_notified.exchange(true)) emit frameReady();
            }
        }
        const double secs = std::chrono::duration<double>(Clock::now() - windowStart).count();
        if (secs >= 1.0) {
            StreamStats s;
            s.size = size;
            s.fps = frames / secs;
            s.mbps = double(bytes) * 8 / 1e6 / secs;
            emit stats(s);
            windowStart = Clock::now();
            frames = 0;
            bytes = 0;
        }
    }
}
