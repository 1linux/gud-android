// SPDX-License-Identifier: MIT
#include <algorithm>
#include <cstdio>
#include <cstring>

#include "gud.hpp"
#include "tunnel.hpp"

using namespace gud::tunnel;
using Buf = std::vector<uint8_t>;

extern "C" int gud_tunnel_c_ok(void);

static int failures = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            ++failures;                                                \
            printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #c);     \
        }                                                              \
    } while (0)

struct Msg {
    Header h;
    Buf payload;
    bool operator==(const Msg&) const = default;
};

struct Collect : Sink {
    std::vector<Msg> done;
    Msg cur;
    int headers = 0;
    bool acceptHeader = true;
    bool acceptEnd = true;
    bool onHeader(const Header& h) override {
        ++headers;
        cur = {h, {}};
        return acceptHeader;
    }
    void onPayload(Bytes p) override { cur.payload.insert(cur.payload.end(), p.begin(), p.end()); }
    bool onEnd(const Header& h) override {
        CHECK(h == cur.h);
        done.push_back(cur);
        return acceptEnd;
    }
};

static Header head(Type t, uint16_t seq = 1) {
    Header h;
    h.type = t;
    h.seq = seq;
    return h;
}

static Buf pattern(size_t n) {
    Buf b(n);
    for (size_t i = 0; i < n; ++i) b[i] = static_cast<uint8_t>(i * 31 + (i >> 8) + 1);
    return b;
}

static Buf wire(Type t, const Buf& payload, uint16_t seq = 1) {
    Buf out;
    CHECK(serialize(out, head(t, seq), payload));
    return out;
}

static Buf hello() {
    auto p = Hello{1, 1, 0x12345678}.encode();
    return wire(Type::Hello, Buf(p.begin(), p.end()));
}

// Raw header with a valid CRC, for values serialize() refuses to write.
static Buf raw(uint8_t type, uint32_t length, uint8_t request = 0, uint8_t status = 0, uint8_t reserved = 0) {
    Header hd = head(static_cast<Type>(type));
    hd.request = request;
    hd.status = status;
    hd.length = length;
    auto h = encodeHeader(hd);
    h[7] = reserved;
    uint32_t c = crc32(Bytes(h).first(16));
    for (size_t i = 0; i < 4; ++i) h[16 + i] = static_cast<uint8_t>(c >> (8 * i));
    return Buf(h.begin(), h.end());
}

static Error parse(const Buf& in, Collect& s, size_t chunk, Receiver r = Receiver::App) {
    Parser p(r, Start::Aligned, s);
    for (size_t i = 0; i < in.size(); i += chunk) p.feed(Bytes(in).subspan(i, std::min(chunk, in.size() - i)));
    return p.error();
}

static Error parse(const Buf& in, Receiver r = Receiver::App) {
    Collect s;
    return parse(in, s, in.size(), r);
}

static void testVectors() {
    const char* s = "123456789";
    CHECK(crc32(Bytes(reinterpret_cast<const uint8_t*>(s), 9)) == 0xCBF43926u);
    const Buf want = {0x47, 0x55, 0x44, 0x54, 1, 0, 0, 0, 1, 0, 0, 0, 8, 0, 0, 0, 0x70, 0x5e, 0xbf, 0x81};
    Header hd = head(Type::Hello);
    hd.length = 8;
    auto h = encodeHeader(hd);
    CHECK(std::equal(h.begin(), h.end(), want.begin(), want.end()));
    gud_tunnel_hdr c;
    memcpy(&c, h.data(), sizeof(c));
    CHECK(c.magic == GUD_TUNNEL_MAGIC && c.type == 1 && c.seq == 1 && c.length == 8 && c.hdr_crc == 0x81bf5e70u);
    CHECK(gud_tunnel_c_ok() == 1);
}

static void testPadding() {
    CHECK(paddingFor(491) == 0 && paddingFor(492) == 4 && paddingFor(493) == 0);
    CHECK(paddingFor(1004) == 4 && paddingFor(16364) == 4);
    // Every message ends with a short packet, for 512 and 1024 byte packets.
    for (uint32_t n = 0; n < 70000; ++n) {
        CHECK(wireSize(n) % 512 != 0);
        CHECK(wireSize(n) % 1024 != 0);
    }
    Buf w = wire(Type::Bulk, pattern(492));
    CHECK(w.size() == 516 && std::all_of(w.end() - 4, w.end(), [](uint8_t b) { return b == 0; }));
}

