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
- The BC PM4 candidate picker uses the current output extent only as a
  plausibility envelope (aspect, minimum relative size, upper bound). It does
  not publish the unverified `GetResolutionStatus` framebuffer values as RENDER,
  and it does not require the output reader to be trusted for RENDER to work.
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


## 15. PM4 scene selection rework — 256x256 false candidate

### Root cause

The hook and submit capture were working. The false `256x256` value came from the
candidate picker, not from GNM discovery:

1. `pick_depth_mode()` returned the first vote in **count-descending order** whose
   own depth target matched within 7 pixels. It did not consider extent size,
   aspect, or whether the draw also had a color target. A small depth-only pass
   with 321 draws therefore beat a larger main-scene pass with fewer draws.
2. The scanner treated `PA_SC_SCREEN_SCISSOR_BR` as the scissor extent. With a
   nonzero `TL`, the old code over-reported the extent by the origin. It also did
   not distinguish a depth-only shadow target from a color+depth scene target.
3. `DB_Z_INFO` validity was tested with `TILE_SURFACE_ENABLE` (bit 29). That is a
   tiling-mode bit, not the format-validity field; OnionHEN validates `FORMAT`
   bits [1:0] instead.

### Register semantics used

Confirmed against OpenGNM `include/pm4/amdgfxregs.h` and OnionHEN
`ctx_shadow.hpp`:

- `PA_SC_SCREEN_SCISSOR_TL/BR` are signed 16-bit corners, and BR is **exclusive**.
  Extent = `BR - TL`, with no +1. GNM's `sceGnmDrawCmdSetScreenScissor` accepts
  `right`/`bottom` up to 16384, one past a 16384-pixel extent at origin 0.
- `DB_DEPTH_SIZE` stores `PITCH_TILE_MAX[10:0]` and `HEIGHT_TILE_MAX[21:11]` in
  8-pixel tiles, so the padded extent is `(tiles + 1) * 8`. A depth target may
  exceed the unpadded scene extent by 0..7 pixels.
- `DB_Z_INFO.FORMAT[1:0] != 0` means an active depth surface.
- `CB_COLOR0_INFO.FORMAT[6:2] != 0` means a valid color target is bound. The
  context-register index is `0x31C` (`(0x028C70 - 0x28000) / 4`).

### Selection rules

`prefbar::pm4::select_scene_mode(result, out_w, out_h, &selection)` now:

1. Requires depth correspondence for the same draw: the depth surface must contain
   the vote and may be up to one 256-pixel alignment step larger per axis
   (e.g. a 1920x1080 drawable extent in a 2048x1152 depth allocation). The depth
   target's aspect must also be within 10% of the vote, so an unrelated shared
   depth buffer cannot validate a much smaller pass.
2. If the stream exposed color-target state at all, requires the same draw to have
   a valid color target. This rejects depth-only shadow passes without requiring
   color state the stream never emitted.
3. Rejects extents below 320x180 or below one quarter of the output extent on
   either axis.
4. Rejects extents larger than the output mode (+8 px tolerance).
5. Requires the aspect to match the output within 6%. A nonstandard aspect is
   accepted only when at least one axis is at least half the output extent, so a
   large square or 4:3 scene survives while a 256x256 offscreen target does not.
6. Chooses the **largest** accepted extent, then the higher vote count, then a
   screen-scissor vote over a viewport vote. Draw count alone can never win.

`SceneWindow` requires a per-scan selection to appear in at least two scans within
an 8-second span before it is published, and picks the largest confirmed candidate.
When a game permanently changes resolution the old candidate expires and the new
one takes over; a returning higher resolution needs re-confirmation. The last
confirmed value is held for 8 seconds when no new submission is scanned, so RENDER
does not flicker off between captures.

### Diagnostics

The first four mapped captures emit bounded, unique-key events:

- `render.bc.pm4.N.sum` — output extent, roots, dwords, draws, register/IB
  counters, depth/color/scissor/viewport draw counts.
