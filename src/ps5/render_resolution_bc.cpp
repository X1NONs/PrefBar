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
#include "prefbar/bc_rtld.hpp"
#include "prefbar/bc_trampoline.hpp"
#include "prefbar/pm4_scan.hpp"
#include "prefbar/proc_dmap.hpp"

#include <ps5/kernel.h>

#include <cstdarg>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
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
constexpr uint32_t kMaxDcbs = prefbar::bc_trampoline::kMaxDcbs;
constexpr uint32_t kMaxDcbBytes = 512u * 1024u;
constexpr uint64_t kHookMin = prefbar::bc_trampoline::kEntryPatchBytes;
using CaptureSlot = prefbar::bc_trampoline::CaptureSlot;
constexpr size_t kCaptureSlotBytes = sizeof(CaptureSlot);
constexpr size_t kTextReserveBytes = 0x300;

struct HookTarget {
    const char* nid;
    uint32_t kind;
    const char* resolve_key;
    const char* installed_key;
    const char* failed_key;
};

/* Prefer the flip variants, matching OnionHEN's known BC hook order. Only
 * one entry point is installed; multiple independent writers are unnecessary. */
constexpr HookTarget kTargets[] = {
    {"Ga6r7H6Y0RI", 2, "render.bc.resolve.flip_workload",
     "render.bc.hook.flip_workload", "render.bc.hook_fail.flip_workload"},
    {"xbxNatawohc", 0, "render.bc.resolve.flip",
     "render.bc.hook.flip", "render.bc.hook_fail.flip"},
    {"jRcI8VcgTz4", 3, "render.bc.resolve.submit_workload",
     "render.bc.hook.submit_workload", "render.bc.hook_fail.submit_workload"},
    {"zwY0YV91TTI", 1, "render.bc.resolve.submit",
     "render.bc.hook.submit", "render.bc.hook_fail.submit"},
};

struct HookFailure {
    const char* stage = "unknown";
    uint64_t address = 0;
    uint64_t detail = 0;
    uint32_t hook_len = 0;
    uint32_t flags = 0;
    int saved_errno = 0;
    int tramp_prot = -1;
    int fn_prot = -1;
    int slot_prot = -1;
    uint8_t prologue[16]{};
};

