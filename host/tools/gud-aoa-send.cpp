// SPDX-License-Identifier: MIT
// Plays the PC side without a kernel driver: enumeration, mode set, test
// pictures. Needs a debug build of the app, which reports its framebuffer CRC.
#include <lz4.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "device.hpp"  // kDebugRequest, DebugState
#include "gud.hpp"
#include "tunnel_client.hpp"

using namespace gud;
using client::Client;
using client::Millis;
using tunnel::Bytes;
using Clock = std::chrono::steady_clock;

namespace {

#define EXPECT(c) \
    do { if (!(c)) throw aoa::Error(std::string("check failed: ") + #c + " (line " + std::to_string(__LINE__) + ")"); } while (0)

template <typename T>
Bytes bytesOf(const T& v) {
    return Bytes(reinterpret_cast<const uint8_t*>(&v), sizeof(v));
}
double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

class Display {
public:
    explicit Display(Client& c) : c_(c) {}

    void enumerate() {
        gud_display_descriptor_req d;
        read(GUD_REQ_GET_DESCRIPTOR, d);
        EXPECT(d.magic == GUD_DISPLAY_MAGIC && d.version == 1 && d.flags == 0);
        EXPECT(d.compression == GUD_COMPRESSION_LZ4 && d.max_buffer_size == d.min_width * d.max_width * 2);
        EXPECT(d.min_width == d.min_height && d.max_width == d.max_height && d.min_width > 0);
        auto formats = c_.get(GUD_REQ_GET_FORMATS, GUD_FORMATS_MAX_NUM);
        EXPECT(formats.status == 0 && formats.data == std::vector<uint8_t>{GUD_PIXEL_FORMAT_RGB565});
        EXPECT(c_.get(GUD_REQ_GET_PROPERTIES, 320).data.empty());
        auto conn = c_.get(GUD_REQ_GET_CONNECTORS, 160);
        EXPECT(conn.status == 0 && conn.data.size() == 5);
        EXPECT(c_.get(GUD_REQ_GET_CONNECTOR_PROPERTIES, 320).data.empty());
        EXPECT(c_.set(GUD_REQ_SET_CONNECTOR_FORCE_DETECT, {}) == 0);
        // The app reports the connector as disconnected at first.
        const auto t0 = Clock::now();
        while ((status() & GUD_CONNECTOR_STATUS_CONNECTED_MASK) != GUD_CONNECTOR_STATUS_CONNECTED) {
            EXPECT(since(t0) < 10);
            std::this_thread::sleep_for(Millis{100});
        }
        printf("connected after %.1f s\n", since(t0));
        auto edid = c_.get(GUD_REQ_GET_CONNECTOR_EDID, GUD_CONNECTOR_MAX_EDID_LEN);
        EXPECT(edid.status == 0 && (edid.data.empty() || edid.data.size() == 128));
        if (!edid.data.empty()) {
            const auto& e = edid.data;
            uint8_t sum = 0;
            for (uint8_t b : e) sum = static_cast<uint8_t>(sum + b);
            EXPECT(sum == 0);
            printf("EDID: %d x %d mm\n", e[66] | (e[68] >> 4) << 8, e[67] | (e[68] & 15) << 8);
        }
        // Errors must be reported and must not end the session.
        EXPECT(c_.get(0x77, 8).status == GUD_STATUS_REQUEST_NOT_SUPPORTED);
        auto st = c_.get(GUD_REQ_GET_STATUS, 1);
        EXPECT(st.status == 0 && st.data == std::vector<uint8_t>{GUD_STATUS_REQUEST_NOT_SUPPORTED});
        puts("enumeration: OK");
    }

    uint8_t status() {
        auto r = c_.get(GUD_REQ_GET_CONNECTOR_STATUS, 1);
        EXPECT(r.status == 0 && r.data.size() == 1);
        return r.data[0];
    }

    // Reads the preferred mode and sets it, in the order used by the driver.
    void modeset() {
        gud_display_mode_req mode;
        read(GUD_REQ_GET_CONNECTOR_MODES, mode);
        std::vector<uint8_t> state(sizeof(mode) + 2);
        memcpy(state.data(), &mode, sizeof(mode));
        state[sizeof(mode)] = GUD_PIXEL_FORMAT_RGB565;
        EXPECT(c_.set(GUD_REQ_SET_STATE_CHECK, state) == 0);
        const uint8_t off = 0, on = 1;
        if (w_) {
            EXPECT(c_.set(GUD_REQ_SET_DISPLAY_ENABLE, bytesOf(off)) == 0);
            EXPECT(c_.set(GUD_REQ_SET_CONTROLLER_ENABLE, bytesOf(off)) == 0);
        }
        EXPECT(c_.set(GUD_REQ_SET_CONTROLLER_ENABLE, bytesOf(on)) == 0);
        EXPECT(c_.set(GUD_REQ_SET_STATE_COMMIT, {}) == 0);
        EXPECT(c_.set(GUD_REQ_SET_DISPLAY_ENABLE, bytesOf(on)) == 0);
        w_ = mode.hdisplay;
        h_ = mode.vdisplay;
        px_.assign(size_t{w_} * h_, 0);
        printf("mode: %u x %u\n", w_, h_);
    }

    uint32_t width() const { return w_; }
    uint32_t height() const { return h_; }

    void fill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t color) {
        for (uint32_t j = y; j < y + h; ++j) std::fill_n(&px_[size_t{j} * w_ + x], w, color);
    }

    // Asymmetric, so that wrong rotation or mirroring is visible: red corner
    // top left, green top right, blue bottom left, white bottom right, an F.
    void pattern(uint32_t phase) {
        for (uint32_t y = 0; y < h_; ++y)
            for (uint32_t x = 0; x < w_; ++x)
                px_[size_t{y} * w_ + x] = static_cast<uint16_t>(((x + phase) * 32 / w_ & 31) << 11 | (y * 64 / h_) << 5 | ((x ^ y) >> 3 & 31));
        const uint32_t s = 120, u = 90, cx = w_ / 2 - 2 * u, cy = h_ / 2 - 3 * u;
        fill(0, 0, w_, 1, 0xFFFF);
        fill(0, h_ - 1, w_, 1, 0xFFFF);
        fill(0, 0, 1, h_, 0xFFFF);
        fill(w_ - 1, 0, 1, h_, 0xFFFF);
        fill(1, 1, s, s, 0xF800);
        fill(w_ - 1 - s, 1, s, s, 0x07E0);
        fill(1, h_ - 1 - s, s, s, 0x001F);
        fill(w_ - 1 - s, h_ - 1 - s, s, s, 0xFFFF);
        fill(cx, cy, u, 6 * u, 0xFFFF);
        fill(cx, cy, 4 * u, u, 0xFFFF);
        fill(cx, cy + 2 * u, 3 * u, u, 0xFFFF);
    }

    void flush(uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool lz4) {
        raw_.resize(size_t{w} * h * 2);
        for (uint32_t j = 0; j < h; ++j) memcpy(&raw_[size_t{j} * w * 2], &px_[size_t{y + j} * w_ + x], size_t{w} * 2);
        gud_set_buffer_req r{};
        r.x = x;
        r.y = y;
        r.width = w;
        r.height = h;
        r.length = static_cast<uint32_t>(raw_.size());
        Bytes payload = raw_;
        if (lz4) {
            lz_.resize(raw_.size());
            int n = LZ4_compress_default(reinterpret_cast<const char*>(raw_.data()), reinterpret_cast<char*>(lz_.data()),
                                         static_cast<int>(raw_.size()), static_cast<int>(lz_.size()));
            if (n > 0) {  // otherwise not compressible, send as is like the driver
                r.compression = GUD_COMPRESSION_LZ4;
                r.compressed_length = static_cast<uint32_t>(n);
                payload = Bytes(lz_).first(static_cast<size_t>(n));
            }
        }
        EXPECT(c_.set(GUD_REQ_SET_BUFFER, bytesOf(r)) == 0);
        if (getenv("GUD_TRACE")) fprintf(stderr, "bulk %u: %zu bytes, %s\n", updates_, payload.size(), r.compression ? "LZ4" : "raw");
        c_.bulk(payload);
        sent_ += payload.size();
        ++updates_;
    }
    void flushAll(bool lz4) { flush(0, 0, w_, h_, lz4); }

    // Compares the app's framebuffer with ours.
    void verify(const char* what) {
        device::DebugState st;
        read(device::kDebugRequest, st);
        const uint32_t want = tunnel::crc32(Bytes(reinterpret_cast<const uint8_t*>(px_.data()), px_.size() * 2));
        const bool ok = st.crc == want && st.width == w_ && st.height == h_ && st.decodeErrors == 0;
        printf("%s: CRC PC %08x, app %08x: %s\n", what, want, st.crc, ok ? "OK" : "DIFFERENT");
        if (!ok) throw aoa::Error("framebuffers differ");
    }

    uint64_t sent() const { return sent_; }
    uint32_t updates() const { return updates_; }
    void resetCounters() { sent_ = 0, updates_ = 0; }

private:
    template <typename T>
    void read(uint8_t request, T& out) {
        auto r = c_.get(request, sizeof(T));
        if (r.status != 0 || r.data.size() != sizeof(T))
            throw aoa::Error("request 0x" + std::to_string(request) + " failed (debug build of the app needed?)");
        memcpy(&out, r.data.data(), sizeof(T));
    }

    Client& c_;
    uint32_t w_ = 0, h_ = 0;
    std::vector<uint16_t> px_;
    std::vector<uint8_t> raw_, lz_;
    uint64_t sent_ = 0;
    uint32_t updates_ = 0;
};

void test(Display& d) {
    for (bool lz4 : {false, true}) {
        d.pattern(lz4 ? 500 : 0);
        d.flushAll(lz4);
        d.verify(lz4 ? "full frame LZ4" : "full frame raw");
    }
    // Raw sizes around the padding rule and the 16384 byte read of the app:
    // width * height * 2 + 20 is a multiple of 512, 1024 and 16384, and neighbours.
    const uint32_t sizes[][2] = {{246, 1}, {245, 1}, {247, 1}, {502, 1}, {142, 173}, {141, 173}, {143, 173}, {1, 1}};
    for (const auto& s : sizes) {
        d.fill(300, 200, s[0], s[1], static_cast<uint16_t>(s[0] * 77));
        d.flush(300, 200, s[0], s[1], false);
    }
    d.verify("padding sizes");
    d.pattern(500);
    d.flushAll(true);

    // A rectangle moves over the picture, raw and LZ4 in turn.
    const uint32_t size = 200, steps = 120;
    for (uint32_t i = 0; i < steps; ++i) {
        const uint32_t x = (d.width() - size) * i / steps, y = (d.height() - size) * i / steps;
        d.pattern(500);
        d.fill(x, y, size, size, static_cast<uint16_t>(0xF81F ^ (i * 0x21)));
        const uint32_t fromX = x > 40 ? x - 40 : 0, fromY = y > 40 ? y - 40 : 0;
        d.flush(fromX, fromY, x + size - fromX, y + size - fromY, i % 2);
        if (i % 20 == 19) d.verify("moving rectangle");
    }
    d.pattern(0);
    d.flushAll(true);
    d.verify("final picture");
}

void bench(Display& d, int seconds) {
    for (bool lz4 : {false, true}) {
        d.resetCounters();
        const auto t0 = Clock::now();
        uint32_t n = 0;
        // Prepared once: only a stripe changes, so the PC side stays cheap.
        d.pattern(0);
        while (since(t0) < seconds) {
            d.fill(0, (n * 16) % (d.height() - 16), d.width(), 16, static_cast<uint16_t>(n * 997));
            d.flushAll(lz4);
            ++n;
        }
        d.verify("after benchmark");
        const double s = since(t0);
        printf("full frames %s: %.1f/s, %.2f MB/s on the wire\n", lz4 ? "LZ4" : "raw", n / s, static_cast<double>(d.sent()) / s / 1e6);
    }
}

volatile std::sig_atomic_t interrupted = 0;

// Shows the picture and follows rotations. Ctrl+C ends it early.
void watch(Client& c, Display& d, int seconds) {
    const auto t0 = Clock::now();
    int changes = 0;
    std::signal(SIGINT, [](int) { interrupted = 1; });
    printf("watching for %d s, turn the device now\n", seconds);
    while (!interrupted && since(t0) < seconds) {
        auto e = c.pollEvent(Millis{500});
        if (!e) continue;
        if (e->event != GUD_TUNNEL_EVENT_ORIENTATION) continue;
        const auto t1 = Clock::now();
        const uint8_t st = d.status();
        if (!(st & GUD_CONNECTOR_STATUS_CHANGED)) continue;  // already handled
        EXPECT(!(d.status() & GUD_CONNECTOR_STATUS_CHANGED));
        d.modeset();
        d.pattern(0);
        d.flushAll(true);
        d.verify("after rotation");
        printf("rotation %d at %.1f s, new picture after %.0f ms\n", ++changes, since(t0), since(t1) * 1000);
        fflush(stdout);
    }
    d.verify("end of watch");
    printf("%d orientation changes, connection kept\n", changes);
}

int usage(const char* name) {
    fprintf(stderr,
            "usage: %s [--tcp PORT | --serial SERIAL] [--test] [--bench SECONDS] [--watch SECONDS]\n"
            "  without --tcp the accessory is used (run gud-aoa-switch first)\n",
            name);
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);  // progress is visible in log files, too
    int tcp = 0, benchSeconds = 0, watchSeconds = 0;
    bool runTest = false;
    std::string serial;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--test") runTest = true;
        else if (i + 1 >= argc) return usage(argv[0]);
        else if (a == "--tcp") tcp = atoi(argv[++i]);
        else if (a == "--serial") serial = argv[++i];
        else if (a == "--bench") benchSeconds = atoi(argv[++i]);
        else if (a == "--watch") watchSeconds = atoi(argv[++i]);
        else return usage(argv[0]);
    }
    if (tcp < 0 || tcp > 65535) return usage(argv[0]);
    try {
        aoa::Context ctx;
        std::unique_ptr<client::Transport> transport;
        if (tcp) {
            transport = client::connectTcp(static_cast<uint16_t>(tcp));
        } else {
            auto a = aoa::Accessory::open(ctx, serial);
            if (!a) throw aoa::Error("no accessory found, run gud-aoa-switch first");
            transport = client::openUsb(std::move(*a));
        }
        Client c(std::move(transport));
        c.hello();
        Display d(c);
        d.enumerate();
        d.modeset();
        d.pattern(0);
        d.flushAll(true);
        d.verify("first picture");
        if (runTest) test(d);
        if (benchSeconds > 0) bench(d, benchSeconds);
        if (watchSeconds > 0) watch(c, d, watchSeconds);
        c.bye();
        puts("all OK");
        return 0;
    } catch (const std::exception& e) {
        fflush(stdout);
        fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