- `render.bc.pm4.N.votes` — top four votes as
  `WxH/sSRC/nCOUNT/dDEPTHWxDEPTHH/cCOLOR:STATUS`, where STATUS is `ok`, `small`,
  `large`, `depth`, `no-depth`, `no-color`, `zero` or `aspect`.
- `render.bc.pm4.N.depth` — top four depth-target extents and counts.
- `render.bc.pm4.N.ops` — top four PM4 opcodes and counts.
- `render.bc.pm4.N.pick` — winning candidate, or the highest-voted rejected
  candidate and its rejection reason.

`N` is the scan index (0..3), so debug-event key cooldown cannot suppress a later
stage. `render.bc.pick` now includes the vote count and `(votes=..., confirmed)`.

### Verification actually performed

- Host PM4 fixtures (`make test`), 9/9 CTest targets passed. New cases cover:
  nonzero/negative scissor origins, exclusive BR, inverted and TL-only scissor
  state, missing depth format, depth-only square passes, color-only post passes,
  multiple depth surfaces, draw-count-only candidates, too-small and too-large
  extents, large square and 4:3 scenes, streams with no exposed color state, and
  multi-submission resolution changes.
- Full host build and test suite: `make test` — all targets built, 9/9 passed.
- PS5-target compile and link: `PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk make payload`
  — succeeded, release artifact checks passed.
- **No PS5 hardware run was performed for this change.** The 256x256 fix is not
  hardware-validated.

### Unresolved hardware assumptions

1. Real PS4 BC streams may not re-emit `CB_COLOR0_INFO` after the hook installs.
   The selector falls back to size/aspect when color state is never observed, but
   if color state is observed only for some passes the main scene could be
   rejected as `no-color`. The new diagnostics report this explicitly.
2. Some games may use a render target larger than the framebuffer-derived output
   extent or an extent smaller than one quarter of it; those are rejected
   deliberately in favor of no RENDER value.
3. Split-screen titles whose scissor/viewport is per-view while the depth target
   spans the full target will not match; RENDER is omitted rather than guessed.
4. The output extent still comes from the unverified `GetResolutionStatus`
   reader. It is used only as a plausibility envelope; a wrong (e.g. 4K
   framebuffer for a 1080p display) value changes which low-resolution passes are
   accepted.
5. PS4 GCN register offsets are assumed to match the verified OpenGNM gfx7/gfx8
   definitions on the target firmware.

### Next console test

1. Install the new payload and run CUSA00093 and CUSA00265.
2. Collect `/data/prefbar/debug.log` from game detection through the first four
   `render.bc.pm4.*` scan blocks.
3. Confirm which candidate is dominant. The `votes` line must show whether
   256x256 is now `no-color`, `small`, or `aspect`.
4. Confirm the main scene candidate appears in at least two scans and that
   `render.bc.pick` reports it. If `pick=none` shows the main extent as
   `no-color`, the color-register state is being exposed inconsistently; the fix
   is to relax that rule, not to lower the size/aspect thresholds.
5. Enter gameplay at a different resolution (or cause dynamic resolution to move)
   and confirm the reported RENDER follows within roughly 8 seconds.


## 16. Hardware run analysis — aligned depth and submit coverage

### What the log proved

**No 256x256 false candidate.** The only early square vote was rejected, and the
selection diagnostics reported `pick=none` with a specific reason instead of a
confident false value. The size/aspect/color rules worked as intended.

**CUSA00265 (game 2)** exposed a different rule that was too strict:

```text
render.bc.pm4.0.votes 1920x1080/s1/n4/d2048x1152/c1:depth
render.bc.pm4.0.depth 2048x1152/n4
render.bc.pm4.0.pick  pick=none top=1920x1080:depth
```

