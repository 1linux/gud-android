// SPDX-License-Identifier: MIT
// PC side of the GUD tunnel over USB or TCP. Synchronous, one thread.
#pragma once
#include <chrono>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "aoa.hpp"
#include "tunnel.hpp"

namespace gud::client {

using tunnel::Bytes;
using Millis = std::chrono::milliseconds;

class Transport {
public:
    virtual ~Transport() = default;
    // Sends one complete message as one transfer. Throws aoa::Error.
    virtual void send(Bytes message) = 0;
    // Returns an empty result on timeout. Throws aoa::Error if disconnected.
    virtual std::vector<uint8_t> receive(Millis timeout) = 0;
};

std::unique_ptr<Transport> openUsb(aoa::Accessory accessory);
std::unique_ptr<Transport> connectTcp(uint16_t port);  // 127.0.0.1

struct Response {
    uint8_t status = 0;
    std::vector<uint8_t> data;
};

class Client : private tunnel::Sink {
public:
    explicit Client(std::unique_ptr<Transport> transport);
    // Throws if there is no GUD app: no valid HELLO_ACK within 2 seconds.
    void hello();
    Response get(uint8_t request, uint16_t wLength, uint16_t value = 0);
    uint8_t set(uint8_t request, Bytes data, uint16_t value = 0);
    void bulk(Bytes data);
    void bye();
    std::optional<tunnel::Event> pollEvent(Millis timeout);

private:
    struct Message {
        tunnel::Header header;
        std::vector<uint8_t> data;
    };
    bool onHeader(const tunnel::Header& h) override;
    void onPayload(Bytes part) override;
    bool onEnd(const tunnel::Header& h) override;

    void send(tunnel::Header h, Bytes data);
    bool pump(Millis timeout);  // false on timeout
    Response control(tunnel::Type type, uint8_t request, uint16_t value, Bytes data);

    std::unique_ptr<Transport> transport_;
    tunnel::Parser parser_;
    Message current_;
    std::deque<Message> replies_;
    std::deque<tunnel::Event> events_;
    std::vector<uint8_t> out_;
    uint16_t seq_ = 0;
};

}  // namespace gud::client
