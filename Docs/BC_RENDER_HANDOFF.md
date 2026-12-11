# PS4 BC RENDER — handoff / blocker write-up

## 1. Goal

Add a `RENDER` metric for PS4 games in the PS5 backward-compatibility environment:
the game's **internal** render extent, not the HDMI output mode.

The PS5-native path already exists and works. This work adds:

- `OUTPUT` (RES): display/output mode. Pending — the current reader returns
  framebuffer values, not an active HDMI mode.
- PS4 BC `RENDER`: GNM submission observation + PM4 parsing. Hook install is the current blocker.

## 2. What is implemented

| Area | File |
|---|---|
| Shared cross-process DMAP read/write | `include/prefbar/proc_dmap.hpp`, `src/ps5/proc_dmap.cpp` |
| RES / video-out reader (currently framebuffer; needs display-mode getter) | `include/prefbar/video_out.hpp`, `src/ps5/video_out.cpp` |
| PS5-native RENDER | `src/ps5/render_resolution.cpp`, `include/prefbar/ctx_shadow.hpp` |
| PS4 BC RENDER backend | `src/ps5/render_resolution_bc.cpp` |
| PM4 decoder (ported from OnionHEN) | `include/prefbar/pm4_scan.hpp` |
| x86-64 prologue length decoder | `src/ps5/compat/hde64.{h,cpp}`, `table64.h` |
| Telemetry/config/web integration | `src/ps5/telemetry/prefbar_telemetry.c`, `web/backend/web_server.cpp`, `web/index.html` |
| Reference sources | Not vendored in this branch; upstream URLs in §9 |

Local test payloads for hardware runs (not committed): `RenderTest_1..4.elf`.
Latest: `RenderTest_4.elf` sha256 `410defd16484c3cae7ee4a61a0ec3810cf5e4c78c6e92b1fe34b98f5e00b5c79`

## 3. Latest supplied hardware result — hook installs, title crashes

The latest supplied PS5 BC run for `CUSA00093` shows:

```text
[    4.084] TRC  render.bc.resolve.flip_workload Ga6r7H6Y0RI -> 0x8005451a0
[    4.088] INFO render.bc.hook.flip_workload GNM hook Ga6r7H6Y0RI fn=0x8005451a0 tramp=0x132ff20 slot=0x23aff90 len=17
[    4.089] INFO render.bc.ready  one GNM submit hook active
[    4.090] TRC  render.bc.idle.capture GNM hooks installed, no submit captured
...
[    6.726] INFO game.exited      game process no longer present (pid 865)
```

The game reports `0xA0020328 (SYSTEM_XO_VIOLATION)` on its `eboot.bin` thread. The hook installs, but no submit capture arrives before the title exits. Therefore the protection preflight blocker is resolved; the new blocker is execution through the patched GNM entry.

The entry patch at this point was `FF 25 00 00 00 00 <trampoline-address>`, an RIP-relative indirect jump. That instruction reads its target pointer as **data** from the bytes immediately following the jump. The target function page is execute-only (`prot=4`), so the pointer read violates XO protection when the game first enters the hook. This explains the crash timing and the absence of `render.bc.capture`.

The entry stub is being replaced with a register-indirect form (`movabs r11, trampoline; jmp r11`). This loads the address from instruction-immediate bytes and branches through a register, so it does not read data from the execute-only GNM text page. `r11` is caller-saved in the GNM SysV ABI and is not used for the function's arguments. This change still needs a new console run.

## 4. Important discovery: debug-log cooldown hides diagnostics

`prefbar_debug_event()` deduplicates by **key** with a cooldown (see `dbg_vevent` in
`src/ps5/telemetry/prefbar_telemetry.c`). Reusing `render.bc.setup` or
`render.bc.alloc` within the cooldown suppresses later lines.

Consequences in the log above:

- `render.bc.setup GNM base=0x...` was suppressed because `render.bc.setup GNM handle=53`
  used the same key just before it.
- The detailed failure line from `align_segments()` (`no tail/cave exec=... data_end=...`)
  is logged with key `render.bc.alloc`, then `setup_hooks()` logs the generic
  `GNM module has no usable text tail` with the **same key** immediately after.
  One of them is suppressed. We cannot currently tell whether:
  - ELF/phdr parsing failed, or
  - the text tail / data tail / code-cave search failed.

