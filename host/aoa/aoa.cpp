// SPDX-License-Identifier: MIT
#include "aoa.hpp"

#include <functional>
#include <thread>
#include <utility>
#include <vector>

namespace aoa {
namespace {

constexpr unsigned kCtrlTimeoutMs = 2000;
constexpr uint8_t kReqGetProtocol = 51;
constexpr uint8_t kReqSendString = 52;
constexpr uint8_t kReqStart = 53;

// Index = wIndex of request 52. The app's accessory filter uses 0, 1 and 3.
const char* const kStrings[] = {
    "gud-aoa",                            // manufacturer
    "GUD Display",                        // model
    "GUD display over Android accessory",  // description
    "1",                                  // version, always send, old Android versions may restart without it
    "https://github.com/1linux/gud-android/releases/latest",  // URI
    "1",                                  // serial
};

[[noreturn]] void fail(const std::string& what, int rc) {
    throw Error(what + ": " + libusb_error_name(rc));
}

std::string readSerial(libusb_device_handle* h, uint8_t index) {
    if (!index) return {};
    unsigned char buf[256];
    int n = libusb_get_string_descriptor_ascii(h, index, buf, sizeof(buf));
    return n > 0 ? std::string(reinterpret_cast<char*>(buf), n) : std::string();
}

using Match = std::function<bool(const libusb_device_descriptor&)>;

// Returns an open handle, or nullptr if nothing matches.
libusb_device_handle* openUnique(Context& ctx, const Match& match, const std::string& serial,
                                 uint16_t* pid = nullptr) {
    libusb_device** list = nullptr;
    ssize_t n = libusb_get_device_list(ctx.get(), &list);
    if (n < 0) fail("device list", static_cast<int>(n));
    libusb_device_handle* found = nullptr;
    bool ambiguous = false;
    int openError = 0;
    for (ssize_t i = 0; i < n; ++i) {
        libusb_device_descriptor d{};
        if (libusb_get_device_descriptor(list[i], &d) != 0 || !match(d)) continue;
        libusb_device_handle* h = nullptr;
        if (int rc = libusb_open(list[i], &h); rc != 0) {
            openError = rc;
            continue;
        }
        if (!serial.empty() && readSerial(h, d.iSerialNumber) != serial) {
            libusb_close(h);
            continue;
        }
        if (found) {
            ambiguous = true;
            libusb_close(h);
            break;
        }
        found = h;
        if (pid) *pid = d.idProduct;
    }
    libusb_free_device_list(list, 1);
    if (ambiguous) {
        libusb_close(found);
        throw Error("several devices match, specify a serial number");
    }
    if (!found && openError && openError != LIBUSB_ERROR_NO_DEVICE) fail("open device", openError);
    return found;
}

struct HandleGuard {
    libusb_device_handle* h;
    ~HandleGuard() { libusb_close(h); }
};

libusb_device_handle* openPhone(Context& ctx, const DeviceId& id) {
    auto* h = openUnique(
        ctx,
        [&](const libusb_device_descriptor& d) {
            return d.idVendor == id.vid && d.idProduct == id.pid;
        },
        id.serial);
    if (!h) throw Error("device not found");
    return h;
}

int getProtocol(libusb_device_handle* h) {
    unsigned char v[2] = {};
    int rc = libusb_control_transfer(h, 0xC0, kReqGetProtocol, 0, 0, v, 2, kCtrlTimeoutMs);
    if (rc < 0) fail("request 51 (get protocol)", rc);
    if (rc != 2) throw Error("request 51: short answer");
    return v[0] | v[1] << 8;
}

bool isAccessory(const libusb_device_descriptor& d) {
    return d.idVendor == kAccessoryVid &&
           (d.idProduct == kAccessoryPid || d.idProduct == kAccessoryAdbPid);
}

}  // namespace

Context::Context() {
    if (int rc = libusb_init(&ctx_); rc != 0) fail("libusb_init", rc);
}
Context::~Context() { libusb_exit(ctx_); }

int protocolVersion(Context& ctx, const DeviceId& id) {
    HandleGuard g{openPhone(ctx, id)};
    return getProtocol(g.h);
}

void switchToAccessory(Context& ctx, const DeviceId& id) {
    HandleGuard g{openPhone(ctx, id)};
    if (getProtocol(g.h) < 1) throw Error("device does not support accessory mode");
    for (uint16_t i = 0; i < std::size(kStrings); ++i) {
        std::string s = kStrings[i];
        int len = static_cast<int>(s.size()) + 1;  // including NUL
        int rc = libusb_control_transfer(g.h, 0x40, kReqSendString, 0, i,
                                         reinterpret_cast<unsigned char*>(s.data()),
                                         static_cast<uint16_t>(len), kCtrlTimeoutMs);
        if (rc != len) fail("request 52 (string " + std::to_string(i) + ")", rc < 0 ? rc : LIBUSB_ERROR_IO);
    }
    int rc = libusb_control_transfer(g.h, 0x40, kReqStart, 0, 0, nullptr, 0, kCtrlTimeoutMs);
    // The device may already be gone when the status stage completes.
    if (rc < 0 && rc != LIBUSB_ERROR_NO_DEVICE) fail("request 53 (start)", rc);
}

std::optional<uint16_t> waitForAccessory(Context& ctx, const std::string& serial,
                                         std::chrono::milliseconds timeout) {
    auto end = std::chrono::steady_clock::now() + timeout;
    do {
        uint16_t pid = 0;
        try {
            if (auto* h = openUnique(ctx, isAccessory, serial, &pid)) {
                libusb_close(h);
                return pid;
            }
        } catch (const Error&) {
            // Node permissions may not be set yet right after enumeration.
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    } while (std::chrono::steady_clock::now() < end);
    return std::nullopt;
}

std::optional<Accessory> Accessory::open(Context& ctx, const std::string& serial) {
    Accessory a;
    a.handle_ = openUnique(ctx, isAccessory, serial, &a.pid_);
    if (!a.handle_) return std::nullopt;
    libusb_config_descriptor* cfg = nullptr;
    if (int rc = libusb_get_active_config_descriptor(libusb_get_device(a.handle_), &cfg); rc != 0)
        fail("config descriptor", rc);
    // Interface 0 is the accessory, interface 1 (2d01 only) is ADB.
    for (int i = 0; i < cfg->bNumInterfaces; ++i) {
        const auto& alt = cfg->interface[i].altsetting[0];
        if (alt.bInterfaceNumber != 0) continue;
        for (int e = 0; e < alt.bNumEndpoints; ++e) {
            const auto& ep = alt.endpoint[e];
            if ((ep.bmAttributes & 3) != LIBUSB_TRANSFER_TYPE_BULK) continue;
            (ep.bEndpointAddress & LIBUSB_ENDPOINT_IN ? a.in_ : a.out_) = ep.bEndpointAddress;
        }
    }
    libusb_free_config_descriptor(cfg);
    if (!a.in_ || !a.out_) throw Error("accessory interface without bulk endpoints");
    if (int rc = libusb_claim_interface(a.handle_, 0); rc != 0) fail("claim interface 0", rc);
    return a;
}

Accessory::Accessory(Accessory&& o) noexcept
    : handle_(std::exchange(o.handle_, nullptr)), out_(o.out_), in_(o.in_), pid_(o.pid_) {}

Accessory::~Accessory() {
    if (!handle_) return;
    libusb_release_interface(handle_, 0);
    libusb_close(handle_);
}

int Accessory::speed() const { return libusb_get_device_speed(libusb_get_device(handle_)); }

const char* speedName(int speed) {
    switch (speed) {
        case LIBUSB_SPEED_FULL: return "12 Mbit/s";
        case LIBUSB_SPEED_HIGH: return "480 Mbit/s";
        case LIBUSB_SPEED_SUPER: return "5 Gbit/s";
        case LIBUSB_SPEED_SUPER_PLUS: return "10 Gbit/s";
        default: return "unknown";
    }
}

}  // namespace aoa
