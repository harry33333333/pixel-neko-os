# Pixel Neko OS - Top-Level 64-Bit Makefile
# Standards: AMD64 Higher-Half Kernel, Limine v8.x Boot Protocol

CC ?= gcc
LD ?= ld
NASM ?= nasm
USER_CC ?= gcc
PYTHON3 ?= python3
PIXEL_NEKO_BUILD_NUMBER ?= 475
PIXEL_NEKO_BUILD_SUFFIX ?= b

# Compiler Flags adhering to Plan Section 9.1
CFLAGS ?= -m64 -march=core2 -mcmodel=kernel -mno-red-zone \
          -mgeneral-regs-only -fno-omit-frame-pointer -fno-asynchronous-unwind-tables \
          -ffreestanding -nostdlib -nostartfiles \
          -fno-builtin -fno-stack-protector -fno-pie -fno-pic \
          -std=gnu11 -O2 -Wall -Wextra \
          -DUACPI_USE_BUILTIN_STRING \
          -DUACPI_PLAIN_LOG_BUFFER_SIZE=256 \
          -DUACPI_STATIC_TABLE_ARRAY_LEN=32 \
          -Iinclude -Iarch/x86_64 -Ikernel/core -Ikernel/mm -Iwm \
          -Idrivers/video -Idrivers/audio -Idrivers/acpi -Idrivers/storage \
          -Idrivers/acpi/uacpi/include -Isdk/ddk/include

NASMFLAGS ?= -f elf64

# Source Files
UACPI_SRCS = drivers/acpi/uacpi/source/tables.c \
             drivers/acpi/uacpi/source/types.c \
             drivers/acpi/uacpi/source/uacpi.c \
             drivers/acpi/uacpi/source/utilities.c \
             drivers/acpi/uacpi/source/interpreter.c \
             drivers/acpi/uacpi/source/opcodes.c \
             drivers/acpi/uacpi/source/namespace.c \
             drivers/acpi/uacpi/source/stdlib.c \
             drivers/acpi/uacpi/source/opregion.c \
             drivers/acpi/uacpi/source/default_handlers.c \
             drivers/acpi/uacpi/source/io.c \
             drivers/acpi/uacpi/source/notify.c \
             drivers/acpi/uacpi/source/sleep.c \
             drivers/acpi/uacpi/source/registers.c \
             drivers/acpi/uacpi/source/resources.c \
             drivers/acpi/uacpi/source/event.c \
             drivers/acpi/uacpi/source/mutex.c \
             drivers/acpi/uacpi/source/osi.c

ASM_SRCS = arch/x86_64/entry.asm \
           arch/x86_64/gdt_flush.asm \
           arch/x86_64/interrupts.asm \
           arch/x86_64/fpu_asm.asm \
           arch/x86_64/syscall_entry.asm \
           arch/x86_64/nmi.asm \
           third_party/freetype/neko/ft_setjmp_x64.asm

FREETYPE_SRCS = third_party/freetype/src/base/ftbase.c \
                third_party/freetype/src/base/ftinit.c \
                third_party/freetype/src/base/ftbitmap.c \
                third_party/freetype/src/truetype/truetype.c \
                third_party/freetype/src/sfnt/sfnt.c \
                third_party/freetype/src/smooth/smooth.c \
                third_party/freetype/src/autofit/autofit.c \
                third_party/freetype/neko/ftsystem_neko.c

