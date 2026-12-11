# Credits and provenance

PrefBar has its own controller organization, telemetry packet, telemetry worker integration, and current overlay data path. Some low-level PS5 integration code remains derivative of earlier open-source work. Existing file-level copyright headers and SPDX identifiers are retained.

- **Common FPS for PS5** — porhe911, GPL-3.0-or-later: portions of the ShellUI loader, hook/controller integration and renderer base; its adaptive DCE sampler is the basis for finding the flip counter on older firmware. https://github.com/porhe911/Common-FPS-for-PS5
- **SimpleFPS** — khalifa007, GPL-3.0-or-later: inherited PS5 firmware compatibility changes. https://github.com/khalifa007/SimpleFPS
- **ps5-dualsense-overlay** — erickdavestech, GPL-3.0-or-later: inherited renderer and injection-flow work. Controller artwork and its renderer path have been removed from PrefBar.
- **shsrv** — John Törnblom, GPL-3.0-or-later: portions of the in-tree ptrace implementation and stable ELF-loader bridge. The required source is included in this repository; a separate checkout is not required. Original per-file notices remain in place. https://github.com/ps5-payload-dev/shsrv
- **PS5 Payload SDK** — John Törnblom and contributors: toolchain and system headers. https://github.com/ps5-payload-dev/sdk
- **etaHEN** — LightningMods and contributors: telemetry API/source reference for DCE, CPU, memory and sensor integrations; it is not a build dependency or separately included source checkout. https://github.com/etaHEN/etaHEN

PrefBar-specific organization is centered on `src/ps5/prefbar_controller.cpp`, `src/ps5/telemetry/prefbar_telemetry.c`, `src/ps5/shellui_payload/`, and `include/prefbar/`.

- **OnionHEN Mod** — OnionHEN Mod contributors, GPL-3.0-or-later: reference and adapted implementation for the GFX10 context-register shadow decoder, scene-pass selection, hysteresis tracker, and read-only DMAP translation used by the optional RENDER metric. https://github.com/windystrife/onionhen-mod
- **OnionHEN Mod (PS4 BC)** — OnionHEN Mod contributors, GPL-3.0-or-later: GNM module/NID discovery and DMAP trampoline pattern (`fps_bc.cpp`), and the PM4 viewport/scissor scanner (`pm4_scan.hpp`) used by the experimental PS4 BC RENDER path. https://github.com/windystrife/onionhen-mod
- **OpenGNM** — PS4-OpenGNM contributors: GNM submission signatures, `GnmCommandBuffer` layout, and PM4 register definitions used to validate the PS4 decoder. https://github.com/PS4-OpenGNM/opengnm
- **Hacker Disassembler Engine 64** — Vyacheslav Patkov, 2008-2009: x86-64 prologue length decoder used by the PS4 BC trampoline (`src/ps5/compat/hde64.cpp`).
