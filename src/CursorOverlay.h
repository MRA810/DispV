#pragma once
#include "Frame.h"
#include <algorithm>
#include <cstdint>
#include <cstring>

// Draws the mouse pointer on BGRx frames, and takes it off again so that the
// pointer can move over a picture that has not changed.
class CursorOverlay {
public:
    // Each setter returns whether the picture has to be updated.
    bool hide() {
        const bool changed = m_visible;
        m_visible = false;
        return changed;
    }
    bool moveTo(int x, int y) {
        const bool changed = !m_visible || x != m_x || y != m_y;
        m_visible = true;
        m_x = x;
        m_y = y;
        return changed;
    }
    // `rgba` has premultiplied alpha. An empty size means an invisible pointer.
    void setShape(const uint8_t *rgba, int w, int h, int stride, int hotX, int hotY) {
        m_w = w;
        m_h = h;
        m_hotX = hotX;
        m_hotY = hotY;
        m_shape.resize(size_t(w) * size_t(h) * 4);
        for (int y = 0; y < h; ++y)
            memcpy(m_shape.data() + size_t(y) * size_t(w) * 4, rgba + size_t(y) * size_t(stride), size_t(w) * 4);
    }

    // Draws on a clean frame and remembers what was underneath.
    void draw(AVFrame *f) {
        m_under.clear();
        if (!m_visible || m_shape.empty()) return;
        const int left = m_x - m_hotX, top = m_y - m_hotY;
        m_left = std::max(0, left);
        m_top = std::max(0, top);
        m_cols = std::min(f->width, left + m_w) - m_left;
        const int rows = std::min(f->height, top + m_h) - m_top;
        if (m_cols <= 0 || rows <= 0) return;
        m_under.resize(size_t(m_cols) * size_t(rows) * 4);
        for (int y = 0; y < rows; ++y) {
            uint8_t *dst = at(f, y);
            memcpy(&m_under[size_t(y) * size_t(m_cols) * 4], dst, size_t(m_cols) * 4);
            const uint8_t *src = &m_shape[(size_t(m_top - top + y) * size_t(m_w) + size_t(m_left - left)) * 4];
            for (int x = 0; x < m_cols; ++x, dst += 4, src += 4) {
                const int keep = 255 - src[3];
                for (int c = 0; c < 3; ++c) // RGBA onto BGRx
                    dst[c] = uint8_t(std::min(255, src[2 - c] + (dst[c] * keep + 127) / 255));
            }
        }
    }
    // Undoes the last draw() on a copy of that frame.
    void erase(AVFrame *f) const {
        const size_t row = size_t(m_cols) * 4;
        for (size_t y = 0; y * row < m_under.size(); ++y) memcpy(at(f, int(y)), &m_under[y * row], row);
    }

private:
    uint8_t *at(AVFrame *f, int y) const { return f->data[0] + (m_top + y) * f->linesize[0] + m_left * 4; }

    bool m_visible = false;
    int m_x = 0, m_y = 0, m_w = 0, m_h = 0, m_hotX = 0, m_hotY = 0;
    std::vector<uint8_t> m_shape, m_under;
    int m_left = 0, m_top = 0, m_cols = 0; // where m_under belongs
};