C_SRCS   = kernel/core/main.c \
           kernel/core/log.c \
           kernel/core/log_disk.c \
           kernel/core/string.c \
           kernel/core/utf8.c \
           kernel/core/panic.c \
           kernel/core/symtab.c \
           kernel/core/crash_dump.c \
           kernel/core/spinlock.c \
           kernel/core/random.c \
           arch/x86_64/cpu.c \
           arch/x86_64/gdt.c \
           arch/x86_64/idt.c \
           arch/x86_64/apic.c \
           arch/x86_64/fpu.c \
           arch/x86_64/percpu.c \
           arch/x86_64/smp.c \
           arch/x86_64/syscall.c \
           kernel/mm/pmm.c \
           kernel/mm/vmm.c \
           kernel/mm/heap.c \
           kernel/mm/dma.c \
           kernel/mm/vm.c \
           kernel/time/time.c \
           kernel/time/sntp.c \
           kernel/process/process.c \
           kernel/process/scheduler.c \
           kernel/process/elf.c \
           kernel/process/ipc.c \
           kernel/process/pxe.c \
           kernel/splash.c \
           kernel/driver.c \
           kernel/pdv.c \
           kernel/ui_compat.c \
           kernel/fb_blit_wc.c \
           kernel/ui_timer.c \
           kernel/ui_settings.c \
           kernel/ui_power.c \
           kernel/sys_sound.c \
           kernel/firmware.c \
           kernel/desktop.c \
           drivers/bus/device.c \
           drivers/bus/pci.c \
           drivers/input/input_manager.c \
           drivers/input/keyboard.c \
           drivers/input/mouse.c \
           drivers/usb/compat/usb_compat.c \
           drivers/usb/core/usb_core.c \
           drivers/usb/core/usb_hub.c \
           drivers/usb/core/usb_hid.c \
           drivers/usb/storage/usb_bot.c \
           drivers/usb/hcd/usb_uhci.c \
           drivers/usb/hcd/usb_ohci.c \
           drivers/usb/hcd/usb_ehci.c \
           drivers/usb/hcd/usb_xhci.c \
           drivers/storage/block.c \
           drivers/storage/ahci.c \
           drivers/storage/ata.c \
             net/net_core.c \
            net/ipv4.c \
            net/udp.c \
            net/dhcp.c \
            net/dns.c \
            net/dns_parse.c \
            net/tcp.c \
            net/socket.c \
            net/net_worker.c \
            net/net_config.c \
            net/net_legacy.c \
            net/wifi/ieee80211_core.c \
            net/wifi/mlme.c \
            net/wifi/rsn.c \
            drivers/net/wifi/rtl8187l.c \
           drivers/storage/isadma.c \
           drivers/storage/storage.c \
           fs/part.c \
           fs/fat.c \
           fs/exfat.c \
           fs/iso9660.c \
           fs/format.c \
           fs/procfs.c \
           fs/vfs.c \
           fs/p5_test.c \
           drivers/acpi/acpi.c \
           drivers/acpi/uacpi_glue.c \
           drivers/video/boot_framebuffer.c \
           drivers/video/display_modes.c \
           drivers/video/gfx_accel.c \
           drivers/audio/speaker.c \
           drivers/audio/wav_dec.c \
           drivers/audio/flac_dec.c \
           drivers/audio/mp3_dec.c \
           drivers/audio/cdda_dec.c \
           drivers/audio/audio.c \
           wm/font.c \
           wm/font_ttf.c \
           wm/ime.c \
           wm/wallpaper.c \
           wm/image_dec.c \
           wm/theme.c \
           wm/theme_assets.c \
           wm/compositor_cpu.c \
           wm/compositor_gpu.c \
           wm/theme_neko.c \
           wm/wm.c

USER_CFLAGS ?= -m64 -march=core2 -msse2 -mno-red-zone \
               -ffreestanding -nostdlib -nostartfiles \
               -fno-builtin -fno-stack-protector -fno-pie -fno-pic \
               -std=gnu11 -O2 -Wall -Wextra -Iinclude

USER_OBJ_DIR = build/userland
USER_OBJS = $(USER_OBJ_DIR)/start.o \
            $(USER_OBJ_DIR)/libneko.o \
            $(USER_OBJ_DIR)/init.o

