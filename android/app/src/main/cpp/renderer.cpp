// SPDX-License-Identifier: MIT
#include "renderer.hpp"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "gud-aoa", __VA_ARGS__)

namespace gud::device {
namespace {

constexpr auto kPartialPictureTimeout = std::chrono::seconds(1);

const char kVertex[] = R"(#version 300 es
uniform float turn;  // -1: by 180 degrees
out vec2 uv;
void main() {
    vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1);
    uv = vec2(p.x, 1.0 - p.y);
    gl_Position = vec4((p * 2.0 - 1.0) * turn, 0.0, 1.0);
})";

const char kFragment[] = R"(#version 300 es
precision highp float;
uniform sampler2D tex;
in vec2 uv;
out vec4 color;
void main() { color = vec4(texture(tex, uv).rgb, 1.0); })";

GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = "";
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        LOGE("shader: %s", log);
    }
    return s;
}

struct Gl {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config{};
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    ANativeWindow* window = nullptr;
    GLuint texture = 0;
    GLint turn = -1;
    uint32_t texW = 0, texH = 0;

    bool init() {
        display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        const EGLint cfg[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                              EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
        const EGLint ctx[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        EGLint n = 0;
        if (!eglInitialize(display, nullptr, nullptr) || !eglChooseConfig(display, cfg, &config, 1, &n) || n < 1)
            return false;
        context = eglCreateContext(display, config, EGL_NO_CONTEXT, ctx);
        return context != EGL_NO_CONTEXT;
    }

    void setWindow(ANativeWindow* w) {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
        if (window) ANativeWindow_release(window);
        surface = EGL_NO_SURFACE;
        window = w;
        if (!w) return;
        surface = eglCreateWindowSurface(display, config, w, nullptr);
        if (surface == EGL_NO_SURFACE || !eglMakeCurrent(display, surface, surface, context)) {
            LOGE("EGL surface: 0x%x", eglGetError());
            return;
        }
        eglSwapInterval(display, 1);
        if (!texture) createObjects();
    }

    void createObjects() {
        GLuint program = glCreateProgram();
        glAttachShader(program, compile(GL_VERTEX_SHADER, kVertex));
        glAttachShader(program, compile(GL_FRAGMENT_SHADER, kFragment));
        glLinkProgram(program);
        glUseProgram(program);
        turn = glGetUniformLocation(program, "turn");
        GLuint vao = 0;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    // The caller holds the screen lock.
    void upload(Screen& s) {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
        if (texW != s.width || texH != s.height) {
            texW = s.width;
            texH = s.height;
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB565, static_cast<GLsizei>(texW), static_cast<GLsizei>(texH), 0, GL_RGB,
                         GL_UNSIGNED_SHORT_5_6_5, s.pixels.data());
        } else {
            const Rect& r = s.dirty;
            glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(s.width));
            glTexSubImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(r.x0), static_cast<GLint>(r.y0),
                            static_cast<GLsizei>(r.x1 - r.x0), static_cast<GLsizei>(r.y1 - r.y0), GL_RGB,
                            GL_UNSIGNED_SHORT_5_6_5, &s.pixels[size_t{r.y0} * s.width + r.x0]);
        }
        s.dirty = {};
    }

    void draw(bool visible, bool flipped) {
        EGLint w = 0, h = 0;
        eglQuerySurface(display, surface, EGL_WIDTH, &w);
        eglQuerySurface(display, surface, EGL_HEIGHT, &h);
        glViewport(0, 0, w, h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        if (visible && texW) {
            // Fit into the window with a border. Same size: exact pixels.
            const float scale = std::min(static_cast<float>(w) / static_cast<float>(texW),
                                         static_cast<float>(h) / static_cast<float>(texH));
            const auto dw = static_cast<GLsizei>(static_cast<float>(texW) * scale + 0.5f);
            const auto dh = static_cast<GLsizei>(static_cast<float>(texH) * scale + 0.5f);
            glViewport((w - dw) / 2, (h - dh) / 2, dw, dh);
            const GLint filter = dw == static_cast<GLsizei>(texW) && dh == static_cast<GLsizei>(texH) ? GL_NEAREST : GL_LINEAR;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
            glUniform1f(turn, flipped ? -1.0f : 1.0f);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        if (!eglSwapBuffers(display, surface)) LOGE("eglSwapBuffers: 0x%x", eglGetError());
    }
};

}  // namespace

void Renderer::setWindow(ANativeWindow* window) {
    std::unique_lock lock(screen_.m);
    if (next_) ANativeWindow_release(next_);  // never picked up
    next_ = window;
    const uint64_t mine = ++requested_;
    screen_.cv.notify_all();
    appliedCv_.wait(lock, [&] { return applied_ >= mine; });
}

void Renderer::setFlipped(bool flipped) {
    std::lock_guard lock(screen_.m);
    flipped_ = flipped;
    screen_.cv.notify_all();
}

void Renderer::run() {
    Gl gl;
    if (!gl.init()) LOGE("EGL is not available: 0x%x", eglGetError());
    bool shown = false;  // what the window currently shows
    bool redraw = false;
    bool turned = false;
    std::unique_lock lock(screen_.m);
    for (;;) {
        // An incomplete picture is shown if the rest does not arrive.
        if (!screen_.ready && screen_.covered && Screen::Clock::now() - screen_.firstUpdate > kPartialPictureTimeout)
            screen_.ready = true;

        if (applied_ != requested_) {
            ANativeWindow* w = next_;
            next_ = nullptr;
            const uint64_t version = requested_;
            lock.unlock();
            gl.setWindow(w);
            lock.lock();
            applied_ = version;
            appliedCv_.notify_all();
            redraw = true;
            continue;
        }
        const bool drawable = gl.surface != EGL_NO_SURFACE;
        const bool fresh = screen_.ready && !screen_.dirty.empty();
        if (drawable && (fresh || redraw || shown != screen_.enabled || turned != flipped_)) {
            if (fresh) {
                gl.upload(screen_);
                ++screen_.frames;
            }
            shown = screen_.enabled;
            turned = flipped_;
            redraw = false;
            lock.unlock();
            gl.draw(shown, turned);  // waits for vsync, updates meanwhile are merged
            lock.lock();
            continue;
        }
        if (!screen_.ready && screen_.covered) screen_.cv.wait_for(lock, kPartialPictureTimeout / 4);
        else screen_.cv.wait(lock);
    }
}

}  // namespace gud::device
