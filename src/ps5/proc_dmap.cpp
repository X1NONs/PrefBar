/* Copyright (C) 2026 PrefBar contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * DMAP page-walk helpers. The algorithm matches OnionHEN Mod's proc_dmap
 * (GPL-3.0-or-later), kstuff-lite virt2phys, and KdirectBackend.
 */
#include "prefbar/proc_dmap.hpp"

#include <ps5/kernel.h>

#include <cstring>
#include <limits>

namespace prefbar::dmap {
namespace {

constexpr uint64_t kPtePresent = 1ULL;
constexpr uint64_t kPteLarge = 128ULL;
constexpr uint64_t kPhysMask52 = (1ULL << 52) - 1ULL;
/* Page-table pages live in RAM. A pointer above this window is garbage or
 * device memory and is never followed. */
constexpr uint64_t kPageTableTop = 0x500000000ULL;

int fallback_pmap_offset(uint32_t version) {
    const uint32_t major = version > 0xFFFFu ? version >> 16 : version;
    if (major >= 0x600u) return 0x2E8;
    if (major >= 0x300u) return 0x2E0;
    return 0x2C0;
}

} // namespace

bool init(pid_t pid, Context* context) {
    if (pid <= 0 || !context)
        return false;

    const intptr_t proc = kernel_get_proc(pid);
    if (proc == 0)
        return false;

    uint64_t vmspace = 0;
    if (kernel_copyout(proc + KERNEL_OFFSET_PROC_P_VMSPACE, &vmspace,
                       sizeof(vmspace)) != 0 || vmspace == 0)
        return false;

    const off_t sdk_offset = KERNEL_OFFSET_VMSPACE_VM_PMAP;
    const uint64_t pmap_offset =
        sdk_offset > 0 ? static_cast<uint64_t>(sdk_offset)
                       : static_cast<uint64_t>(fallback_pmap_offset(
                             kernel_get_fw_version()));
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
    context->base = pmap_values[0] - pmap_values[1];
    return context->base != 0;
}

bool translate(const Context& context, uint64_t address, uint64_t* physical,
               uint64_t* physical_limit) {
    if (context.pid <= 0 || context.cr3 == 0 || !physical ||
        context.cr3 > kPageTableTop - 0x1000ULL || context.base == 0)
        return false;

    uint64_t table = context.cr3;
    for (int shift = 39; shift >= 12; shift -= 9) {
        const uint64_t index = (address & (0x1FFULL << shift)) >> (shift - 3);
        if (table > std::numeric_limits<uint64_t>::max() - index ||
            context.base >
                std::numeric_limits<uint64_t>::max() - table - index)
            return false;

        const uint64_t pte_address = context.base + table + index;
        uint64_t entry = 0;
        if (kernel_copyout(static_cast<intptr_t>(pte_address), &entry,
                           sizeof(entry)) != 0 ||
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

        const uint64_t next = entry & (kPhysMask52 & ~0xFFFULL);
        if (next == 0 || next > kPageTableTop - 0x1000ULL)
            return false;
        table = next;
    }
    return false;
}

bool read_phys(const Context& context, uint64_t physical,
               uint64_t physical_limit, void* destination, size_t length) {
    if (context.pid <= 0 || context.base == 0 || !destination || length == 0 ||
        physical > kPageTableTop ||
        static_cast<uint64_t>(length) > kPageTableTop - physical ||
        physical_limit < physical ||
        static_cast<uint64_t>(length) > physical_limit - physical ||
        context.base > std::numeric_limits<uint64_t>::max() - physical)
        return false;
    return kernel_copyout(static_cast<intptr_t>(context.base + physical),
                          destination, length) == 0;
}

bool write_phys(const Context& context, uint64_t physical,
                uint64_t physical_limit, const void* source, size_t length) {
    if (context.pid <= 0 || context.base == 0 || !source || length == 0 ||
        physical > kPageTableTop ||
        static_cast<uint64_t>(length) > kPageTableTop - physical ||
        physical_limit < physical ||
        static_cast<uint64_t>(length) > physical_limit - physical ||
        context.base > std::numeric_limits<uint64_t>::max() - physical)
        return false;
    return kernel_copyin(source, static_cast<intptr_t>(context.base + physical),
                         length) == 0;
}

bool read(const Context& context, uint64_t va, void* destination,
          size_t length) {
    if (!destination || length == 0)
        return false;
    uint8_t* out = static_cast<uint8_t*>(destination);
    while (length) {
        uint64_t physical = 0, limit = 0;
        if (!translate(context, va, &physical, &limit))
            return false;
        size_t chunk = limit > physical ? static_cast<size_t>(limit - physical)
                                        : 0;
        if (chunk == 0 || chunk > length)
            chunk = length;
        if (!read_phys(context, physical, limit, out, chunk))
            return false;
        va += chunk;
        out += chunk;
        length -= chunk;
    }
    return true;
}

bool write(const Context& context, uint64_t va, const void* source,
           size_t length) {
    if (!source || length == 0)
        return false;
    const uint8_t* in = static_cast<const uint8_t*>(source);
    while (length) {
        uint64_t physical = 0, limit = 0;
        if (!translate(context, va, &physical, &limit))
            return false;
        size_t chunk = limit > physical ? static_cast<size_t>(limit - physical)
                                        : 0;
        if (chunk == 0 || chunk > length)
            chunk = length;
        if (!write_phys(context, physical, limit, in, chunk))
            return false;
        va += chunk;
        in += chunk;
        length -= chunk;
    }
    return true;
}

} // namespace prefbar::dmap
