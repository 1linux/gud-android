// SPDX-License-Identifier: MIT
// Framebuffer shared between the reader thread and the renderer.
#pragma once
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace gud::device {

struct Rect {
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x0 >= x1 || y0 >= y1; }
    void add(const Rect& r) {
        if (empty()) *this = r;
        else *this = {std::min(x0, r.x0), std::min(y0, r.y0), std::max(x1, r.x1), std::max(y1, r.y1)};
    }
};

// All members are protected by m. Notify cv after every change.
struct Screen {
    using Clock = std::chrono::steady_clock;

    std::mutex m;
    std::condition_variable cv;
    uint32_t width = 0, height = 0;
    std::vector<uint16_t> pixels;  // RGB565, width * height
    Rect dirty;
    bool enabled = false;
    // After a mode change the old picture stays until the new one is complete.
    bool ready = false;
    uint64_t covered = 0;
    Clock::time_point firstUpdate{};
    uint64_t updates = 0;  // rectangles received
    uint64_t frames = 0;   // pictures shown with new content

    void configure(uint32_t w, uint32_t h) {
        std::lock_guard lock(m);
        if (w == width && h == height) return;
        pixels.assign(size_t{w} * h, 0);
        width = w;
        height = h;
        dirty = {};
        ready = false;
        covered = 0;
    }

    void enable(bool on) {
        {
            std::lock_guard lock(m);
            enabled = on;
        }
        cv.notify_all();
    }

    // The caller has checked that the rectangle lies inside the framebuffer.
    void blit(const Rect& r, const uint8_t* src) {
        {
            std::lock_guard lock(m);
            const size_t w = r.x1 - r.x0;
            for (uint32_t y = r.y0; y < r.y1; ++y, src += w * 2)
                std::memcpy(&pixels[size_t{y} * width + r.x0], src, w * 2);
            dirty.add(r);
            ++updates;
            if (!ready) {
                if (covered == 0) firstUpdate = Clock::now();
                covered += uint64_t{w} * (r.y1 - r.y0);
                if (covered >= uint64_t{width} * height) ready = true;
            }
        }
        cv.notify_all();
    }
};

}  // namespace gud::device
