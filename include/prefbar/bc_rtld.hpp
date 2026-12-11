/* Copyright (C) 2026 PrefBar contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Minimal PS5 RTLD module-section reader. The metadata layout and section
 * kinds are adapted from OnionHEN Mod's rtld_inspector (GPL-3.0-or-later).
 * All reads are bounded and failure is closed: callers must not allocate from
 * a module unless its runtime section records were read successfully.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <sys/types.h>

namespace prefbar::bc_rtld {

inline constexpr uint32_t kSectionText = 1;
inline constexpr uint32_t kSectionXoText = 2;
inline constexpr uint32_t kSectionData = 16;
inline constexpr size_t kMaxSections = 32;

struct Section {
    uint32_t kind = 0;
    uint64_t start = 0;
    uint64_t length = 0;
};

struct Module {
    uint32_t handle = 0;
    uint64_t object = 0;
    uint64_t next = 0;
    std::array<Section, kMaxSections> sections{};
    size_t section_count = 0;
};

/* Returns the first loaded module as the process image and the requested
 * dynlib handle's module record. Uses the same bounded RTLD metadata layout
 * as OnionHEN Mod; unsupported or unreadable layouts fail closed. */
bool find_modules(pid_t pid, uint32_t target_handle, Module* process_image,
                  Module* target_module);

} // namespace prefbar::bc_rtld
