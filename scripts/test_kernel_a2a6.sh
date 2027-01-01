#!/bin/bash
# Host tests for Phase A2/A3/A4/A6 kernel+SDK changes (no QEMU required).
set -u
export PATH="/c/msys64/usr/bin:$PATH"
cd "$(dirname "$0")/.." || exit 1
OUT="${TMPDIR:-/tmp}/neko-kernel-tests"
mkdir -p "$OUT"
RC=0

echo "== test_kernel_abi =="
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -I. scripts/test_kernel_abi.c -o "$OUT/test_kernel_abi.exe" &&
    "$OUT/test_kernel_abi.exe" || RC=1

echo "== test_dns_parse =="
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -Iinclude scripts/test_dns_parse.c \
    net/dns_parse.c -o "$OUT/test_dns_parse.exe" &&
    "$OUT/test_dns_parse.exe" || RC=1

echo "== test_wifi_ccmp =="
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -I. -Iscripts/wifi_test_stubs \
    -Iinclude -Inet -Inet/wifi -Iarch/x86_64 scripts/test_wifi_ccmp.c \
    -o "$OUT/test_wifi_ccmp.exe" &&
    "$OUT/test_wifi_ccmp.exe" || RC=1

echo "== test_ar9280_tx =="
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -I. -Iscripts/wifi_test_stubs \
    -Iinclude -Isdk/ddk/include scripts/test_ar9280_tx.c \
    -o "$OUT/test_ar9280_tx.exe" &&
    "$OUT/test_ar9280_tx.exe" || RC=1

echo "== test_time_logic =="
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -Iscripts/host_stubs -Iinclude \
    scripts/test_time_logic.c kernel/time/time.c -o "$OUT/test_time_logic.exe" &&
    "$OUT/test_time_logic.exe" || RC=1

echo "== test_mkpxe =="
python3 scripts/test_mkpxe.py || RC=1

echo "== test_vm_logic =="
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -Iscripts/host_stubs_vm -Iinclude \
    scripts/test_vm_logic.c kernel/mm/vm.c -o "$OUT/test_vm_logic.exe" &&
    "$OUT/test_vm_logic.exe" || RC=1

echo "== test_symtab =="
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -DNEKO_SYMTAB_HOST_TEST -Iinclude \
    scripts/test_symtab.c kernel/core/symtab.c -o "$OUT/test_symtab.exe" &&
    "$OUT/test_symtab.exe" || RC=1

echo "== test_blit_sse2 =="
gcc -std=gnu11 -O2 -msse2 -Wall -Wextra -Werror -Isdk/include \
    scripts/test_blit_sse2.c sdk/libpxe/gfx_blit_sse2.c -o "$OUT/test_blit_sse2.exe" &&
    "$OUT/test_blit_sse2.exe" || RC=1

echo "== test_fat32_lfn =="
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -Iinclude \
    scripts/test_fat32_lfn.c fs/fat.c -o "$OUT/test_fat32_lfn.exe" &&
    "$OUT/test_fat32_lfn.exe" || RC=1

exit $RC
