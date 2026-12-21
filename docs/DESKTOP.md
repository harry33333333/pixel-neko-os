# Pixel Neko OS Desktop (v26A453a)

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

**NV43 (GeForce 6600LE) 3D validation and refresh (v26A453a)** — the NV40_3D
pushbuffer had been emitting two method offsets that do not exist on NV43:
`NORMALIZE_ENABLE` (an NV30/NV35 method at `0x37c`) and `0x1da4` (an NV20
method). A real 6600LE responded with a PGRAPH illegal-method interrupt; the
stalled pushbuffer then also made the 2D-idle check time out, disabling 2D
acceleration and leaving the desktop with inconsistent screen refreshes.
The driver now emits only NV40-valid methods, and the host test
`scripts/test_nv43.c` asserts every emitted method against an explicit
NV40_3D whitelist. NV43 3D DWM self-test and 2D fallback remain independently
gated. In addition, the WM forces one full composite for the first window
present following a mouse-button edge, so the visual result of a click is
never left on the incremental/direct-scanout path. The NVIDIA driver
descriptor is now named `NVIDIA PCIe GPU` so Pascal
GP106 boards that use the shared GOP/VBE BAR1 scanout path are not reported as
"G7x" in `[DRV ] probing/active` logs.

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