# Standalone Loadable Drivers (*.pdv in PDEVICE\)
PDV_CFLAGS ?= -m64 -march=core2 -mcmodel=kernel -mno-red-zone \
              -mgeneral-regs-only -fno-omit-frame-pointer -fno-asynchronous-unwind-tables \
              -ffreestanding -nostdlib -nostartfiles \
              -fno-builtin -fno-stack-protector -fno-pie -fno-pic \
              -std=gnu11 -O2 -Wall -Wextra -Isdk/ddk/include

PDV_DRIVERS = vmwgfx mach64 nvg7x fdc ac97 ct4810 cmi8738 hdaudio \
              e1000 rtl8139 rtl8168 ar9280
PDV_OUT_DIR = build/pdevice
PDV_TARGETS = $(patsubst %,$(PDV_OUT_DIR)/%.pdv,$(PDV_DRIVERS))

# Native PXE SDK and optional developer examples
PXE_OUT_DIR = build/pxe_examples
PXE_EXAMPLES = $(PXE_OUT_DIR)/hello.pxe $(PXE_OUT_DIR)/sdl_demo.pxe
PXE_SDK_STAMP = build/pxe_sdk.stamp
PXE_SDK_DEPS = sdk/pxe_app.mk \
               include/neko_abi.h \
               sdk/crt/crt0_r3.asm sdk/crt/crt0_r0.asm sdk/crt/crt0_r3_posix.asm \
               sdk/crt/pxe_pie.ld \
               sdk/libpxe/runtime_r3.c sdk/libpxe/runtime_r0.c \
               sdk/libpxe/thread.c sdk/libpxe/pthread.c sdk/libpxe/bsdsock.c \
               sdk/libpxe/gfx.c sdk/libpxe/gfx_blit_sse2.c sdk/libpxe/gfx_ttf.c sdk/libpxe/file_dialog.c sdk/libpxe/str.c \
               sdk/libpxe/theme.c sdk/include/pxe/theme.h sdk/include/pxe/file_dialog.h \
               $(wildcard sdk/libsdl_pxe/include/SDL3/*.h sdk/libsdl_pxe/src/*.[ch]) \
               include/font_ttf_engine.h include/font_gamma_lut.h \
               third_party/freetype/neko/ftsystem_neko.c \
               third_party/freetype/neko/ft_setjmp_x64.asm \
               sdk/libc/build.sh sdk/libc/pxe/*.c sdk/libc/pxe/*.h \
               sdk/libcxx/build.sh sdk/libcxx/include/__config_site \
               sdk/libcxx/pxe/*.cpp \
               sdk/libc/mimalloc/build.sh sdk/libc/mimalloc/pxe_mimalloc.c \
               $(wildcard sdk/posix/include/*.h sdk/include/pxe/*.h)

# Built-in Modular PXE Applications (*.pxe in APPS\)
APPS_OUT_DIR = build/apps
APPS_PXE_NAMES = about clock calc notepad cpanel cmd player vplayer browser viewer files sysinfo cpuz taskmgr install
APPS_PXE_TARGETS = $(patsubst %,$(APPS_OUT_DIR)/%.pxe,$(APPS_PXE_NAMES))

# Default games live in GAME\ so system applications and user games have
# separate, predictable storage.
GAMES_OUT_DIR = build/games
GAME_PXE_NAMES = puzzle solitaire gomoku aerochess 2048 minesweeper othello
GAME_PXE_TARGETS = $(patsubst %,$(GAMES_OUT_DIR)/%.pxe,$(GAME_PXE_NAMES))

# Optional Plants vs. Zombies 64-bit port (private Git Submodule games/pvz).
# Default BUILD_PVZ=0 keeps public/open-source builds clean without submodule access.
BUILD_PVZ ?= 0
ifeq ($(BUILD_PVZ),1)
  ifneq ($(wildcard games/pvz/Makefile),)
    GAME_PXE_TARGETS += $(GAMES_OUT_DIR)/pvz.pxe $(GAMES_OUT_DIR)/pvz_trainer.pxe
  endif
endif

# Object Files
ASM_OBJS = $(ASM_SRCS:.asm=.o)
C_OBJS   = $(C_SRCS:.c=.o) $(UACPI_SRCS:.c=.o) $(FREETYPE_SRCS:.c=.o)
USER_EMBED_OBJ = bin/userland/init_elf.o
OBJS     = $(ASM_OBJS) $(C_OBJS) $(USER_EMBED_OBJ)

TARGET   = bin/kernel.elf
SYMTAB_TARGET = bin/KERNEL.SYM

.PHONY: all pdv pxe-sdk pxe-examples apps games iso clean version

all: version $(TARGET) $(SYMTAB_TARGET) $(PDV_TARGETS) $(APPS_PXE_TARGETS) $(GAME_PXE_TARGETS)

pdv: $(PDV_TARGETS)

pxe-sdk: $(PXE_SDK_STAMP)

pxe-examples: $(PXE_EXAMPLES)

apps: $(APPS_PXE_TARGETS)

games: $(GAME_PXE_TARGETS)

$(PXE_SDK_STAMP): $(PXE_SDK_DEPS)
	@mkdir -p build
	$(MAKE) -C sdk/examples/hello_gui sdk_libs
	@touch $@

$(PXE_OUT_DIR)/hello.pxe: $(PXE_SDK_STAMP) sdk/tools/mkpxe.py \
                          sdk/examples/hello_gui/hello.c \
                          sdk/examples/hello_gui/hello.pxi \
                          sdk/examples/hello_gui/Makefile
	$(MAKE) -C sdk/examples/hello_gui \
		OBJ_DIR="$(abspath $(PXE_OUT_DIR)/obj_hello)" \
		OUT_DIR="$(abspath $(PXE_OUT_DIR))"

$(PXE_OUT_DIR)/sdl_demo.pxe: $(PXE_SDK_STAMP) sdk/tools/mkpxe.py \
                             sdk/examples/sdl_demo/sdl_demo.c \
                             sdk/examples/sdl_demo/sdl_demo.pxi \
                             sdk/examples/sdl_demo/Makefile
	$(MAKE) -C sdk/examples/sdl_demo \
		OBJ_DIR="$(abspath $(PXE_OUT_DIR)/obj_sdl_demo)" \
		OUT_DIR="$(abspath $(PXE_OUT_DIR))"

define BUILD_BUILTIN_APP
$$(APPS_OUT_DIR)/$(1).pxe: $$(PXE_SDK_STAMP) sdk/tools/mkpxe.py \
                           $$(wildcard apps/$(1)/*.c apps/$(1)/*.cpp apps/$(1)/*.h \
                           apps/$(1)/*.pxi apps/$(1)/compat/*.c apps/$(1)/compat/*.cpp \
                           apps/$(1)/compat/*.h apps/$(1)/libcpuid/*.c \
                           apps/$(1)/libcpuid/*.h apps/$(1)/libcpuid/COPYING) \
                           apps/$(1)/Makefile
	$$(MAKE) -C apps/$(1) \
		OBJ_DIR="$$(abspath $$(APPS_OUT_DIR)/obj_$(1))" \
		OUT_DIR="$$(abspath $$(APPS_OUT_DIR))"
endef

$(foreach app,$(APPS_PXE_NAMES),$(eval $(call BUILD_BUILTIN_APP,$(app))))

$(APPS_OUT_DIR)/vplayer.pxe: apps/vplayer/third_party/miniaac/maac.h drivers/audio/minimp3.h

# Neko Browse v3 has its own engine subtrees; keep incremental root builds
# honest when any browser source/SDK file changes.
$(APPS_OUT_DIR)/browser.pxe: $(wildcard apps/browser/shell/* apps/browser/ui/*.[ch] \
                             apps/browser/net/*.[ch] apps/browser/renderer/*.[ch] \
                             apps/browser/renderer/*.cpp apps/browser/js/*.[ch] \
                             apps/browser/js/*/*.[ch] apps/browser/js/runtime/*.[ch] \
                             apps/browser/compat/*.[ch] apps/browser/third_party/*/LICENSE) \
                             $(PXE_SDK_DEPS)

