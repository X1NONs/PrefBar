/* Copyright (C) 2026 PrefBar contributors.
 * Read-only RENDER probe adapted from OnionHEN Mod (GPL-3.0-or-later):
 * https://github.com/windystrife/onionhen-mod
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * This file only reads the AGC context-register shadow. It contains no
 * game-memory write, injection, patching, or game-directed ioctl path.
 */
#include "prefbar/ctx_shadow.hpp"
#include <ps5/kernel.h>

#include <cstdint>
#include <cstring>
#include <ctime>
#include <limits>
#include <pthread.h>
#include <sys/types.h>
#include <unistd.h>

extern "C" int sceKernelLoadStartModule(const char* name, size_t argc,
                                         const void* argv, uint32_t flags,
                                         void* unknown, int* result);

namespace {
namespace cs = prefbar::ctx_shadow;
constexpr uint64_t kSecond = 1000000000ULL;
constexpr int kBurstSamples = 24;
constexpr useconds_t kBurstGapUs = 4000;
constexpr uint64_t kWindowNs = 3ULL * kSecond;
constexpr uint64_t kHoldNs = 10ULL * kSecond;
constexpr uint64_t kVideoRetryNs = 5ULL * kSecond;
constexpr uint64_t kVideoRefreshNs = 30ULL * kSecond;
constexpr uint64_t kShadowBytes =
    static_cast<uint64_t>(cs::kShadowDwords) * sizeof(uint32_t);
constexpr uint64_t kPtePresent = 1ULL;
constexpr uint64_t kPteLarge = 128ULL;
constexpr uint64_t kPhysMask52 = (1ULL << 52) - 1ULL;
constexpr uint64_t kPageTableTop = 0x500000000ULL;

static_assert((cs::kShadowVa & 0xFFFULL) == 0, "shadow address must be page aligned");
static_assert(kShadowBytes <= 0x1000ULL, "shadow snapshot must fit in one page");

struct DmapContext {
    pid_t pid = -1;
    uint64_t cr3 = 0;
    uint64_t dmap_base = 0;
};
struct VideoOutApi {
    using Open = int (*)(int, int, int, const void*);
    using Status = int (*)(int, void*);
    using Close = int (*)(int);
    bool attempted = false;
    Open open = nullptr;
    Status status = nullptr;
    Close close = nullptr;
};
struct VideoOutCache {
    bool valid = false;
    uint16_t width = 0;
    uint16_t height = 0;
    uint64_t next_try_ns = 0;
};
struct ProbeState {
    pid_t pid = -1;
    cs::Tracker tracker{kWindowNs, kHoldNs};
};

VideoOutApi g_video_api;
VideoOutCache g_video_out;
ProbeState g_probe;
pthread_mutex_t g_probe_mutex = PTHREAD_MUTEX_INITIALIZER;

uint64_t monotonic_ns() {
    timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return static_cast<uint64_t>(ts.tv_sec) * kSecond +
           static_cast<uint64_t>(ts.tv_nsec);
}

int fallback_pmap_offset(uint32_t version) {
    const uint32_t major = version > 0xFFFFu ? version >> 16 : version;
    if (major >= 0x600u) return 0x2E8;
    if (major >= 0x300u) return 0x2E0;
    return 0x2C0;
}

bool dmap_init(pid_t pid, DmapContext* context) {
    if (pid <= 0 || !context)
        return false;
    const intptr_t proc = kernel_get_proc(pid);
    if (proc == 0)
        return false;

    uint64_t vmspace = 0;
    if (kernel_copyout(proc + KERNEL_OFFSET_PROC_P_VMSPACE,
                       &vmspace, sizeof(vmspace)) != 0 || vmspace == 0)
        return false;

    const off_t sdk_offset = KERNEL_OFFSET_VMSPACE_VM_PMAP;
    const uint64_t pmap_offset = sdk_offset > 0
        ? static_cast<uint64_t>(sdk_offset)
        : static_cast<uint64_t>(fallback_pmap_offset(kernel_get_fw_version()));
    if (vmspace > std::numeric_limits<uint64_t>::max() - pmap_offset - 32ULL)
        return false;

    uint64_t pmap_values[2] = {0, 0};
    const intptr_t pmap_address =
        static_cast<intptr_t>(vmspace + pmap_offset + 32ULL);
    if (kernel_copyout(pmap_address, pmap_values, sizeof(pmap_values)) != 0 ||
        pmap_values[1] == 0 || pmap_values[0] < pmap_values[1])
        return false;

    context->pid = pid;
    context->cr3 = pmap_values[1];
    context->dmap_base = pmap_values[0] - pmap_values[1];
    return context->dmap_base != 0;
}

/* 4-level page walk, large-page aware. Never follow a page-table pointer
 * outside the RAM window; every primitive is a kernel read (kernel_copyout). */
bool translate_user_va(const DmapContext& context, uint64_t address,
                       uint64_t* physical, uint64_t* physical_limit) {
    if (context.pid <= 0 || context.cr3 == 0 ||
        context.cr3 > kPageTableTop - 0x1000ULL ||
        context.dmap_base == 0 || !physical)
        return false;

    /* Validate CR3 before the first DMAP page-table read too. */
    uint64_t pml = context.cr3;
    for (int shift = 39; shift >= 12; shift -= 9) {
        const uint64_t index =
            (address & (0x1FFULL << shift)) >> (shift - 3);
        if (pml > std::numeric_limits<uint64_t>::max() - index ||
            context.dmap_base >
                std::numeric_limits<uint64_t>::max() - pml - index)
            return false;

        const uint64_t pte_address = context.dmap_base + pml + index;
        uint64_t entry = 0;
        if (kernel_copyout(static_cast<intptr_t>(pte_address),
                           &entry, sizeof(entry)) != 0 ||
            (entry & kPtePresent) == 0)
            return false;

        if ((entry & kPteLarge) || shift == 12) {
            const uint64_t page_mask = (1ULL << shift) - 1ULL;
            const uint64_t base = entry & kPhysMask52 & ~page_mask;
            const uint64_t offset = address & page_mask;
            if (base > std::numeric_limits<uint64_t>::max() - offset)
                return false;
            *physical = base | offset;
            if (physical_limit) {
                if (base > std::numeric_limits<uint64_t>::max() -
                               (1ULL << shift))
                    return false;
                *physical_limit = base + (1ULL << shift);
            }
            return true;
        }

        const uint64_t next_table = entry & (kPhysMask52 & ~0xFFFULL);
        if (next_table == 0 || next_table > kPageTableTop - 0x1000ULL)
            return false;
        pml = next_table;
    }
    return false;
}

bool copyout_physical(const DmapContext& context, uint64_t physical,
                      uint64_t physical_limit, void* destination,
                      size_t length) {
    if (context.pid <= 0 || context.dmap_base == 0 || !destination ||
        length == 0 || physical > kPageTableTop ||
        static_cast<uint64_t>(length) > kPageTableTop - physical ||
        physical_limit < physical ||
        static_cast<uint64_t>(length) > physical_limit - physical ||
        context.dmap_base > std::numeric_limits<uint64_t>::max() - physical)
        return false;
    return kernel_copyout(static_cast<intptr_t>(context.dmap_base + physical),
                          destination, length) == 0;
}

bool load_video_out_api() {
    if (g_video_api.attempted)
        return g_video_api.open && g_video_api.status && g_video_api.close;
    const int module = sceKernelLoadStartModule(
        "/system/common/lib/libSceVideoOut.sprx", 0, nullptr, 0, nullptr, nullptr);
    if (module < 0)
        return false;

    /* A failed module load is transient on some startup paths; let the caller's
     * five-second retry try again. Once loaded, cache the resolved API. */
    g_video_api.attempted = true;
    const uint32_t handle = static_cast<uint32_t>(module);
    g_video_api.open = reinterpret_cast<VideoOutApi::Open>(
        kernel_dynlib_dlsym(-1, handle, "sceVideoOutOpen"));
    g_video_api.status = reinterpret_cast<VideoOutApi::Status>(
        kernel_dynlib_dlsym(-1, handle, "sceVideoOutGetResolutionStatus"));
    g_video_api.close = reinterpret_cast<VideoOutApi::Close>(
        kernel_dynlib_dlsym(-1, handle, "sceVideoOutClose"));
    return g_video_api.open && g_video_api.status && g_video_api.close;
}

bool read_video_out(uint16_t* width, uint16_t* height) {
    if (!width || !height || !load_video_out_api())
        return false;

    const int handle = g_video_api.open(0xFF, 0, 0, nullptr);
    if (handle < 0)
        return false;

    alignas(8) uint8_t status_buffer[0x80] = {};
    const int rc = g_video_api.status(handle, status_buffer);
    g_video_api.close(handle);
    if (rc != 0)
        return false;

    uint32_t full_w = 0, full_h = 0;
    std::memcpy(&full_w, status_buffer, sizeof(full_w));
    std::memcpy(&full_h, status_buffer + 4, sizeof(full_h));
    if (full_w == 0 || full_h == 0 || full_w > 8192 || full_h > 8192)
        return false;
    *width = static_cast<uint16_t>(full_w);
    *height = static_cast<uint16_t>(full_h);
    return true;
}

void refresh_video_out(uint64_t now_ns) {
    if (now_ns < g_video_out.next_try_ns)
        return;
    g_video_out.next_try_ns = now_ns +
        (g_video_out.valid ? kVideoRefreshNs : kVideoRetryNs);
    uint16_t width = 0, height = 0;
    if (read_video_out(&width, &height)) {
        /* Keep the last good mode if an open fails while the game owns the port. */
        g_video_out.valid = true;
        g_video_out.width = width;
        g_video_out.height = height;
    }
}
} // namespace

