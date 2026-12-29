# Pixel Neko OS Desktop (v26A454b)

The desktop uses ordinary files on the installed system volume:

```text
C:\
├── APPS\                 Protected system applications
├── Desktop\              Desktop contents
│   ├── File Management.pnk
│   ├── About This Machine.pnk
│   ├── Pixel CPU Detect.pnk
│   ├── GAME.pnk
│   └── .desktop-layout   Persistent icon coordinates
├── GAME\                 Default games
├── PDEVICE\              Protected loadable drivers
├── boot\                 Protected boot files
└── system\               Protected installed-system metadata
```

## Shortcut format

`.pnk` is a small UTF-8 text shortcut:

```ini
PNK1
kind=app
target=\APPS\notepad.pxe
title=Notepad
locked=0
```

`kind` may be `app`, `folder`, or `file`. A target beginning with `\` is
resolved against the current boot-system volume. The Desktop hides the `.pnk`
extension and draws a shortcut marker in the lower-right corner of the icon.
Long desktop names wrap to two lines with at most seven English characters per
line. If the remaining text is still too long, the second line ends with `...`.

`File Management.pnk` and `About This Machine.pnk` have `locked=1` and are
also protected by the VFS. They cannot be deleted, renamed, or overwritten
through File Manager.

## Icon layout

`Desktop\.desktop-layout` stores every icon position as:

```text
PNK_LAYOUT2
r,72,30,File Management.pnk
a,640,86,Clock.pnk
```

`r` entries are automatically anchored to the top-right corner and are
reflowed whenever the screen resolution changes. The first value is the
right-side margin and the second is the vertical position. `a` entries are
manual absolute positions created by dragging an icon.

`View > Rearrange Desktop` switches every icon back to the top-right
resolution-aware layout. `Clean Up Desktop` no longer exists. Legacy
`PNK_LAYOUT1` files are migrated automatically.

The Desktop directory is scanned at startup, on explicit `Refresh`, and after
supported file-system mutations under `Desktop\`. These mutations only set a
pending flag; the compositor performs one refresh on its next update. The
directory is never polled every second, keeping blocking FAT/ATA I/O out of the
mouse, keyboard and audio hot path on older real-hardware chipsets.

Automatic icons use a 72-pixel right margin, 96-pixel column spacing and
72-pixel row spacing. Existing automatic `PNK_LAYOUT2` entries are normalized
to these values on load.

## Top-bar clock, theme and wallpaper

Control Panel can toggle the date and seconds independently. Both are enabled
by default. The setting is stored in the existing `.pse` reserved flags so old
configuration slots remain readable.

The desktop background and look are driven by the unified `.pth` theme system
(Tier 0 Classic / Tier 1 Neko Basic / Tier 2 Neko Crystal). The default
**Neko Basic** theme uses the **Neko Aurora** wallpaper
(`system/wallpapers/neko_aurora.png`, 1920×1200); wallpapers support Fill, Fit,
Stretch, Tile and Center (1:1). A solid desktop colour (default grey
`#A8A8A8`) can be chosen instead. `Restore Default Wallpaper` (or the
`PXE_CFG_RESTORE_DEFAULT` syscall) clears any custom image and returns the
desktop colour to that neutral default; the built-in themes specify Neko Aurora
in their `.pth`. The old 8×8 stipple pattern was removed in v26A450a
(`pxe_desktop_set_pattern()` is now a compatibility stub returning 0).

Since v26A452d, Control Panel → General also exposes two independent preview
switches — **Window Drag** and **Window Size** — each choosing between showing
the live window contents or only the outline (in Neko Crystal the outline is
the GPU-drawn black/white dashed border). Both are stored in `SYSTEM.PSE` and
reported through `pxe_basic_sysinfo_t.theme_pad[0]`.

**Clock and the BIOS RTC (v26A452f)** — the CMOS RTC is interpreted as
**local wall-clock time**. With the default timezone Asia/Shanghai (UTC+8) the
desktop clock therefore shows the BIOS time directly; previously the RTC was
treated as UTC and the +8 offset was added again on display. Changing the
timezone (Control Panel → General → Time zone), an SNTP correction or
`pxe_time_set_unix_ms()` recomputes the local time and writes it back to the
CMOS RTC, so the BIOS clock and the taskbar stay in sync across reboots.