**First fix: give every diagnostic sample a unique key** (e.g. `render.bc.elf`,
`render.bc.phdr`, `render.bc.seg`, `render.bc.tail`, `render.bc.cave`,
`render.bc.nid.xbxNatawohc`, `render.bc.hook.xbxNatawohc`). Or combine each stage
into one multi-line key. Do not rely on repeated same-key lines.

## 5. Likely allocation failure causes

`align_segments()` in `src/ps5/render_resolution_bc.cpp` currently:

1. Reads an ELF header at `kernel_dynlib_mapbase_addr(pid, handle)` (scans forward
   up to `0x4000` for `\x7fELF`).
2. Reads program headers at `base + e_phoff`.
3. Finds the highest `PF_X` segment end and a `PF_W` segment end.
4. Tries padding after the segment end (text tail, then data tail).
5. Falls back to scanning the last 1 MiB of the exec segment for a `0x100`-byte
   run of `0x00`/`0xCC` (code cave).

Possible failures:

- `kernel_dynlib_mapbase_addr` does **not** point at the mapped ELF header for this
  module, and the forward scan does not find it (header may be before `base` or
  unmapped).
- ELF header is readable but program headers are not mapped at `base + e_phoff`.
- Segment `p_memsz` ends exactly on a page boundary, so there is no tail padding.
- The last 1 MiB of exec text contains no long zero/0xCC run.
- The data-tail/cave path is reached, but the detailed line is suppressed by the
  cooldown (see §4), so the log looks like a generic failure.

OnionHEN does not rely on the mapped ELF header. Its `libonion_rtld`
(`source/libonion_rtld/`) gets module sections from runtime module metadata and
carves a trampoline from section tails. That is why its BC hook works.

## 6. Recommended next steps (ordered)

### Step 1 — Diagnostics and runtime-section discovery

**Status update:** unique per-stage diagnostic keys and the bounded runtime-section
reader described in §12 have now been added. The original in-memory ELF-header
parser and arbitrary whole-module cave scan were removed.

The old alternatives below are retained as investigation history, not as the
current implementation plan.

- Use unique log keys per stage.
- Log:
  - `base` value and whether ELF magic was found at `base`, `base+off`, or `base-off`.
  - `e_phnum`, `e_phentsize`, `e_phoff`.
  - Each `PT_LOAD`: `vaddr`, `memsz`, `flags`, computed `start/end`.
  - Text/data tail candidates and the cave search range.
  - Each resolved NID address and each hook install result.

### Step 2 — Replace in-memory ELF parsing with a robust module-range discovery

Preferred options, in order:

1. **Current implementation: runtime RTLD metadata**  
   The minimal reader in `src/ps5/bc_rtld.cpp` uses the upstream module-object
   and section metadata layout. It finds the process image and GNM module, then
   considers their runtime text/data section tails.

2. **No broad address-space cave scan**  
   Allocation is restricted to mapped, permission-checked, zero/INT3 padding
   near the end of those section records. If no candidate satisfies the checks,
   setup fails closed. This still needs firmware/hardware confirmation.

3. **Do not fall back to guessed ELF offsets**  
   Do not reintroduce the old mapped-ELF-header parser or widen the zero-byte
   scan to arbitrary module memory. If the RTLD metadata does not validate on
   the target firmware, gather its diagnostics and revise the metadata reader.

### Step 3 — Verify hooks install and fire

- Log NID resolution for all four:
  - `Ga6r7H6Y0RI` — `sceGnmSubmitAndFlipCommandBuffersForWorkload`
  - `xbxNatawohc` — `sceGnmSubmitAndFlipCommandBuffers`
  - `jRcI8VcgTz4` — `sceGnmSubmitCommandBuffersForWorkload`
  - `zwY0YV91TTI` — `sceGnmSubmitCommandBuffers`