extern "C" int prefbar_render_resolution_sample(int pid,
                                                  uint16_t* width,
                                                  uint16_t* height) {
    if (pid <= 0 || !width || !height)
        return 0;
    if (pthread_mutex_lock(&g_probe_mutex) != 0)
        return 0;

    if (static_cast<pid_t>(pid) != g_probe.pid) {
        g_probe = ProbeState{};
        g_probe.pid = static_cast<pid_t>(pid);
    }

    DmapContext context{};
    if (!dmap_init(static_cast<pid_t>(pid), &context)) {
        pthread_mutex_unlock(&g_probe_mutex);
        return 0;
    }

    uint64_t now = monotonic_ns();
    refresh_video_out(now);

    uint64_t physical = 0, physical_limit = 0;
    if (translate_user_va(context, cs::kShadowVa, &physical, &physical_limit) &&
        physical_limit >= physical && physical_limit - physical >= kShadowBytes) {
        uint32_t snapshot[cs::kShadowDwords] = {};
        for (int index = 0; index < kBurstSamples; ++index) {
            if (index != 0)
                usleep(kBurstGapUs);
            if (!copyout_physical(context, physical, physical_limit,
                                  snapshot, static_cast<size_t>(kShadowBytes)))
                continue;
            const cs::Sample sample = cs::decode(snapshot, cs::kShadowDwords);
            if (sample.valid)
                g_probe.tracker.add(sample, monotonic_ns());
        }
    }

    now = monotonic_ns();
    uint16_t render_w = 0, render_h = 0;
    const uint16_t output_w = g_video_out.valid ? g_video_out.width : 0;
    const uint16_t output_h = g_video_out.valid ? g_video_out.height : 0;
    const bool picked = g_probe.tracker.pick(
        output_w, output_h, now, &render_w, &render_h);
    if (picked) {
        *width = render_w;
        *height = render_h;
    }

    pthread_mutex_unlock(&g_probe_mutex);
    return picked ? 1 : 0;
}