**Window shadows in the GPU compositor (v26A452f)** — each window now owns an
ARGB shadow surface ((frame+2×shadow) square) drawn immediately before that
window in z-order. The earlier single full-screen shadow underlay was drawn
below every window, so a window stacked on top of another window hid the
lower window's boundary shadow. The per-window shadow uses the same
`wm_theme_shadow_*` alpha tables as the CPU compositor (also for Neko Crystal).

**NV43 (GeForce 6600LE) 3D validation and 2D fault isolation (v26A453a–v26A453c)** —
v26A453a removed invalid NV20/NV30 method offsets (`0x37c`, `0x1da4`) and added
PGRAPH fault diagnostics; v26A453b registered a dedicated class-`0x003D`
(`NV_DMA_IN_MEMORY`) RW VRAM DMA object in PRAMIN/RAMHT (`0x80000021 -> 0x1214`),
fixed `NV40_FP_OUT_REG(1/2/3)` in `fp_blur_separable`/`fp_crystal_glass`, and
added 2D PFIFO+PGRAPH recovery and SMP serialization. v26A453c fixes the next
real-hardware PGRAPH fault on 6600LE (`intr=00100000 nstatus=01000000
INVALID_STATE nsource=00040000 DMA_WIDTH_B`): binds all remaining NV40_3D DMA
slots (`DMA_COLOR1..3`, `DMA_VTXBUF1`, `DMA_FENCE`, `DMA_QUERY`), programs valid
64-byte aligned pitches for `COLOR1..3` in `nv43_3d_emit_rt()` (eliminating
post-reset zero `COLOR1_PITCH`), initializes `ANTI_ALIASING_CONTROL`
(`0xFFFF0000`), `TRANSFORM_TIMEOUT` (`0x0000FFFF`), `ZCULL_ENABLE`,
`RENDER_ENABLE`, `FP_PACKER`, `TEX_COORD_CONTROL[0..7]` and unused vertex/texture
units without relying on a preloaded grctx, strips NV30-only high bits from
`TEX_FORMAT`/`TEX_SWIZZLE`, fixes the `COL1` VP output/result mapping (`o[2]` /
`VP_RESULT_EN` bit 1), invalidates the vertex/texture caches properly, and
splits the fault diagnostic log into two lines so `mthd`/`data` are never
truncated by `LOG_LINE_SIZE`. The host test `scripts/test_nv43.c` verifies all
DMA bindings, MRT pitches, NV40 texture encodings, and `COL1` VP routing. In
addition, the WM forces one full composite for the first window present
following a mouse-button edge, and the NVIDIA driver descriptor is named
`NVIDIA PCIe GPU`.

**NV43 (GeForce 6600LE) DMA_FENCE fix (v26A453h)** — the next 6600LE hardware
log faulted at `mthd=01a4` (`NV40_3D DMA_FENCE`) with `intr=00100000
nstatus=01000000 INVALID_STATE nsource=00000004 PROTECTION_ERROR`. PGRAPH
rejects the shared class-0x003D VRAM DMA object in that slot: `DMA_FENCE`
requires a fence notifier whose VRAM address is 4KiB aligned (DMA object
`adjust` == 0). The driver never uses `FENCE_OFFSET`/`FENCE_VALUE`, so it now
binds the null handle there like Mesa's older nv40 driver, while the other DMA
slots stay bound. NV4x DMA descriptors also repeat the frame/flags word in
dword 3 equal to dword 2 (2 for the 2D VRAM/ring and 3D objects, following
`nv04_dmaobj_bind`); the fault log dumps the DMA object fields when
`DMA_FENCE` traps again. `scripts/test_nv43.c` asserts both changes.

**NV43 DMA_FENCE null object fix (v26A453J)** — the v26A453h log showed the
next failure as `PFIFO intr=00000001` (CACHE_ERROR), `GET=PUT=0x51c`,
`PGRAPH intr=0`, with the last PGRAPH method `0x01A0` (`DMA_VTXBUF1`). The
`DMA_FENCE` slot was bound to method argument 0, but methods 0x0180..0x01FC
resolve every argument through RAMHT; handle 0 had no entry (the 2D surface
object hashes to slot 0), so PFIFO raised NO_HASH before PGRAPH received
`0x01A4`. The driver now registers a real NV01_NULL_CLASS (0x0030) object at
RAMHT handle 0 using the NV4x linear probe and the canonical instance words
`0x00001030` / `0xFFFFFFFF`, and binds only `DMA_FENCE` to it. The unused
`DMA_QUERY` binding is omitted: the slot expects a query/notifier object, not
the generic VRAM DMA object used for texture/RT/vertex slots. The PFIFO
CACHE_ERROR path now dumps `CACHE1_GET`, `PULL0`/`PULL1`/`HASH` and the failing
cache method/data; `scripts/test_nv43.c` models RAMHT linear probing and
asserts the handle-0 object, its class words and the `DMA_FENCE` instance.