struct Hook {
    uint64_t fn = 0;
    uint64_t tramp = 0;
    uint64_t slot = 0;
    uint32_t kind = 0;
    uint32_t hook_len = 0;
    uint32_t last_gen = 0;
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
    uint64_t data_next = 0;
    uint64_t data_end = 0;
    uint64_t next_attempt_ns = 0;
    Hook hooks[4];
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

struct Region {
    uint64_t begin = 0;
    uint64_t end = 0;
};

const prefbar::bc_rtld::Section* find_section(
    const prefbar::bc_rtld::Module& module, uint32_t kind_a,
    uint32_t kind_b = 0) {
    for (size_t i = 0; i < module.section_count; ++i) {
        const auto& section = module.sections[i];
        if (section.kind == kind_a || (kind_b != 0 && section.kind == kind_b))
            return &section;
    }
    return nullptr;
}

bool is_unused_fill(const uint8_t* bytes, size_t length, bool executable) {
    for (size_t i = 0; i < length; ++i) {
        if (bytes[i] != 0 && (!executable || bytes[i] != 0xCC))
            return false;
    }
    return true;
}

/* Search only the final 64 KiB of a runtime section, page by page. A candidate
 * must be mapped, have the expected permissions, and contain only section
 * padding (zero bytes, or INT3 padding for executable text). No arbitrary
 * address-space or whole-module cave scan is used. */
bool find_free_region(prefbar::dmap::Context& ctx,
                      const prefbar::bc_rtld::Section& section,
                      size_t need, bool executable, Region* out) {
    if (!out || section.start == 0 || section.length < need ||
        section.length > UINT64_MAX - section.start || need == 0 ||
        need >= 0x1000)
        return false;

    const uint64_t section_end = section.start + section.length;
    const uint64_t scan_bytes =
        section.length < 0x10000ULL ? section.length : 0x10000ULL;
    const uint64_t scan_start = section_end - scan_bytes;
    uint64_t page = (section_end - 1ULL) & ~0xFFFULL;

    for (;;) {
        const uint64_t page_end =
            page > UINT64_MAX - 0x1000ULL ? UINT64_MAX : page + 0x1000ULL;
        const uint64_t low = std::max(page, std::max(section.start, scan_start));
        const uint64_t high = std::min(page_end, section_end);
        if (high > low && high - low >= need) {
            uint8_t contents[0x1000]{};
            const size_t readable = static_cast<size_t>(high - low);
            if (prefbar::dmap::read(ctx, low, contents, readable)) {
                uint64_t candidate = (high - need) & ~0xFULL;
                for (;;) {
                    if (candidate < low)
                        break;
                    const size_t offset = static_cast<size_t>(candidate - low);
                    if (is_unused_fill(contents + offset, need, executable)) {
                        const int prot = kernel_get_vmem_protection(
                            ctx.pid, static_cast<intptr_t>(candidate), need);
                        const bool permissions_ok =
                            prot >= 0 && (prot & PROT_READ) != 0 &&
                            (executable ? (prot & PROT_EXEC) != 0
                                        : (prot & PROT_WRITE) != 0);
                        if (permissions_ok) {
                            out->begin = candidate;
                            out->end = candidate + need;
                            return true;
                        }
                    }
                    if (candidate < low + 16ULL)
                        break;
                    candidate -= 16ULL;
                }
            }
        }

        if (page < 0x1000ULL || page - 0x1000ULL < scan_start)
            break;
        page -= 0x1000ULL;
    }
    return false;
}

bool setup_allocator_for_module(prefbar::dmap::Context& ctx,
                                const prefbar::bc_rtld::Module& module) {
    const auto* text = find_section(module, prefbar::bc_rtld::kSectionText,
                                   prefbar::bc_rtld::kSectionXoText);
    const auto* data = find_section(module, prefbar::bc_rtld::kSectionData);
    if (!text || !data)
        return false;

    Region text_region{};
    Region data_region{};
    if (!find_free_region(ctx, *text, kTextReserveBytes, true, &text_region) ||
        !find_free_region(ctx, *data, kCaptureSlotBytes, false, &data_region))
        return false;

    if (text_region.begin < data_region.end &&
        data_region.begin < text_region.end)
        return false;

    g_state.text_next = text_region.end;
    g_state.text_end = text_region.begin;
    g_state.data_next = data_region.end;
    g_state.data_end = data_region.begin;
    g_state.alloc_ready = true;
    return true;
}

bool setup_allocators(prefbar::dmap::Context& ctx,
                      const prefbar::bc_rtld::Module& process_image,
                      const prefbar::bc_rtld::Module& gnm_module) {
    if (setup_allocator_for_module(ctx, process_image)) {
        prefbar_debug_event(3, "render.bc.alloc.process_image",
                            "using runtime image text/data tails");
        return true;
    }
    if (setup_allocator_for_module(ctx, gnm_module)) {
        prefbar_debug_event(3, "render.bc.alloc.gnm",
                            "using GNM runtime text/data tails");
        return true;
    }
    prefbar_debug_event(2, "render.bc.alloc.none",
                        "no mapped zero-fill text and writable data section tails");
    return false;
}

uint64_t alloc_text(size_t bytes) {
    if (!g_state.alloc_ready)
        return 0;
    const uint64_t aligned = (static_cast<uint64_t>(bytes) + 15ULL) & ~15ULL;
    if (g_state.text_next < g_state.text_end ||
        aligned > g_state.text_next - g_state.text_end)
        return 0;
    g_state.text_next -= aligned;
    return g_state.text_next;
}

uint64_t alloc_data(size_t bytes) {
    if (!g_state.alloc_ready)
        return 0;
    const uint64_t aligned = (static_cast<uint64_t>(bytes) + 15ULL) & ~15ULL;
    if (g_state.data_next < g_state.data_end ||
        aligned > g_state.data_next - g_state.data_end)
        return 0;
    g_state.data_next -= aligned;
    return g_state.data_next;
}

bool install_hook(prefbar::dmap::Context& ctx, uint64_t fn, uint32_t kind,
                  Hook* hook, HookFailure* failure) {
    uint8_t prologue[32]{};
    auto fail = [&](const char* stage, uint64_t address, uint64_t detail,
                    uint32_t length = 0, uint32_t flags = 0) {
        if (failure) {
            *failure = HookFailure{};
            failure->stage = stage;
            failure->address = address;
            failure->detail = detail;
            failure->hook_len = length;
            failure->flags = flags;
            std::memcpy(failure->prologue, prologue,
                        sizeof(failure->prologue));
        }
        return false;
    };

    if (!hook || fn == 0 ||
        (fn & 0xFFFULL) >
            (0x1000ULL - prefbar::bc_trampoline::kEntryPatchBytes))
        return fail("invalid-target", fn, 0); // keep the entry patch in-page

    if (!prefbar::dmap::read(ctx, fn, prologue, sizeof(prologue)))
        return fail("prologue-read", fn, 0);

    uint32_t hook_len = 0;
    while (hook_len < kHookMin) {
        hde64s decoded{};
        const uint32_t length = hde64_disasm(prologue + hook_len, &decoded);
        if (length == 0 || (decoded.flags & F_ERROR) ||
            hook_len + length > sizeof(prologue))
            return fail("prologue-decode", fn + hook_len, decoded.flags,
                        hook_len, decoded.flags);

        /* We replay these instructions at a different address. Reject relative
         * branches and RIP-relative memory operands until a relocator exists. */
        const bool rip_relative =
            (decoded.flags & F_MODRM) && decoded.modrm_mod == 0 &&
            decoded.modrm_rm == 5 && !decoded.p_67;
        if (decoded.flags & F_RELATIVE)
            return fail("relative-prologue", fn + hook_len, decoded.flags,
                        hook_len, decoded.flags);
        if (rip_relative)
            return fail("rip-relative-prologue", fn + hook_len,
                        decoded.modrm, hook_len, decoded.flags);
        hook_len += length;
    }

    const uint64_t old_text_next = g_state.text_next;
    const uint64_t old_data_next = g_state.data_next;
    auto allocation_failed = [&]() {
        g_state.text_next = old_text_next;
        g_state.data_next = old_data_next;
        return false;
    };

    const uint64_t tramp = alloc_text(192 + hook_len);
    const uint64_t slot = alloc_data(sizeof(CaptureSlot));
    if (!tramp || !slot) {
        fail("allocation", fn, (tramp == 0 ? 1ULL : 0ULL) |
                                (slot == 0 ? 2ULL : 0ULL), hook_len);
        return allocation_failed();
    }

    const uint64_t tramp_page = tramp & ~0xFFFULL;
    const uint64_t fn_page = fn & ~0xFFFULL;
    const uint64_t slot_page = slot & ~0xFFFULL;
    if (slot_page == tramp_page || slot_page == fn_page) {
        fail("slot-page-alias", slot, fn_page, hook_len);
        return allocation_failed();
    }

    const int tramp_prot = kernel_get_vmem_protection(
        ctx.pid, static_cast<intptr_t>(tramp_page), 0x1000);
    const int fn_prot = kernel_get_vmem_protection(
        ctx.pid, static_cast<intptr_t>(fn_page), 0x1000);
    const int slot_prot = kernel_get_vmem_protection(
        ctx.pid, static_cast<intptr_t>(slot_page), 0x1000);
    if (tramp_prot < 0 || fn_prot < 0 || slot_prot < 0 ||
        (tramp_prot & (PROT_READ | PROT_EXEC)) != (PROT_READ | PROT_EXEC) ||
        /* GNM entry pages may be execute-only. Reads/writes go through the
         * kernel dmap path; only instruction-fetch permission is required
         * here because the page is temporarily changed to RWX below. */
        (fn_prot & PROT_EXEC) == 0 ||
        (slot_prot & (PROT_READ | PROT_WRITE)) != (PROT_READ | PROT_WRITE)) {
        fail("page-protection", fn_page, 0, hook_len);
        if (failure) {
            failure->tramp_prot = tramp_prot;
            failure->fn_prot = fn_prot;
            failure->slot_prot = slot_prot;
        }
        return allocation_failed();
    }
    if (tramp_page == fn_page && tramp_prot != fn_prot) {
        fail("shared-page-protection", fn_page, 0, hook_len);
        if (failure) {
            failure->tramp_prot = tramp_prot;
            failure->fn_prot = fn_prot;
            failure->slot_prot = slot_prot;
        }
        return allocation_failed();
    }

    const std::vector<uint8_t> code = prefbar::bc_trampoline::build(
        prologue, hook_len, slot, fn + hook_len, kind);
    if (code.size() > 192 + hook_len) {
        fail("trampoline-size", tramp, code.size(), hook_len);
        return allocation_failed();
    }

    const int rwx = PROT_READ | PROT_WRITE | PROT_EXEC;
    bool tramp_writable = false;
    bool fn_writable = false;
    const int tramp_mprotect_rc = kernel_mprotect(
        ctx.pid, static_cast<intptr_t>(tramp_page), 0x1000, rwx);
    if (tramp_mprotect_rc != 0) {
        fail("mprotect-trampoline", tramp_page,
             static_cast<uint64_t>(static_cast<int64_t>(tramp_mprotect_rc)),
             hook_len);
        if (failure) failure->saved_errno = errno;
        return allocation_failed();
    }
    tramp_writable = true;

    if (fn_page != tramp_page) {
        const int fn_mprotect_rc = kernel_mprotect(
            ctx.pid, static_cast<intptr_t>(fn_page), 0x1000, rwx);
        if (fn_mprotect_rc != 0) {
            fail("mprotect-target", fn_page,
                 static_cast<uint64_t>(static_cast<int64_t>(fn_mprotect_rc)),
                 hook_len);
            if (failure) failure->saved_errno = errno;
            (void)kernel_mprotect(ctx.pid, static_cast<intptr_t>(tramp_page),
                                  0x1000, tramp_prot);
            return allocation_failed();
        }
    }
    fn_writable = true;

    const CaptureSlot empty_slot{};
    const char* write_failure_stage = nullptr;
    uint64_t write_failure_address = 0;
    bool written = prefbar::dmap::write(ctx, slot, &empty_slot,
                                        sizeof(empty_slot));
    if (!written) {
        write_failure_stage = "slot-write";
        write_failure_address = slot;
    }
    if (written && !prefbar::dmap::write(ctx, tramp, code.data(), code.size())) {
        written = false;
        write_failure_stage = "trampoline-write";
        write_failure_address = tramp;
    }
    if (written) {
        CaptureSlot verify_slot{};
        std::vector<uint8_t> verify_code(code.size());
        if (!prefbar::dmap::read(ctx, slot, &verify_slot,
                                 sizeof(verify_slot))) {
            written = false;
            write_failure_stage = "slot-readback";
            write_failure_address = slot;
        } else if (std::memcmp(&verify_slot, &empty_slot,
                               sizeof(empty_slot)) != 0) {
            written = false;
            write_failure_stage = "slot-compare";
            write_failure_address = slot;
        } else if (!prefbar::dmap::read(ctx, tramp, verify_code.data(),
                                        verify_code.size())) {
            written = false;
            write_failure_stage = "trampoline-readback";
            write_failure_address = tramp;
        } else if (std::memcmp(verify_code.data(), code.data(),
                               code.size()) != 0) {
            written = false;
            write_failure_stage = "trampoline-compare";
            write_failure_address = tramp;
        }
    }

    const auto patch = prefbar::bc_trampoline::make_entry_patch(tramp);
    bool patch_attempted = false;
    if (written) {
        patch_attempted = true;
        written = prefbar::dmap::write(ctx, fn, patch.data(), patch.size());
        if (!written) {
            write_failure_stage = "entry-patch-write";
            write_failure_address = fn;
        }
    }
    if (written) {
        uint8_t verify_patch[prefbar::bc_trampoline::kEntryPatchBytes]{};
        if (!prefbar::dmap::read(ctx, fn, verify_patch, patch.size())) {
            written = false;
            write_failure_stage = "entry-patch-readback";
            write_failure_address = fn;
        } else if (std::memcmp(verify_patch, patch.data(), patch.size()) != 0) {
            written = false;
            write_failure_stage = "entry-patch-compare";
            write_failure_address = fn;
        }
    }
    if (!written && patch_attempted)
        (void)prefbar::dmap::write(ctx, fn, prologue, patch.size());

    if (fn_writable && fn_page != tramp_page &&
        kernel_mprotect(ctx.pid, static_cast<intptr_t>(fn_page), 0x1000,
                        fn_prot) != 0)
        prefbar_debug_event(2, "render.bc.protect.fn_restore",
                            "failed to restore GNM entry page protection");
    if (tramp_writable &&
        kernel_mprotect(ctx.pid, static_cast<intptr_t>(tramp_page), 0x1000,
                        tramp_prot) != 0)
        prefbar_debug_event(2, "render.bc.protect.tramp_restore",
                            "failed to restore trampoline page protection");

    if (!written) {
        fail(write_failure_stage ? write_failure_stage : "unknown-write-failure",
             write_failure_address, 0, hook_len);
        return allocation_failed();
    }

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
        prefbar_debug_event(4, "render.bc.gnm.missing",
                            "libSceGnmDriver not present in BC process");
        return false;
    }

