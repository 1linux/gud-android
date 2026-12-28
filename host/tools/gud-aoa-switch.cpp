// SPDX-License-Identifier: MIT
// Switches exactly one named Android device into accessory mode.
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "aoa.hpp"

int main(int argc, char** argv) {
    bool probe = false;
    aoa::DeviceId id;
    for (int i = 1; i < argc; ++i) {
        unsigned vid, pid;
        char tail;
        if (!strcmp(argv[i], "--probe")) {
            probe = true;
        } else if (!strcmp(argv[i], "--serial") && i + 1 < argc) {
            id.serial = argv[++i];
        } else if (sscanf(argv[i], "%4x:%4x%c", &vid, &pid, &tail) == 2) {
            id.vid = static_cast<uint16_t>(vid);
            id.pid = static_cast<uint16_t>(pid);
        } else {
            id = {};
            break;
        }
    }
    // Deliberately no search: never send switch requests to arbitrary devices.
    if (!id.vid) {
        fprintf(stderr, "usage: %s VID:PID [--serial SERIAL] [--probe]\n"
                        "  --probe  only read the AOA protocol version, do not switch\n", argv[0]);
        return 2;
    }
    try {
        aoa::Context ctx;
        if (probe) {
            printf("AOA protocol version: %d\n", aoa::protocolVersion(ctx, id));
            return 0;
        }
        auto t0 = std::chrono::steady_clock::now();
        aoa::switchToAccessory(ctx, id);
        auto pid = aoa::waitForAccessory(ctx, id.serial, std::chrono::seconds(10));
        if (!pid) {
            fprintf(stderr, "switch requested, but no accessory appeared within 10 s\n");
            return 1;
        }
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        printf("accessory ready: %04x:%04x after %lld ms\n", aoa::kAccessoryVid, *pid,
               static_cast<long long>(ms));
    } catch (const std::exception& e) {
        fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
