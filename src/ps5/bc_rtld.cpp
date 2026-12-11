/* Copyright (C) 2026 PrefBar contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Runtime module-section metadata reader adapted from OnionHEN Mod's
 * rtld_inspector.cpp (GPL-3.0-or-later).
 */
#include "prefbar/bc_rtld.hpp"

#include <ps5/kernel.h>

#include <cstring>
#include <limits>

namespace prefbar::bc_rtld {
namespace {

constexpr uint64_t kProcDynlibPtrOffset = 0x3E8;
constexpr size_t kDynlibObjectReadSize = 0x180;
constexpr size_t kObjectNextOffset = 0x00;
constexpr size_t kObjectHandleOffset = 0x28;
constexpr size_t kObjectSectionsPtrOffset = 0x40;
constexpr size_t kObjectNumSectionsOffset = 0x48;
constexpr size_t kSectionEntrySize = 0x18;
constexpr size_t kSectionTypeFieldOffset = 0x08;
constexpr size_t kMaxModules = 512;

bool valid_pointer(uint64_t value) {
    return value != 0 && value != std::numeric_limits<uint64_t>::max();
}

bool read_module(uint64_t object, Module* out) {
    if (!out || !valid_pointer(object))
        return false;

    uint8_t raw[kDynlibObjectReadSize]{};
    if (kernel_copyout(static_cast<intptr_t>(object), raw, sizeof(raw)) != 0)
        return false;

    Module parsed{};
    parsed.object = object;
    std::memcpy(&parsed.next, raw + kObjectNextOffset, sizeof(parsed.next));
    std::memcpy(&parsed.handle, raw + kObjectHandleOffset,
                sizeof(parsed.handle));

    uint64_t sections_address = 0;
    size_t section_count = 0;
    std::memcpy(&sections_address, raw + kObjectSectionsPtrOffset,
                sizeof(sections_address));
    std::memcpy(&section_count, raw + kObjectNumSectionsOffset,
                sizeof(section_count));

    if (section_count > kMaxSections ||
        (section_count != 0 && !valid_pointer(sections_address)))
        return false;

    if (section_count != 0) {
        uint8_t section_raw[kMaxSections * kSectionEntrySize]{};
        const size_t section_bytes = section_count * kSectionEntrySize;
        if (kernel_copyout(static_cast<intptr_t>(sections_address), section_raw,
                           section_bytes) != 0)
            return false;

        for (size_t i = 0; i < section_count; ++i) {
            const uint8_t* entry = section_raw + i * kSectionEntrySize;
            uint64_t type_descriptor = 0;
            uint64_t start = 0;
            uint64_t length = 0;
            std::memcpy(&type_descriptor, entry, sizeof(type_descriptor));
            std::memcpy(&start, entry + 0x08, sizeof(start));
            std::memcpy(&length, entry + 0x10, sizeof(length));

            if (!valid_pointer(type_descriptor) ||
                type_descriptor > std::numeric_limits<uint64_t>::max() -
                                      kSectionTypeFieldOffset ||
                !valid_pointer(start) || length == 0 ||
                length > std::numeric_limits<uint64_t>::max() - start)
                continue;

            uint32_t kind = 0;
            if (kernel_copyout(
                    static_cast<intptr_t>(type_descriptor +
                                          kSectionTypeFieldOffset),
                    &kind, sizeof(kind)) != 0)
                continue;

            if (kind != kSectionText && kind != kSectionXoText &&
                kind != kSectionData)
                continue;

            parsed.sections[parsed.section_count++] = Section{kind, start, length};
        }
    }

    *out = parsed;
    return true;
}

} // namespace

bool find_modules(pid_t pid, uint32_t target_handle, Module* process_image,
                  Module* target_module) {
    if (pid <= 0 || target_handle == 0 || !process_image || !target_module)
        return false;

    const intptr_t proc = kernel_get_proc(pid);
    if (proc == 0 || proc == -1)
        return false;

    uint64_t dynlib_table = 0;
    if (kernel_copyout(proc + static_cast<intptr_t>(kProcDynlibPtrOffset),
                       &dynlib_table, sizeof(dynlib_table)) != 0 ||
        !valid_pointer(dynlib_table))
        return false;

    uint64_t current = 0;
    if (kernel_copyout(static_cast<intptr_t>(dynlib_table), &current,
                       sizeof(current)) != 0 ||
        !valid_pointer(current))
        return false;

    Module first{};
    Module target{};
    bool have_first = false;
    bool have_target = false;
    uint64_t visited[kMaxModules]{};
    size_t visited_count = 0;

    while (valid_pointer(current) && visited_count < kMaxModules) {
        for (size_t i = 0; i < visited_count; ++i) {
            if (visited[i] == current)
                return false;
        }
        visited[visited_count++] = current;

        Module module{};
        if (!read_module(current, &module))
            return false;

        if (!have_first) {
            first = module;
            have_first = true;
        }
        if (module.handle == target_handle) {
            target = module;
            have_target = true;
        }

        if (!valid_pointer(module.next) || module.next == current)
            break;
        current = module.next;
    }

    if (!have_first || !have_target || first.section_count == 0 ||
        target.section_count == 0)
        return false;

    *process_image = first;
    *target_module = target;
    return true;
}

} // namespace prefbar::bc_rtld
