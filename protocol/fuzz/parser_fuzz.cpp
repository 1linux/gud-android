// SPDX-License-Identifier: MIT
// libFuzzer target. Byte 0 selects options, byte 1 seeds the chunk sizes, the
// rest is the received stream.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "tunnel.hpp"

using namespace gud::tunnel;
using Buf = std::vector<uint8_t>;

#define REQUIRE(c)                                                        \
    do {                                                                  \
        if (!(c)) {                                                       \
            fprintf(stderr, "violated: %s (line %d)\n", #c, __LINE__);    \
            abort();                                                      \
        }                                                                 \
    } while (0)

namespace {

// Rebuilds the stream from accepted messages: it must equal the input.
struct Rebuild : Sink {
    Buf stream, payload;
    Header open;
    bool busy = false;
    bool onHeader(const Header& h) override {
        REQUIRE(!busy);
        REQUIRE(h.length <= (h.type == Type::Bulk ? GUD_TUNNEL_MAX_BULK : GUD_TUNNEL_MAX_CTRL));
        busy = true;
        open = h;
        payload.clear();
        return true;
    }
    void onPayload(Bytes p) override {
        REQUIRE(busy && !p.empty() && payload.size() + p.size() <= open.length);
        payload.insert(payload.end(), p.begin(), p.end());
    }
    bool onEnd(const Header& h) override {
        REQUIRE(busy && h == open && payload.size() == h.length);
        busy = false;
        REQUIRE(serialize(stream, h, payload));
        (void)Hello::decode(payload);
        (void)HelloAck::decode(payload);
        (void)CtrlIn::decode(payload);
        (void)Event::decode(payload);
        return true;
    }
};

uint32_t get32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

// Gives every frame a valid magic and CRC, otherwise fuzzing ends at the header.
void repair(Buf& b) {
    size_t pos = 0;
    while (b.size() - pos >= GUD_TUNNEL_HDR_SIZE) {
        uint8_t* h = &b[pos];
        memcpy(h, "GUDT", 4);
        uint32_t c = crc32(Bytes(h, 16));
        for (int i = 0; i < 4; ++i) h[16 + i] = static_cast<uint8_t>(c >> (8 * i));
        uint64_t next = pos + wireSize(get32(h + 12));
        if (next > b.size()) break;
        pos = static_cast<size_t>(next);
    }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    const uint8_t opt = data[0];
    uint32_t rnd = data[1] + 1u;
    Buf in(data + 2, data + size);
    if (opt & 1) repair(in);
    const Receiver r = opt & 2 ? Receiver::Pc : Receiver::App;
    const Start start = opt & 4 ? Start::AwaitHello : Start::Aligned;

    Rebuild whole;
    Parser a(r, start, whole);
    const Error ea = a.feed(in);
    if (a.synced()) {
        REQUIRE(whole.stream.size() <= in.size());
        REQUIRE(std::equal(whole.stream.begin(), whole.stream.end(), in.begin()));
        // Without an error, less than one header may be left over.
        if (ea == Error::None && !whole.busy) REQUIRE(in.size() - whole.stream.size() < GUD_TUNNEL_HDR_SIZE);
    } else {
        REQUIRE(ea == Error::None && whole.stream.empty() && !whole.busy);
    }

    // The same input in pieces must give the same result.
    Rebuild pieces;
    Parser b(r, start, pieces);
    for (size_t pos = 0; pos < in.size();) {
        rnd = rnd * 1103515245u + 12345u;
        size_t n = 1 + (rnd >> 16) % (opt & 8 ? 7 : 600);
        n = std::min(n, in.size() - pos);
        b.feed(Bytes(in).subspan(pos, n));
        pos += n;
    }
    if (start == Start::Aligned) REQUIRE(b.error() == ea && pieces.stream == whole.stream && pieces.busy == whole.busy);
    return 0;
}
