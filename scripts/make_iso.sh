#!/usr/bin/env bash
set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

cd "${ROOT_DIR}"

TEST_KIND="${1:-}"
if [ -n "${TEST_KIND}" ] &&
   [ "${TEST_KIND}" != "acpi-uacpi" ] &&
   [ "${TEST_KIND}" != "acpi-fallback" ] &&
   [ "${TEST_KIND}" != "net-smoke" ]; then
    echo "Unknown ISO test kind: ${TEST_KIND}" >&2
    exit 2
fi

# 1. Ensure version header exists
if [ ! -f "include/version.h" ]; then
    bash scripts/version_gen.sh
fi

BUILD_ID=$(grep "OS_BUILD" include/version.h | head -1 | cut -d '"' -f 2)
if [ -z "$BUILD_ID" ]; then
    printf '%s\n' 'Missing OS_BUILD in include/version.h' >&2
    exit 1
fi

ISO_NAME="pixel-neko-os_${BUILD_ID}.iso"
if [ -n "${TEST_KIND}" ]; then
    ISO_NAME="pixel-neko-os_${BUILD_ID}-${TEST_KIND}-test.iso"
fi

echo "=== Preparing ISO layout for ${ISO_NAME} ==="
rm -rf iso_root
mkdir -p iso_root/boot/limine iso_root/EFI/BOOT iso_root/PDEVICE iso_root/APPS
mkdir -p iso_root/GAME iso_root/Desktop iso_root/system
mkdir -p iso_root/payload/boot/limine iso_root/payload/EFI/BOOT iso_root/payload/PDEVICE iso_root/payload/APPS
mkdir -p iso_root/payload/GAME iso_root/payload/Desktop
mkdir -p iso_root/payload/system

# Copy kernel
if [ ! -f "bin/kernel.elf" ]; then
    echo "Error: bin/kernel.elf not found! Run make first."
    exit 1
fi
cp bin/kernel.elf iso_root/boot/
if [ ! -f "bin/KERNEL.SYM" ]; then
    python3 scripts/gen_symtab.py bin/kernel.elf bin/KERNEL.SYM
fi
cp bin/KERNEL.SYM iso_root/boot/KERNEL.SYM
cp boot/limine.conf iso_root/boot/limine.conf
cp boot/limine.conf iso_root/boot/limine/

