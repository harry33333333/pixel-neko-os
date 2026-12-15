# PXE_RUNTIME=posix mimalloc smoke test.
#
# Build from this directory (or `make -C tests/mimalloc/pxe`):
#   make CC=clang.sh CXX=clangxx.sh LD=ld.sh AR=ar.sh
# on Windows/MSYS with /c/temp/dsh-tools in PATH (same setup as sdk/libc/README.md),
# or plain `make` on Linux with clang/lld installed.
#
# This Makefile emulates the proposed PXE_ALLOC=mimalloc hook by prepending
# libmimalloc_pxe.a to PXE_LIBS after including sdk/pxe_app.mk; sdk/pxe_app.mk
# itself is owned by the lead and is not modified here.

APP_NAME := mimalloc_smoke
APP_CXX_SRCS := mimalloc_smoke.cpp
APP_PXI := mimalloc_smoke.pxi
PXE_RING := 3
PXE_RUNTIME := posix
SDK_DIR ?= ../../../sdk
MIMALLOC_DIR ?= $(SDK_DIR)/../apps/browser/third_party/mimalloc
EXTRA_CXXFLAGS := -I$(MIMALLOC_DIR)/include
CXX ?= g++
include $(SDK_DIR)/pxe_app.mk

MIMALLOC_LIB := $(SDK_DIR)/lib/libmimalloc_pxe.a
PXE_LIBS := $(MIMALLOC_LIB) $(PXE_LIBS)
$(APP_ELF): $(MIMALLOC_LIB)

$(MIMALLOC_LIB):
	PXE_CC="$(CC)" AR="$(AR)" bash $(SDK_DIR)/libc/mimalloc/build.sh