- After install, expect `render.bc.ready N GNM submit hook(s) active`.
- Then `render.bc.capture ... dcb0=0x... size0=...` on the first submit.
- Current idle message distinguishes:
  - `GNM present, hook not installed`
  - `GNM hooks installed, no submit captured`
  - `GNM submit captured, no PM4 scene pass`

### Step 4 — Validate the captured DCB/GPU address

`dcb_gpu_addrs[]` entries are GPU addresses. Confirm they translate with
`prefbar::dmap::translate()` in the BC PID. If not, add the OpenGNM/Orbis
GPU→CPU mapping for the observed value. Log the raw `dcb0` once. This is the next
unknown after the hook installs.

### Step 5 — PM4 pass selection

`pm4_scan.hpp` already extracts screen-scissor and viewport-scale votes and follows
`INDIRECT_BUFFER` chains. For PS4:

- Viewport/scissor register offsets match PS4 GCN:
  - `PA_SC_SCREEN_SCISSOR_TL/BR` = `0x028030/0x028034` → reg indices `0x0C/0x0D`
  - `PA_CL_VPORT_XSCALE/YSCALE` = `0x02843C/0x028444` → reg indices `0x10F/0x111`
- Depth register offsets differ from the PS5/GFX10 code:
  - PS4 `DB_DEPTH_SIZE` = `0x028058` → index `0x16`
  - PS4 `DB_Z_INFO` = `0x028040` → index `0x10`
  Add depth-bound filtering using those PS4 offsets.

## 7. OUTPUT / RES: required semantics vs current reader

Product requirement: **OUTPUT must be the display/output mode** (what the PS5 is
sending to the screen), not a framebuffer or scanout surface. The two user-facing
values are:

1. **OUTPUT** — display resolution + refresh.
2. **RENDER** — game internal render resolution (PS5 done, PS4 in progress).

Current implementation reads `sceVideoOutGetResolutionStatus` and uses its
full/pane fields:

```text
res.videoout  output mode 3840x2160 pane 3840x2160 with refresh
```

On this console both full and pane are `3840x2160`, while the user reports a
1080p/240 Hz display and a 1080p PS5 video setting. That means the current reader
is exposing a framebuffer/scanout surface, which is **not** acceptable for
OUTPUT. Do not ship framebuffer values as OUTPUT.

Next step for OUTPUT: treat this as a separate probe and only publish OUTPUT when a
real display/output mode is available.

Candidate exports (private, undocumented; `libSceVideoOut`):

- `sceVideoOutGetCurrentOutputMode_`
- `sceVideoOutSysGetCurrentOutputMode`
- `sceVideoOutGetDeviceInfoEx_`
- `sceVideoOutGetOutputStatus`
- `sceVideoOutGetPortStatusInfo_`
- `sceVideoOutGetHdmiRawEdid_` (EDID gives monitor capability, not current mode)
- `sceVideoOutSysGetResolutionStatus2`

Approach:

1. Hex-dump the raw `sceVideoOutGetResolutionStatus` buffer once (0x80 bytes) to
   see whether a real display mode exists at a different offset than the PS4 layout.
2. Resolve the candidate exports by name via `kernel_dynlib_dlsym`; try one per
   diagnostic payload with an oversized zeroed buffer and log the raw result.
3. Prefer a current-output-mode/port-status API. EDID is a fallback for display
   capability, not the active mode.
4. If no reliable display-mode source is found, **omit OUTPUT** rather than show
   the framebuffer. PS5 has no 240 Hz output mode; 120 Hz is the maximum refresh
   enum in this API.

## 8. Safety

- The user's kernel panic was **kstuff**, not PrefBar. Still, the BC hook writes a
  trampoline into game code and calls `kernel_mprotect` + DMAP `kernel_copyin`.
  Treat it as experimental.
- Once allocation is fixed, validate in stages:
  1. resolve NIDs and log the planned patch without writing (dry-run),
  2. install one hook and confirm it fires,
  3. parse DCBs,
  4. enable the overlay metric.
- Avoid hooking while the title is actively submitting until the trampoline bytes
  and prologue length are verified.

## 9. References

Upstream references (not vendored; clone from these URLs):