The drawable extent is 1920x1080 (both scissor and viewport agree), while the
allocated depth surface is 2048x1152 — a 256-pixel-aligned allocation. The old
0..7-pixel rule rejected it as `depth` mismatch. The depth rule now accepts at
most one 256-pixel alignment step per axis and requires the depth aspect to be
within 10% of the vote. A 256x256 vote against a 1920x1080 depth target still
fails, so permissive padding cannot revive offscreen square passes.

**CUSA00093 (game 1)** showed a capture-coverage problem, not a selection problem:

```text
render.bc.pm4.0.sum out=3840x2160 dcb=5 roots=5 dw=3047 draws=1 regs=304 ib=0 chain=0 depth=0 ... scr=1 vp=1
render.bc.pm4.0.votes 1920x1080/s1/n1/d0x0/c1:no-depth; ...
render.bc.pm4.0.pick  pick=none top=1920x1080:no-depth
```

`depth=0` means no captured draw had an active depth surface, and `zinfo`/`zsize`
were not written in those DCBs at all. The captured DCBs are state-only passes
(304 context-register writes, one draw, no INDIRECT_BUFFER), so the main 3D scene
is being submitted through a different GNM entry point than the one hooked.

### Changes made in response

- **Depth matching:** accepts aligned depth surfaces (`depth >= vote`, at most
  +256 px per axis, aspect within 10%). See §15.
- **Submit coverage:** installs every resolvable GNM submit entry point (up to
  four), not just the first. Overlapping or aliased exports are skipped. The
  allocator reserves space for four trampolines and four capture slots, with a
  fallback to the original single-hook reserve when the section tail is smaller.
  An execute-only-safe entry patch and trampoline are unchanged; each hook gets
  its own 13-byte patch, trampoline and capture slot.
- **Slot protection:** capture storage is written through the kernel DMAP copyin
  path, so the whole-page slot protection check was removed. That check queried
  an entire page even when the section tail ended mid-page and caused the
  preferred GNM entry to fail on CUSA00093 (`prot=5/4/-1` at
  `render.bc.hook_fail.flip_workload`). Trampoline and patched-entry pages are
  still mprotect-checked and restored.
- **Diagnostics:** logs the first two scans per hook, plus the first scan that
  writes `DB_Z_INFO`/`DB_DEPTH_SIZE` and the first scan with an accepted
  candidate, capped at four diagnostic scans per hook. This avoids spending all
  diagnostics on startup/menu passes. The `sum` line now includes `zinfo` and
  `zsize` write counts so "depth not submitted here" is distinguishable from a
  register-parsing failure. Keys are `render.bc.pm4.H.S.*` for hook index H and
  diagnostic scan index S.

New host regressions cover the aligned depth allocation, the bounded alignment
slack, a wrong-aspect depth target, and a tiny vote against a large depth target.
Host suite: 9/9 passed. PS5-target build: passed with release artifact checks.
No hardware run has validated these changes yet.

### What the next log should show

1. `render.bc.ready  N GNM submit hook(s) active` with N > 1 if more exports
   resolved.
2. For CUSA00265: `render.bc.pick  1920x1080 ... (votes=..., confirmed)` once the
   same extent is seen in two scans.
3. For CUSA00093: at least one hook whose `sum` block has `zinfo`/`zsize` non-zero
   and `depth` draws > 0 during gameplay. If none of the four hooks ever show
   depth state, the scene is not submitted through libSceGnmDriver's submit
   exports; the next probe must then look at driver-internal submission paths or
   a different depth-binding mechanism.
4. If a hook shows `zinfo` writes but every vote is `depth` mismatch, compare the
   reported vote extent with the `depth` line; the alignment rule may need a
   wider bound for that title, but do not widen it for tiny square votes.


## 17. Second hardware run — CUSA00265 fixed, CUSA00093 still uncovered

### Result

**CUSA00265 now works.** With the aligned-depth rule and multi-hook capture:

```text
render.bc.pm4.0.0.votes 1920x1080/s1/n4/d2048x1152/c1:ok
render.bc.pick         BC render candidate: 1920x1080 (votes=4, hook=1, confirmed)
render.pick            dominant internal render extent: 1920x1080
```

