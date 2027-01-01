# Pixel Neko OS Native Application SDK (v1.1)
# Usage:
#   APP_NAME  := myapp
#   APP_SRCS  := main.c
#   APP_CXX_SRCS := app.cpp
#   APP_PXI   := myapp.pxi
#   PXE_RING  := 3        # 3 (Userland, default) or 0 (Ring 0 Privileged)
#   PXE_RUNTIME := classic | posix   # default classic (legacy freestanding shims)
#   PXE_RTTI ?= 1         # posix C++ only: 1 = -frtti (default), 0 = -fno-rtti
#   PXE_ALLOC ?= default  # posix runtime allocator: default (picolibc) or mimalloc
#   SDK_DIR   := /path/to/pixel-neko-os/sdk
#   include $(SDK_DIR)/pxe_app.mk
#
# PXE_RUNTIME=posix links the SDK libc (picolibc), libc++/libc++abi and the PXE
# POSIX glue (pthread + BSD sockets).  It requires PXE_RING=3.  Classic apps
# are unchanged: they keep crt0_r3, libpxe_r3.a, no libc and no POSIX headers.

CC      ?= gcc
CXX     ?= g++
LD      ?= ld
AR      ?= ar
NASM    ?= nasm
PYTHON3 ?= python3

SDK_DIR  := $(or $(SDK_DIR),$(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST)))))
MKPXE    ?= $(SDK_DIR)/tools/mkpxe.py

# Keep the application image as the default goal even if an SDK helper rule
# (for example an order-only dependency on a runtime archive) is declared
# before the `all` target below.
.DEFAULT_GOAL := all

PXE_RING    ?= 3
PXE_RUNTIME ?= classic
APP_PXI     ?= $(APP_NAME).pxi
OUT_DIR     ?= build
OBJ_DIR     ?= $(OUT_DIR)/obj_$(APP_NAME)
APP_CXX_SRCS ?=
APP_ASM_SRCS ?=
EXTRA_CFLAGS ?=
EXTRA_CXXFLAGS ?=
EXTRA_ASMFLAGS ?=
PXE_RTTI ?= 1
PXE_CXX_STD ?= gnu++20
PXE_ALLOC ?= default
PXE_USE_SDL ?= 0

PXE_COMMON_CFLAGS := -m64 -march=core2 -mno-red-zone \
                     -fno-omit-frame-pointer \
                     -fno-asynchronous-unwind-tables \
                     -fPIE -fno-plt -fvisibility=hidden \
                     -ffreestanding -nostdlib -nostartfiles \
                     -fno-builtin -fno-stack-protector \
                     -std=gnu11 -O2 -Wall -Wextra -I$(SDK_DIR)/include

PXE_R3_CFLAGS := $(PXE_COMMON_CFLAGS) -msse2
PXE_R0_CFLAGS := $(PXE_COMMON_CFLAGS) -mgeneral-regs-only

ifeq ($(PXE_RING),0)
PXE_TARGET_CFLAGS := $(PXE_R0_CFLAGS)
PXE_ENTRY         := _start_r0
PXE_CRT0          := $(SDK_DIR)/crt/crt0_r0.o
PXE_LIB           := $(SDK_DIR)/lib/libpxe_r0.a
else
PXE_TARGET_CFLAGS := $(PXE_R3_CFLAGS)
PXE_ENTRY         := _start
PXE_CRT0          := $(SDK_DIR)/crt/crt0_r3.o
PXE_LIB           := $(SDK_DIR)/lib/libpxe_r3.a
endif

PXE_LDFLAGS := -m elf_x86_64 -nostdlib -pie -Bsymbolic --no-dynamic-linker \
               --build-id=none -z max-page-size=0x1000 -z norelro -z noexecstack \
               -T $(SDK_DIR)/crt/pxe_pie.ld -e $(PXE_ENTRY)

PXE_POSIX_LIBS := $(SDK_DIR)/lib/libcxx.a $(SDK_DIR)/lib/libcxxabi.a \
                  $(SDK_DIR)/lib/libpxec.a

ifeq ($(PXE_ALLOC),mimalloc)
  ifneq ($(PXE_RUNTIME),posix)
    $(error PXE_ALLOC=mimalloc requires PXE_RUNTIME=posix)
  endif
  PXE_POSIX_LIBS := $(SDK_DIR)/lib/libmimalloc_pxe.a $(PXE_POSIX_LIBS)
else ifneq ($(PXE_ALLOC),default)
  $(error PXE_ALLOC must be 'default' or 'mimalloc')