**NV43 TRANSFORM_TIMEOUT register-count fix (v26A453k)** — the v26A453J
hardware log confirmed the PFIFO `CACHE_ERROR` was resolved (`PFIFO intr=0`,
`GET=PUT=0x514`), and advanced PGRAPH execution to method `0x1EF8`
(`NV40_3D TRANSFORM_TIMEOUT`), which trapped with `PGRAPH intr=00100000`,
`nstatus=02000000` (`INVALID_VALUE`), `nsource=00000002` (`DATA_ERROR`),
`data=0000ffff`. On NV40_3D (`0x4097`), `0x1EF8` packs two 16-bit fields:
bits `[15:0]` are the instruction timeout count (`0xFFFF`) and bits `[31:16]`
are the vertex-program temporary register file size (`REGISTER_COUNT`, 32 or
48). Sending `0x0000FFFF` left `REGISTER_COUNT == 0`, which real NV43 silicon
rejects. The driver now emits `0x0020FFFF` (32 VP registers | `0xFFFF` count)
and `scripts/test_nv43.c` enforces a valid `REGISTER_COUNT` on `0x1EF8`.

**NV43 TEX_FORMAT required bit 15 fix (v26A454a1)** — the v26A453k hardware
log confirmed the PFIFO `CACHE_ERROR` and the `TRANSFORM_TIMEOUT` fault were
both resolved and trapped at `mthd=0x1a04` (`NV40_3D TEX_FORMAT0`) with
`intr=00100000`, `nstatus=02000000` (`INVALID_VALUE`), `nsource=00000002`
(`DATA_ERROR`) and `data=00016529`. On NV40_3D the `FORMAT` field is only
bits `[12:8]`; bit 15 (`0x8000`) is a mandatory separate bit, unnamed in
Envytools but programmed unconditionally by Mesa for every NV40 texture view
(`nv30_texture.c`: `so->fmt |= 0x00008000`) and by its NV40 blit path
(`nv30_transfer.c`: `texfmt |= 0x00008000`). v26A453c removed it together
with the NV30-only LOG2 size bits, which turned the correct value
`0x0001E529` into `0x00016529`. The driver now sets
`NV43_3D_TEXFMT_UNK15` again (A8R8G8B8 | LINEAR | RECT | NO_BORDER |
DIMS_2D | DMA0 | MIPMAP_COUNT=1 = `0x0001E529`). `scripts/test_nv43.c`
asserts that bit 15 is present, bits `[31:20]` are zero, and the self-test
texture format is exactly `0x0001E529`.

**NV43 TEX_FILTER required bit 13 fix (v26A454a2)** — the v26A454a1 hardware
log confirmed the `TEX_FORMAT` fault was resolved and trapped at
`mthd=0x1a14` (`NV40_3D TEX_FILTER0`) with `intr=00100000`,
`nstatus=02000000` (`INVALID_VALUE`), `nsource=00000002` (`DATA_ERROR`) and
`data=02020000`. NV40 `TEX_FILTER` bit 13 (`0x2000`) is required on real
silicon but is unnamed in Envytools; Mesa sets it for every sampler
(`nv30_texture.c`: `so->filt = filter_mode(cso) | 0x00002000`) and for both
LINEAR and NEAREST in its NV40 blit path (`nv30_transfer.c`). The driver now
emits `NV43_3D_TEXFILTER_LINEAR = 0x02022000` and
`NV43_3D_TEXFILTER_NEAREST = 0x01012000`. `scripts/test_nv43.c` asserts that
bit 13 is present and that the self-test linear filter value is exactly
`0x02022000`.