static void testLengthsAndSplits() {
    for (int base : {0, 512, 1024, 16384, 32768}) {
        for (int d = -30; d <= 30; ++d) {
            if (base + d < 0) continue;
            Msg m{head(Type::Bulk), pattern(static_cast<size_t>(base + d))};
            m.h.length = static_cast<uint32_t>(base + d);
            Buf w = wire(Type::Bulk, m.payload);
            CHECK(w.size() == wireSize(m.h.length));
            Buf bye = wire(Type::Bye, {}, 2);  // proves that the end was found
            w.insert(w.end(), bye.begin(), bye.end());
            for (size_t chunk : {size_t{1}, size_t{3}, size_t{19}, size_t{20}, size_t{21}, size_t{511}, size_t{512},
                                 size_t{513}, size_t{16384}, w.size()}) {
                Collect s;
                CHECK(parse(w, s, chunk) == Error::None);
                CHECK(s.done.size() == 2 && s.done[0] == m && s.done[1].h.type == Type::Bye);
            }
        }
    }
    // Every single split point of a short stream.
    Buf w = hello();
    Buf b = wire(Type::Bulk, pattern(492));
    w.insert(w.end(), b.begin(), b.end());
    for (size_t cut = 0; cut <= w.size(); ++cut) {
        Collect s;
        Parser p(Receiver::App, Start::Aligned, s);
        p.feed(Bytes(w).first(cut));
        p.feed(Bytes(w).subspan(cut));
        CHECK(p.error() == Error::None && s.done.size() == 2 && s.done[1].payload == pattern(492));
    }
}

