# P6 Desktop and Offline Installer

Build version: `26A454a1`

## Boot modes

The ISO exposes the following Limine entries:

1. Live Desktop
2. Graphical Installer
3. Advanced Boot Options → Safe Graphics Fallback (Live Desktop), Safe Mode (Skip PDEVICE Drivers, `nopdv=1`), Full Logging Mode (Live Desktop)

Every entry boots through Limine with the same configured initial framebuffer
(currently `resolution: 1024x768`) so the boot progress screen and initial
scanout follow one compatible path. The kernel then uses EDID or the GOP/VBE
firmware mode table to populate the resolutions available inside the Desktop
settings.
For fixed-LFB NVIDIA and ATI hardware, confirming a new mode updates the
installed `boot\limine.conf` and root fallback configuration, then restarts so
Limine programs the selected real GOP/VBE scanout. VMware remains an immediate
runtime modeset.

`mode=install` opens the installer in a near-full-screen classic window after
the desktop and splash have initialized.

While installer mode is active, the desktop application menus are hidden.
The system menu remains available with only Restart Computer and Shut Down
Computer; About and System Information are not exposed during installation.

## Installer flow

The installer operates only on an existing writable AHCI/IDE GPT or MBR
partition. It never creates, resizes or deletes partitions.

1. Select an existing partition.
2. Choose FAT32 (default) or FAT16 when the partition size is compatible.
3. Confirm the destructive format of that partition.
4. Format its VBR/BPB, FSInfo, FAT mirrors and root directory.
5. Recursively copy the complete offline payload.
6. Verify the kernel, EFI loader, Limine BIOS stage and configuration.
7. Deploy Limine UEFI and BIOS boot files.

Supported end states:

- UEFI boots `EFI/BOOT/BOOTX64.EFI` from the installed FAT volume.
- BIOS boots the embedded Limine Stage 1/2 from GPT or MBR and loads
  `boot/limine/limine-bios.sys`.
- `boot/limine.conf`, `boot/limine/limine.conf` and `limine.conf` are written
  for bootloader discovery compatibility.

GPT embedding follows Limine's standard algorithm: unused partition-entry
slots are compressed, the primary and backup GPT CRCs are recalculated, and
the Stage 2 halves are placed in the resulting reserved areas. Existing
partition start/end sectors and type GUIDs are preserved.

## Payload

`payload/` on the ISO contains:

- `boot/kernel.elf`
- `boot/limine.conf`
- `boot/limine/limine.conf`
- `boot/limine/limine-bios.sys`
- `EFI/BOOT/BOOTX64.EFI`
- `APPS/*.pxe`
- `PDEVICE/*.pdv`
- `GAME/puzzle.pxe`, `solitaire.pxe`, `gomoku.pxe`, `aerochess.pxe`, `2048.pxe`, `minesweeper.pxe`, `othello.pxe`
- `Desktop/*.pnk` and `Desktop/.desktop-layout`
- `system/LICENSE.TXT`
- `system/PAYLOAD.TXT`
- `system/README.TXT`
- `system/THIRDPARTY.TXT`

The kernel, window manager, fonts, wallpaper assets and splash resources are
contained in `kernel.elf`; system applications, hardware drivers, games and
desktop shortcuts are versioned offline payload files. Keep-filesystem mode
preserves an existing `Desktop\` layout during upgrades.

## Automated acceptance

The P6 CI matrix installs through the actual graphical installer and then
boots the installed disk without an ISO attached:

- Live desktop
- Installer into an existing GPT partition
- Installer into an existing MBR partition
- Installer into an existing MBR partition using FAT16
- Installed GPT disk through UEFI
- Installed GPT disk through Legacy BIOS
- Installed MBR disk through Legacy BIOS
- Installed FAT16 MBR disk through Legacy BIOS

The tests validate the rendered installer, completion dialog, copied payload
size, on-disk `limine-bios.sys` identity and full desktop boot from the
installed disk.