    g_state.gnm_present = true;
    prefbar_debug_event(3, "render.bc.gnm.handle", "GNM handle=%u",
                        static_cast<unsigned>(handle));

    const intptr_t base = kernel_dynlib_mapbase_addr(ctx.pid, handle);
    if (base > 0)
        prefbar_debug_event(4, "render.bc.gnm.base", "GNM map base=0x%llx",
                            static_cast<unsigned long long>(base));

    prefbar::bc_rtld::Module process_image{};
    prefbar::bc_rtld::Module gnm_module{};
    if (!prefbar::bc_rtld::find_modules(ctx.pid, handle, &process_image,
                                        &gnm_module)) {
        prefbar_debug_event(2, "render.bc.rtld",
                            "runtime module metadata unavailable or incomplete");
        return false;
    }
    prefbar_debug_event(4, "render.bc.rtld",
                        "runtime sections: image=%zu GNM=%zu",
                        process_image.section_count, gnm_module.section_count);

    if (!setup_allocators(ctx, process_image, gnm_module))
        return false;

    int installed = 0;
    for (const HookTarget& target : kTargets) {
        const intptr_t fn =
            kernel_dynlib_resolve(ctx.pid, handle, target.nid);
        prefbar_debug_event(4, target.resolve_key, "%s -> 0x%llx",
                            target.nid, static_cast<unsigned long long>(fn));
        if (fn <= 0)
            continue;

        Hook hook{};
        HookFailure failure{};
        if (install_hook(ctx, static_cast<uint64_t>(fn), target.kind, &hook,
                         &failure)) {
            for (Hook& existing : g_state.hooks)
                existing = Hook{};
            g_state.hooks[0] = hook;
            installed = 1;
            prefbar_debug_event(
                3, target.installed_key,
                "GNM hook %s fn=0x%llx tramp=0x%llx slot=0x%llx len=%u",
                target.nid, static_cast<unsigned long long>(hook.fn),
                static_cast<unsigned long long>(hook.tramp),
                static_cast<unsigned long long>(hook.slot),
                static_cast<unsigned>(hook.hook_len));
            break;
        }
        prefbar_debug_event(
            2, target.failed_key,
            "GNM hook %s failed stage=%s addr=0x%llx detail=0x%llx "
            "len=%u flags=0x%x errno=%d prot=%d/%d/%d "
            "bytes=%02x%02x%02x%02x%02x%02x%02x%02x"
            "%02x%02x%02x%02x%02x%02x%02x%02x",
            target.nid, failure.stage,
            static_cast<unsigned long long>(failure.address),
            static_cast<unsigned long long>(failure.detail),
            static_cast<unsigned>(failure.hook_len),
            static_cast<unsigned>(failure.flags), failure.saved_errno,
            failure.tramp_prot, failure.fn_prot, failure.slot_prot,
            failure.prologue[0], failure.prologue[1], failure.prologue[2],
            failure.prologue[3], failure.prologue[4], failure.prologue[5],
            failure.prologue[6], failure.prologue[7], failure.prologue[8],
            failure.prologue[9], failure.prologue[10], failure.prologue[11],
            failure.prologue[12], failure.prologue[13], failure.prologue[14],
            failure.prologue[15]);
    }