endif

ifeq ($(PXE_RUNTIME),posix)
  ifeq ($(PXE_RING),0)
    $(error PXE_RUNTIME=posix requires PXE_RING=3)
  endif
  # POSIX headers live under sdk/posix/include and are ONLY added in posix
  # mode so classic apps keep their own compat/ headers.
  PXE_POSIX_BASE_CFLAGS := $(filter-out -std=gnu11 -fno-builtin,$(PXE_R3_CFLAGS)) \
                           -D_GNU_SOURCE \
                           -I$(SDK_DIR)/posix/include -I$(SDK_DIR)/include \
                           -isystem $(SDK_DIR)/libc/include
  # Keep native Linux/macOS clang from falling back to host /usr/include
  # (the PXE runtime has its own picolibc/libc++ headers).  -ffreestanding is
  # deliberately not used for C++ apps because clang mangles main with it.
  ifneq (,$(findstring clang,$(notdir $(CC))))
    PXE_POSIX_BASE_CFLAGS += --target=x86_64-unknown-elf
  endif
  PXE_TARGET_CFLAGS := $(PXE_POSIX_BASE_CFLAGS) -std=gnu11
  PXE_CRT0          := $(SDK_DIR)/crt/crt0_r3_posix.o
  PXE_LIBS          := $(PXE_POSIX_LIBS)
ifeq ($(PXE_USE_SDL),1)
  PXE_TARGET_CFLAGS += -I$(SDK_DIR)/libsdl_pxe/include
  PXE_LIBS          := $(SDK_DIR)/lib/libsdl_pxe.a $(PXE_LIBS)
endif
  PXE_LDFLAGS       += -u _user_strerror
  # Pull picolibc's POSIX console objects so the weak stdin/stdout/stderr
  # references left by tinystdio are resolved (mkpxe rejects unresolved dynamic
  # symbols).  pxe_posix.o also carries strong anchors for these three objects,
  # so custom link commands that do not use pxe_app.mk are covered as well.
  PXE_LDFLAGS       += -u __posix_stdin -u __posix_stdout -u __posix_stderr
  PXE_CXX_TARGET_FLAGS := -isystem $(SDK_DIR)/libcxx/include \
                          -isystem $(SDK_DIR)/libcxx/llvm/libcxx/include \
                          $(filter-out -std=gnu11 -ffreestanding,$(PXE_TARGET_CFLAGS)) \
                          -std=$(PXE_CXX_STD) -fno-exceptions -nostdinc++ \
                          $(if $(filter 0,$(PXE_RTTI)),-fno-rtti,-frtti)
  ifneq (,$(findstring clang,$(notdir $(CXX))))
    PXE_CXX_TARGET_FLAGS += --target=x86_64-unknown-elf
  endif
else ifeq ($(PXE_RUNTIME),classic)
  PXE_LIBS          := $(PXE_LIB)
  PXE_CXX_TARGET_FLAGS := $(filter-out -std=gnu11,$(PXE_TARGET_CFLAGS)) \
                          -fno-exceptions -fno-rtti
else
  $(error PXE_RUNTIME must be 'classic' or 'posix')
endif

PXE_HEADERS := $(SDK_DIR)/include/pxe/abi.h \
               $(SDK_DIR)/include/pxe/audio.h \
               $(SDK_DIR)/include/pxe/file_dialog.h \
               $(SDK_DIR)/include/pxe/format.h \
               $(SDK_DIR)/include/pxe/fs.h \
               $(SDK_DIR)/include/pxe/gfx.h \
               $(SDK_DIR)/include/pxe/gui.h \
               $(SDK_DIR)/include/pxe/mem.h \
               $(SDK_DIR)/include/pxe/mimalloc.h \
               $(SDK_DIR)/include/pxe/ring0.h \
               $(SDK_DIR)/include/pxe/str.h \
               $(SDK_DIR)/include/pxe/sys.h \
               $(SDK_DIR)/include/pxe/theme.h \
               $(SDK_DIR)/include/pxe/thread.h

FT_DIR := $(SDK_DIR)/../third_party/freetype

PXE_FT_R3_OBJS := $(SDK_DIR)/lib/obj_r3/ft_base.o \
                  $(SDK_DIR)/lib/obj_r3/ft_init.o \
                  $(SDK_DIR)/lib/obj_r3/ft_bitmap.o \
                  $(SDK_DIR)/lib/obj_r3/ft_truetype.o \
                  $(SDK_DIR)/lib/obj_r3/ft_sfnt.o \
                  $(SDK_DIR)/lib/obj_r3/ft_smooth.o \
                  $(SDK_DIR)/lib/obj_r3/ft_autofit.o \
                  $(SDK_DIR)/lib/obj_r3/ft_system.o \
                  $(SDK_DIR)/lib/obj_r3/ft_setjmp.o

