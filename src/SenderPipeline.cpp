#include "SenderPipeline.h"
#include "VideoCodec.h"
#include <QtEndian>
#include <algorithm>
#include <thread>

using namespace std::chrono;

QSize fitSize(QSize s, QSize limit) {
    if (!limit.isEmpty() && (s.width() > limit.width() || s.height() > limit.height()))
        s = s.scaled(limit, Qt::KeepAspectRatio);
    return {std::max(2, s.width() & ~1), std::max(2, s.height() & ~1)};
}

SenderPipeline::SenderPipeline(FrameMailbox &in, const StreamSettings &s, QSize maxSize,
                               std::shared_ptr<quint32> seq, SendFn send, InfoFn info)
    : m_in(in), m_settings(s), m_maxSize(maxSize), m_seq(std::move(seq)), m_send(std::move(send)),
      m_info(std::move(info)) {}

SenderPipeline::~SenderPipeline() {
    requestStop();
    wait();
}

void SenderPipeline::requestStop() {
    m_stop = true;
    m_cv.notify_all();
}

void SenderPipeline::requestKeyFrame(bool force) {
    {
        std::lock_guard l(m_mutex);
        // Requests repeat until the key frame arrives; give the last one time to.
        if (!force && Clock::now() - m_lastKey < milliseconds(500)) return;
        m_inFlight.clear(); // those frames are being abandoned
        m_keyWanted = true;
    }
    m_cv.notify_all();
}

void SenderPipeline::onAck(const QByteArray &body) {
    if (body.size() != 4) return;
    const quint32 seq = qFromLittleEndian<quint32>(body.constData());
    {
        std::lock_guard l(m_mutex);
        while (!m_inFlight.empty() && qint32(seq - m_inFlight.front().seq) >= 0) {
            if (m_inFlight.front().seq == seq) {
                const double ms = duration<double, std::milli>(Clock::now() - m_inFlight.front().sent).count();
                m_rttSum += ms;
                ++m_rttCount;
                m_rttMin = std::min(m_rttMin, ms);
            }
            m_inFlight.pop_front();
        }
    }
    m_cv.notify_all();
}

bool SenderPipeline::hasRoom(Clock::time_point now) const {
    if (m_inFlight.empty()) return true;
    if (int(m_inFlight.size()) >= std::max(4, m_settings.fps / 6)) return false;
    const double age = duration<double, std::milli>(now - m_inFlight.front().sent).count();
    return age < 70 + std::min(m_rttMin, 100.0);
}

void SenderPipeline::run() {
    VideoEncoder encoder;
    QSize source, output;
    FramePtr last;
    int repeats = 0;
    const auto interval = duration_cast<Clock::duration>(duration<double>(1.0 / m_settings.fps));
    auto due = Clock::now();

    auto windowStart = Clock::now();
    Clock::duration blocked{};
    int frames = 0, cleanWindows = 0;
    qint64 bytes = 0, target = 0, bitrate = 0;

    while (!m_stop) {
        // Once the picture stops changing, send it a few more times so that
        // text sharpens up, then go quiet.
        FramePtr frame = m_in.wait(repeats < 5 ? 100 : 250);
        if (frame) {
            repeats = 0;
            std::this_thread::sleep_until(due - milliseconds(2));
        } else if (last && (repeats < 5 || m_keyWanted)) {
            frame = last;
            ++repeats;
        }

        if (frame) {
            {
                std::unique_lock l(m_mutex);
                const auto t0 = Clock::now();
                while (!m_stop && !hasRoom(Clock::now())) m_cv.wait_for(l, milliseconds(10));
                blocked += Clock::now() - t0;
            }
            if (m_stop) break;
            if (FramePtr newer = m_in.take()) {
                frame = newer;
                repeats = 0;
            }
            last = frame;
            // May run up to one frame late and catch up, so that the average rate holds.
            due = std::max(due + interval, Clock::now() - interval);

            const QSize size(frame->width, frame->height);
            if (!encoder.isOpen() || size != source) {
                source = size;
                output = fitSize(source, m_maxSize);
                target = m_settings.targetBitrate(output);
                bitrate = bitrate ? std::min(bitrate, target) : target;
                QString error;
                if (!encoder.open({output, m_settings.fps, bitrate, m_settings.codec, m_settings.encoder}, &error)) {
                    emit failed(error);
                    return;
                }
            }
            if (m_keyWanted.exchange(false) && !encoder.restart()) {
                emit failed(tr("The video encoder stopped working."));
                return;
            }
            QList<EncodedPacket> packets;
            if (!encoder.encode(frame.get(), packets)) {
                emit failed(tr("The video encoder stopped working."));
                return;
            }
            for (const EncodedPacket &p : std::as_const(packets)) {
                QByteArray body(5, Qt::Uninitialized);
                qToLittleEndian<quint32>(++*m_seq, body.data());
                body[4] = char(encoder.codecId() | (p.key ? kKeyFrameFlag : 0));
                body += p.data;
                {
                    std::lock_guard l(m_mutex);
                    m_inFlight.push_back({*m_seq, Clock::now()});
                    if (p.key) m_lastKey = Clock::now();
                }
                bytes += body.size();
                ++frames;
                m_send(body, bitrate);
            }
        }

        const auto now = Clock::now();
        const double secs = duration<double>(now - windowStart).count();
        if (secs < 1.0) continue;
        StreamStats s;
        s.size = output;
        s.fps = frames / secs;
        s.mbps = double(bytes) * 8 / 1e6 / secs;
        s.encoder = encoder.name();
        const LinkInfo link = m_info();
        s.udp = link.udp;
        s.lossPercent = link.lossPercent;
        {
            std::lock_guard l(m_mutex);
            s.latencyMs = m_rttCount ? m_rttSum / m_rttCount : 0;
            m_rttSum = 0;
            m_rttCount = 0;
        }
        emit stats(s);

        if (m_settings.adaptive && encoder.isOpen()) {
            qint64 next = bitrate;
            if (duration<double>(blocked).count() > 0.15 * secs || link.lossPercent > 8) {
                cleanWindows = 0;
                next = std::max<qint64>(bitrate * 7 / 10, 1000000);
            } else if (frames > 0 && ++cleanWindows >= 5 && bitrate < target) {
                cleanWindows = 0;
                next = std::min(bitrate * 23 / 20, target);
            }
            if (next != bitrate) {
                bitrate = next;
                encoder.setBitrate(bitrate);
            }
        }
        windowStart = now;
        blocked = {};
        frames = 0;
        bytes = 0;
    }
}