    if (installed == 0)
        prefbar_debug_event(2, "render.bc.hook.none",
                            "no supported GNM submit entry point installed");
    else
        prefbar_debug_event(3, "render.bc.ready",
                            "one GNM submit hook active");
    g_state.installed = installed;
    return installed > 0;
}

bool read_capture(prefbar::dmap::Context& ctx, CaptureSlot* out,
                  Hook* hook) {
    if (!hook || !hook->installed || !out)
        return false;

    struct CaptureHeader {
        uint32_t lock;
        uint32_t generation;
    };

    for (int attempt = 0; attempt < 3; ++attempt) {
        CaptureHeader before{};
        if (!prefbar::dmap::read(ctx, hook->slot, &before, sizeof(before)))
            return false;
        if (before.lock != 0)
            continue;

        CaptureSlot snapshot{};
        if (!prefbar::dmap::read(ctx, hook->slot, &snapshot,
                                 sizeof(snapshot)))
            return false;

        CaptureHeader after{};
        if (!prefbar::dmap::read(ctx, hook->slot, &after, sizeof(after)))
            return false;

        if (before.lock == 0 && after.lock == 0 &&
            before.generation == snapshot.generation &&
            after.generation == snapshot.generation &&
            snapshot.generation != 0 && snapshot.count <= kMaxDcbs) {
            *out = snapshot;
            return true;
        }
    }
    return false;
}