- OnionHEN Mod, GPL-3.0-or-later — https://github.com/windystrife/onionhen-mod
  - `source/libonion_fps/source/fps_bc.cpp` — GNM module/NID discovery + DMAP trampoline.
  - `source/libonion_fps/include/onion/pm4_scan.hpp` — PM4 viewport/scissor scanner.
  - `source/libonion_proc/source/proc_dmap.cpp` — DMAP read/write.
  - `source/libonion_rtld/` — runtime module sections + `SectionTailAllocator`.
  - `source/daemon/source/daemon_stats.cpp` — video-out (RES) reader.
- OpenGNM — https://github.com/PS4-OpenGNM/opengnm
  - `include/gnmdriver.h` — GNM submit signatures.
  - `include/gnm_commandbuffer.h` — `GnmCommandBuffer` layout (0x40 bytes).
  - `include/pm4/amdgfxregs.h` — GCN register byte offsets.
  - `include/pm4/sid.h` — PM4 opcodes (`SET_CONTEXT_REG` 0x69, `INDIRECT_BUFFER` 0x3F/0x33).

The OnionHEN Mod and OpenGNM source trees are **not** included in this
repository. The code in this branch is a port/adaptation; use the upstream URLs
above for the originals.

Current ABI for the hook arguments (OpenGNM `gnmdriver.h`):

```c
int sceGnmSubmitAndFlipCommandBuffers(
    uint32_t count, void* const dcb_gpu_addrs[],
    uint32_t* dcb_sizes_in_bytes, void* const ccb_gpu_addrs[],
    uint32_t* ccb_sizes_in_bytes, uint32_t vo_handle, uint32_t buf_idx,
    uint32_t flip_mode, int64_t flip_arg);
```

Workload variants prepend `uint32_t workload`, so:
- non-workload: `rdi=count, rsi=dcb_addrs, rdx=dcb_sizes`
- workload: `rsi=count, rdx=dcb_addrs, rcx=dcb_sizes`

## 10. Build / test

```sh
make test     # host tests
make payload  # PS5 build
# stage dist/Prefbar_V0.3.1.elf under a local RenderTest_N.elf name for hardware
```

Build outputs (`build-host/`, `build-ps5/`, `dist/`) and test payloads are
git-ignored and must not be committed.

Collect from hardware:

- `/data/prefbar/debug.log`
- `/data/prefbar/status.kv`

The cleanest next log needs the full `game.detected` onward block, including the
new unique-key `render.bc.*` stage lines.

## 11. Current status and remaining validation

There are still two independent tracks:

1. **OUTPUT** remains unverified. The current
   `sceVideoOutGetResolutionStatus` full/pane values are not accepted as a
   trustworthy active HDMI output mode. Do not label those framebuffer values
   as OUTPUT. This track has not been repaired by the BC RENDER work.

2. **PS4 BC RENDER** now has source-level implementations for runtime RTLD
   section discovery, a single-entry GNM submit hook, submit-time DCB argument
   snapshots, and PM4 viewport/scissor plus depth-target matching. The original
   ELF-header/cave-search blocker has been replaced with section-bounded
   allocation, but that allocation is not yet proven on the target firmware.

3. **Before calling BC RENDER working**, build with the actual PS5 Payload SDK
   and verify on the console that:
   - RTLD module and section metadata are valid for the active BC process;
   - a suitable unused section-tail region exists and protection checks pass;
   - the selected GNM entry point's ABI/prologue is correct and the hook fires;
   - submitted DCB addresses translate to readable process memory (otherwise a
     GPU-to-CPU mapping is still required);
   - real command buffers produce calibrated PM4/depth votes.

The hook still patches a live process entry point. Prologue checks fail closed for
relative or RIP-relative instructions, but this is experimental code and has not
been proven safe under a running title on hardware. Do not treat host tests as a
substitute for that validation. See §12 for the exact source changes.


## 12. Implementation update — source changes, hardware status unverified

The current `game-render` implementation now has the following source-level changes:

- A bounded RTLD metadata reader obtains the first process-image module and the
  GNM module's runtime section records using the same metadata layout documented
  in OnionHEN Mod's `rtld_inspector.cpp`.