The PS5-native titles PPSA17221 and PPSA24913 reported `1920x1080`, and
PPSA38500 reported `3840x2160` through the context-shadow path, as expected.

**CUSA00093 still reports nothing.** The new diagnostics localize it:

- Flip hooks (0/1): `dcb=5 draws=1 depth=0 zinfo=5 zsize=1` — depth registers
  are written, but the one draw had no active depth extent. The 1920x1080 vote is
  `no-depth`. This looks like a present/composite submission, not the scene.
- Submit hooks (2/3): a 113-draw pass at `384x136`, of which 18 draws have a
  `512x256` depth (`384x136` vs `512x256` is a 41% aspect mismatch and below the
  size floor). The other 92 draws have no depth and no color target. This looks
  like an auxiliary/low-resolution pass (post/particles/shadow), not a 1080p
  scene.
- A 48 KB submit appeared at 213 s on hook 0 after the four-scan diagnostic cap,
  so it was never inspected. That may be the missing scene submit.

### Changes in response

- **Adaptive diagnostics:** a coarse pass-shape fingerprint (presence flags plus
  the top vote extents, not volatile draw counts) triggers one diagnostic block
  when the command stream changes shape. Capped at eight blocks per hook. This
  keeps startup logs bounded while guaranteeing that a later large-scene submit
  is described instead of being hidden by the cap.
- **At-draw depth diagnostics:** the `sum` line now includes `dz=` (DB_Z_INFO) and
  `ds=` (DB_DEPTH_SIZE) values in effect at the last draw. A `depth=0` draw can
  now be distinguished from "depth disabled" (`dz` format 0) and "depth target
  not programmed yet" (`ds=0`).
- **Executable allocation pages:** trampoline candidates must now lie in a page
  fully contained within the runtime text section. This addresses the recoverable
  `render.bc.hook_fail.flip_workload ... prot=-1/4/-1` seen on CUSA00265, where
  the section tail ended mid-page and the whole-page protection query failed.

### What the next CUSA00093 log should show

1. A diagnostic block for the large submit (`dw`/`draws` much higher than the
   3047-dword present submits), with its `votes`, `depth`, `dz`/`ds`, and reason.
2. Either a plausible candidate (`ok`) or a precise rejection (`no-depth`,
   `small`, `large`, `aspect`, `depth`) for the 1080p votes.
3. If every large submit still shows only 384x136/scissor state and `dz=0` at
   draws, then the title's scene is not submitted through these GNM exports (or
   is compute-driven); the next step would be a different probe rather than more
   threshold tuning.


## 18. Third hardware run — both BC titles confirmed

With `RenderTest_11` both supported BC cases now report RENDER:

```text
CUSA00265: render.bc.pick  BC render candidate: 1920x1080 (votes=4, hook=1, confirmed)
CUSA00093: render.bc.pick  BC render candidate: 1920x1080 (votes=26, hook=3, confirmed)
```

CUSA00093 confirmed at 66 s on **hook 3**, `sceGnmSubmitCommandBuffers`. The
earlier single-hook builds only saw its flip/present path, which programs depth
but disables it at the draw (`dz=00000000`, `ds=0002787f`). The scene itself is
submitted through the non-workload submit export. This validates the multi-hook
change: installing all four entry points was necessary for coverage.

The delay to 66 s is the title's own menu/loading period; once scene submissions
started, the two-scan confirmation completed immediately.

Ref opcode check (`opengnm/include/pm4/sid.h`) for the blocks that looked
suspicious in the previous run:

| Opcode | Meaning |
|---|---|
| `0x3C` | `WAIT_REG_MEM` |
| `0x47` | `EVENT_WRITE_EOP` |
| `0x50` | `DMA_DATA` |
| `0x85` | `INCREMENT_DE_COUNTER` |
| `0x86` | `WAIT_ON_CE_COUNTER` |

