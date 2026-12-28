// SPDX-License-Identifier: MIT
#include "device.hpp"

#include <lz4.h>

#include <cstring>

namespace gud::device {

using tunnel::Bytes;
using tunnel::Header;
using tunnel::Start;
using tunnel::Type;

namespace {

template <typename T>
void append(std::vector<uint8_t>& out, const T& value) {
    const auto* p = reinterpret_cast<const uint8_t*>(&value);
    out.insert(out.end(), p, p + sizeof(value));
}

const char* describe(tunnel::Error e) {
    switch (e) {
        case tunnel::Error::None: return "message cut short";
        case tunnel::Error::BadHeader: return "bad header";
        case tunnel::Error::BadType: return "bad message type";
        case tunnel::Error::BadLength: return "bad length";
        case tunnel::Error::BadPadding: return "bad padding";
        case tunnel::Error::Rejected: return "unexpected message";
    }
    return "?";
}

}  // namespace

gud_display_mode_req makeMode(bool landscape, const Panel& panel) {
    const auto h = static_cast<uint16_t>(landscape ? panel.longPx : panel.shortPx);
    const auto v = static_cast<uint16_t>(landscape ? panel.shortPx : panel.longPx);
    // The blanking is made up, there is no real scanout behind it.
    gud_display_mode_req m{};
    m.hdisplay = h;
    m.hsync_start = static_cast<uint16_t>(h + 48);
    m.hsync_end = static_cast<uint16_t>(h + 80);
    m.htotal = static_cast<uint16_t>(h + 160);
    m.vdisplay = v;
    m.vsync_start = static_cast<uint16_t>(v + 3);
    m.vsync_end = static_cast<uint16_t>(v + 8);
    m.vtotal = static_cast<uint16_t>(v + 40);
    m.clock = uint32_t{m.htotal} * m.vtotal * 60 / 1000;  // kHz
    m.flags = GUD_DISPLAY_MODE_FLAG_PREFERRED;
    return m;
}

Device::Device(Screen& screen, Send send, Start start, bool landscape, bool debugRequests, Panel panel,
               std::chrono::milliseconds connectDelay)
    : screen_(screen),
      send_(std::move(send)),
      parser_(tunnel::Receiver::App, start, *this),
      debugRequests_(debugRequests),
      panel_(std::move(panel)),
      connectDelay_(connectDelay),
      landscape_(landscape) {}

Device::~Device() { screen_.enable(false); }

void Device::feedRead(Bytes data) {
    const bool wasIdle = parser_.idle();
    parser_.feed(data);
    // Every message is one USB transfer, so a short read ends it. If the parser
    // still waits for data, the PC gave up in the middle of a message.
    const bool cut = parser_.synced() && !parser_.idle() && data.size() < GUD_TUNNEL_READ_SIZE;
    if (parser_.error() == tunnel::Error::None && !cut) return;
    endSession(describe(parser_.error()));
    parser_.reset(Start::AwaitHello);
    if (wasIdle) return;
    // The read that revealed the problem may itself be the new HELLO.
    parser_.feed(data);
    if (parser_.error() != tunnel::Error::None || !parser_.idle()) {
        endSession("bad restart");
        parser_.reset(Start::AwaitHello);
    }
}

bool Device::feedStream(Bytes data) {
    if (parser_.feed(data) == tunnel::Error::None) return true;
    endSession(describe(parser_.error()));
    return false;
}

void Device::setLandscape(bool landscape) {
    Header h;
    h.type = Type::Event;
    {
        std::lock_guard lock(m_);
        if (landscape == landscape_) return;
        landscape_ = landscape;
        changed_ = true;
        h.seq = eventSeq_++;
    }
    if (!connected_) return;
    transmit(h, tunnel::Event{GUD_TUNNEL_EVENT_ORIENTATION, 0}.encode());
}

std::string Device::lastError() const {
    std::lock_guard lock(m_);
    return error_;
}

void Device::setError(const std::string& e) {
    std::lock_guard lock(m_);
    error_ = e;
}

void Device::endSession(const std::string& why) {
    if (!why.empty()) setError(why);
    connected_ = false;
    bulkExpected_ = false;
    screen_.enable(false);
}

bool Device::onHeader(const Header& h) {
    payload_.clear();
    if (h.type == Type::Hello || h.type == Type::Bye) return true;
    if (!connected_) return false;
    if (h.type != Type::Bulk) return true;
    const uint32_t expected = buffer_.compression ? buffer_.compressed_length : buffer_.length;
    return bulkExpected_ && h.length == expected;
}

void Device::onPayload(Bytes part) { payload_.insert(payload_.end(), part.begin(), part.end()); }

bool Device::onEnd(const Header& h) {
    Header r;
    r.type = Type::CtrlResp;
    r.request = h.request;
    r.seq = h.seq;
    r.value = h.value;
    switch (h.type) {
        case Type::Hello: return hello();
        case Type::Bye: endSession({}); return true;
        case Type::Bulk: finishBulk(); return true;
        case Type::CtrlIn: {
            auto in = tunnel::CtrlIn::decode(payload_);
            if (!in) return false;
            std::vector<uint8_t> reply;
            if (h.request == GUD_REQ_GET_STATUS) {
                reply.push_back(status_);  // does not change the stored status
            } else {
                status_ = r.status = handleIn(h, reply);
                if (r.status != GUD_STATUS_OK) reply.clear();
            }
            if (reply.size() > in->wLength) reply.resize(in->wLength);
            return transmit(r, reply);
        }
        case Type::CtrlOut: status_ = r.status = handleOut(h); return transmit(r, {});
        default: return false;
    }
}

bool Device::hello() {
    auto in = tunnel::Hello::decode(payload_);
    if (!in || in->minVersion > GUD_TUNNEL_VERSION || in->maxVersion < GUD_TUNNEL_VERSION) return false;
    status_ = GUD_STATUS_OK;
    bulkExpected_ = false;
    stateValid_ = false;
    helloAt_ = std::chrono::steady_clock::now();
    setError({});
    {
        // The PC is about to read the modes anyway.
        std::lock_guard lock(m_);
        changed_ = false;
    }
    Header r;
    r.type = Type::HelloAck;
    connected_ = transmit(r, tunnel::HelloAck{GUD_TUNNEL_VERSION, in->nonce}.encode());
    return connected_;
}

uint8_t Device::handleIn(const Header& h, std::vector<uint8_t>& reply) {
    if (h.request >= GUD_REQ_GET_CONNECTOR_PROPERTIES && h.request <= GUD_REQ_GET_CONNECTOR_EDID && h.value != 0)
        return GUD_STATUS_INVALID_PARAMETER;  // there is only connector 0
    switch (h.request) {
        case GUD_REQ_GET_DESCRIPTOR: {
            gud_display_descriptor_req d{};
            d.magic = GUD_DISPLAY_MAGIC;
            d.version = 1;
            d.compression = GUD_COMPRESSION_LZ4;
            d.max_buffer_size = panel_.longPx * panel_.shortPx * 2;
            d.min_width = d.min_height = panel_.shortPx;
            d.max_width = d.max_height = panel_.longPx;
            append(reply, d);
            return GUD_STATUS_OK;
        }
        case GUD_REQ_GET_FORMATS: reply.push_back(GUD_PIXEL_FORMAT_RGB565); return GUD_STATUS_OK;
        case GUD_REQ_GET_CONNECTORS: {
            gud_connector_descriptor_req c{};
            c.connector_type = GUD_CONNECTOR_TYPE_PANEL;
            c.flags = GUD_CONNECTOR_FLAGS_POLL_STATUS;
            append(reply, c);
            return GUD_STATUS_OK;
        }
        case GUD_REQ_GET_PROPERTIES:
        case GUD_REQ_GET_CONNECTOR_PROPERTIES: return GUD_STATUS_OK;
        case GUD_REQ_GET_CONNECTOR_EDID: {
            if (!panel_.shortMm || !panel_.longMm) return GUD_STATUS_OK;
            std::lock_guard lock(m_);
            append(reply, makeEdid(panel_, makeMode(landscape_, panel_)));
            return GUD_STATUS_OK;
        }
        case GUD_REQ_GET_CONNECTOR_STATUS: {
            if (std::chrono::steady_clock::now() - helloAt_ < connectDelay_) {
                reply.push_back(GUD_CONNECTOR_STATUS_DISCONNECTED);
                return GUD_STATUS_OK;
            }
            std::lock_guard lock(m_);
            reply.push_back(static_cast<uint8_t>(GUD_CONNECTOR_STATUS_CONNECTED |
                                                 (changed_ ? GUD_CONNECTOR_STATUS_CHANGED : 0)));
            changed_ = false;
            return GUD_STATUS_OK;
        }
        case GUD_REQ_GET_CONNECTOR_MODES: {
            std::lock_guard lock(m_);
            append(reply, makeMode(landscape_, panel_));
            return GUD_STATUS_OK;
        }
        case kDebugRequest: {
            if (!debugRequests_) break;
            std::lock_guard lock(screen_.m);
            Bytes px(reinterpret_cast<const uint8_t*>(screen_.pixels.data()), screen_.pixels.size() * 2);
            append(reply, DebugState{tunnel::crc32(px), screen_.width, screen_.height,
                                     static_cast<uint32_t>(screen_.updates), decodeErrors_});
            return GUD_STATUS_OK;
        }
        default: break;
    }
    return GUD_STATUS_REQUEST_NOT_SUPPORTED;
}

uint8_t Device::handleOut(const Header& h) {
    switch (h.request) {
        // Must succeed, otherwise gud reports the connector as unknown.
        case GUD_REQ_SET_CONNECTOR_FORCE_DETECT:
            return h.value == 0 ? GUD_STATUS_OK : GUD_STATUS_INVALID_PARAMETER;
        case GUD_REQ_SET_BUFFER: return setBuffer();
        case GUD_REQ_SET_STATE_CHECK: return stateCheck();
        case GUD_REQ_SET_STATE_COMMIT:
            // Waking up sends COMMIT without a new STATE_CHECK, so keep the state.
            if (!stateValid_) return GUD_STATUS_PROTOCOL_ERROR;
            width_ = checkedWidth_;
            height_ = checkedHeight_;
            bulkExpected_ = false;
            screen_.configure(width_, height_);
            return GUD_STATUS_OK;
        case GUD_REQ_SET_CONTROLLER_ENABLE:
        case GUD_REQ_SET_DISPLAY_ENABLE:
            if (payload_.size() != 1 || payload_[0] > 1) return GUD_STATUS_INVALID_PARAMETER;
            if (h.request == GUD_REQ_SET_DISPLAY_ENABLE || payload_[0] == 0) screen_.enable(payload_[0] == 1);
            return GUD_STATUS_OK;
        default: return GUD_STATUS_REQUEST_NOT_SUPPORTED;
    }
}

uint8_t Device::stateCheck() {
    // No properties are offered, so none may follow.
    constexpr size_t kSize = sizeof(gud_display_mode_req) + 2;
    if (payload_.size() != kSize) return GUD_STATUS_INVALID_PARAMETER;
    gud_display_mode_req mode;
    std::memcpy(&mode, payload_.data(), sizeof(mode));
    const uint8_t format = payload_[sizeof(mode)];
    const uint8_t connector = payload_[sizeof(mode) + 1];
    // Both orientations are always fine: the device may turn at any time.
    const bool landscape = mode.hdisplay == panel_.longPx && mode.vdisplay == panel_.shortPx;
    const bool portrait = mode.hdisplay == panel_.shortPx && mode.vdisplay == panel_.longPx;
    if ((!landscape && !portrait) || format != GUD_PIXEL_FORMAT_RGB565 || connector != 0)
        return GUD_STATUS_INVALID_PARAMETER;
    checkedWidth_ = mode.hdisplay;
    checkedHeight_ = mode.vdisplay;
    stateValid_ = true;
    return GUD_STATUS_OK;
}

uint8_t Device::setBuffer() {
    bulkExpected_ = false;
    if (payload_.size() != sizeof(gud_set_buffer_req)) return GUD_STATUS_INVALID_PARAMETER;
    if (width_ == 0) return GUD_STATUS_PROTOCOL_ERROR;
    gud_set_buffer_req b;
    std::memcpy(&b, payload_.data(), sizeof(b));
    const bool inside = b.width > 0 && b.height > 0 && b.x < width_ && b.width <= width_ - b.x && b.y < height_ &&
                        b.height <= height_ - b.y;
    if (!inside || b.length != b.width * b.height * 2) return GUD_STATUS_INVALID_PARAMETER;
    if (b.compression != 0 &&
        (b.compression != GUD_COMPRESSION_LZ4 || b.compressed_length == 0 || b.compressed_length > b.length))
        return GUD_STATUS_INVALID_PARAMETER;
    buffer_ = b;
    bulkExpected_ = true;
    return GUD_STATUS_OK;
}

void Device::finishBulk() {
    bulkExpected_ = false;
    const uint8_t* pixels = payload_.data();
    if (buffer_.compression) {
        decoded_.resize(buffer_.length);
        const int n = LZ4_decompress_safe(reinterpret_cast<const char*>(payload_.data()),
                                          reinterpret_cast<char*>(decoded_.data()), static_cast<int>(payload_.size()),
                                          static_cast<int>(decoded_.size()));
        if (n < 0 || static_cast<uint32_t>(n) != buffer_.length) {
            ++decodeErrors_;
            status_ = GUD_STATUS_ERROR;
            setError("LZ4 data is damaged");
            return;
        }
        pixels = decoded_.data();
    }
    screen_.blit({buffer_.x, buffer_.y, buffer_.x + buffer_.width, buffer_.y + buffer_.height}, pixels);
}

bool Device::transmit(const Header& h, Bytes payload) {
    std::vector<uint8_t> out;
    if (!tunnel::serialize(out, h, payload)) return false;
    std::lock_guard lock(sendMutex_);
    return send_(out);
}

}  // namespace gud::device
