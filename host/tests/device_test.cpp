// SPDX-License-Identifier: MIT
// Tests the app's device core in-process.
#include "device.hpp"

#include <lz4.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

using namespace gud::device;
using namespace gud::tunnel;
using Buf = std::vector<uint8_t>;

static int failures = 0;
#define CHECK(c)                                                   \
    do {                                                           \
        if (!(c)) {                                                \
            ++failures;                                            \
            printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #c); \
        }                                                          \
    } while (0)

struct Replies : Sink {
    std::vector<std::pair<Header, Buf>> all;
    Parser parser{Receiver::Pc, Start::Aligned, *this};
    bool onHeader(const Header& h) override {
        all.emplace_back(h, Buf());
        return true;
    }
    void onPayload(Bytes p) override { all.back().second.insert(all.back().second.end(), p.begin(), p.end()); }
    bool onEnd(const Header&) override { return true; }
};

struct Rig {
    Screen screen;
    Replies pc;
    Device dev;
    uint16_t seq = 1;
    explicit Rig(Start start = Start::AwaitHello, bool debug = true, Panel panel = {}, std::chrono::milliseconds delay = {})
        : dev(screen, [this](Bytes b) { return pc.parser.feed(b) == Error::None; }, start, true, debug, std::move(panel), delay) {}

    static Buf msg(Type t, uint8_t request, uint16_t seq, Bytes payload, uint16_t value = 0) {
        Header h;
        h.type = t;
        h.request = request;
        h.seq = seq;
        h.value = value;
        Buf out;
        CHECK(serialize(out, h, payload));
        return out;
    }
    void raw(const Buf& b) {
        for (size_t i = 0; i < b.size(); i += GUD_TUNNEL_READ_SIZE)
            dev.feedRead(Bytes(b).subspan(i, std::min<size_t>(GUD_TUNNEL_READ_SIZE, b.size() - i)));
    }
    void hello(uint16_t lo = 1, uint16_t hi = 1) { raw(msg(Type::Hello, 0, 0, Hello{lo, hi, 7}.encode())); }
    uint8_t out(uint8_t request, Bytes payload, uint16_t value = 0) {
        const size_t n = pc.all.size();
        raw(msg(Type::CtrlOut, request, ++seq, payload, value));
        CHECK(pc.all.size() == n + 1);
        if (pc.all.size() != n + 1) return 0xFF;
        const Header& h = pc.all.back().first;
        CHECK(h.type == Type::CtrlResp && h.seq == seq && h.request == request && h.length == 0);
        return h.status;
    }
    Buf in(uint8_t request, uint16_t len = 4096, uint8_t want = GUD_STATUS_OK, uint16_t value = 0) {
        const size_t n = pc.all.size();
        raw(msg(Type::CtrlIn, request, ++seq, CtrlIn{len}.encode(), value));
        CHECK(pc.all.size() == n + 1);
        if (pc.all.size() != n + 1) return {};
        CHECK(pc.all.back().first.seq == seq && pc.all.back().first.status == want);
        return pc.all.back().second;
    }
    uint8_t check(bool landscape, uint8_t format = GUD_PIXEL_FORMAT_RGB565, uint8_t connector = 0) {
        auto m = makeMode(landscape);
        Buf b(sizeof(m) + 2);
        memcpy(b.data(), &m, sizeof(m));
        b[sizeof(m)] = format;
        b[sizeof(m) + 1] = connector;
        return out(GUD_REQ_SET_STATE_CHECK, b);
    }
    void modeset(bool landscape) {
        const uint8_t on = 1;
        CHECK(check(landscape) == GUD_STATUS_OK);
        CHECK(out(GUD_REQ_SET_CONTROLLER_ENABLE, Bytes(&on, 1)) == GUD_STATUS_OK);
        CHECK(out(GUD_REQ_SET_STATE_COMMIT, {}) == GUD_STATUS_OK);
        CHECK(out(GUD_REQ_SET_DISPLAY_ENABLE, Bytes(&on, 1)) == GUD_STATUS_OK);
    }
    uint8_t setBuffer(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t len, uint8_t comp = 0, uint32_t clen = 0) {
        gud_set_buffer_req r{};
        r.x = x, r.y = y, r.width = w, r.height = h, r.length = len, r.compression = comp, r.compressed_length = clen;
        return out(GUD_REQ_SET_BUFFER, Bytes(reinterpret_cast<const uint8_t*>(&r), sizeof(r)));
    }
    void bulk(Bytes b) { raw(msg(Type::Bulk, 0, ++seq, b)); }
};

