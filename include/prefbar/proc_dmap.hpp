/* Copyright (C) 2026 PrefBar contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Read-only/write-through DMAP access to another process's user memory.
 * The page walk and safety bounds follow the OnionHEN Mod implementation
 * (GPL-3.0-or-later), which in turn follows kstuff-lite and KdirectBackend.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <sys/types.h>

namespace prefbar::dmap {

struct Context {
    pid_t pid = -1;
    uint64_t cr3 = 0;
    uint64_t base = 0;
};

bool init(pid_t pid, Context* context);
bool translate(const Context& context, uint64_t va, uint64_t* physical,
               uint64_t* physical_limit);
bool read_phys(const Context& context, uint64_t physical,
               uint64_t physical_limit, void* destination, size_t length);
bool write_phys(const Context& context, uint64_t physical,
                uint64_t physical_limit, const void* source, size_t length);
bool read(const Context& context, uint64_t va, void* destination,
          size_t length);
bool write(const Context& context, uint64_t va, const void* source,
           size_t length);

} // namespace prefbar::dmap
