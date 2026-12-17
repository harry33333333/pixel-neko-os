#!/usr/bin/env python3
"""Host test for sdk/tools/mkpxe.py: .pxi heap_max parsing + header layout."""
import importlib.util
import os
import struct
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location("mkpxe", os.path.join(ROOT, "sdk", "tools", "mkpxe.py"))
mkpxe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mkpxe)

failures = 0


def check(cond, what):
    global failures
    if not cond:
        print("FAIL:", what)
        failures += 1


def write_pxi(text):
    fd, path = tempfile.mkstemp(suffix=".pxi")
    with os.fdopen(fd, "w", encoding="utf-8") as f:
        f.write(text)
    return path


BASE = "[app]\nname = t\ntitle = Test\nring = 3\nsubsystem = GUI\n"

# Defaults: legacy manifests (no heap_max) get 1 GiB.
p = write_pxi(BASE)
app, _ = mkpxe.parse_pxi(p)
os.unlink(p)
check(app["heap_max"] == 1024 * 1024 * 1024, "default heap_max is 1 GiB")
check(mkpxe.PXE_MAX_FILE_BYTES == 256 * 1024 * 1024, "PXE_MAX_FILE_BYTES is 256 MiB")
check(mkpxe.parse_size("4G") == 4 * 1024 ** 3, "parse_size 4G")
check(mkpxe.parse_size("4GB") == 4 * 1024 ** 3, "parse_size 4GB")
check(mkpxe.parse_size("256K") == 256 * 1024, "parse_size 256K")

# Browser manifest with heap_max = 4G.
p = write_pxi(BASE + "heap_max = 4G\n")
app4, _ = mkpxe.parse_pxi(p)
os.unlink(p)
check(app4["heap_max"] == 4 * 1024 ** 3, "heap_max parsed as 4 GiB")

# Out-of-range values are rejected.
for bad in ("heap_max = 8G\n", "heap_max = 0\n", "heap_max = 512K\n"):
    p = write_pxi(BASE + bad)
    try:
        mkpxe.parse_pxi(p)
        check(False, "rejected: " + bad.strip())
    except ValueError:
        pass
    finally:
        os.unlink(p)

# heap_init_size > heap_max is rejected.
p = write_pxi(BASE + "heap_max = 1M\nheap_init_size = 2M\n")
try:
    mkpxe.parse_pxi(p)
    check(False, "heap_init_size > heap_max rejected")
except ValueError:
    pass
finally:
    os.unlink(p)

# Header layout: 128 bytes, heap_max at 0x78 (little endian), legacy fields intact.
hdr = mkpxe.pack_header(app4, 4096, 0x11223344)
check(len(hdr) == 128, "header size 128")
check(hdr[0x00:0x04] == mkpxe.PXE_MAGIC, "magic offset")
check(struct.unpack_from("<I", hdr, 0x0C)[0] == 128, "header_size field")
check(struct.unpack_from("<I", hdr, 0x24)[0] == app4["heap_init_size"], "heap_init_size offset")
check(struct.unpack_from("<I", hdr, 0x30)[0] == 0x11223344, "crc32 offset")
check(hdr[0x34:0x34 + 1] == b"t", "app_name offset")
check(struct.unpack_from("<Q", hdr, 0x78)[0] == 4 * 1024 ** 3, "heap_max at 0x78")
check(hdr[0x64:0x78] == b"\x00" * 20, "reserved[20] zeroed")
check(struct.unpack_from("<Q", hdr, 0x78)[0] == 4 * 1024 ** 3, "heap_max little endian uint64")
# Legacy default header still encodes 1 GiB.
hdr_default = mkpxe.pack_header(app, 1, 0)
check(struct.unpack_from("<Q", hdr_default, 0x78)[0] == 1024 ** 3, "legacy default 1 GiB in header")

if failures:
    print(f"test_mkpxe: {failures} failure(s)")
    sys.exit(1)
print("test_mkpxe: OK")
