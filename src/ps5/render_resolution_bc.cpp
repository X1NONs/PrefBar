/* Copyright (C) 2026 PrefBar contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * PS4 backward-compatibility RENDER probe. It observes the GNM submission
 * path and parses the submitted PM4 command buffers. The module discovery and
 * remote trampoline approach are adapted from OnionHEN Mod (fps_bc.cpp,
 * GPL-3.0-or-later); the PM4 vote extraction is adapted from onion/pm4_scan.hpp.
 *
 * The hook only records the submit arguments into a data slot and executes the
 * original prologue; it never modifies command buffers or returns early.
 */
#include "prefbar/pm4_scan.hpp"
#include "prefbar/proc_dmap.hpp"
#include "prefbar/video_out.hpp"

#include <ps5/kernel.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <elf.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

#include "compat/hde64.h"

extern "C" void prefbar_debug_event(int level, const char* key,
                                     const char* fmt, ...);

namespace {
namespace pm4 = prefbar::pm4;

constexpr uint64_t kSecond = 1000000000ULL;
constexpr uint64_t kHoldNs = 3ULL * kSecond;
constexpr int kMaxDcbs = 8;
constexpr uint32_t kMaxDcbBytes = 512u * 1024u;
constexpr uint64_t kHookMin = 14;
constexpr size_t kCaptureSlotBytes = 64;

struct CaptureSlot {
    volatile uint32_t gen;
    uint32_t kind;
    uint64_t rdi;
    uint64_t rsi;
    uint64_t rdx;
    uint64_t rcx;
    uint64_t r8;
    uint64_t r9;
};
static_assert(sizeof(CaptureSlot) <= kCaptureSlotBytes, "capture slot too large");

struct HookTarget {
    const char* nid;
    uint32_t kind; /* 0/1: rdi=count,rsi=dcbs,rdx=sizes; 2/3: rsi=count,rdx=dcbs,rcx=sizes */
};

constexpr HookTarget kTargets[] = {
    {"xbxNatawohc", 0}, /* sceGnmSubmitAndFlipCommandBuffers */
    {"zwY0YV91TTI", 1}, /* sceGnmSubmitCommandBuffers */
    {"Ga6r7H6Y0RI", 2}, /* sceGnmSubmitAndFlipCommandBuffersForWorkload */
    {"jRcI8VcgTz4", 3}, /* sceGnmSubmitCommandBuffersForWorkload */
};

struct Hook {
    uint64_t fn = 0;
    uint64_t tramp = 0;
    uint64_t slot = 0;
    uint32_t kind = 0;
    uint32_t hook_len = 0;
    bool installed = false;
};

struct State {
    pid_t pid = -1;
    bool gnm_present = false;
    bool attempted = false;
    bool alloc_ready = false;
    int installed = 0;
    bool capture_seen = false;
    uint64_t text_next = 0;
    uint64_t text_end = 0;
    Hook hooks[4];
    uint64_t last_gen = 0;
    bool have_pick = false;
    uint16_t pick_w = 0;
    uint16_t pick_h = 0;
    uint64_t pick_ns = 0;
    uint64_t last_log_ns = 0;
    int log_count = 0;
};

State g_state;
pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;

uint64_t monotonic_ns() {
    timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return static_cast<uint64_t>(ts.tv_sec) * kSecond +
           static_cast<uint64_t>(ts.tv_nsec);
}

void log_once(uint64_t* last_ns, int level, const char* key, const char* fmt,
              ...) {
    const uint64_t now = monotonic_ns();
    if (*last_ns && now - *last_ns < 30ULL * kSecond)
        return;
    *last_ns = now;
    va_list ap;
    va_start(ap, fmt);
    char msg[256];
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    prefbar_debug_event(level, key, "%s", msg);
}

bool usable_tail(uint64_t end, uint64_t* a, uint64_t* b) {
    const uint64_t page_end = (end + 0xFFFULL) & ~0xFFFULL;
    *a = (end + 15ULL) & ~15ULL;
    *b = page_end - 16ULL;
    return *b >= *a + 0x300ULL;
}

bool find_cave(prefbar::dmap::Context& ctx, uint64_t start, uint64_t end,
               uint64_t* cave) {
    constexpr uint64_t kWindow = 0x100000ULL;
    const uint64_t scan_start = end > start + kWindow ? end - kWindow : start;
    uint8_t page[0x1000];
    uint64_t p = end & ~0xFFFULL;
    while (p >= scan_start) {
        if (prefbar::dmap::read(ctx, p, page, sizeof(page))) {
            for (int off = 0xD00; off >= 0; off -= 0x10) {
                bool zeros = true;
                for (int k = 0; k < 0x100; ++k) {
                    if (page[off + k] != 0 && page[off + k] != 0xCC) {
                        zeros = false;
                        break;
                    }
                }
                if (zeros) {
                    *cave = p + static_cast<uint64_t>(off);
                    return true;
                }
            }
        }
        if (p == 0)
            break;
        p -= 0x1000;
    }
    return false;
}

bool align_segments(prefbar::dmap::Context& ctx, uint64_t base, uint64_t* text_a,
                    uint64_t* text_b) {
    Elf64_Ehdr eh{};
    if (!prefbar::dmap::read(ctx, base, &eh, sizeof(eh)) ||
        std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0) {
        /* Some modules map the first PT_LOAD at base without the header. */
        bool found = false;
        for (uint64_t off = 0; off < 0x4000 && !found; off += 0x1000) {
            if (prefbar::dmap::read(ctx, base + off, &eh, sizeof(eh)) &&
                std::memcmp(eh.e_ident, ELFMAG, SELFMAG) == 0) {
                base += off;
                found = true;
            }
        }
        if (!found)
            return false;
    }
    if (eh.e_phnum == 0 || eh.e_phentsize != sizeof(Elf64_Phdr))
        return false;

    uint64_t exec_start = 0, exec_end = 0, write_end = 0;
    for (int i = 0; i < eh.e_phnum; ++i) {
        Elf64_Phdr ph{};
        if (!prefbar::dmap::read(ctx, base + eh.e_phoff +
                                          static_cast<uint64_t>(i) * sizeof(ph),
                                 &ph, sizeof(ph)))
            return false;
        if (ph.p_type != PT_LOAD || ph.p_memsz == 0)
            continue;
        const uint64_t start = base + ph.p_vaddr;
        const uint64_t end = start + ph.p_memsz;
        if (ph.p_flags & PF_X) {
            if (!exec_start || start < exec_start)
                exec_start = start;
            if (end > exec_end)
                exec_end = end;
        }
        if ((ph.p_flags & PF_W) && end > write_end)
            write_end = end;
    }
    if (!exec_end)
        return false;

    uint64_t a = 0, b = 0;
    if (usable_tail(exec_end, &a, &b)) {
        prefbar_debug_event(3, "render.bc.alloc",
                            "using text tail 0x%llx-0x%llx",
                            static_cast<unsigned long long>(a),
                            static_cast<unsigned long long>(b));
        *text_a = a;
        *text_b = b;
        return true;
    }
    if (usable_tail(write_end, &a, &b)) {
        prefbar_debug_event(3, "render.bc.alloc",
                            "using data tail 0x%llx-0x%llx",
                            static_cast<unsigned long long>(a),
                            static_cast<unsigned long long>(b));
        *text_a = a;
        *text_b = b;
        return true;
    }
    uint64_t cave = 0;
    if (find_cave(ctx, exec_start, exec_end, &cave)) {
        prefbar_debug_event(3, "render.bc.alloc",
                            "using code cave 0x%llx",
                            static_cast<unsigned long long>(cave));
        *text_a = cave;
        *text_b = cave + 0x300ULL;
        return true;
    }
    prefbar_debug_event(
        2, "render.bc.alloc",
        "no tail/cave exec=0x%llx-0x%llx data_end=0x%llx",
        static_cast<unsigned long long>(exec_start),
        static_cast<unsigned long long>(exec_end),
        static_cast<unsigned long long>(write_end));
    return false;
}

uint64_t alloc_text(size_t bytes) {
    if (!g_state.alloc_ready)
        return 0;
    const uint64_t aligned = (static_cast<uint64_t>(bytes) + 15) & ~15ULL;
    if (g_state.text_next < g_state.text_end)
        return 0;
    if (aligned > g_state.text_next - g_state.text_end)
        return 0;
    g_state.text_next -= aligned;
    return g_state.text_next;
}

void put8(std::vector<uint8_t>& out, uint8_t v) { out.push_back(v); }
void put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i)
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
void put64(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 0; i < 8; ++i)
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

