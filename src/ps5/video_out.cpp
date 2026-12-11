/* Copyright (C) 2026 PrefBar contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Output-mode (RES) reader. Adapted from OnionHEN Mod's daemon_stats.cpp
 * (GPL-3.0-or-later), which follows the PHU call sequence. Read-only.
 */
#include "prefbar/video_out.hpp"

#include <ps5/kernel.h>

#include <cstdint>
#include <cstring>
#include <ctime>
#include <pthread.h>

extern "C" int sceKernelLoadStartModule(const char* name, size_t argc,
                                         const void* argv, uint32_t flags,
                                         void* unknown, int* result);
extern "C" void prefbar_debug_event(int level, const char* key,
                                    const char* fmt, ...);

namespace {

constexpr uint64_t kSecond = 1000000000ULL;
constexpr uint64_t kRetryNs = 5ULL * kSecond;
constexpr uint64_t kRefreshNs = 30ULL * kSecond;

using OpenFn = int (*)(int, int, int, const void*);
using StatusFn = int (*)(int, void*);
using CloseFn = int (*)(int);

struct VideoApi {
    bool attempted = false;
    bool resolved = false;
    OpenFn open = nullptr;
    StatusFn status = nullptr;
    CloseFn close = nullptr;
};

struct Mode {
    bool valid = false;
    bool have_hz = false;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t pane_width = 0;
    uint16_t pane_height = 0;
    uint16_t hz = 0;
    uint64_t next_try_ns = 0;
};

VideoApi g_api;
Mode g_mode;
pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;

uint64_t monotonic_ns() {
    timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return static_cast<uint64_t>(ts.tv_sec) * kSecond +
           static_cast<uint64_t>(ts.tv_nsec);
}

bool load_api() {
    if (g_api.attempted)
        return g_api.resolved;
    g_api.attempted = true;

    const int module = sceKernelLoadStartModule(
        "/system/common/lib/libSceVideoOut.sprx", 0, nullptr, 0, nullptr,
        nullptr);
    if (module < 0) {
        prefbar_debug_event(3, "res.videoout",
                            "libSceVideoOut load failed (0x%x)",
                            static_cast<unsigned>(module));
        return false;
    }

    const uint32_t handle = static_cast<uint32_t>(module);
    g_api.open = reinterpret_cast<OpenFn>(
        kernel_dynlib_dlsym(-1, handle, "sceVideoOutOpen"));
    g_api.status = reinterpret_cast<StatusFn>(
        kernel_dynlib_dlsym(-1, handle, "sceVideoOutGetResolutionStatus"));
    g_api.close = reinterpret_cast<CloseFn>(
        kernel_dynlib_dlsym(-1, handle, "sceVideoOutClose"));
    g_api.resolved =
        g_api.open && g_api.status && g_api.close;
    if (!g_api.resolved)
        prefbar_debug_event(2, "res.videoout",
                            "sceVideoOut entry points not resolved");
    return g_api.resolved;
}

bool read_mode(Mode* out) {
    if (!out || !load_api())
        return false;

    static bool logged_open = false;
    static bool logged_status = false;
    const int handle = g_api.open(0xFF, 0, 0, nullptr);
    if (handle < 0) {
        if (!logged_open) {
            logged_open = true;
            prefbar_debug_event(4, "res.videoout.open",
                                "sceVideoOutOpen failed (0x%x)",
                                static_cast<unsigned>(handle));
        }
        return false;
    }

    alignas(8) uint8_t status[0x80] = {};
    const int rc = g_api.status(handle, status);
    g_api.close(handle);
    if (rc != 0) {
        if (!logged_status) {
            logged_status = true;
            prefbar_debug_event(4, "res.videoout.status",
                                "GetResolutionStatus failed (0x%x)",
                                static_cast<unsigned>(rc));
        }
        return false;
    }

    uint32_t full_w = 0, full_h = 0, pane_w = 0, pane_h = 0;
    uint64_t rate = 0;
    std::memcpy(&full_w, status + 0, sizeof(full_w));
    std::memcpy(&full_h, status + 4, sizeof(full_h));
    std::memcpy(&pane_w, status + 8, sizeof(pane_w));
    std::memcpy(&pane_h, status + 12, sizeof(pane_h));
    std::memcpy(&rate, status + 16, sizeof(rate));
    if (full_w == 0 || full_h == 0 || full_w > 8192 || full_h > 8192)
        return false;

    out->width = static_cast<uint16_t>(full_w);
    out->height = static_cast<uint16_t>(full_h);
    out->pane_width = static_cast<uint16_t>(pane_w);
    out->pane_height = static_cast<uint16_t>(pane_h);
    /* On a 1080 display the full fields can still be the 4K scanout; the
     * pane is the real display area when it is sane. */
    if (pane_w > 0 && pane_h > 0 && pane_w <= full_w && pane_h <= full_h) {
        out->width = static_cast<uint16_t>(pane_w);
        out->height = static_cast<uint16_t>(pane_h);
    }
    out->have_hz = false;
    out->hz = 0;
    if (pane_w > 0 && pane_w <= full_w && pane_h > 0 && pane_h <= full_h) {
        switch (rate) {
        case 1: out->hz = 24; out->have_hz = true; break;
        case 2: out->hz = 50; out->have_hz = true; break;
        case 3: out->hz = 60; out->have_hz = true; break;
        case 6: out->hz = 30; out->have_hz = true; break;
        case 35: out->hz = 120; out->have_hz = true; break;
        default: break;
        }
    }
    return true;
}

} // namespace

extern "C" int prefbar_video_out_get(uint16_t* width, uint16_t* height,
                                      uint16_t* hz, int* have_hz) {
    if (!width || !height || !hz || !have_hz)
        return 0;
    if (pthread_mutex_lock(&g_mutex) != 0)
        return 0;

    const uint64_t now = monotonic_ns();
    if (now >= g_mode.next_try_ns) {
        g_mode.next_try_ns = now + (g_mode.valid ? kRefreshNs : kRetryNs);
        Mode fresh{};
        if (read_mode(&fresh)) {
            static bool logged_ok = false;
            if (!logged_ok) {
                logged_ok = true;
                prefbar_debug_event(
                    3, "res.videoout",
                    "output mode %ux%u pane %ux%u%s",
                    static_cast<unsigned>(fresh.width),
                    static_cast<unsigned>(fresh.height),
                    static_cast<unsigned>(fresh.pane_width),
                    static_cast<unsigned>(fresh.pane_height),
                    fresh.have_hz ? " with refresh" : "");
            }
            fresh.valid = true;
            fresh.next_try_ns = 0;
            g_mode = fresh;
        }
    }

    const int available = g_mode.valid;
    if (available) {
        *width = g_mode.width;
        *height = g_mode.height;
        *hz = g_mode.hz;
        *have_hz = g_mode.have_hz;
    }
    pthread_mutex_unlock(&g_mutex);
    return available;
}