bool scan_capture(prefbar::dmap::Context& ctx, const CaptureSlot& cap) {
    const uint32_t count = cap.count;
    if (count == 0 || count > kMaxDcbs)
        return false;

    if (g_state.log_count < 8) {
        ++g_state.log_count;
        prefbar_debug_event(
            3, "render.bc.capture",
            "GNM submit kind=%u count=%u dcb0=0x%llx size0=%u",
            static_cast<unsigned>(cap.kind), static_cast<unsigned>(count),
            static_cast<unsigned long long>(cap.dcb_addrs[0]),
            static_cast<unsigned>(cap.dcb_sizes[0]));
    }

    pm4::ScanConfig cfg{};
    cfg.max_dwords = kMaxDcbBytes * kMaxDcbs / 4u;
    cfg.max_ib_depth = 2;
    pm4::ScanResult result{};
    auto reader = [&](uint64_t va, uint32_t* dst, uint32_t dwords) {
        const uint64_t n = static_cast<uint64_t>(dwords) * 4;
        if (n > kMaxDcbBytes)
            return false;
        return prefbar::dmap::read(ctx, va, dst, static_cast<size_t>(n));
    };
    pm4::Scanner<decltype(reader)> scanner(cfg, result, reader);
    bool added_root = false;

    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t dcb_address = cap.dcb_addrs[i];
        const uint32_t dcb_size = cap.dcb_sizes[i];
        if (!dcb_address || dcb_size < 16)
            continue;

        uint64_t physical = 0;
        uint64_t physical_limit = 0;
        if (!prefbar::dmap::translate(ctx, dcb_address, &physical,
                                     &physical_limit) ||
            physical_limit <= physical) {
            prefbar_debug_event(4, "render.bc.dcb.unmapped",
                                "submitted DCB 0x%llx is not mapped in the BC process",
                                static_cast<unsigned long long>(dcb_address));
            continue;
        }

        const uint32_t bytes =
            dcb_size > kMaxDcbBytes ? kMaxDcbBytes : dcb_size;
        scanner.add_root(dcb_address, bytes / 4);
        added_root = true;
    }
    if (!added_root)
        return false;

    scanner.finish();
    uint16_t best_w = 0, best_h = 0;
    if (!result.valid_pm4 || result.draws == 0 ||
        !pm4::pick_depth_mode(result, &best_w, &best_h))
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
                                static_cast<unsigned>(result.draws));
        }
        g_state.pick_w = best_w;
        g_state.pick_h = best_h;
        g_state.pick_ns = now;
        g_state.have_pick = true;
    }
    return g_state.have_pick;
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

    const uint64_t attempt_time = monotonic_ns();
    if (!g_state.attempted && attempt_time >= g_state.next_attempt_ns) {
        g_state.next_attempt_ns = attempt_time + 5ULL * kSecond;
        g_state.attempted = setup_hooks(ctx);
    }

    for (size_t i = 0; i < sizeof(g_state.hooks) / sizeof(g_state.hooks[0]);
         ++i) {
        CaptureSlot cap{};
        if (!read_capture(ctx, &cap, &g_state.hooks[i]))
            continue;
        if (cap.generation == g_state.hooks[i].last_gen)
            continue;
        g_state.hooks[i].last_gen = cap.generation;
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
        const char* idle_key = g_state.installed <= 0
                                   ? "render.bc.idle.hook"
                                   : (!g_state.capture_seen
                                          ? "render.bc.idle.capture"
                                          : "render.bc.idle.pm4");
        log_once(&g_state.last_log_ns, 4, idle_key, "%s", reason);
    }
    pthread_mutex_unlock(&g_mutex);
    return picked ? 1 : 0;
}
