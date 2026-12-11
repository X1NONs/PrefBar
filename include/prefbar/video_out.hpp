/* Copyright (C) 2026 PrefBar contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Video-out (RES) reader. The call sequence follows OnionHEN Mod's
 * daemon_stats.cpp (GPL-3.0-or-later), itself following PHU:
 *   sceVideoOutOpen(0xFF, 0, 0, NULL), GetResolutionStatus, Close.
 */
#pragma once

#include <cstdint>

extern "C" {
/* Returns 1 when a mode is available. The mode is cached system-wide. */
int prefbar_video_out_get(uint16_t* width, uint16_t* height, uint16_t* hz,
                          int* have_hz);
}