static void testBitFlips() {
    for (const Buf& w : {hello(), wire(Type::Bulk, pattern(492)), wire(Type::Bye, {}), wire(Type::CtrlOut, pattern(25))}) {
        for (size_t bit = 0; bit < 160; ++bit) {
            Buf bad = w;
            bad[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
            Collect s;
            CHECK(parse(bad, s, bad.size()) == Error::BadHeader);
            CHECK(s.headers == 0);
        }
    }
}

static void testErrors() {
    for (int t = 0; t < 256; ++t) {
        bool app = t == 1 || t == 3 || t == 4 || t == 6 || t == 7;
        bool pc = t == 2 || t == 5 || t == 7 || t == 8;
        CHECK((parse(raw(static_cast<uint8_t>(t), 0)) == Error::BadType) == !app);
        CHECK((parse(raw(static_cast<uint8_t>(t), 0), Receiver::Pc) == Error::BadType) == !pc);
    }
    struct Limit {
        uint8_t type;
        Receiver r;
        uint32_t good, bad;
    };
    const Limit limits[] = {
        {GUD_TUNNEL_HELLO, Receiver::App, 8, 7},
        {GUD_TUNNEL_HELLO, Receiver::App, 8, 9},
        {GUD_TUNNEL_HELLO_ACK, Receiver::Pc, 8, 0},
        {GUD_TUNNEL_CTRL_IN, Receiver::App, 2, 3},
        {GUD_TUNNEL_CTRL_OUT, Receiver::App, 4096, 4097},
        {GUD_TUNNEL_CTRL_RESP, Receiver::Pc, 4096, 4097},
        {GUD_TUNNEL_BULK, Receiver::App, 64u << 20, (64u << 20) + 1},
        {GUD_TUNNEL_BULK, Receiver::App, 0, 0xFFFFFFFFu},
        {GUD_TUNNEL_BYE, Receiver::App, 0, 1},
        {GUD_TUNNEL_EVENT, Receiver::Pc, 8, 12},
    };
    for (const Limit& l : limits) {
        CHECK(parse(raw(l.type, l.good), l.r) == Error::None);
        CHECK(parse(raw(l.type, l.bad), l.r) == Error::BadLength);
    }
    CHECK(parse(raw(GUD_TUNNEL_BYE, 0, 0, 0, 1)) == Error::BadHeader);       // reserved
    CHECK(parse(raw(GUD_TUNNEL_BYE, 0, 1)) == Error::BadHeader);             // request without control
    CHECK(parse(raw(GUD_TUNNEL_CTRL_OUT, 0, 0x60, 1)) == Error::BadHeader);  // status outside CTRL_RESP
    CHECK(parse(raw(GUD_TUNNEL_CTRL_RESP, 0, 0x60, 4), Receiver::Pc) == Error::None);

    Buf w = wire(Type::Bulk, pattern(492));
    for (size_t i = 1; i <= 4; ++i) {
        Buf bad = w;
        bad[bad.size() - i] = 1;
        Collect s;
        CHECK(parse(bad, s, 7) == Error::BadPadding && s.done.empty());
    }

    // After an error everything is ignored, even a valid HELLO, until reset().
    Collect s;
    Parser p(Receiver::App, Start::Aligned, s);
    CHECK(p.feed(Buf(20, 0)) == Error::BadHeader);
    CHECK(p.feed(hello()) == Error::BadHeader && s.headers == 0);
    p.reset(Start::Aligned);
    CHECK(p.feed(hello()) == Error::None && s.done.size() == 1);

    // Incomplete messages are not reported.
    Collect part;
    Buf cut = w;
    cut.pop_back();
    CHECK(parse(cut, part, 100) == Error::None && part.done.empty());

    Collect no;
    no.acceptHeader = false;
    CHECK(parse(wire(Type::Bulk, pattern(10)), no, 30) == Error::Rejected && no.cur.payload.empty());
    Collect noEnd;
    noEnd.acceptEnd = false;
    CHECK(parse(hello(), noEnd, 28) == Error::Rejected);

    Buf out;
    Header byeWithRequest = head(Type::Bye);
    byeWithRequest.request = 1;
    CHECK(!serialize(out, head(Type::CtrlOut), pattern(4097)));
    CHECK(!serialize(out, head(Type::Bye), pattern(1)));
    CHECK(!serialize(out, byeWithRequest, {}));
    CHECK(!serialize(out, head(static_cast<Type>(9)), {}));
    CHECK(out.empty());
}

static void testAwaitHello() {
    Collect s;
    Parser p(Receiver::App, Start::AwaitHello, s);
    Buf bulk = wire(Type::Bulk, pattern(100));
    Buf shifted = hello();
    shifted.insert(shifted.begin(), uint8_t{0});
    Buf broken = hello();
    broken[8] ^= 1;
    for (const Buf& b : {pattern(16384), bulk, shifted, broken, Buf(19), Buf()}) CHECK(p.feed(b) == Error::None);
    CHECK(!p.synced() && s.headers == 0);
    Buf h = hello();
    h.insert(h.end(), bulk.begin(), bulk.end());
    CHECK(p.feed(h) == Error::None && p.synced() && s.done.size() == 2);
    CHECK(p.feed(pattern(20)) == Error::BadHeader);  // strict from here on
}

static void testPayloads() {
    auto h = Hello::decode(Hello{1, 3, 0xDEADBEEF}.encode());
    CHECK(h && h->minVersion == 1 && h->maxVersion == 3 && h->nonce == 0xDEADBEEF);
    CHECK(!Hello::decode(Hello{2, 1, 0}.encode()) && !Hello::decode(Buf(7)));
    auto a = HelloAck::decode(HelloAck{1, 0xDEADBEEF}.encode());
    CHECK(a && a->version == 1 && a->nonce == 0xDEADBEEF);
    CHECK(!HelloAck::decode(Buf{1, 0, 1, 0, 0, 0, 0, 0}) && !HelloAck::decode(Buf(9)));
    auto c = CtrlIn::decode(CtrlIn{4096}.encode());
    CHECK(c && c->wLength == 4096);
    CHECK(!CtrlIn::decode(CtrlIn{4097}.encode()) && !CtrlIn::decode(Buf(1)));
    auto e = Event::decode(Event{GUD_TUNNEL_EVENT_ORIENTATION, 90}.encode());
    CHECK(e && e->event == 1 && e->param == 90);
    CHECK(!Event::decode(Buf{1, 0, 0, 1, 0, 0, 0, 0}) && !Event::decode(Buf()));
}

int main() {
    testVectors();
    testPadding();
    testLengthsAndSplits();
    testBitFlips();
    testErrors();
    testAwaitHello();
    testPayloads();
    printf("%s (%d failures)\n", failures ? "FAILED" : "OK", failures);
    return failures != 0;
}