std::vector<uint8_t> build_trampoline(const uint8_t* prologue,
                                      uint32_t hook_len, uint64_t slot,
                                      uint64_t back, uint32_t kind) {
    std::vector<uint8_t> code;
    code.reserve(128 + hook_len);
    put8(code, 0x9C);                    /* pushfq */
    put8(code, 0x50);                    /* push rax */
    put8(code, 0x41); put8(code, 0x53);  /* push r11 */
    put8(code, 0x49); put8(code, 0xBB);  /* movabs r11, slot */
    put64(code, slot);
    put8(code, 0x41); put8(code, 0xFF); put8(code, 0x43); put8(code, 0x00);
    put8(code, 0x49); put8(code, 0x89); put8(code, 0x7B); put8(code, 0x08);
    put8(code, 0x49); put8(code, 0x89); put8(code, 0x73); put8(code, 0x10);
    put8(code, 0x49); put8(code, 0x89); put8(code, 0x53); put8(code, 0x18);
    put8(code, 0x49); put8(code, 0x89); put8(code, 0x4B); put8(code, 0x20);
    put8(code, 0x4D); put8(code, 0x89); put8(code, 0x43); put8(code, 0x28);
    put8(code, 0x4D); put8(code, 0x89); put8(code, 0x4B); put8(code, 0x30);
    put8(code, 0x41); put8(code, 0xC7); put8(code, 0x43); put8(code, 0x04);
    put32(code, kind);
    put8(code, 0x41); put8(code, 0xFF); put8(code, 0x43); put8(code, 0x00);
    put8(code, 0x41); put8(code, 0x5B);  /* pop r11 */
    put8(code, 0x58);                    /* pop rax */
    put8(code, 0x9D);                    /* popfq */
    for (uint32_t i = 0; i < hook_len; ++i)
        put8(code, prologue[i]);
    put8(code, 0xFF); put8(code, 0x25);  /* jmp qword ptr [rip+0] */
    put32(code, 0);
    put64(code, back);
    return code;
}