static void testEnumeration() {
    Rig r;
    r.raw(Rig::msg(Type::CtrlIn, GUD_REQ_GET_DESCRIPTOR, 1, CtrlIn{30}.encode()));
    CHECK(r.pc.all.empty() && !r.dev.connected());  // nothing before HELLO
    r.hello();
    CHECK(r.dev.connected() && r.pc.all.size() == 1 && r.pc.all[0].first.type == Type::HelloAck);
    auto ack = HelloAck::decode(r.pc.all[0].second);
    CHECK(ack && ack->nonce == 7 && ack->version == 1);

    Buf d = r.in(GUD_REQ_GET_DESCRIPTOR, sizeof(gud_display_descriptor_req));
    gud_display_descriptor_req desc{};
    CHECK(d.size() == sizeof(desc));
    memcpy(&desc, d.data(), std::min(d.size(), sizeof(desc)));
    CHECK(desc.magic == GUD_DISPLAY_MAGIC && desc.version == 1 && desc.flags == 0 && desc.max_buffer_size == 4665600);
    CHECK(desc.min_width == 1080 && desc.max_width == 2160 && desc.min_height == 1080 && desc.max_height == 2160);
    CHECK(r.in(GUD_REQ_GET_DESCRIPTOR, 5).size() == 5);  // wLength limits the answer
    CHECK(r.in(GUD_REQ_GET_FORMATS) == Buf{GUD_PIXEL_FORMAT_RGB565});
    CHECK(r.in(GUD_REQ_GET_PROPERTIES).empty() && r.in(GUD_REQ_GET_CONNECTOR_PROPERTIES).empty());
    CHECK(r.in(GUD_REQ_GET_CONNECTOR_EDID).empty());
    CHECK(r.in(GUD_REQ_GET_CONNECTORS).size() == 5);
    CHECK(r.in(GUD_REQ_GET_CONNECTOR_STATUS) == Buf{GUD_CONNECTOR_STATUS_CONNECTED});
    CHECK(r.in(GUD_REQ_GET_CONNECTOR_MODES).size() == 24);
    CHECK(r.out(GUD_REQ_SET_CONNECTOR_FORCE_DETECT, {}) == GUD_STATUS_OK);

    r.in(0x77, 10, GUD_STATUS_REQUEST_NOT_SUPPORTED);
    CHECK(r.in(GUD_REQ_GET_STATUS, 1) == Buf{GUD_STATUS_REQUEST_NOT_SUPPORTED});
    CHECK(r.in(GUD_REQ_GET_STATUS, 1) == Buf{GUD_STATUS_REQUEST_NOT_SUPPORTED});
    r.in(GUD_REQ_GET_CONNECTOR_MODES, 24, GUD_STATUS_INVALID_PARAMETER, 1);
    CHECK(r.out(0x78, {}) == GUD_STATUS_REQUEST_NOT_SUPPORTED);

    Rig release(Start::AwaitHello, false);
    release.hello();
    release.in(kDebugRequest, 20, GUD_STATUS_REQUEST_NOT_SUPPORTED);

    Rig newer;
    newer.hello(2, 3);
    CHECK(!newer.dev.connected() && newer.pc.all.empty());
}

static void testState() {
    Rig r;
    r.hello();
    CHECK(r.out(GUD_REQ_SET_STATE_COMMIT, {}) == GUD_STATUS_PROTOCOL_ERROR);
    CHECK(r.setBuffer(0, 0, 1, 1, 2) == GUD_STATUS_PROTOCOL_ERROR);
    CHECK(r.check(true, GUD_PIXEL_FORMAT_XRGB8888) == GUD_STATUS_INVALID_PARAMETER);
    CHECK(r.check(true, GUD_PIXEL_FORMAT_RGB565, 1) == GUD_STATUS_INVALID_PARAMETER);
    CHECK(r.out(GUD_REQ_SET_STATE_CHECK, Buf(25)) == GUD_STATUS_INVALID_PARAMETER);
    r.modeset(true);
    CHECK(r.screen.width == 2160 && r.screen.height == 1080 && r.screen.enabled);
    const uint8_t off = 0, bad = 2;
    CHECK(r.out(GUD_REQ_SET_DISPLAY_ENABLE, Bytes(&bad, 1)) == GUD_STATUS_INVALID_PARAMETER);
    CHECK(r.out(GUD_REQ_SET_DISPLAY_ENABLE, Bytes(&off, 1)) == GUD_STATUS_OK && !r.screen.enabled);
    CHECK(r.out(GUD_REQ_SET_STATE_COMMIT, {}) == GUD_STATUS_OK);  // wake up without a new check
}

