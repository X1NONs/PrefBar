/* Copyright (C) 2026 PrefBar contributors.
 * Read-only RENDER probe adapted from OnionHEN Mod (GPL-3.0-or-later):
 * https://github.com/windystrife/onionhen-mod
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * This file only reads the AGC context-register shadow. It contains no
 * game-memory write, injection, patching, or game-directed ioctl path.
 */
#include "prefbar/ctx_shadow.hpp"
#include "prefbar/proc_dmap.hpp"
#include "prefbar/video_out.hpp"

#include <cstdint>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <sys/types.h>
#include <unistd.h>

namespace {
namespace cs = prefbar::ctx_shadow;
constexpr uint64_t kSecond = 1000000000ULL;
constexpr int kBurstSamples = 24;
constexpr useconds_t kBurstGapUs = 4000;
constexpr uint64_t kWindowNs = 3ULL * kSecond;
constexpr uint64_t kHoldNs = 10ULL * kSecond;
constexpr uint64_t kShadowBytes =
    static_cast<uint64_t>(cs::kShadowDwords) * sizeof(uint32_t);

static_assert((cs::kShadowVa & 0xFFFULL) == 0, "shadow address must be page aligned");
static_assert(kShadowBytes <= 0x1000ULL, "shadow snapshot must fit in one page");

struct ProbeState {
    pid_t pid = -1;
    cs::Tracker tracker{kWindowNs, kHoldNs};
};

ProbeState g_probe;
pthread_mutex_t g_probe_mutex = PTHREAD_MUTEX_INITIALIZER;

uint64_t monotonic_ns() {
    timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return static_cast<uint64_t>(ts.tv_sec) * kSecond +
           static_cast<uint64_t>(ts.tv_nsec);
}

} // namespace

extern "C" int prefbar_render_resolution_sample(int pid, uint16_t* width,
                                                 uint16_t* height) {
    if (pid <= 0 || !width || !height)
        return 0;
    if (pthread_mutex_lock(&g_probe_mutex) != 0)
        return 0;

    if (static_cast<pid_t>(pid) != g_probe.pid) {
        g_probe = ProbeState{};
        g_probe.pid = static_cast<pid_t>(pid);
    }

    prefbar::dmap::Context context{};
    if (!prefbar::dmap::init(static_cast<pid_t>(pid), &context)) {
        pthread_mutex_unlock(&g_probe_mutex);
        return 0;
    }

    uint64_t physical = 0, physical_limit = 0;
    if (prefbar::dmap::translate(context, cs::kShadowVa, &physical,
                                 &physical_limit) &&
        physical_limit >= physical && physical_limit - physical >= kShadowBytes) {
        uint32_t snapshot[cs::kShadowDwords] = {};
        for (int index = 0; index < kBurstSamples; ++index) {
            if (index != 0)
                usleep(kBurstGapUs);
            if (!prefbar::dmap::read_phys(context, physical, physical_limit,
                                          snapshot,
                                          static_cast<size_t>(kShadowBytes)))
                continue;
            const cs::Sample sample = cs::decode(snapshot, cs::kShadowDwords);
            if (sample.valid)
                g_probe.tracker.add(sample, monotonic_ns());
        }
    }

    const uint64_t now = monotonic_ns();
    uint16_t render_w = 0, render_h = 0;
    uint16_t output_w = 0, output_h = 0, hz = 0;
    int have_hz = 0;
    (void)prefbar_video_out_get(&output_w, &output_h, &hz, &have_hz);
    const bool picked = g_probe.tracker.pick(output_w, output_h, now,
                                              &render_w, &render_h);
    if (picked) {
        *width = render_w;
        *height = render_h;
    }

    pthread_mutex_unlock(&g_probe_mutex);
    return picked ? 1 : 0;
}