# Copy native loadable PDV drivers for Live CD and offline installer payload
shopt -s nullglob
PDV_FILES=(build/pdevice/*.pdv)
shopt -u nullglob
if [ "${#PDV_FILES[@]}" -eq 0 ]; then
    echo "Error: No PDV drivers found in build/pdevice/! Run make first."
    exit 1
fi
cp "${PDV_FILES[@]}" iso_root/PDEVICE/
cp "${PDV_FILES[@]}" iso_root/payload/PDEVICE/

# Copy user games into the root GAME directory (never copy *.pak assets)
shopt -s nullglob
GAME_FILES=(build/games/*.pxe)
shopt -u nullglob
if [ "${#GAME_FILES[@]}" -eq 0 ]; then
    echo "Error: No game binaries found in build/games/! Run make first."
    exit 1
fi
for gf in "${GAME_FILES[@]}"; do
    base="$(basename "${gf}")"
    if [ "${base}" = "pvz.pxe" ] || [ "${base}" = "pvz_trainer.pxe" ]; then
        mkdir -p iso_root/GAME/pvz iso_root/payload/GAME/pvz
        cp "${gf}" iso_root/GAME/pvz/
        cp "${gf}" iso_root/payload/GAME/pvz/
    else
        cp "${gf}" iso_root/GAME/
        cp "${gf}" iso_root/payload/GAME/
    fi
done
if [ -f "iso_root/GAME/pvz/pvz.pxe" ]; then
    cat > iso_root/GAME/pvz/README.txt <<'EOF'
Plants vs. Zombies for Pixel Neko OS (64-bit)
=============================================
1. Copy your own PC GOTY main.pak to C:\GAME\pvz\main.pak
   (or simply launch pvz.pxe and select main.pak in the file dialog).
2. Optional standalone trainer: C:\GAME\pvz\pvz_trainer.pxe
3. Built-in hotkeys: Ctrl+F1..F12, Ctrl+NUM0..9, F11 fullscreen.
EOF
    cp iso_root/GAME/pvz/README.txt iso_root/payload/GAME/pvz/README.txt
fi

# Copy modular built-in system applications (*.pxe in APPS\) for Live CD and offline installer payload
REQUIRED_APPS=(about clock calc notepad cpanel cmd player vplayer browser viewer files sysinfo cpuz taskmgr install)
for app_name in "${REQUIRED_APPS[@]}"; do
    app_pxe="build/apps/${app_name}.pxe"
    if [ ! -f "${app_pxe}" ]; then
        echo "Error: Required built-in PXE app missing: ${app_pxe}! Run make first." >&2
        exit 1
    fi
    cp "${app_pxe}" iso_root/APPS/
    cp "${app_pxe}" iso_root/payload/APPS/
done

# Desktop is persisted as a normal directory. Shortcuts are .pnk text files,
# while .desktop-layout stores every icon position just like macOS Finder.
cp -R desktop/. iso_root/Desktop/
cp -R desktop/. iso_root/payload/Desktop/

# Copy Limine BIOS & UEFI CD boot images
cp boot/limine/limine-bios.sys iso_root/boot/limine/
cp boot/limine/limine-bios-cd.bin iso_root/boot/limine/
cp boot/limine/limine-uefi-cd.bin iso_root/boot/limine/
cp boot/limine/BOOTX64.EFI iso_root/EFI/BOOT/BOOTX64.EFI

if [ "${TEST_KIND}" = "net-smoke" ]; then
    sed -i 's/^timeout: .*/timeout: 1/; s/mode=live loglevel=debug$/mode=live loglevel=debug net_smoke=1/' \
        iso_root/boot/limine.conf
    cp iso_root/boot/limine.conf iso_root/boot/limine/limine.conf
elif [ -n "${TEST_KIND}" ]; then
    sed -i \
        's/mode=\(live\|install\)/mode=\1 shutdown_test=1/' \
        iso_root/boot/limine.conf
    if [ "${TEST_KIND}" = "acpi-fallback" ]; then
        sed -i 's/shutdown_test=1/shutdown_test=1 disable_uacpi=1/' \
            iso_root/boot/limine.conf
    fi
fi

# Build the offline install payload.
cp bin/kernel.elf iso_root/payload/boot/kernel.elf
cp bin/KERNEL.SYM iso_root/payload/boot/KERNEL.SYM
cp boot/limine.conf iso_root/payload/limine.conf
cp boot/limine.conf iso_root/payload/boot/limine.conf
cp boot/limine.conf iso_root/payload/boot/limine/limine.conf
cp boot/limine/limine-bios.sys iso_root/payload/boot/limine/limine-bios.sys
cp boot/limine/BOOTX64.EFI iso_root/payload/EFI/BOOT/BOOTX64.EFI
cp boot/limine-installed.conf iso_root/payload/system/limine-installed.conf
cp LICENSE iso_root/system/LICENSE.TXT
cp LICENSE iso_root/payload/system/LICENSE.TXT
cp docs/THIRD_PARTY_NOTICES.md iso_root/system/THIRDPARTY.TXT
cp docs/THIRD_PARTY_NOTICES.md iso_root/payload/system/THIRDPARTY.TXT
cp README.md iso_root/system/README.TXT
cp README.md iso_root/payload/system/README.TXT
for sysdir in iso_root/system iso_root/payload/system; do
    cp apps/vplayer/third_party/openh264/LICENSE "$sysdir/H264LIC.TXT"
    cp apps/vplayer/third_party/miniaac/LICENSE "$sysdir/MAACLIC.TXT"
done
if [ -f "system/FONT_CJK.FNT" ]; then
    cp system/FONT_CJK.FNT iso_root/system/FONT_CJK.FNT
    cp system/FONT_CJK.FNT iso_root/payload/system/FONT_CJK.FNT
fi
if [ -f "system/IME.PNY" ]; then
    cp system/IME.PNY iso_root/system/IME.PNY
    cp system/IME.PNY iso_root/payload/system/IME.PNY
fi
if [ -f "system/assoc.ini" ]; then
    cp system/assoc.ini iso_root/system/assoc.ini
    cp system/assoc.ini iso_root/payload/system/assoc.ini
fi
if [ -f "system/CAROOTS.PEM" ]; then
    cp system/CAROOTS.PEM iso_root/system/CAROOTS.PEM
    cp system/CAROOTS.PEM iso_root/payload/system/CAROOTS.PEM
fi
# Fonts and third-party license texts are required release assets: the
# offline installer payload and the live system must both carry them.
if [ ! -f "system/fonts/fonts.ini" ]; then
    echo "Error: system/fonts/fonts.ini is missing! Run scripts/subset_fonts.py or restore the committed fonts." >&2
    exit 1
fi
if [ ! -f "system/licenses/MANIFEST.tsv" ]; then
    echo "Error: system/licenses/MANIFEST.tsv is missing! Restore system/licenses/ before building an ISO." >&2
    exit 1
fi
mkdir -p iso_root/system/fonts iso_root/payload/system/fonts
cp -r system/fonts/. iso_root/system/fonts/
cp -r system/fonts/. iso_root/payload/system/fonts/
mkdir -p iso_root/system/licenses iso_root/payload/system/licenses
cp -r system/licenses/. iso_root/system/licenses/
cp -r system/licenses/. iso_root/payload/system/licenses/
# Default Neko Aurora wallpaper (system/wallpapers/neko_aurora.png) shipped
# in the live system and the offline install payload.
if [ ! -f "system/wallpapers/neko_aurora.png" ]; then
    echo "Error: system/wallpapers/neko_aurora.png is missing! Restore the committed default wallpaper." >&2
    exit 1
fi
mkdir -p iso_root/system/wallpapers iso_root/payload/system/wallpapers
cp system/wallpapers/neko_aurora.png iso_root/system/wallpapers/neko_aurora.png
cp system/wallpapers/neko_aurora.png iso_root/payload/system/wallpapers/neko_aurora.png
# Built-in .pth themes and system power sounds (Phase 4).
for req_theme in "Neko Crystal.pth" "Neko Basic.pth" "Classic.pth"; do
    if [ ! -f "system/themes/${req_theme}" ]; then
        echo "Error: system/themes/${req_theme} is missing! Restore the committed built-in themes." >&2
        exit 1
    fi
done
for req_sound in "startup.wav" "shutdown.wav"; do
    if [ ! -f "system/sounds/${req_sound}" ]; then
        echo "Error: system/sounds/${req_sound} is missing! Run scripts/gen_system_sounds.py." >&2
        exit 1
    fi
done
mkdir -p iso_root/system/themes iso_root/payload/system/themes
cp -r system/themes/. iso_root/system/themes/
cp -r system/themes/. iso_root/payload/system/themes/
mkdir -p iso_root/system/sounds iso_root/payload/system/sounds
cp -r system/sounds/. iso_root/system/sounds/
cp -r system/sounds/. iso_root/payload/system/sounds/
if [ -d "system/firmware" ]; then
    mkdir -p iso_root/system/firmware iso_root/payload/system/firmware
    cp -r system/firmware/. iso_root/system/firmware/
    cp -r system/firmware/. iso_root/payload/system/firmware/
fi
cat > iso_root/payload/system/PAYLOAD.TXT <<EOF
Pixel Neko OS ${BUILD_ID} complete offline payload

Static system executable: boot/kernel.elf
Loadable hardware drivers: PDEVICE/*.pdv
Default games: GAME/*.pxe (puzzle, solitaire, gomoku, aerochess, 2048, minesweeper, othello)
Persistent desktop: Desktop/*.pnk and Desktop/.desktop-layout
System PXE applications: APPS/*.pxe (about, clock, calc, notepad, cpanel, player, vplayer, browser, viewer, files, sysinfo, cpuz, taskmgr, install)
UEFI boot executable: EFI/BOOT/BOOTX64.EFI
BIOS Limine stage 2: boot/limine/limine-bios.sys
Boot configuration: boot/limine.conf
Legacy compatibility configuration: boot/limine/limine.conf
Installed-system configuration: system/limine-installed.conf
System fonts: system/fonts/ (Noto Sans SC Regular/Bold, Noto Sans Regular/Bold, Noto Sans Mono Regular, fonts.ini, OFL texts)
Third-party licenses: system/licenses/ (MANIFEST.tsv index and full license texts)
Default wallpaper: system/wallpapers/neko_aurora.png (Neko Aurora 1920x1200 PNG)
Built-in themes: system/themes/ (Neko Crystal.pth, Neko Basic.pth, Classic.pth)
System sounds: system/sounds/ (startup.wav, shutdown.wav)
File associations: system/assoc.ini (pth=cpanel.pxe)
Notices: system/LICENSE.TXT, system/THIRDPARTY.TXT, system/README.TXT

Loadable PDV drivers in PDEVICE/:
- Display: vmwgfx.pdv, mach64.pdv, nvg7x.pdv
- Audio: hdaudio.pdv, ac97.pdv, ct4810.pdv, cmi8738.pdv
- Storage: fdc.pdv
- Network: e1000.pdv, rtl8139.pdv, rtl8168.pdv, ar9280.pdv

Built-in PXE applications in APPS/:
- Ring 3: about.pxe, clock.pxe, calc.pxe, notepad.pxe, cpanel.pxe, player.pxe, vplayer.pxe, browser.pxe, viewer.pxe, files.pxe
- Ring 0: sysinfo.pxe, cpuz.pxe, taskmgr.pxe, install.pxe

Default games in GAME/:
- puzzle.pxe, solitaire.pxe, gomoku.pxe, aerochess.pxe, 2048.pxe, minesweeper.pxe, othello.pxe

Embedded in kernel.elf:
- Core kernel, USB stack, boot storage and filesystems
- Classic window manager shell and PXE/PDV dynamic loaders

The installer recursively releases this tree to the selected existing
partition, then deploys Limine UEFI and BIOS boot files. The partition table
is not repartitioned or rewritten.
EOF

# 2. Build host limine utility if needed
if [ ! -f "boot/limine/limine" ]; then
    if [ -f "boot/limine/limine.c" ]; then
        echo "Compiling host limine installer..."
        gcc -O2 -Iboot/limine -o boot/limine/limine boot/limine/limine.c
        chmod +x boot/limine/limine
    elif command -v limine >/dev/null 2>&1; then
        cp "$(command -v limine)" boot/limine/limine
        chmod +x boot/limine/limine
    fi
fi
chmod +x boot/limine/limine 2>/dev/null || true

# 3. Create El Torito Dual-Boot Hybrid ISO via xorriso
echo "Building Hybrid ISO with xorriso..."
xorriso -as mkisofs -R -r -J \
        -b boot/limine/limine-bios-cd.bin \
        -no-emul-boot -boot-load-size 4 -boot-info-table \
        --efi-boot boot/limine/limine-uefi-cd.bin \
        -efi-boot-part --efi-boot-image --protective-msdos-label \
        iso_root -o "${ISO_NAME}"

# 4. Inject Limine hybrid MBR for Legacy BIOS booting from USB/HDD
if [ -f "boot/limine/limine" ]; then
    echo "Installing Limine BIOS boot sector..."
    ./boot/limine/limine bios-install "${ISO_NAME}"
fi

# Create symlink or copy to pixel-neko-os_latest.iso
if [ -z "${TEST_KIND}" ]; then
    cp "${ISO_NAME}" pixel-neko-os_latest.iso
fi

echo "=== ISO successfully generated: ${ISO_NAME} ==="
ls -lh "${ISO_NAME}"
