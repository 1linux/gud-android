// SPDX-License-Identifier: MIT
#include "tunnel_client.hpp"

#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <random>

namespace gud::client {
namespace {

using Clock = std::chrono::steady_clock;
constexpr Millis kHelloTimeout{2000};
constexpr Millis kControlTimeout{5000};  // like USB_CTRL_GET_TIMEOUT in the kernel
constexpr unsigned kBulkTimeoutMs = 3000;  // like gud_usb_bulk()

class UsbTransport : public Transport {
public:
    explicit UsbTransport(aoa::Accessory a) : a_(std::move(a)) {
        // Answers to a previous program may still be waiting.
        while (!receive(Millis{50}).empty()) {}
    }
    void send(Bytes m) override {
        int done = 0;
        int rc = libusb_bulk_transfer(a_.handle(), a_.out(), const_cast<uint8_t*>(m.data()),
                                      static_cast<int>(m.size()), &done, kBulkTimeoutMs);
        if (rc != 0) throw aoa::Error(std::string("USB send: ") + libusb_error_name(rc));
        if (static_cast<size_t>(done) != m.size()) throw aoa::Error("USB send: incomplete");
    }
    std::vector<uint8_t> receive(Millis timeout) override {
        std::vector<uint8_t> buf(GUD_TUNNEL_READ_SIZE);
        int done = 0;
        int rc = libusb_bulk_transfer(a_.handle(), a_.in(), buf.data(), static_cast<int>(buf.size()), &done,
                                      static_cast<unsigned>(std::max<long long>(1, timeout.count())));
        if (rc != 0 && rc != LIBUSB_ERROR_TIMEOUT)
            throw aoa::Error(std::string("USB receive: ") + libusb_error_name(rc));
        buf.resize(static_cast<size_t>(done));
        return buf;
    }

private:
    aoa::Accessory a_;
};

class TcpTransport : public Transport {
public:
    explicit TcpTransport(uint16_t port) {
        fd_ = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (fd_ < 0 || connect(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            std::string e = strerror(errno);
            if (fd_ >= 0) close(fd_);
            throw aoa::Error("TCP connect: " + e);
        }
        int one = 1;
        setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }
    ~TcpTransport() override { close(fd_); }
    void send(Bytes m) override {
        while (!m.empty()) {
            ssize_t n = ::send(fd_, m.data(), m.size(), MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw aoa::Error(std::string("TCP send: ") + strerror(errno));
            m = m.subspan(static_cast<size_t>(n));
        }
    }
    std::vector<uint8_t> receive(Millis timeout) override {
        pollfd p{fd_, POLLIN, 0};
        if (poll(&p, 1, static_cast<int>(timeout.count())) <= 0) return {};
        std::vector<uint8_t> buf(GUD_TUNNEL_READ_SIZE);
        ssize_t n = recv(fd_, buf.data(), buf.size(), 0);
        if (n <= 0) throw aoa::Error("TCP: connection closed");
        buf.resize(static_cast<size_t>(n));
        return buf;
    }

private:
    int fd_ = -1;
};

Millis until(Clock::time_point end) {
    return std::max(Millis{0}, std::chrono::duration_cast<Millis>(end - Clock::now()));
}

}  // namespace

std::unique_ptr<Transport> openUsb(aoa::Accessory a) { return std::make_unique<UsbTransport>(std::move(a)); }
std::unique_ptr<Transport> connectTcp(uint16_t port) { return std::make_unique<TcpTransport>(port); }

Client::Client(std::unique_ptr<Transport> t)
    : transport_(std::move(t)), parser_(tunnel::Receiver::Pc, tunnel::Start::Aligned, *this) {}

bool Client::onHeader(const tunnel::Header& h) {
    current_ = {h, {}};
    return true;
}
void Client::onPayload(Bytes p) { current_.data.insert(current_.data.end(), p.begin(), p.end()); }
bool Client::onEnd(const tunnel::Header& h) {
    if (h.type == tunnel::Type::Bye) return false;
    if (h.type == tunnel::Type::Event) {
        auto e = tunnel::Event::decode(current_.data);
        if (e) events_.push_back(*e);
        return e.has_value();
    }
    replies_.push_back(std::move(current_));
    return true;
}

void Client::send(tunnel::Header h, Bytes data) {
    out_.clear();
    if (!tunnel::serialize(out_, h, data)) throw aoa::Error("invalid message");
    transport_->send(out_);
}

bool Client::pump(Millis timeout) {
    auto data = transport_->receive(timeout);
    if (data.empty()) return false;
    const auto error = parser_.feed(data);
    if (error != tunnel::Error::None) {
        // The first bytes tell a damaged transfer from a wrong message.
        std::string hex;
        for (size_t i = 0; i < std::min<size_t>(data.size(), GUD_TUNNEL_HDR_SIZE); ++i) {
            char b[4];
            snprintf(b, sizeof(b), " %02x", data[i]);
            hex += b;
        }
        throw aoa::Error("the app broke the protocol (error " + std::to_string(static_cast<int>(error)) + ", " +
                         std::to_string(data.size()) + " bytes:" + hex + ")");
    }
    return true;
}

void Client::hello() {
    tunnel::Header h;
    h.type = tunnel::Type::Hello;
    h.seq = seq_++;
    tunnel::Hello hi;
    hi.nonce = std::random_device{}();
    send(h, hi.encode());
    const auto end = Clock::now() + kHelloTimeout;
    while (Clock::now() < end) {
        pump(until(end));
        while (!replies_.empty()) {
            Message m = std::move(replies_.front());
            replies_.pop_front();
            if (m.header.type != tunnel::Type::HelloAck) continue;
            auto ack = tunnel::HelloAck::decode(m.data);
            if (!ack || ack->nonce != hi.nonce) continue;
            if (ack->version != GUD_TUNNEL_VERSION) throw aoa::Error("unsupported tunnel version");
            return;
        }
    }
    throw aoa::Error("no answer to HELLO, not a GUD app");
}

Response Client::control(tunnel::Type type, uint8_t request, uint16_t value, Bytes data) {
    tunnel::Header h;
    h.type = type;
    h.request = request;
    h.value = value;
    h.seq = seq_++;
    send(h, data);
    const auto end = Clock::now() + kControlTimeout;
    while (replies_.empty()) {
        if (Clock::now() >= end) throw aoa::Error("no answer to a control request");
        pump(until(end));
    }
    Message m = std::move(replies_.front());
    replies_.pop_front();
    if (m.header.type != tunnel::Type::CtrlResp || m.header.seq != h.seq || m.header.request != request)
        throw aoa::Error("answer does not match the request");
    return {m.header.status, std::move(m.data)};
}

Response Client::get(uint8_t request, uint16_t wLength, uint16_t value) {
    auto r = control(tunnel::Type::CtrlIn, request, value, tunnel::CtrlIn{wLength}.encode());
    if (r.data.size() > wLength) throw aoa::Error("answer is longer than requested");
    return r;
}

uint8_t Client::set(uint8_t request, Bytes data, uint16_t value) {
    return control(tunnel::Type::CtrlOut, request, value, data).status;
}

void Client::bulk(Bytes data) {
    tunnel::Header h;
    h.type = tunnel::Type::Bulk;
    h.seq = seq_++;
    send(h, data);
}

void Client::bye() {
    tunnel::Header h;
    h.type = tunnel::Type::Bye;
    h.seq = seq_++;
    send(h, {});
}

std::optional<tunnel::Event> Client::pollEvent(Millis timeout) {
    if (events_.empty()) pump(timeout);
    if (events_.empty()) return std::nullopt;
    auto e = events_.front();
    events_.pop_front();
    return e;
}

}  // namespace gud::client
