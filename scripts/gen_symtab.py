#!/usr/bin/env python3
"""Generate compact binary KERNEL.SYM symbol table from an ELF64 kernel image.

Format (little-endian, packed):
    struct neko_symtab_hdr_t {
        uint32_t magic;       // 'NKSY' = 0x59534B4E
        uint16_t version;     // 1
        uint16_t flags;       // 0
        uint32_t entry_count; // sorted ascending by addr
        uint32_t strtab_size; // NUL-terminated ASCII strings
    };
    struct neko_symtab_entry_t {
        uint64_t addr;
        uint32_t name_off;
        uint32_t size;
    };
    char strtab[strtab_size];
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

SYMTAB_MAGIC = 0x59534B4E  # 'NKSY'
SYMTAB_VERSION = 1

SHT_SYMTAB = 2
SHF_EXECINSTR = 0x4
STT_FUNC = 2
STT_NOTYPE = 0
STB_GLOBAL = 1
STB_WEAK = 2
SHN_UNDEF = 0
SHN_LORESERVE = 0xFF00


def extract_elf64_symbols(elf_bytes: bytes) -> list[tuple[int, int, int, str]]:
    """Return list of (addr, size, priority, name) for defined code symbols."""
    if len(elf_bytes) < 64 or elf_bytes[:4] != b"\x7fELF":
        raise ValueError("input is not an ELF file")
    if elf_bytes[4] != 2 or elf_bytes[5] != 1:
        raise ValueError("input is not 64-bit little-endian ELF")

    e_shoff, = struct.unpack_from("<Q", elf_bytes, 40)
    e_shentsize, e_shnum = struct.unpack_from("<HH", elf_bytes, 58)
    if e_shoff == 0 or e_shnum == 0 or e_shentsize < 64:
        raise ValueError("ELF has no section header table")

    sections = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        if off + 64 > len(elf_bytes):
            raise ValueError(f"section header {i} out of bounds")
        sh = struct.unpack_from("<IIQQQQIIQQ", elf_bytes, off)
        # (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link, sh_info, sh_addralign, sh_entsize)
        sections.append(sh)

    symtab_sh = None
    for sh in sections:
        if sh[1] == SHT_SYMTAB:
            symtab_sh = sh
            break
    if symtab_sh is None:
        raise ValueError("ELF has no SHT_SYMTAB section (was it stripped?)")

    sh_offset, sh_size, sh_link, sh_entsize = symtab_sh[4], symtab_sh[5], symtab_sh[6], symtab_sh[9]
    if sh_entsize < 24 or sh_link >= len(sections):
        raise ValueError("invalid SHT_SYMTAB metadata")

    str_sh = sections[sh_link]
    strtab = elf_bytes[str_sh[4]: str_sh[4] + str_sh[5]]

    sym_count = sh_size // sh_entsize
    raw_syms: list[tuple[int, int, int, str]] = []

    for idx in range(sym_count):
        off = sh_offset + idx * sh_entsize
        st_name, st_info, _st_other, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", elf_bytes, off)
        if st_shndx == SHN_UNDEF or st_shndx >= SHN_LORESERVE or st_shndx >= len(sections):
            continue
        sec_flags = sections[st_shndx][2]
        if not (sec_flags & SHF_EXECINSTR):
            continue
        if st_value < 0xFFFFFFFF80000000:
            continue
        sym_type = st_info & 0xF
        sym_bind = st_info >> 4
        if sym_type not in (STT_FUNC, STT_NOTYPE):
            continue
        if st_name == 0 or st_name >= len(strtab):
            continue
        end = strtab.find(b"\x00", st_name)
        if end < 0:
            end = len(strtab)
        name = strtab[st_name:end].decode("ascii", errors="replace").strip()
        if not name or name.startswith(".") or name.startswith("$"):
            continue
        # Prefer global/weak FUNC symbols over local NOTYPE labels at the same address.
        prio = 0
        if sym_type == STT_FUNC:
            prio += 4
        if sym_bind == STB_GLOBAL:
            prio += 2
        elif sym_bind == STB_WEAK:
            prio += 1
        raw_syms.append((st_value, st_size, prio, name))

    # Deduplicate by address, keeping the highest priority / longest-sized / shortest-named symbol.
    by_addr: dict[int, tuple[int, int, str]] = {}
    for addr, size, prio, name in raw_syms:
        prev = by_addr.get(addr)
        if prev is None:
            by_addr[addr] = (size, prio, name)
        else:
            prev_size, prev_prio, prev_name = prev
            if (prio, size, -len(name)) > (prev_prio, prev_size, -len(prev_name)):
                by_addr[addr] = (size, prio, name)

    sorted_addrs = sorted(by_addr.keys())
    result: list[tuple[int, int, int, str]] = []
    for i, addr in enumerate(sorted_addrs):
        size, prio, name = by_addr[addr]
        if size == 0 and i + 1 < len(sorted_addrs):
            gap = sorted_addrs[i + 1] - addr
            if 0 < gap <= 0x10000:
                size = gap
        if size > 0xFFFFFFFF:
            size = 0xFFFFFFFF
        result.append((addr, size, prio, name))
    return result


def build_symtab_blob(symbols: list[tuple[int, int, int, str]]) -> bytes:
    str_chunks = bytearray(b"\x00")
    entries = bytearray()
    for addr, size, _prio, name in symbols:
        name_bytes = name.encode("ascii", errors="replace")
        if len(name_bytes) > 120:
            name_bytes = name_bytes[:120]
        name_off = len(str_chunks)
        str_chunks.extend(name_bytes)
        str_chunks.append(0)
        entries.extend(struct.pack("<QII", addr, name_off, size))

    hdr = struct.pack(
        "<IHHII",
        SYMTAB_MAGIC,
        SYMTAB_VERSION,
        0,
        len(symbols),
        len(str_chunks),
    )
    return hdr + bytes(entries) + bytes(str_chunks)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Generate KERNEL.SYM from ELF64 kernel image.")
    parser.add_argument("elf", type=Path, help="Input ELF64 file (e.g. bin/kernel.elf)")
    parser.add_argument("output", type=Path, help="Output symbol table file (e.g. bin/KERNEL.SYM)")
    args = parser.parse_args(argv)

    elf_bytes = args.elf.read_bytes()
    symbols = extract_elf64_symbols(elf_bytes)
    blob = build_symtab_blob(symbols)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(blob)
    print(f"[SYM ] Generated {args.output}: {len(symbols)} symbols, {len(blob)} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

