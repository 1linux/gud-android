// SPDX-License-Identifier: MIT
// Describes the panel in an EDID, so that the desktop knows its size and picks
// a scale. The modes still come from GUD_REQ_GET_CONNECTOR_MODES.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "gud.hpp"

namespace gud::device {

struct Panel {
    uint32_t shortMm = 0, longMm = 0;  // 0: unknown, no EDID is offered
    uint32_t serial = 0;               // tells two devices apart
    std::string name;
    uint32_t shortPx = 1080, longPx = 2160;  // at most 4095, more does not fit into an EDID
};

using Edid = std::array<uint8_t, 128>;

// VESA E-EDID 1.4, one block. Only size and mode depend on the orientation, so
// the desktop recognizes the same monitor after a turn.
inline Edid makeEdid(const Panel& panel, const gud_display_mode_req& m) {
    const bool landscape = m.hdisplay > m.vdisplay;
    const uint32_t w = std::min(landscape ? panel.longMm : panel.shortMm, 4095u);
    const uint32_t h = std::min(landscape ? panel.shortMm : panel.longMm, 4095u);
    const auto u8 = [](uint32_t v) { return static_cast<uint8_t>(v); };

    Edid e{};
    std::fill_n(&e[1], 6, uint8_t{0xFF});
    constexpr char kVendor[] = "GAO";  // unassigned in the PNP ID list, unlike "GUD"
    const uint32_t vendor = (kVendor[0] - '@') << 10 | (kVendor[1] - '@') << 5 | (kVendor[2] - '@');
    e[8] = u8(vendor >> 8), e[9] = u8(vendor);
    e[10] = 1;  // product code
    for (int i = 0; i < 4; ++i) e[12 + i] = u8(panel.serial >> (8 * i));
    e[17] = 2026 - 1990;
    e[18] = 1, e[19] = 4;
    e[20] = 0x80;  // digital
    e[21] = u8(std::min((w + 5) / 10, 255u));
    e[22] = u8(std::min((h + 5) / 10, 255u));
    e[23] = 120;   // gamma 2.2
    e[24] = 0x06;  // sRGB, the first timing is the native one
    constexpr uint8_t kSrgb[] = {0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54};
    std::copy(std::begin(kSrgb), std::end(kSrgb), &e[25]);
    std::fill_n(&e[38], 16, uint8_t{1});  // no standard timings

    uint8_t* d = &e[54];
    const uint32_t clock = m.clock / 10, hblank = m.htotal - m.hdisplay, vblank = m.vtotal - m.vdisplay;
    const uint32_t hoff = m.hsync_start - m.hdisplay, hlen = m.hsync_end - m.hsync_start;
    const uint32_t voff = m.vsync_start - m.vdisplay, vlen = m.vsync_end - m.vsync_start;
    d[0] = u8(clock), d[1] = u8(clock >> 8);
    d[2] = u8(m.hdisplay), d[3] = u8(hblank), d[4] = u8((m.hdisplay >> 8) << 4 | hblank >> 8);
    d[5] = u8(m.vdisplay), d[6] = u8(vblank), d[7] = u8((m.vdisplay >> 8) << 4 | vblank >> 8);
    d[8] = u8(hoff), d[9] = u8(hlen), d[10] = u8((voff & 15) << 4 | (vlen & 15));
    d[11] = u8((hoff >> 8) << 6 | (hlen >> 8) << 4 | (voff >> 4) << 2 | vlen >> 4);
    d[12] = u8(w), d[13] = u8(h), d[14] = u8((w >> 8) << 4 | h >> 8);
    d[17] = 0x18;  // digital separate sync

    const auto text = [&](size_t at, uint8_t tag, std::string_view s) {
        e[at + 3] = tag;
        for (size_t i = 0; i < 13; ++i) {
            const char c = i < s.size() ? s[i] : i == s.size() ? '\n' : ' ';
            e[at + 5 + i] = u8(i < s.size() && (c < 0x20 || c > 0x7E) ? '?' : c);
        }
    };
    char serial[9];
    snprintf(serial, sizeof(serial), "%08X", panel.serial);
    text(72, 0xFC, panel.name.empty() ? "Android" : panel.name);
    text(90, 0xFF, serial);
    e[108 + 3] = 0x10;  // unused

    uint8_t sum = 0;
    for (uint8_t b : e) sum = u8(sum + b);
    e[127] = u8(256 - sum);
    return e;
}

}  // namespace gud::device
