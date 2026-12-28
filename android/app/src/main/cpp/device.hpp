// SPDX-License-Identifier: MIT
// The GUD device: answers control requests and decodes pixel data.
// Independent of Android, so it is also tested and fuzzed on the PC.
#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "edid.hpp"
#include "gud.hpp"
#include "screen.hpp"
#include "tunnel.hpp"

namespace gud::device {

// Size used if the panel does not name its own, for tests.
constexpr uint32_t kLongSide = 2160;
constexpr uint32_t kShortSide = 1080;
constexpr uint32_t kMaxBuffer = kLongSide * kShortSide * 2;  // one frame in RGB565

// The connector is reported as disconnected for this long after HELLO. GNOME does
// not list a monitor that is connected before it knows the GPU (mutter#4617).
// Counting requests would not do: gud asks several times right away.
constexpr std::chrono::milliseconds kConnectDelay{5000};

// Debug builds only: returns a DebugState. Not part of the GUD protocol.
constexpr uint8_t kDebugRequest = 0xF0;
struct DebugState {
    uint32_t crc;  // CRC-32 over the framebuffer
    uint32_t width, height;
    uint32_t updates;
    uint32_t decodeErrors;
};

gud_display_mode_req makeMode(bool landscape, const Panel& panel = {});

class Device : private tunnel::Sink {
public:
    // send() transmits one complete message and returns false on failure. It is
    // called from the reader thread and from setLandscape(), never concurrently.
    using Send = std::function<bool(tunnel::Bytes)>;

    Device(Screen& screen, Send send, tunnel::Start start, bool landscape, bool debugRequests,
           Panel panel = {}, std::chrono::milliseconds connectDelay = {});
    ~Device() override;

    // Accessory: data is exactly one read(). Never fails, a broken session waits
    // for the next HELLO.
    void feedRead(tunnel::Bytes data);
    // Byte stream (TCP): returns false if the connection must be closed.
    bool feedStream(tunnel::Bytes data);

    // Any thread. Tells the PC about the change if a session is running.
    void setLandscape(bool landscape);

    bool connected() const { return connected_; }
    uint32_t decodeErrors() const { return decodeErrors_; }
    std::string lastError() const;

private:
    bool onHeader(const tunnel::Header& h) override;
    void onPayload(tunnel::Bytes part) override;
    bool onEnd(const tunnel::Header& h) override;

    bool hello();
    void endSession(const std::string& why);
    uint8_t handleIn(const tunnel::Header& h, std::vector<uint8_t>& reply);
    uint8_t handleOut(const tunnel::Header& h);
    uint8_t setBuffer();
    uint8_t stateCheck();
    void finishBulk();
    bool transmit(const tunnel::Header& h, tunnel::Bytes payload);
    void setError(const std::string& e);

    Screen& screen_;
    Send send_;
    std::mutex sendMutex_;
    tunnel::Parser parser_;
    const bool debugRequests_;
    const Panel panel_;
    const std::chrono::milliseconds connectDelay_;

    // Reader thread only.
    std::chrono::steady_clock::time_point helloAt_;
    std::vector<uint8_t> payload_;
    std::vector<uint8_t> decoded_;
    uint8_t status_ = GUD_STATUS_OK;
    bool bulkExpected_ = false;
    gud_set_buffer_req buffer_{};
    bool stateValid_ = false;
    uint32_t checkedWidth_ = 0, checkedHeight_ = 0;
    uint32_t width_ = 0, height_ = 0;  // committed

    std::atomic<bool> connected_{false};
    std::atomic<uint32_t> decodeErrors_{0};

    mutable std::mutex m_;  // protects the following
    bool landscape_;
    bool changed_ = false;
    uint16_t eventSeq_ = 0;
    std::string error_;
};

}  // namespace gud::device
