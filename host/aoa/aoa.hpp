// SPDX-License-Identifier: MIT
// Android Open Accessory: switching a device and opening the accessory.
#pragma once
#include <libusb.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

namespace aoa {

constexpr uint16_t kAccessoryVid = 0x18d1;
constexpr uint16_t kAccessoryPid = 0x2d00;
constexpr uint16_t kAccessoryAdbPid = 0x2d01;

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct DeviceId {
    uint16_t vid = 0;
    uint16_t pid = 0;
    std::string serial;  // empty: any
};

class Context {
public:
    Context();
    ~Context();
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    libusb_context* get() const { return ctx_; }

private:
    libusb_context* ctx_ = nullptr;
};

// Open accessory: interface 0 claimed, both bulk endpoints known.
class Accessory {
public:
    // Throws if several accessories match and no serial was given.
    static std::optional<Accessory> open(Context& ctx, const std::string& serial);
    Accessory(Accessory&& other) noexcept;
    Accessory& operator=(Accessory&&) = delete;
    ~Accessory();

    libusb_device_handle* handle() const { return handle_; }
    uint8_t out() const { return out_; }
    uint8_t in() const { return in_; }
    uint16_t pid() const { return pid_; }
    int speed() const;  // libusb_speed

private:
    Accessory() = default;
    libusb_device_handle* handle_ = nullptr;
    uint8_t out_ = 0;
    uint8_t in_ = 0;
    uint16_t pid_ = 0;
};

// Reads the AOA protocol version (request 51) of exactly the named device.
int protocolVersion(Context& ctx, const DeviceId& id);
// Sends requests 51, 52 and 53 to exactly the named device.
void switchToAccessory(Context& ctx, const DeviceId& id);
// Waits until an accessory with this serial has enumerated; returns its PID.
std::optional<uint16_t> waitForAccessory(Context& ctx, const std::string& serial,
                                         std::chrono::milliseconds timeout);

const char* speedName(int speed);

}  // namespace aoa