bool install_hook(prefbar::dmap::Context& ctx, uint64_t fn, uint32_t kind,
                  Hook* hook) {
    uint8_t prologue[32] = {};
    if (!prefbar::dmap::read(ctx, fn, prologue, sizeof(prologue)))
        return false;

    uint32_t hook_len = 0;
    while (hook_len < kHookMin) {
        hde64s hs{};
        const uint32_t n = hde64_disasm(prologue + hook_len, &hs);
        if (n == 0 || (hs.flags & F_ERROR) || hook_len + n > sizeof(prologue))
            return false;
        hook_len += n;
    }

    const uint64_t tramp = alloc_text(80 + hook_len);
    const uint64_t slot = alloc_text(kCaptureSlotBytes);
    if (!tramp || !slot)
        return false;

    const uint64_t tramp_page = tramp & ~0xFFFULL;
    const uint64_t fn_page = fn & ~0xFFFULL;
    if (kernel_mprotect(ctx.pid, static_cast<intptr_t>(tramp_page), 0x1000,
                        PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return false;

    const std::vector<uint8_t> code =
        build_trampoline(prologue, hook_len, slot, fn + hook_len, kind);
    const uint64_t zero = 0;
    if (!prefbar::dmap::write(ctx, slot, &zero, sizeof(zero)) ||
        !prefbar::dmap::write(ctx, tramp, code.data(), code.size()))
        return false;

    if (kernel_mprotect(ctx.pid, static_cast<intptr_t>(fn_page), 0x1000,
                        PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return false;
    uint8_t patch[14] = {0xFF, 0x25, 0, 0, 0, 0};
    std::memcpy(patch + 6, &tramp, sizeof(tramp));
    const bool patched = prefbar::dmap::write(ctx, fn, patch, sizeof(patch));
    if (fn_page != tramp_page)
        (void)kernel_mprotect(ctx.pid, static_cast<intptr_t>(fn_page), 0x1000,
                              PROT_READ | PROT_EXEC);
    if (!patched)
        return false;

    hook->fn = fn;
    hook->tramp = tramp;
    hook->slot = slot;
    hook->kind = kind;
    hook->hook_len = hook_len;
    hook->installed = true;
    return true;
}

bool setup_hooks(prefbar::dmap::Context& ctx) {
    uint32_t handle = 0;
    static const char* const kGnmNames[] = {
        "libSceGnmDriver.sprx",
        "libSceGnmDriver.prx",
        "libSceGnmDriver",
    };
    for (const char* name : kGnmNames) {
        if (kernel_dynlib_handle(ctx.pid, name, &handle) == 0 && handle != 0)
            break;
        handle = 0;
    }
    if (handle == 0) {
        g_state.gnm_present = false;
        return false;
    }
    g_state.gnm_present = true;
    prefbar_debug_event(3, "render.bc.setup", "GNM handle=%u",
                        static_cast<unsigned>(handle));

    const intptr_t base = kernel_dynlib_mapbase_addr(ctx.pid, handle);
    if (base <= 0) {
        prefbar_debug_event(2, "render.bc.setup", "GNM base unavailable");
        return false;
    }
    prefbar_debug_event(3, "render.bc.setup", "GNM base=0x%llx",
                        static_cast<unsigned long long>(base));

    uint64_t text_a = 0, text_b = 0;
    if (!align_segments(ctx, static_cast<uint64_t>(base), &text_a, &text_b)) {
        prefbar_debug_event(2, "render.bc.alloc",
                            "GNM module has no usable text tail");
        return false;
    }
    g_state.text_next = text_b;
    g_state.text_end = text_a;
    g_state.alloc_ready = true;

    int installed = 0;
    for (size_t i = 0; i < sizeof(kTargets) / sizeof(kTargets[0]); ++i) {
        const intptr_t fn =
            kernel_dynlib_resolve(ctx.pid, handle, kTargets[i].nid);
        prefbar_debug_event(4, "render.bc.resolve", "%s -> 0x%llx",
                            kTargets[i].nid,
                            static_cast<unsigned long long>(fn));
        if (fn <= 0)
            continue;
        bool duplicate = false;
        for (size_t j = 0; j < i; ++j)
            if (g_state.hooks[j].installed &&
                g_state.hooks[j].fn == static_cast<uint64_t>(fn))
                duplicate = true;
        if (duplicate)
            continue;
        Hook hook{};
        if (install_hook(ctx, static_cast<uint64_t>(fn), kTargets[i].kind,
                         &hook)) {
            g_state.hooks[i] = hook;
            ++installed;
            prefbar_debug_event(3, "render.bc.hook",
                                "GNM hook %s fn=0x%llx tramp=0x%llx slot=0x%llx len=%u",
                                kTargets[i].nid,
                                static_cast<unsigned long long>(hook.fn),
                                static_cast<unsigned long long>(hook.tramp),
                                static_cast<unsigned long long>(hook.slot),
                                static_cast<unsigned>(hook.hook_len));
        } else {
            prefbar_debug_event(2, "render.bc.hook",
                                "GNM hook %s failed fn=0x%llx",
                                kTargets[i].nid,
                                static_cast<unsigned long long>(fn));
        }
    }
    if (installed == 0)
        prefbar_debug_event(2, "render.bc.hook", "no GNM submit hook installed");
    else
        prefbar_debug_event(3, "render.bc.ready", "%d GNM submit hook(s) active",
                            installed);
    g_state.installed = installed;
    return installed > 0;
}

bool read_capture(prefbar::dmap::Context& ctx, CaptureSlot* slot,
                  Hook* hook) {
    if (!hook->installed || !slot)
        return false;
    CaptureSlot value{};
    if (!prefbar::dmap::read(ctx, hook->slot, &value, sizeof(value)))
        return false;
    if (value.gen == 0 || (value.gen & 1u) != 0)
        return false;
    *slot = value;
    return true;
}

bool scan_capture(prefbar::dmap::Context& ctx, const CaptureSlot& cap) {
    uint64_t count = 0, addrs = 0, sizes = 0;
    if (cap.kind == 0 || cap.kind == 1) {
        count = cap.rdi;
        addrs = cap.rsi;
        sizes = cap.rdx;
    } else {
        count = cap.rsi;
        addrs = cap.rdx;
        sizes = cap.rcx;
    }
    if (count == 0 || count > kMaxDcbs || !addrs || !sizes)
        return false;

    uint64_t addr_values[kMaxDcbs] = {};
    uint32_t size_values[kMaxDcbs] = {};
    if (!prefbar::dmap::read(ctx, addrs, addr_values,
                             count * sizeof(addr_values[0])) ||
        !prefbar::dmap::read(ctx, sizes, size_values,
                             count * sizeof(size_values[0])))
        return false;

    if (g_state.log_count < 8) {
        ++g_state.log_count;
        prefbar_debug_event(
            3, "render.bc.capture",
            "GNM submit kind=%u count=%llu dcb0=0x%llx size0=%u",
            static_cast<unsigned>(cap.kind),
            static_cast<unsigned long long>(count),
            static_cast<unsigned long long>(addr_values[0]),
            static_cast<unsigned>(size_values[0]));
    }

    uint16_t output_w = 0, output_h = 0, output_hz = 0;
    int have_hz = 0;
    (void)prefbar_video_out_get(&output_w, &output_h, &output_hz, &have_hz);

    uint16_t best_w = 0, best_h = 0;
    uint32_t best_draws = 0;
    for (uint64_t i = 0; i < count; ++i) {
        if (!addr_values[i] || size_values[i] < 16)
            continue;
        const uint32_t bytes =
            size_values[i] > kMaxDcbBytes ? kMaxDcbBytes : size_values[i];
        pm4::ScanConfig cfg{};
        cfg.max_dwords = bytes / 4;
        cfg.max_ib_depth = 2;
        pm4::ScanResult result{};
        auto reader = [&](uint64_t va, uint32_t* dst, uint32_t dwords) {
            const uint64_t n = static_cast<uint64_t>(dwords) * 4;
            if (n > kMaxDcbBytes)
                return false;
            return prefbar::dmap::read(ctx, va, dst, static_cast<size_t>(n));
        };
        pm4::scan(addr_values[i], bytes / 4, cfg, result, reader);
        if (!result.valid_pm4 || result.draws < best_draws)
            continue;
        uint16_t w = 0, h = 0;
        if (pm4::pick_mode(result, output_w, output_h, &w, &h)) {
            best_w = w;
            best_h = h;
            best_draws = result.draws;
        }
    }
    if (!best_w || !best_h)
        return false;

    const uint64_t now = monotonic_ns();
    const uint32_t area = static_cast<uint32_t>(best_w) * best_h;
    const uint32_t held_area = static_cast<uint32_t>(g_state.pick_w) *
                               g_state.pick_h;
    if (!g_state.have_pick || area >= held_area ||
        now - g_state.pick_ns >= kHoldNs) {
        if (!g_state.have_pick || best_w != g_state.pick_w ||
            best_h != g_state.pick_h) {
            prefbar_debug_event(3, "render.bc.pick",
                                "BC render candidate: %ux%u (draws=%u)",
                                static_cast<unsigned>(best_w),
                                static_cast<unsigned>(best_h),
                                static_cast<unsigned>(best_draws));
        }
        g_state.pick_w = best_w;
        g_state.pick_h = best_h;
        g_state.pick_ns = now;
        g_state.have_pick = true;
    }
    if (!g_state.have_pick)
        return false;
    return true;
}

} // namespace

extern "C" int prefbar_render_resolution_bc_sample(int pid, uint16_t* width,
                                                    uint16_t* height) {
    if (pid <= 0 || !width || !height)
        return 0;
    if (pthread_mutex_lock(&g_mutex) != 0)
        return 0;

    if (g_state.pid != pid) {
        g_state = State{};
        g_state.pid = pid;
    }

    int picked = 0;
    prefbar::dmap::Context ctx{};
    if (!prefbar::dmap::init(static_cast<pid_t>(pid), &ctx)) {
        pthread_mutex_unlock(&g_mutex);
        return 0;
    }

    if (!g_state.attempted) {
        g_state.attempted = true;
        (void)setup_hooks(ctx);
    }

    for (size_t i = 0; i < sizeof(g_state.hooks) / sizeof(g_state.hooks[0]);
         ++i) {
        CaptureSlot cap{};
        if (!read_capture(ctx, &cap, &g_state.hooks[i]))
            continue;
        if (cap.gen == g_state.last_gen)
            continue;
        g_state.last_gen = cap.gen;
        g_state.capture_seen = true;
        if (scan_capture(ctx, cap)) {
            picked = 1;
            break;
        }
    }

    if (picked) {
        *width = g_state.pick_w;
        *height = g_state.pick_h;
    }
    if (!picked && g_state.gnm_present) {
        const char* reason = g_state.installed <= 0
                                 ? "GNM present, hook not installed"
                                 : (!g_state.capture_seen
                                        ? "GNM hooks installed, no submit captured"
                                        : "GNM submit captured, no PM4 scene pass");
        log_once(&g_state.last_log_ns, 4, "render.bc.idle", "%s", reason);
    }
    pthread_mutex_unlock(&g_mutex);
    return picked ? 1 : 0;
}