static void testRectangles() {
    Rig r;
    r.hello();
    r.modeset(true);
    struct Bad {
        uint32_t x, y, w, h, len;
        uint8_t comp;
        uint32_t clen;
    };
    const Bad bad[] = {
        {0, 0, 0, 1, 0, 0, 0},          {0, 0, 1, 0, 0, 0, 0},
        {2160, 0, 1, 1, 2, 0, 0},       {2159, 0, 2, 1, 4, 0, 0},
        {0, 1080, 1, 1, 2, 0, 0},       {0, 1079, 1, 2, 4, 0, 0},
        {0xFFFFFFFF, 0, 2, 1, 4, 0, 0}, {1, 0, 0xFFFFFFFF, 1, 0xFFFFFFFE, 0, 0},
        {0, 0, 0x10000, 0x10000, 0, 0, 0}, {0, 0, 2, 2, 7, 0, 0},
        {0, 0, 2, 2, 8, 2, 4},          {0, 0, 2, 2, 8, 1, 0},
        {0, 0, 2, 2, 8, 1, 9},
    };
    for (const Bad& b : bad) CHECK(r.setBuffer(b.x, b.y, b.w, b.h, b.len, b.comp, b.clen) == GUD_STATUS_INVALID_PARAMETER);
    CHECK(r.screen.updates == 0 && r.dev.connected());

    CHECK(r.setBuffer(2158, 1078, 2, 2, 8) == GUD_STATUS_OK);
    r.bulk(Buf{1, 0, 2, 0, 3, 0, 4, 0});
    const auto& px = r.screen.pixels;
    CHECK(px[1078 * 2160 + 2158] == 1 && px[1078 * 2160 + 2159] == 2 && px[1079 * 2160 + 2158] == 3 && px.back() == 4);
    CHECK(!r.screen.ready);

    // LZ4, full frame: larger than one read.
    Buf full(kMaxBuffer);
    for (size_t i = 0; i < full.size(); ++i) full[i] = static_cast<uint8_t>(i / 100);
    Buf lz(full.size());
    const int n = LZ4_compress_default(reinterpret_cast<const char*>(full.data()), reinterpret_cast<char*>(lz.data()),
                                       static_cast<int>(full.size()), static_cast<int>(lz.size()));
    CHECK(n > 0);
    lz.resize(static_cast<size_t>(n));
    CHECK(r.setBuffer(0, 0, 2160, 1080, kMaxBuffer, 1, static_cast<uint32_t>(n)) == GUD_STATUS_OK);
    r.bulk(lz);
    CHECK(r.screen.ready && memcmp(px.data(), full.data(), full.size()) == 0);
    Buf dbg = r.in(kDebugRequest);
    DebugState st{};
    CHECK(dbg.size() == sizeof(st));
    memcpy(&st, dbg.data(), std::min(dbg.size(), sizeof(st)));
    CHECK(st.crc == crc32(full) && st.width == 2160 && st.height == 1080 && st.updates == 2 && st.decodeErrors == 0);

    // Damaged LZ4 data changes nothing on screen and does not end the session.
    CHECK(r.setBuffer(0, 0, 100, 100, 20000, 1, 50) == GUD_STATUS_OK);
    r.bulk(Buf(50, 0xFF));
    CHECK(r.dev.decodeErrors() == 1 && r.dev.connected() && memcmp(px.data(), full.data(), full.size()) == 0);
    CHECK(r.in(GUD_REQ_GET_STATUS, 1) == Buf{GUD_STATUS_ERROR});

    // BULK without SET_BUFFER, or with a different length, ends the session.
    r.bulk(Buf(8));
    CHECK(!r.dev.connected() && !r.screen.enabled);
    r.hello();
    CHECK(r.dev.connected() && r.setBuffer(0, 0, 2, 2, 8) == GUD_STATUS_OK);
    r.bulk(Buf(10));
    CHECK(!r.dev.connected());
}

