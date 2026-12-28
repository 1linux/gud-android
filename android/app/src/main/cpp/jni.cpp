// SPDX-License-Identifier: MIT
#include <android/log.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "device.hpp"
#include "renderer.hpp"

using namespace gud::device;
using gud::tunnel::Bytes;
using gud::tunnel::Start;

namespace {

struct App {
    Screen screen;
    Renderer renderer{screen};
    std::mutex m;  // protects the following
    Device* device = nullptr;
    bool landscape = true;
    Panel panel;
    std::string error;
};

App& app() {
    static App* a = new App;  // lives as long as the process
    return *a;
}

bool writeAll(int fd, Bytes data) {
    while (!data.empty()) {
        const ssize_t n = write(fd, data.data(), data.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        data = data.subspan(static_cast<size_t>(n));
    }
    return true;
}

}  // namespace

extern "C" {

// Serves one connection until it ends. Takes ownership of fd.
JNIEXPORT void JNICALL Java_de_gudaoa_display_Native_run(JNIEnv*, jobject, jint fd, jboolean accessory, jboolean debug) {
    App& a = app();
    std::string why;
    {
        std::unique_lock lock(a.m);
        if (a.device) {
            close(fd);
            return;
        }
        Device device(a.screen, [fd](Bytes b) { return writeAll(fd, b); }, accessory ? Start::AwaitHello : Start::Aligned,
                      a.landscape, debug, a.panel, kConnectDelay);
        a.device = &device;
        a.error.clear();
        lock.unlock();

        // f_accessory drops the rest of a packet if the buffer is smaller.
        std::vector<uint8_t> buf(GUD_TUNNEL_READ_SIZE);
        for (;;) {
            const ssize_t n = read(fd, buf.data(), buf.size());
            if (n < 0 && errno == EINTR) continue;
            // EIO and ENODEV: the PC or the cable is gone.
            if (n < 0) why = accessory && (errno == EIO || errno == ENODEV) ? "usb-disconnected" : strerror(errno);
            if (n < 0 || (n == 0 && !accessory)) break;
            const Bytes data = Bytes(buf).first(static_cast<size_t>(n));
            if (accessory) {
                device.feedRead(data);
            } else if (!device.feedStream(data)) {
                why = device.lastError();
                break;
            }
        }
        lock.lock();
        a.device = nullptr;
        a.error = why;
    }
    close(fd);
    __android_log_print(ANDROID_LOG_INFO, "gud-aoa", "connection closed: %s", why.c_str());
}

JNIEXPORT void JNICALL Java_de_gudaoa_display_Native_setSurface(JNIEnv* env, jobject, jobject surface) {
    app().renderer.setWindow(surface ? ANativeWindow_fromSurface(env, surface) : nullptr);
}

JNIEXPORT void JNICALL Java_de_gudaoa_display_Native_setFlipped(JNIEnv*, jobject, jboolean flipped) {
    app().renderer.setFlipped(flipped);
}

// Takes effect with the next connection.
JNIEXPORT void JNICALL Java_de_gudaoa_display_Native_setPanel(JNIEnv* env, jobject, jint shortMm, jint longMm, jint shortPx,
                                                              jint longPx, jint serial, jstring name) {
    const char* s = env->GetStringUTFChars(name, nullptr);
    App& a = app();
    {
        std::lock_guard lock(a.m);
        a.panel = {static_cast<uint32_t>(shortMm), static_cast<uint32_t>(longMm), static_cast<uint32_t>(serial), s ? s : "",
                   static_cast<uint32_t>(shortPx), static_cast<uint32_t>(longPx)};
    }
    if (s) env->ReleaseStringUTFChars(name, s);
}

// May block while the PC does not read, so not on the UI thread.
JNIEXPORT void JNICALL Java_de_gudaoa_display_Native_setLandscape(JNIEnv*, jobject, jboolean landscape) {
    App& a = app();
    std::lock_guard lock(a.m);
    a.landscape = landscape;
    if (a.device) a.device->setLandscape(landscape);
}

// connected, enabled and ready, width, height, frames, updates
JNIEXPORT jlongArray JNICALL Java_de_gudaoa_display_Native_status(JNIEnv* env, jobject) {
    App& a = app();
    jlong v[6] = {};
    {
        std::lock_guard lock(a.m);
        v[0] = a.device && a.device->connected();
    }
    {
        std::lock_guard lock(a.screen.m);
        v[1] = a.screen.enabled && a.screen.ready;
        v[2] = a.screen.width;
        v[3] = a.screen.height;
        v[4] = static_cast<jlong>(a.screen.frames);
        v[5] = static_cast<jlong>(a.screen.updates);
    }
    jlongArray out = env->NewLongArray(6);
    env->SetLongArrayRegion(out, 0, 6, v);
    return out;
}

JNIEXPORT jstring JNICALL Java_de_gudaoa_display_Native_lastError(JNIEnv* env, jobject) {
    App& a = app();
    std::lock_guard lock(a.m);
    return env->NewStringUTF((a.device ? a.device->lastError() : a.error).c_str());
}

}  // extern "C"