- Trampoline space is selected only from mapped, permission-checked, zero/INT3
  section padding in the final 64 KiB of a text section. Capture storage is
  selected separately from zero-filled, writable data-section padding. The
  arbitrary whole-module ELF/cave scan has been removed.
- The backend attempts one GNM entry point at a time, preferring the two flip
  variants. Prologues containing relative branches or RIP-relative operands are
  rejected because the current trampoline does not relocate those instructions.
- The entry trampoline snapshots up to eight DCB addresses and sizes before the
  submit function can return and reuse its argument arrays. A non-blocking slot
  lock and generation check prevent torn snapshots and competing writers from
  overwriting the active capture.
- The BC PM4 candidate picker no longer filters against the unverified
  `GetResolutionStatus` framebuffer values. Unmapped submitted DCB addresses
  are reported explicitly.
- A host test executes the generated x86-64 trampoline for all four register
  layouts, including count clamping, null arrays, and a busy capture slot.
- The PM4 scanner preserves register state across indirect buffers and all DCB
  roots in one submit. PS4 GCN `DB_Z_INFO` / `DB_DEPTH_SIZE` votes reject
  viewport/scissor extents that do not match an active depth surface, allowing
  the depth target's 8-pixel tile padding.

**This is not yet a claim of working PS4 BC RENDER.** The following still require
verification on the target console:

1. Build with the exact PS5 Payload SDK and the target firmware.
2. Confirm the RTLD metadata offsets and section kinds on the target firmware.
3. Confirm the selected GNM export's ABI and that the prologue is suitable.
4. Confirm that submitted GPU DCB addresses are also readable as BC-process VAs.
   If they are not, the Orbis GPU-to-CPU mapping is still required.
5. Calibrate viewport/scissor and depth-target matching against real BC
   command buffers, including games with unusual render passes.

No `RENDER` value should be treated as hardware-validated until those checks pass.


## 13. Follow-up fixes from the latest hardware log

The latest log showed that the resolved GNM entry pages can be execute-only.
The target-page preflight has therefore been relaxed from requiring
`PROT_READ | PROT_EXEC` to requiring `PROT_EXEC` only. This is appropriate for
the current implementation because code bytes are read/written through the
kernel DMAP path; the target page is temporarily changed to RWX through
`kernel_mprotect` before the patch and restored to its original protection.
The result of that protection change still needs to be observed on hardware.

The trampoline's short-branch targets are now emitted as labels and patched
from their actual byte offsets instead of relying on hand-counted displacement
constants. In particular, the busy-slot path now branches directly to register
cleanup without reaching the generation increment or lock release. Host tests
cover all four argument layouts, count clamping, zero count, each null argument
path, and a busy slot.

The exact generated trampoline was compiled and executed on an x86-64 host with
`-Wall -Wextra -Werror` under both AddressSanitizer/UBSan and an optimized
`-O2 -DNDEBUG` build; both test runs passed. This is targeted host validation,
not a PS5 Payload SDK build or hardware validation.


## 14. XO fault after hook installation

The later hardware log proves that the previous execute-only permission preflight fix
allowed the hook to install. It also exposed a second bug in the entry patch: the old
`FF 25 [RIP+0]` stub dereferenced an inline pointer from the GNM function page.
Because that page is execute-only, the indirect-memory read can raise
`SYSTEM_XO_VIOLATION`. This is consistent with the console report and with the
PS5Link SDK note that data reads from execute-only text cause this exception:
https://github.com/Rufidj/ps5link-sdk#debugging

The patch now uses `49 BB <imm64> 41 FF E3` (`movabs r11, trampoline; jmp r11`).
It is 13 bytes and performs no data-memory read from the GNM entry page. `r11` is a
caller-saved scratch register under the GNM SysV ABI; the submit arguments remain in
their original registers. The hook's prologue decoder now copies at least the patch
length, and the page-boundary check uses the exact patch size.

Host tests verify the emitted opcode/address and execute the exact entry stub against
a small x86-64 trampoline. This does not reproduce the console's hardware XO page
permissions, and it does not replace a real BC title launch test. The next console
run must confirm that the title starts normally, emits `render.bc.capture`, and
does not report `SYSTEM_XO_VIOLATION`.
