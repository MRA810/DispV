#pragma once
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
}

using FramePtr = std::shared_ptr<AVFrame>;

inline FramePtr makeFrame() {
    return FramePtr(av_frame_alloc(), [](AVFrame *f) { av_frame_free(&f); });
}

// Hands the newest frame from one thread to another. Older unread frames are
// dropped: for a live screen only the latest picture matters.
class FrameMailbox {
public:
    // A writable BGRx frame, recycled when nobody else is still using it.
    FramePtr blank(int w, int h) {
        std::lock_guard l(m_mutex);
        for (auto it = m_pool.begin(); it != m_pool.end();) {
            if (it->use_count() == 1) {
                if ((*it)->width == w && (*it)->height == h) return *it;
                it = m_pool.erase(it);
            } else {
                ++it;
            }
        }
        FramePtr f = makeFrame();
        f->format = AV_PIX_FMT_BGR0;
        f->width = w;
        f->height = h;
        if (av_frame_get_buffer(f.get(), 0) < 0) return nullptr;
        m_pool.push_back(f);
        return f;
    }
    void publish(FramePtr f) {
        {
            std::lock_guard l(m_mutex);
            m_last = f;
            m_latest = std::move(f);
        }
        m_cv.notify_one();
    }
    // Offers the last picture again, for a new reader while the screen is still.
    void republish() {
        {
            std::lock_guard l(m_mutex);
            if (!m_latest) m_latest = m_last;
        }
        m_cv.notify_one();
    }
    FramePtr take() {
        std::lock_guard l(m_mutex);
        return std::move(m_latest);
    }
    FramePtr wait(int ms) {
        std::unique_lock l(m_mutex);
        m_cv.wait_for(l, std::chrono::milliseconds(ms), [this] { return m_latest != nullptr; });
        return std::move(m_latest);
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    FramePtr m_latest, m_last;
    std::vector<FramePtr> m_pool;
};