static void testRestart() {
    Rig r;
    r.hello();
    r.modeset(true);
    CHECK(r.setBuffer(0, 0, 200, 100, 40000) == GUD_STATUS_OK);
    // The PC dies in the middle of a message, then a new one says HELLO.
    Buf m = Rig::msg(Type::Bulk, 0, 9, Buf(40000, 1));
    r.dev.feedRead(Bytes(m).first(16384));
    CHECK(r.dev.connected());
    size_t n = r.pc.all.size();
    r.hello();
    CHECK(r.dev.connected() && r.pc.all.size() == n + 1 && r.pc.all.back().first.type == Type::HelloAck);
    CHECK(r.screen.updates == 0);
    r.modeset(true);

    // The cut-off message itself ends with a short read.
    CHECK(r.setBuffer(0, 0, 200, 100, 40000) == GUD_STATUS_OK);
    r.dev.feedRead(Bytes(m).first(16384));
    r.dev.feedRead(Bytes(m).subspan(16384, 1000));
    CHECK(!r.dev.connected());
    r.hello();
    CHECK(r.dev.connected());

    r.raw(Rig::msg(Type::Bye, 0, 0, {}));
    CHECK(!r.dev.connected() && !r.screen.enabled);
    r.hello();
    CHECK(r.dev.connected());

    Rig tcp(Start::Aligned);
    CHECK(!tcp.dev.feedStream(Buf(20)) && !tcp.dev.connected());
}

static void testRotation() {
    Rig r;
    r.dev.setLandscape(false);  // before the session: no EVENT
    CHECK(r.pc.all.empty());
    r.hello();
    CHECK(r.in(GUD_REQ_GET_CONNECTOR_STATUS) == Buf{GUD_CONNECTOR_STATUS_CONNECTED});
    r.modeset(false);
    CHECK(r.screen.width == 1080);
    r.dev.setLandscape(false);
    size_t n = r.pc.all.size();
    r.dev.setLandscape(true);
    CHECK(r.pc.all.size() == n + 1 && r.pc.all.back().first.type == Type::Event);
    auto e = Event::decode(r.pc.all.back().second);
    CHECK(e && e->event == GUD_TUNNEL_EVENT_ORIENTATION);
    CHECK(r.in(GUD_REQ_GET_CONNECTOR_STATUS) == Buf{0x81});
    CHECK(r.in(GUD_REQ_GET_CONNECTOR_STATUS) == Buf{0x01});  // only once
    gud_display_mode_req m{};
    Buf b = r.in(GUD_REQ_GET_CONNECTOR_MODES);
    memcpy(&m, b.data(), std::min(b.size(), sizeof(m)));
    CHECK(m.hdisplay == 2160 && m.vdisplay == 1080 && (m.flags & GUD_DISPLAY_MODE_FLAG_PREFERRED));
    CHECK(r.check(false) == GUD_STATUS_OK);  // the other orientation stays valid
    r.modeset(true);
    CHECK(r.screen.width == 2160 && !r.screen.ready);
}

static uint32_t sum(const Buf& b) {
    uint32_t s = 0;
    for (uint8_t v : b) s += v;
    return s & 0xFF;
}

// With a prefix the blocks are written to files, for edid-decode.
static void testEdid(const char* prefix) {
    Rig r(Start::AwaitHello, false, {65, 129, 0x12AB34CD, "Memor 20"});
    r.hello();
    Buf blocks[2];
    for (bool landscape : {true, false}) {
        r.dev.setLandscape(landscape);
        Buf e = r.in(GUD_REQ_GET_CONNECTOR_EDID);
        CHECK(e.size() == 128);
        if (e.size() != 128) return;
        CHECK((Buf(e.begin(), e.begin() + 8) == Buf{0, 255, 255, 255, 255, 255, 255, 0}) && sum(e) == 0);
        const uint32_t w = landscape ? 129 : 65, h = landscape ? 65 : 129;
        CHECK(e[21] == (w + 5) / 10 && e[22] == (h + 5) / 10);
        CHECK((e[66] | (e[68] >> 4) << 8) == static_cast<int>(w) && (e[67] | (e[68] & 15) << 8) == static_cast<int>(h));
        const auto m = makeMode(landscape);
        CHECK((e[56] | (e[58] >> 4) << 8) == m.hdisplay && (e[59] | (e[61] >> 4) << 8) == m.vdisplay);
        CHECK(memcmp(&e[77], "Memor 20\n    ", 13) == 0 && memcmp(&e[95], "12AB34CD\n    ", 13) == 0);
        blocks[landscape] = e;
        if (!prefix) continue;
        FILE* f = fopen((std::string(prefix) + (landscape ? "landscape" : "portrait")).c_str(), "wb");
        CHECK(f && fwrite(e.data(), 1, e.size(), f) == e.size());
        if (f) fclose(f);
    }
    // Vendor, product and serial stay, so it is the same monitor after a turn.
    CHECK(memcmp(&blocks[0][8], &blocks[1][8], 8) == 0 && memcmp(&blocks[0][72], &blocks[1][72], 36) == 0);
    CHECK(r.in(GUD_REQ_GET_CONNECTOR_EDID, 128).size() == 128);

    // A name that is too long or not printable, sizes beyond the fields.
    const Edid odd = makeEdid({5000, 9999, 1, "abcdefghijklm\x01nop"}, makeMode(true));
    CHECK(sum(Buf(odd.begin(), odd.end())) == 0 && odd[21] == 255 && memcmp(&odd[77], "abcdefghijklm", 13) == 0);
    CHECK(makeEdid({65, 129, 1, "a\x01"}, makeMode(true))[78] == '?');
}