The 0-draw submit-hook blocks were synchronization/state traffic, not missed
draws. The draw-opcode set matches OnionHEN's full list
(`0x24/25/27/2C/2D/30/35/38/9C/9D`).

One diagnostic improvement followed: the first confirmed pick now always emits a
diagnostic block even after the per-hook cap, so the winning scan's votes/depth
details appear in future logs. This is diagnostics only; selection behavior is
unchanged.

Current verified behavior: host suite 9/9, PS5-target build and release checks
pass. Hardware validation now covers CUSA00265 and CUSA00093 both reporting
1920x1080. CUSA00265 draws 1080p into a 2048x1152 aligned depth allocation, and
CUSA00093 submits its scene through the non-workload submit entry point.


## 19. Hook-slot loss and hold-time robustness

A `RenderTest_12` run of CUSA00093 reported `3 GNM submit hook(s) active`, and
the diagnostics showed hook indices 0, 1 and 2 only — the missing one is index 3,
`sceGnmSubmitCommandBuffers`, which is exactly the entry point that produced the
scene candidate in the previous run. That session ended at 64 s, just before the
66 s point where the scene submit appeared in the prior run, so the log does not
disprove the scene being present; but losing the submit hook makes a successful
pick impossible.

The user also reported the value appearing briefly and then disappearing. Two
contributors are addressed:

1. **Hook-slot allocation is now capacity-aware.**
   - Executable allocations must lie entirely within pages fully contained in
     the runtime text section (first *and* last page), not just start in a
     contained page. A trampoline carved from the final partial page was the
     likely fourth-slot failure.
   - The allocator tries 4, 3, 2, then 1 hook slots instead of 4 or 1.
   - When capacity is below four, target order still covers both families:
     - 4: flip_workload, flip, submit_workload, submit
     - 3: flip_workload, flip, submit, submit_workload
     - 2: flip, submit, flip_workload, submit_workload
     - 1: flip, submit, flip_workload, submit_workload
   This way a three-slot tail still includes the non-workload submit path that
   CUSA00093 uses.
2. **Longer hold and window.**
   - A confirmed candidate is held for 20 s without new confirmations (was 8 s).
   - The candidate window span is 12 s (was 8 s).
   - This prevents a valid value from dropping during loading/menu gaps while
     still resetting on PID change.

The next CUSA00093 log should include the `render.bc.resolve.*`,
`render.bc.hook.*` / `hook_fail.*` and `render.bc.ready` lines so the exact
missing target is visible if a slot still fails. Host suite: 9/9. PS5-target
build: passed. No hardware run of this revision yet.


## 20. Transient hook loss and PM4 root prefixes

A `RenderTest_13` run showed a new failure mode on CUSA00093:

```text
render.bc.alloc.process_image  using runtime image text/data tails (4 hook slot(s))
render.bc.hook.flip_workload   ...
render.bc.hook.submit          ...
render.bc.ready                2 GNM submit hook(s) active
```

Four slots were reserved, but only two targets installed. The missing ones were
`flip` and `submit_workload`; the log contained no failure lines for them. The
likely cause is a transient `kernel_dynlib_resolve` failure (which previously
returned silently) or a target-specific install failure whose log key was
suppressed. In the same submission stream:

```text
render.bc.pm4.1.2  dcb=6 roots=3 ... draws=270 zinfo=0 zsize=0 color=0/0
render.bc.pm4.1.3  dcb=1 roots=1 ... draws=170 zinfo=0 zsize=0 color=0/0
```

Half of the six DCBs did not pass the PM4 root check. The parsed roots were
constant/shader register + CE-counter traffic with no color or depth. The graphics
scene may be in one of the rejected roots, or the scene submit simply had not
started before the log ended.

### Changes

1. **Missing exports are logged.** Each target has a unique
   `render.bc.missing.<target>` event when `kernel_dynlib_resolve` fails.