PXE_R3_OBJS := $(SDK_DIR)/lib/obj_r3/runtime_r3.o \
               $(SDK_DIR)/lib/obj_r3/thread.o \
               $(SDK_DIR)/lib/obj_r3/gfx.o \
               $(SDK_DIR)/lib/obj_r3/gfx_blit_sse2.o \
               $(SDK_DIR)/lib/obj_r3/gfx_ttf.o \
               $(SDK_DIR)/lib/obj_r3/file_dialog.o \
               $(SDK_DIR)/lib/obj_r3/theme.o \
               $(SDK_DIR)/lib/obj_r3/str.o \
               $(PXE_FT_R3_OBJS)

PXE_R0_OBJS := $(SDK_DIR)/lib/obj_r0/runtime_r0.o \
               $(SDK_DIR)/lib/obj_r0/gfx.o \
               $(SDK_DIR)/lib/obj_r0/file_dialog.o \
               $(SDK_DIR)/lib/obj_r0/str.o

APP_OBJS := $(patsubst %.c,$(OBJ_DIR)/%.o,$(APP_SRCS)) \
            $(patsubst %.cpp,$(OBJ_DIR)/%.o,$(filter %.cpp,$(APP_CXX_SRCS))) \
            $(patsubst %.cc,$(OBJ_DIR)/%.o,$(filter %.cc,$(APP_CXX_SRCS))) \
            $(patsubst %.asm,$(OBJ_DIR)/%.o,$(APP_ASM_SRCS))

ifeq ($(PXE_RUNTIME),posix)
# libc/build.sh reinstalls sdk/libc/include; wait for it before compiling any
# application/engine source so parallel clean builds never see a half-installed
# header tree.
$(APP_OBJS): | $(SDK_DIR)/lib/libpxec.a
endif

APP_ELF := $(OBJ_DIR)/$(APP_NAME).elf
APP_OUT ?= $(OUT_DIR)/$(APP_NAME).pxe

.PHONY: all clean sdk_libs sdk_posix_libs

all: $(APP_OUT)

sdk_libs: $(SDK_DIR)/crt/crt0_r3.o $(SDK_DIR)/crt/crt0_r0.o \
          $(SDK_DIR)/lib/libpxe_r3.a $(SDK_DIR)/lib/libpxe_r0.a

# Build the POSIX runtime libraries on demand (only invoked for posix apps).
sdk_posix_libs: $(SDK_DIR)/crt/crt0_r3_posix.o $(PXE_POSIX_LIBS)