**NV43 3D PGRAPH context, FP30 condition mask & pipeline state fix (v26A454a3)** —
fixing `TEX_FILTER` in v26A454a2 allowed real 6600LE silicon to pass the
method validator and execute its first 3D textured draw, which exposed a boot
hang right before entering the desktop because `nv43_init_engines()` only
programmed X.Org `nv`'s 2D PGRAPH registers after `PMC_ENABLE` reset (leaving
NV43 3D PGRAPH context registers zeroed without a `ctxprog`) and toggled
`PMC_ENABLE` without quiescing PFIFO/PGRAPH first. v26A454a3 quiesces PFIFO
and PGRAPH before engine reset and loads the NV43 (`0x43`) PGRAPH 3D context
defaults (including all 16 fragment and 4 vertex texture unit defaults and
clip rects). It also fixes silent 3D rendering blockers previously hidden
behind the early method faults: missing `COND_TR` (`0x1C9C0000`) in all four
FP30 shaders (which encoded `COND=FL`, skipping every instruction),
`NV40_FP_NONE_SRC` using `INPUT` instead of `TEMP(0)`, `RENDER_ENABLE`
(`0x1E98`) set to `0` instead of `0x01000000`, `ENGINE` (`0x1E94`) set to
`0x00000103` instead of `0x00000001`, `DEPTH_CONTROL` (`0x1D78`) missing
window-space `0x00000110`, missing NV40_3D attribute routing (`0x1FC4..0x1FD4`),
ZCULL (`0x1EA4..0x1EAC`), `CONST_READ_LIMITS` (`0x1D64`), `FP_REG_CONTROL`
(`0x1450 = 0xF`), and full 16-unit texture disable, `VIEWPORT_SCALE_W = 0.0f`,
texture-cache invalidation on RT switch, and restoring `blur_ready` across
mode switches. `scripts/test_nv43.c` verifies all of these invariants.