// Other devices than the one this was built with.
static void testOtherSizes() {
    const uint32_t sizes[][2] = {{720, 1600}, {1080, 2400}, {1200, 2000}, {1440, 3200}, {1536, 1536}, {4094, 4094}};
    for (const auto& s : sizes) {
        const Panel panel{70, 150, 1, "x", s[0], s[1]};
        Rig r(Start::AwaitHello, false, panel);
        r.hello();
        gud_display_descriptor_req d{};
        const Buf raw = r.in(GUD_REQ_GET_DESCRIPTOR, sizeof(d));
        CHECK(raw.size() == sizeof(d));
        memcpy(&d, raw.data(), std::min(raw.size(), sizeof(d)));
        CHECK(d.min_width == s[0] && d.max_width == s[1] && d.max_buffer_size == s[0] * s[1] * 2);
        for (bool landscape : {true, false}) {
            r.dev.setLandscape(landscape);
            const auto m = makeMode(landscape, panel);
            CHECK(m.hdisplay == s[landscape] && m.vdisplay == s[!landscape]);
            const Buf modes = r.in(GUD_REQ_GET_CONNECTOR_MODES);
            CHECK(modes.size() == sizeof(m) && memcmp(modes.data(), &m, sizeof(m)) == 0);
            const Buf e = r.in(GUD_REQ_GET_CONNECTOR_EDID);
            CHECK((e[56] | (e[58] >> 4) << 8) == m.hdisplay && (e[59] | (e[61] >> 4) << 8) == m.vdisplay);
            Buf state(sizeof(m) + 2);
            memcpy(state.data(), &m, sizeof(m));
            state[sizeof(m)] = GUD_PIXEL_FORMAT_RGB565;
            const uint8_t on = 1;
            CHECK(r.out(GUD_REQ_SET_STATE_CHECK, state) == GUD_STATUS_OK);
            CHECK(r.out(GUD_REQ_SET_CONTROLLER_ENABLE, Bytes(&on, 1)) == GUD_STATUS_OK);
            CHECK(r.out(GUD_REQ_SET_STATE_COMMIT, {}) == GUD_STATUS_OK);
            CHECK(r.screen.width == m.hdisplay && r.screen.height == m.vdisplay);
            CHECK(r.setBuffer(m.hdisplay - 1u, m.vdisplay - 1u, 1, 1, 2) == GUD_STATUS_OK);
            CHECK(r.setBuffer(m.hdisplay, 0, 1, 1, 2) != GUD_STATUS_OK);
        }
        CHECK(r.check(true) != GUD_STATUS_OK);  // 2160x1080 does not fit here
    }
}

static void testConnectDelay() {
    Rig r(Start::AwaitHello, false, {}, std::chrono::milliseconds(200));
    for (int session = 0; session < 2; ++session) {  // starts anew with every HELLO
        r.hello();
        for (int i = 0; i < 5; ++i)
            CHECK(r.in(GUD_REQ_GET_CONNECTOR_STATUS) == Buf{GUD_CONNECTOR_STATUS_DISCONNECTED});
        CHECK(r.in(GUD_REQ_GET_CONNECTOR_MODES).size() == 24);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        CHECK(r.in(GUD_REQ_GET_CONNECTOR_STATUS) == Buf{GUD_CONNECTOR_STATUS_CONNECTED});
    }
}

int main(int argc, char** argv) {
    testEnumeration();
    testEdid(argc > 1 ? argv[1] : nullptr);
    testConnectDelay();
    testOtherSizes();
    testState();
    testRectangles();
    testRestart();
    testRotation();
    printf("%s (%d failures)\n", failures ? "FAILED" : "OK", failures);
    return failures != 0;
}
