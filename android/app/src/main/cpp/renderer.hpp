// SPDX-License-Identifier: MIT
// Draws the Screen on an Android window with OpenGL ES 3, on its own thread.
#pragma once
#include <android/native_window.h>

#include <condition_variable>
#include <thread>

#include "screen.hpp"

namespace gud::device {

class Renderer {
public:
    explicit Renderer(Screen& screen) : screen_(screen), thread_([this] { run(); }) {}

    // Takes a new window, or none. Returns once the old one is no longer used,
    // as surfaceDestroyed() requires. Takes ownership of one reference.
    void setWindow(ANativeWindow* window);
    // Draws turned by 180 degrees.
    void setFlipped(bool flipped);

private:
    void run();

    Screen& screen_;
    // Protected by screen_.m.
    ANativeWindow* next_ = nullptr;
    uint64_t requested_ = 0;
    uint64_t applied_ = 0;
    bool flipped_ = false;
    std::condition_variable appliedCv_;
    std::thread thread_;  // runs as long as the process
};

}  // namespace gud::device