**NV43 3D FP30 little-endian microcode, 256B FP alignment & window-space pass-through fix (v26A454a4)** —
the v26A454a3 real GeForce 6600 LE hardware log confirmed the boot hang was
resolved and the full 3D self-test command stream drained with zero PFIFO and
zero PGRAPH interrupts (`GET == PUT == 0x83c`, `mthd=1808`, `data=0`), yet
Stage 1 read back `00000000` at `(0,0)` instead of `ff2a6cd0`. The primary
root cause was `NV40_FP_SWAP()` in `nv43_shaders.h` unconditionally performing
a 16-bit half-word swap on little-endian x86-64: on NV40/NV43 silicon only
big-endian hosts (PowerPC/Cell) swap half-words, whereas little-endian x86-64
hosts store FP30 instruction words and inline float32 constants verbatim (as
in Mesa `nv30_fragprog.c` and `nv30_transfer.c`). Swapping corrupted every
opcode, END bit, write mask, `COND_TR` mask and blur weight in all four
shaders. v26A454a4 removes the swap on little-endian hosts (`NV40_FP_WORD`),
switches `ENGINE` (`0x1E94`) to `0x00000103` with `VIEWPORT_SCALE_W = 1.0f`
(Mesa's NV40 window-space pass-through VP mode), aligns `atlas_off` and all
four FP30 program offsets (`0x000`/`0x100`/`0x200`/`0x300`) to 256 bytes for
`FP_ACTIVE_PROGRAM`, aligns `FP_REG_CONTROL` (`0x00000004`),
`ATTRIB_TEX_COORD_EX` (`0x0000006F`), `CONST_READ_LIMITS` (`0x01D300D4`),
`MIPMAP_ROUNDING` (`0x00100000`), `DEPTH_CONTROL` (`0x00000010`) and
`DMA_UNK190/1AC/1B0` (null) to Mesa `nv30_screen.c`/`nv30_state.c`, and emits
`0x1710`/`0x1714`/`0x1718` (x3) vertex cache invalidation before each quad.
`scripts/test_nv43.c` asserts raw little-endian FP30 words, 256B alignment and
all updated pipeline state values.

**NV43 3D hardware PGRAPH ctxprog, NV40_3D object class & FP cache flush fix (v26A454a5)** —
the v26A454a4 real GeForce 6600 LE hardware log (`testlogs/20261225-1.log`)
confirmed the 3D command stream drained cleanly (`GET == PUT == 0x890`,
`PFIFO intr=0`, `PGRAPH intr=0`, `mthd=1808`, `data=0`), yet Stage 1 still
read back unrendered garbage `ece733ff` at `(0,0)` instead of `ff2a6cd0`.
Cross-checking against MIT NV40/NV43 hardware documentation (`nouveau`
`gr_nv40.c`/`gr_ctxnv40.c`, Mesa `nv30`/`nvfx`, `xf86-video-nouveau`)
identified five root causes: (1) `nv43_init_engines()` never ran the NV43
(`0x43`) hardware `ctxprog` via `USER_LOAD` (`0x400304`) after `PMC_ENABLE`
reset, leaving the non-MMIO internal 3D pipe RAM (`0x800001`) and all 3
vertex-shader unit internal SRAM blocks (`0x800041`) completely uninitialized,
while writing wrong `DEBUG_3` (`0x60DE8051` instead of `0xE0DE8055`),
stomping `0x400BC4`, omitting `0x400710`/`0x400714`, and leaving
`PFIFO_GRCTX_INSTANCE` (`0x0032E0`) zero; (2) `NV43_3D_INST` used 2D-style
class/context words `{0x02084097, 0, 0x1214, 0x1214, 0}` instead of the NV40
3D object layout `{0x00004097, 0, 0, 0, 0}`; (3) `nv43_3d_emit_static()`
emitted unreferenced methods `0x1FEC` (`FP_PACKER`) and `0x1D84`
(`ZCULL_ENABLE`); (4) `nv43_3d_bind_fp()` lacked `TEX_CACHE_CTL` (`2`, `1`)
flushes after FP microcode upload, all four FP30 shaders lacked Mesa's
trailing NOP+END instruction (`{0x00000001, 0, 0, 0}`), and BAR1 uploads
lacked a readback drain; (5) the self-test RT was not pre-seeded, masking
whether the GPU wrote at all. v26A454a5 maps a PRAMIN GRCTX buffer
(`0x00720000`, instance `0x2000`), generates and executes the full NV43
`ctxprog` (`USER_LOAD`) during `nv43_init_engines()`, fixes all four
PGRAPH/object/FP/cache issues, pre-seeds the `32x32` self-test RT with
`0x5A5AA5A5` plus `ctxprog` diagnostics on failure, and expands
`scripts/test_nv43.c` to emulate `ctxprog`/`USER_LOAD` and assert every fix.

**NV43 3D ghosting & tearing fix (v26A454a6)** —
the v26A454a5 real GeForce 6600 LE hardware log (`testlogs/20261229-1.log`)
confirmed NV43 3D self-test passed end-to-end (`solid/tex/blur/crystal_glass`)
and Tier 2 Neko Crystal activated on real silicon, but live rendering showed
heavy ghosting ("拖影") and tearing ("撕裂"). Root-cause analysis identified
five compounding bugs: (1) `kernel/ui_compat.c` (`ui_desktop_poll`,
`ui_desktop_start`, `ui_desktop_poll_pointer`, `copy_direct_surface_to_lfb`)
continued copying the stale CPU `backbuffer` (and XOR dragbox) into `lfb`
whenever `need_mr` was set; on NV43, `lfb` is VRAM offset `0x00000000`
(`NV43_3D_FRONT_OFF`), so every alternate GPU frame had its live visible
front buffer clobbered mid-scanout by the stale CPU backbuffer;
(2) `nvidia_wait_vblank()` waited for VBlank to *end* (`0->1->0`) instead of
VBlank entry, `nv43_3d_frame_present()` wrote `NV_CRTC_START_REG` *after*
waiting and immediately swapped `front_off`/`back_off` (causing the next
frame to draw into the buffer still being scanned out until the following
VBlank), and boot-mode `NV_CRTC_CONFIG_REG` (`0x600804`) never cleared
`NV10_PCRTC_CONFIG_START_ADDRESS_HSYNC` (bit 1) or set `MMIO_START` (bit 0);
(3) NV43 already has a RAMDAC hardware cursor, yet `wm/compositor_gpu.c`
still composited a second lagging software cursor and re-rendered the full
screen on every mouse move; (4) tearing down `back_rt` (Tier 2 -> Tier 1
switch) left CRTC scanout on the secondary buffer if `front_off != 0`;
(5) `nv43_3d_surf_upload_rect` lacked a BAR1 readback drain, blur margin was
1 texel tight for Pass 4 bilinear edges, and `gpu_draw_frame()` overdrew the
full-screen background 3x. v26A454a6 fixes all five issues (writing
`NV_CRTC_START_REG` first and awaiting `NV_PCRTC_INTR_0` bit 0 VBlank latch
before swapping `front_off`/`back_off`, suppressing GPU software cursor when
a hardware cursor is active, gating all CPU LFB copies while Tier 2 is
active, restoring scanout to `0` on `back_rt` teardown) and adds VBlank
latch + `NV_CRTC_CONFIG_REG` + teardown assertions to `scripts/test_nv43.c`.

**NV43 3D hardware cursor freeze regression fix (v26A454a7)** —
in v26A454a6, an unintended edit in `kernel/ui_compat.c` added
`|| wm_gpu_compositor_is_active()` to `ui_update_hardware_cursor()` in
addition to `copy_direct_surface_to_lfb()`. As a result, switching to Tier 2
Neko Crystal on real GeForce 6600 LE hardware stopped calling
`gfx_accel_set_cursor()` while `ui_desktop_uses_hw_cursor()` remained true
(suppressing the GPU software cursor), freezing the pointer in place while
keyboard shortcuts (`Ctrl+Shift+Esc`) continued to work. v26A454a7 restores
`ui_update_hardware_cursor()` to check only `g_hw_cursor_active` so the NV43
RAMDAC hardware cursor tracks pointer motion smoothly under Tier 2.

**NV43 3D stutter optimization & `vplayer` crash fix (v26A454b)** —
real-hardware testing of v26A454a7 on GeForce 6600 LE (NV43, 8-core i7-870)
showed smooth display correctness but sluggish 3D frame pacing plus repeatable
`#PF` faults (`RIP=0x49e924`) in `vplayer.pxe`:
1. `kernel/process/scheduler.c` (`scheduler_compositor_entry`) previously added
   a full `frame_ns` sleep whenever `scheduler_compositor_frame()` already spent
   a refresh period waiting on hardware VBlank, skipping every second VBlank
   (halving 60/75 Hz to 30/37 FPS); active VBlank-paced Tier 2 frames now use a
   1 ms breather before preparing the next frame.
2. `drivers/pdv/nvg7x/nv43_3d.inc` caches persistent BAR1 WC mappings for the
   vertex slot pool (`vert_map`) and dynamic surfaces (`surf[i].map`) to remove
   dozens of per-frame `mmio_map_wc()` page-table/`invlpg` calls, copies surface
   uploads via 64-bit WC stores, and polls both `NV_PCRTC_INTR_0` and VGA
   `0x3DA` bit 3 rising edges in a single bounded VBlank latch loop.
3. `wm/compositor_gpu.c` caches menubar and per-window titlebar overlays via
   64-bit content signatures (skipping redundant ClearType TTF rasterization
   during window dragging) and renders 2px hairline side/bottom borders with
   tinted translucent quads instead of three extra 4-pass blur pipelines per
   window.
4. `apps/vplayer/vplayer_h264.cpp` + OpenH264 (`welsDecoderExt.cpp`,
   `wels_decoder_thread.h/.cpp`): fixed asynchronous worker threads writing
   decoded Y/U/V plane pointers back through `vp_h264_decode()`'s dangling
   stack-local `dst[3]` (which overwrote `SemWait`'s saved `%r15` during
   `CloseDecoderThreads()` and faulted at `0x49e924`), replaced the lockless
   Linux `SemWait`/`SemRelease` counter with a mutex+condvar semaphore, and
   closed a `scheduler_block_on_join()` lost-wakeup window.

## Live mode

Live boots use the read-only `Desktop\` tree from the boot ISO/USB image.
They never resolve the Desktop through a local disk partition. Dragging,
creating, copying into, renaming, and deleting desktop items are rejected in
Live mode.

Shortcut launches from Live media are resolved again through `APPS\` instead
of relying only on the current drive letter. Ring 0 system shortcuts use an
explicit trusted launch path.

On xHCI systems the event-ring segment table sets the required Change bit, so
Intel H610 controllers continue retiring HID transfer events after the ring
wraps instead of losing mouse input after 15–30 seconds.

## Upgrade behavior

The graphical installer's keep-filesystem mode copies missing versioned files
into `GAME\`, `APPS\`, `PDEVICE\`, and related system folders, but preserves
existing `Desktop\` files and `.desktop-layout`. Legacy `APPS\puzzle.pxe` and
the `DEMO\` directory are migrated/removed on the first local boot of
26A262e. Missing locked desktop shortcuts are recreated automatically, and
the new `Pixel CPU Detect.pnk` shortcut is added without overwriting user
desktop files or manual icon positions.
