# Host tests for the PXE mimalloc integration (mimalloc 3.7.2 + <pxe/mimalloc.h>).
#
# Requirements: host gcc/g++ with pthreads (MSYS2 on Windows or Linux CI).
# Run from the repository root or via `make -C tests/mimalloc run`.
#
# The host builds do NOT define MI_MALLOC_OVERRIDE: on MSYS/Cygwin mimalloc
# deliberately leaves the Cygwin DLL allocator alone, and overriding malloc in
# an MSYS executable breaks the Cygwin startup before constructors run.  The
# PXE ELF link/override check lives in tests/mimalloc/pxe/.

CC      ?= gcc
CXX     ?= g++
ROOT    := ../..
SDK     := $(ROOT)/sdk
MI_DIR  := $(ROOT)/apps/browser/third_party/mimalloc
BUILD   ?= $(ROOT)/.build-tmp/mimalloc-tests

HOST_MI_CFLAGS := -O2 -g -DNDEBUG -DMI_STATIC_LIB -DMI_NO_CXX_NEW_HANDLER=1 \
                  -DMI_TLS_MODEL_PTHREADS=1 -DMI_USE_PTHREADS=1 -I$(MI_DIR)/include
HOST_PXE_MI_CFLAGS := $(HOST_MI_CFLAGS) -DMI_PXE=1 -DMI_HAS_UNISTDH=0 \
                      -DMI_NO_PTHREAD_ATFORK=1 -I$(SDK)/include
GLUE_CFLAGS := -O2 -g -Wall -Wextra -I$(SDK)/include -I$(MI_DIR)/include
TEST_CXXFLAGS := -std=gnu++17 -O2 -g -Wall -Wextra -pthread \
                 -I$(MI_DIR)/include -I$(SDK)/include

MI_SRC := $(MI_DIR)/src/static.c

.PHONY: all run clean pxe-lib

all: $(BUILD)/test_mimalloc_api $(BUILD)/test_mimalloc_pxe_sim

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/mimalloc_host.o: $(MI_SRC) | $(BUILD)
	$(CC) $(HOST_MI_CFLAGS) -c $< -o $@

$(BUILD)/mimalloc_pxe_host.o: $(MI_SRC) | $(BUILD)
	$(CC) $(HOST_PXE_MI_CFLAGS) -c $< -o $@

$(BUILD)/pxe_mimalloc.o: $(SDK)/libc/mimalloc/pxe_mimalloc.c | $(BUILD)
	$(CC) $(GLUE_CFLAGS) -c $< -o $@

$(BUILD)/pxe_sim_stubs.o: pxe_sim_stubs.c | $(BUILD)
	$(CC) -O2 -g -Wall -Wextra -I$(SDK)/include -c $< -o $@

$(BUILD)/test_mimalloc_api: test_mimalloc_api.cpp $(BUILD)/pxe_mimalloc.o $(BUILD)/mimalloc_host.o
	$(CXX) $(TEST_CXXFLAGS) $^ -o $@

$(BUILD)/test_mimalloc_pxe_sim: test_mimalloc_pxe_sim.cpp $(BUILD)/pxe_sim_stubs.o $(BUILD)/pxe_mimalloc.o $(BUILD)/mimalloc_pxe_host.o
	$(CXX) $(TEST_CXXFLAGS) $^ -o $@

run: all
	$(BUILD)/test_mimalloc_api
	MIMALLOC_MAX_VABITS=47 $(BUILD)/test_mimalloc_pxe_sim

# Build the real PXE static library (sdk/lib/libmimalloc_pxe.a).  Set PXE_CC/AR
# as for sdk/libc/build.sh (e.g. PXE_CC=clang.sh AR=ar on Windows/MSYS).
pxe-lib:
	bash $(SDK)/libc/mimalloc/build.sh

clean:
	rm -rf $(BUILD)