$(SDK_DIR)/lib/libpxec.a: $(SDK_DIR)/libc/build.sh \
                          $(wildcard $(SDK_DIR)/libc/pxe/*.c $(SDK_DIR)/libc/pxe/*.h) \
                          $(SDK_DIR)/libpxe/pthread.c $(SDK_DIR)/libpxe/bsdsock.c \
                          $(SDK_DIR)/libpxe/runtime_r3.c $(SDK_DIR)/libpxe/thread.c \
                          $(SDK_DIR)/libpxe/gfx.c $(SDK_DIR)/libpxe/gfx_blit_sse2.c $(SDK_DIR)/libpxe/gfx_ttf.c \
                          $(SDK_DIR)/libpxe/file_dialog.c $(SDK_DIR)/libpxe/theme.c $(SDK_DIR)/libpxe/str.c \
                          $(SDK_DIR)/libc/picolibc/CMakeLists.txt
	@mkdir -p $(SDK_DIR)/lib
	CC="$(CC)" bash $(SDK_DIR)/libc/build.sh

MIMALLOC_DIR := $(SDK_DIR)/../apps/browser/third_party/mimalloc
MIMALLOC_SRCS := $(wildcard $(MIMALLOC_DIR)/src/*.c $(MIMALLOC_DIR)/src/*/*.c \
                            $(MIMALLOC_DIR)/src/prim/pxe/prim.c \
                            $(MIMALLOC_DIR)/include/*.h)
$(SDK_DIR)/lib/libmimalloc_pxe.a: $(SDK_DIR)/libc/mimalloc/build.sh \
                                  $(SDK_DIR)/libc/mimalloc/pxe_mimalloc.c \
                                  $(SDK_DIR)/include/pxe/mimalloc.h $(MIMALLOC_SRCS) \
                                  $(SDK_DIR)/lib/libpxec.a
	@mkdir -p $(SDK_DIR)/lib
	PXE_CC="$(CC)" AR="$(AR)" bash $(SDK_DIR)/libc/mimalloc/build.sh

$(SDK_DIR)/lib/libcxx.a $(SDK_DIR)/lib/libcxxabi.a &: $(SDK_DIR)/libcxx/build.sh \
                          $(wildcard $(SDK_DIR)/libcxx/pxe/*.cpp) \
                          $(SDK_DIR)/libcxx/include/__config_site \
                          $(SDK_DIR)/libcxx/llvm/libcxx/LICENSE.TXT \
                          $(SDK_DIR)/lib/libpxec.a
	@mkdir -p $(SDK_DIR)/lib
	CXX="$(CXX)" bash $(SDK_DIR)/libcxx/build.sh

SDL_PXE_SRCS := $(SDK_DIR)/libsdl_pxe/src/sdl_video.c \
                $(SDK_DIR)/libsdl_pxe/src/sdl_events.c \
                $(SDK_DIR)/libsdl_pxe/src/sdl_audio.c \
                $(SDK_DIR)/libsdl_pxe/src/sdl_sys.c
SDL_PXE_HDRS := $(wildcard $(SDK_DIR)/libsdl_pxe/include/SDL3/*.h $(SDK_DIR)/libsdl_pxe/src/*.h)
SDL_PXE_OBJS := $(patsubst $(SDK_DIR)/libsdl_pxe/src/%.c,$(SDK_DIR)/lib/obj_sdl/%.o,$(SDL_PXE_SRCS))

$(SDK_DIR)/lib/obj_sdl/%.o: $(SDK_DIR)/libsdl_pxe/src/%.c $(SDL_PXE_HDRS) $(PXE_HEADERS) | $(SDK_DIR)/lib/libpxec.a
	@mkdir -p $(dir $@)
	$(CC) $(PXE_POSIX_BASE_CFLAGS) -std=gnu11 -I$(SDK_DIR)/libsdl_pxe/include -c $< -o $@

$(SDK_DIR)/lib/libsdl_pxe.a: $(SDL_PXE_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(SDK_DIR)/crt/crt0_r3.o: $(SDK_DIR)/crt/crt0_r3.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 -o $@ $<

$(SDK_DIR)/crt/crt0_r3_posix.o: $(SDK_DIR)/crt/crt0_r3_posix.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 -o $@ $<

$(SDK_DIR)/crt/crt0_r0.o: $(SDK_DIR)/crt/crt0_r0.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 -o $@ $<

$(SDK_DIR)/lib/obj_r3/runtime_r3.o: $(SDK_DIR)/../include/neko_abi.h

PXE_FT_CFLAGS := $(PXE_R3_CFLAGS) -DFT2_BUILD_LIBRARY -DNEKO_FT_USER \
                 -I$(FT_DIR)/neko -I$(FT_DIR)/include \
                 -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -Wno-unused-variable

$(SDK_DIR)/lib/obj_r3/gfx_ttf.o: $(SDK_DIR)/libpxe/gfx_ttf.c $(PXE_HEADERS) \
                                 $(SDK_DIR)/../include/font_ttf_engine.h \
                                 $(SDK_DIR)/../include/font_gamma_lut.h \
                                 $(SDK_DIR)/../include/neko_abi.h
	@mkdir -p $(dir $@)
	$(CC) $(PXE_R3_CFLAGS) -I$(FT_DIR)/neko -I$(FT_DIR)/include -c $< -o $@

$(SDK_DIR)/lib/obj_r3/ft_base.o: $(FT_DIR)/src/base/ftbase.c
	@mkdir -p $(dir $@)
	$(CC) $(PXE_FT_CFLAGS) -c $< -o $@

$(SDK_DIR)/lib/obj_r3/ft_init.o: $(FT_DIR)/src/base/ftinit.c
	@mkdir -p $(dir $@)
	$(CC) $(PXE_FT_CFLAGS) -c $< -o $@

$(SDK_DIR)/lib/obj_r3/ft_bitmap.o: $(FT_DIR)/src/base/ftbitmap.c
	@mkdir -p $(dir $@)
	$(CC) $(PXE_FT_CFLAGS) -c $< -o $@

$(SDK_DIR)/lib/obj_r3/ft_truetype.o: $(FT_DIR)/src/truetype/truetype.c
	@mkdir -p $(dir $@)
	$(CC) $(PXE_FT_CFLAGS) -c $< -o $@

$(SDK_DIR)/lib/obj_r3/ft_sfnt.o: $(FT_DIR)/src/sfnt/sfnt.c
	@mkdir -p $(dir $@)
	$(CC) $(PXE_FT_CFLAGS) -c $< -o $@

$(SDK_DIR)/lib/obj_r3/ft_smooth.o: $(FT_DIR)/src/smooth/smooth.c
	@mkdir -p $(dir $@)
	$(CC) $(PXE_FT_CFLAGS) -c $< -o $@

$(SDK_DIR)/lib/obj_r3/ft_autofit.o: $(FT_DIR)/src/autofit/autofit.c
	@mkdir -p $(dir $@)
	$(CC) $(PXE_FT_CFLAGS) -c $< -o $@

$(SDK_DIR)/lib/obj_r3/ft_system.o: $(FT_DIR)/neko/ftsystem_neko.c
	@mkdir -p $(dir $@)
	$(CC) $(PXE_FT_CFLAGS) -c $< -o $@

$(SDK_DIR)/lib/obj_r3/ft_setjmp.o: $(FT_DIR)/neko/ft_setjmp_x64.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 -o $@ $<

$(SDK_DIR)/lib/obj_r3/%.o: $(SDK_DIR)/libpxe/%.c $(PXE_HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(PXE_R3_CFLAGS) -c $< -o $@

$(SDK_DIR)/lib/obj_r0/%.o: $(SDK_DIR)/libpxe/%.c $(PXE_HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(PXE_R0_CFLAGS) -c $< -o $@

$(SDK_DIR)/lib/libpxe_r3.a: $(PXE_R3_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(SDK_DIR)/lib/libpxe_r0.a: $(PXE_R0_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(OBJ_DIR)/%.o: %.c $(PXE_HEADERS) $(SDK_DIR)/pxe_app.mk
	@mkdir -p $(dir $@)
	$(CC) $(PXE_TARGET_CFLAGS) $(EXTRA_CFLAGS) -c $< -o $@

$(OBJ_DIR)/%.o: %.cpp $(PXE_HEADERS) $(SDK_DIR)/pxe_app.mk
	@mkdir -p $(dir $@)
	$(CXX) $(PXE_CXX_TARGET_FLAGS) $(EXTRA_CXXFLAGS) -c $< -o $@

$(OBJ_DIR)/%.o: %.cc $(PXE_HEADERS) $(SDK_DIR)/pxe_app.mk
	@mkdir -p $(dir $@)
	$(CXX) $(PXE_CXX_TARGET_FLAGS) $(EXTRA_CXXFLAGS) -c $< -o $@

$(OBJ_DIR)/%.o: %.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $(EXTRA_ASMFLAGS) -o $@ $<

ifeq ($(PXE_RUNTIME),posix)
APP_LINK_RSP := $(OBJ_DIR)/$(APP_NAME).link.rsp
$(APP_LINK_RSP): $(APP_OBJS) $(PXE_LIBS) $(SDK_DIR)/crt/pxe_pie.ld $(SDK_DIR)/pxe_app.mk
	@mkdir -p $(dir $@)
	$(file >$@,$(PXE_CRT0) $(APP_OBJS) $(PXE_LIBS))
	@if uname -s 2>/dev/null | grep -q '^MSYS'; then sed -i -E 's#(^| )/([A-Za-z])/#\1\2:/#g' $@; fi
$(APP_ELF): $(APP_LINK_RSP) $(APP_OBJS) $(PXE_CRT0) $(PXE_LIBS) $(SDK_DIR)/crt/pxe_pie.ld $(SDK_DIR)/pxe_app.mk
	@mkdir -p $(dir $@)
	$(LD) $(PXE_LDFLAGS) -o $@ @$(APP_LINK_RSP)
else
$(APP_ELF): $(PXE_CRT0) $(APP_OBJS) $(PXE_LIB) $(SDK_DIR)/crt/pxe_pie.ld $(SDK_DIR)/pxe_app.mk
	@mkdir -p $(dir $@)
	$(LD) $(PXE_LDFLAGS) -o $@ $(PXE_CRT0) $(APP_OBJS) $(PXE_LIB)
endif

$(APP_OUT): $(APP_PXI) $(APP_ELF) $(MKPXE)
	@mkdir -p $(dir $@)
	$(PYTHON3) $(MKPXE) --manifest $(APP_PXI) --elf $(APP_ELF) --output $@

clean:
	rm -rf $(OBJ_DIR) $(APP_OUT)