2. **Hook installation retries.** Pending targets are retried every 5 s for up to
   12 attempts (one minute) when slots remain. Successfully installed targets are
   never re-patched; deterministic install failures clear their pending bit.
   `render.bc.ready` is re-emitted when the installed count changes.
3. **PM4 root resync.** If a root does not begin on a type-3 packet, the scanner
   searches at most the first 64 dwords for a plausible PM4 start and scans from
   there. `roots_rejected` / `roots_resynced` are counted, and the `sum` line now
   includes `rej=` and `rsync=`.
4. The 20 s hold and 12 s candidate window from the previous revision remain.

### Tests and build

New host tests cover a type-0-prefixed root that must resync and still produce a
scene candidate, and a garbage root that must be rejected without a false resync.
Host suite: 9/9. PS5-target build and release checks: pass. No hardware run of
this revision yet.

### What the next log decides

- `render.bc.ready` should reach 4 (or the missing-target events will name the
  export that cannot resolve).
- `roots=`/`rej=`/`rsync=` show whether rejected DCBs are recovered.
- If CUSA00093 still shows only no-depth compute/transfer roots after ~60 s of
  gameplay, its graphics submission is not among these DCBs/exports; the next
  step is a different probe rather than more selection tuning.


## 21. Driveclub (CUSA00093): timing and session-persistent hold

The title is Driveclub v1.0.0 — a 3D title, so the missing depth pass is a
coverage/timing issue, not a 2D edge case. Comparing runs:

| Run | Detected | Exited / pick | Delta |
|---|---|---|---|
| Successful (RenderTest_11) | 12.3 s | pick 66.1 s | 53.7 s |
| RenderTest_14 | 38.9 s | exit 89.9 s | 51.1 s |
| RenderTest_13 (2 hooks) | 63.3 s | log end 130.2 s | 66.8 s |

The latest run exited 51.1 s after detection, about 2.6 s before the point where
the successful run captured the scene submit. The same log shows Driveclub at
8.0 FPS (122 ms) while it was still loading/compiling, and the submit hooks were
still seeing only constant/CE-counter traffic. This is consistent with the title
not having reached gameplay before it was closed.

Earlier reports of RENDER appearing for a second and then disappearing are
explained by Driveclub submitting the depth-bearing scene rarely (around load
completion) while the per-frame flip path explicitly disables depth
(`dz=00000000`). The 20 s hold expired during the long stretch without another
scene submit.

Change: the last confirmed candidate is now held for the rest of the game
session; only a PID change clears it, and a newly confirmed size still replaces
it. The candidate window still expires old sizes after 12 s so updates work.

### Next test

Launch Driveclub, wait through the initial load until an actual race is running,
and keep the game open for at least **90 seconds after `game.detected`**. The
previous success appeared 53.7 s after detection. Include the full log; the
expected line is:

```text
render.bc.pick  BC render candidate: 1920x1080 (votes=..., hook=..., confirmed)
```

If a race is running for more than 60 s and still no depth-bearing stream appears,
the remaining hypothesis is a DCB array larger than the trampoline's 8-entry
snapshot. The next revision would then log the requested DCB count and either
capture the tail entries or raise the cap. That change is not in this revision.


## 22. Defaults — OUTPUT and RENDER enabled

`show_resolution` and `show_render_resolution` are now both enabled by default:

- `config_defaults()` sets both to 1.
- New configurations are generated with both set to 1.
- Config migration adds a missing `show_render_resolution=1`.
- The Control Center UI renders both switches checked and its fallback defaults
  are true.

Existing configurations are not overwritten: if a `prefbar.conf` already says
`show_render_resolution=0`, it stays off. Use the Control Center switch, edit the
file, or regenerate the config to turn it on.

Publishing caution: RENDER default-on also enables the experimental PS4 BC hook
path for BC titles. That path patches live GNM submit entry points and has been
followed by console panics in testing. Keep the build labeled experimental for
testers who can recover their console; a separate hard kill switch for BC hooking
would be the safer public default.
