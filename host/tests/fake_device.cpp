// SPDX-License-Identifier: MIT
// The app's device core behind a TCP port, to test gud-aoa-send without a phone.
// Serves one connection. With a second argument it turns every N milliseconds.
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <thread>

#include "device.hpp"

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const int turnMs = argc > 2 ? atoi(argv[2]) : 0;
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<uint16_t>(atoi(argv[1])));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(s, 1) != 0) {
        perror("listen");
        return 1;
    }
    const int fd = accept(s, nullptr, nullptr);
    if (fd < 0) return 1;

    gud::device::Screen screen;
    gud::device::Device dev(
        screen,
        [fd](gud::tunnel::Bytes b) {
            while (!b.empty()) {
                ssize_t n = send(fd, b.data(), b.size(), MSG_NOSIGNAL);
                if (n <= 0) return false;
                b = b.subspan(static_cast<size_t>(n));
            }
            return true;
        },
        gud::tunnel::Start::Aligned, true, true, {65, 129, 1, "Fake"}, std::chrono::milliseconds(300));

    std::atomic<bool> stop{false};
    std::thread turner([&] {
        bool landscape = true;
        while (turnMs > 0 && !stop) {
            std::this_thread::sleep_for(std::chrono::milliseconds(turnMs));
            dev.setLandscape(landscape = !landscape);
        }
    });
    std::vector<uint8_t> buf(GUD_TUNNEL_READ_SIZE);
    bool ok = true;
    for (ssize_t n; ok && (n = recv(fd, buf.data(), buf.size(), 0)) > 0;)
        ok = dev.feedStream(gud::tunnel::Bytes(buf).first(static_cast<size_t>(n)));
    stop = true;
    turner.join();
    close(fd);
    close(s);
    if (!ok) fprintf(stderr, "session ended: %s\n", dev.lastError().c_str());
    return ok ? 0 : 1;
}