$(GAMES_OUT_DIR)/puzzle.pxe: $(PXE_SDK_STAMP) sdk/tools/mkpxe.py \
                             apps/puzzle/puzzle.c apps/puzzle/puzzle.pxi \
                             apps/puzzle/Makefile
	@mkdir -p $(GAMES_OUT_DIR)
	$(MAKE) -C apps/puzzle \
		OBJ_DIR="$(abspath $(GAMES_OUT_DIR)/obj_puzzle)" \
		OUT_DIR="$(abspath $(GAMES_OUT_DIR))"

define BUILD_GAME_APP
$$(GAMES_OUT_DIR)/$(1).pxe: $$(PXE_SDK_STAMP) sdk/tools/mkpxe.py \
                            games/$(1)/$(1).c games/$(1)/$(1).pxi \
                            games/$(1)/Makefile
	$$(MAKE) -C games/$(1) \
		OBJ_DIR="$$(abspath $$(GAMES_OUT_DIR)/obj_$(1))" \
		OUT_DIR="$$(abspath $$(GAMES_OUT_DIR))"
endef

$(foreach game,solitaire gomoku aerochess 2048 minesweeper othello,$(eval $(call BUILD_GAME_APP,$(game))))

ifeq ($(BUILD_PVZ),1)
ifneq ($(wildcard games/pvz/Makefile),)
$(GAMES_OUT_DIR)/pvz.pxe $(GAMES_OUT_DIR)/pvz_trainer.pxe &: $(PXE_SDK_STAMP) sdk/tools/mkpxe.py \
                                                             $(wildcard games/pvz/Makefile games/pvz/*.pxi \
                                                             games/pvz/platform/pixel_neko/* \
                                                             games/pvz/trainer/*)
	@mkdir -p $(GAMES_OUT_DIR)
	$(MAKE) -C games/pvz \
		OBJ_DIR="$(abspath $(GAMES_OUT_DIR)/obj_pvz)" \
		OUT_DIR="$(abspath $(GAMES_OUT_DIR))" \
		SDK_DIR="$(abspath sdk)"
endif
endif

# Generate the version header before objects that consume it, also under make -j.
include/version.h: version
	@test -f $@

kernel/core/main.o kernel/core/panic.o kernel/core/crash_dump.o kernel/process/pxe.o kernel/splash.o wm/wm.o: include/version.h
wm/theme.o wm/wm.o wm/wallpaper.o kernel/ui_settings.o kernel/process/pxe.o: include/wm_theme.h include/settings.h
wm/theme.o wm/theme_assets.o wm/theme_neko.o wm/wm.o wm/compositor_gpu.o: include/wm_theme_assets.h include/compositor_cpu.h include/compositor_gpu.h include/wm_theme_neko.h include/wallpaper.h

$(filter net/%.o drivers/net/%.o,$(C_OBJS)): include/net.h include/net_internal.h include/neko_abi.h
arch/x86_64/syscall.o kernel/process/scheduler.o fs/procfs.o: include/net.h include/neko_abi.h

version:
	@PIXEL_NEKO_BUILD_NUMBER=$(PIXEL_NEKO_BUILD_NUMBER) PIXEL_NEKO_BUILD_SUFFIX=$(PIXEL_NEKO_BUILD_SUFFIX) bash scripts/version_gen.sh

%.o: %.asm
	@mkdir -p $(dir $@)
	$(NASM) $(NASMFLAGS) -o $@ $<

drivers/audio/mp3_dec.o: drivers/audio/mp3_dec.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -mgeneral-regs-only,$(CFLAGS)) -msse -msse2 -fno-tree-vectorize -mstackrealign -c -o $@ $<

third_party/freetype/%.o: third_party/freetype/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DFT2_BUILD_LIBRARY -DNEKO_FT_KERNEL \
		-Ithird_party/freetype/neko -Ithird_party/freetype/include \
		-Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -Wno-unused-variable \
		-c -o $@ $<

wm/font_ttf.o: wm/font_ttf.c include/font.h include/font_ttf_engine.h include/font_gamma_lut.h include/neko_abi.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Ithird_party/freetype/neko -Ithird_party/freetype/include -c -o $@ $<

%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(USER_OBJ_DIR)/start.o: userland/start.asm
	@mkdir -p $(dir $@)
	$(NASM) $(NASMFLAGS) -o $@ $<

$(USER_OBJ_DIR)/%.o: userland/%.c
	@mkdir -p $(dir $@)
	$(USER_CC) $(USER_CFLAGS) -c -o $@ $<

bin/init.elf: $(USER_OBJS) userland/user.ld
	@mkdir -p bin
	$(LD) -m elf_x86_64 -nostdlib -static --build-id=none -z noexecstack \
		-T userland/user.ld -o $@ $(USER_OBJS)

$(USER_EMBED_OBJ): bin/init.elf
	@mkdir -p $(dir $@)
	$(LD) -r -b binary -o $@ $<

define BUILD_PDV_DRIVER
$$(PDV_OUT_DIR)/$(1).o: drivers/pdv/$(1)/$(1).c sdk/ddk/include/pdv/ddk.h sdk/ddk/include/pdv/format.h
	@mkdir -p $$(dir $$@)
	$$(CC) $$(PDV_CFLAGS) -c -o $$@ $$<

$$(PDV_OUT_DIR)/$(1).rel.o: $$(PDV_OUT_DIR)/$(1).o
	@mkdir -p $$(dir $$@)
	$$(LD) -m elf_x86_64 -r -o $$@ $$<

$$(PDV_OUT_DIR)/$(1).pdv: drivers/pdv/$(1)/$(1).pdi $$(PDV_OUT_DIR)/$(1).rel.o scripts/mkpdv.py
	@mkdir -p $$(dir $$@)
	$$(PYTHON3) scripts/mkpdv.py --manifest drivers/pdv/$(1)/$(1).pdi --object $$(PDV_OUT_DIR)/$(1).rel.o --output $$@
endef

$(foreach drv,$(PDV_DRIVERS),$(eval $(call BUILD_PDV_DRIVER,$(drv))))

$(PDV_OUT_DIR)/nvg7x.o: drivers/pdv/nvg7x/nv43_2d.inc drivers/pdv/nvg7x/nv43_3d.inc drivers/pdv/nvg7x/nv43_shaders.h include/ui_cursor_shape.h
$(PDV_OUT_DIR)/vmwgfx.o: drivers/pdv/vmwgfx/svga3d.inc drivers/pdv/vmwgfx/svga3d_shaders.h
kernel/ui_compat.o: include/ui_cursor_shape.h

LDFLAGS ?= -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 -T link64.ld

$(TARGET): $(OBJS) link64.ld
	@mkdir -p bin
	$(LD) $(LDFLAGS) -o $(TARGET) $(OBJS)
	@echo "Kernel successfully linked: $(TARGET)"

$(SYMTAB_TARGET): $(TARGET) scripts/gen_symtab.py
	$(PYTHON3) scripts/gen_symtab.py $(TARGET) $(SYMTAB_TARGET)

iso: all
	@bash scripts/make_iso.sh

host-test:
	@bash scripts/test_kernel_a2a6.sh

clean:
	rm -rf bin build iso_root $(OBJS) *.iso *.log boot/limine/limine sdk/lib sdk/crt/*.o
