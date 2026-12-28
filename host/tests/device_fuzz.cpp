// SPDX-License-Identifier: MIT
// libFuzzer target for the app's device core. Input: repeated records of
// type, request, value, length (u16) and payload. Headers are always valid, so
// the fuzzer reaches the request handling.
#include <cstdlib>
#include <cstring>

#include "device.hpp"

using namespace gud::device;
using namespace gud::tunnel;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    // Reused, because a frame has 4.6 MB.
    static Screen screen;
    Device dev(screen, [](Bytes) { return true; }, Start::AwaitHello, true, false);
    std::vector<uint8_t> out;
    Header hello;
    hello.type = Type::Hello;
    serialize(out, hello, Hello{}.encode());
    dev.feedRead(out);
    if (!dev.connected()) abort();

    while (size >= 5) {
        Header h;
        h.type = static_cast<Type>(data[0] % 9);
        h.request = data[1];
        h.value = data[2];
        const size_t len = std::min<size_t>(size - 5, static_cast<size_t>(data[3] | data[4] << 8));
        out.clear();
        if (serialize(out, h, Bytes(data + 5, len))) {
            for (size_t i = 0; i < out.size(); i += GUD_TUNNEL_READ_SIZE)
                dev.feedRead(Bytes(out).subspan(i, std::min<size_t>(GUD_TUNNEL_READ_SIZE, out.size() - i)));
        } else {
            dev.feedRead(Bytes(data, 5 + len));
        }
        if (data[0] == 0xFF) dev.setLandscape(data[1] & 1);
        data += 5 + len;
        size -= 5 + len;
    }
    return 0;
}
