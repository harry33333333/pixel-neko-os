#!/usr/bin/env python3
"""Neko Browse v3 - build-time JS runtime shim embedding/precompiler.

Reads apps/browser/js/runtime/manifest.txt and generates:

  apps/browser/js/runtime/neko_runtime_source.c   (default, used by the PXE build)
      The shim sources embedded as C strings (base.js, intl.js and the
      vendored fake-indexeddb bundle).  The browser evaluates these UTF-8
      sources at context creation; this is ~198 KB of C instead of ~3.9 MB
      of precompiled bytecode, which keeps browser.pxe under 8 MiB.  The
      table entries carry only manifest-relative file names, so regeneration
      is deterministic on every machine.

  apps/browser/js/runtime/neko_runtime_bytecode.{c,h}   (--bytecode)
      Optional QuickJS bytecode table for hosts that prefer JS_ReadObject.
      Requires a host QuickJS compiler (built automatically with --cc or
      supplied with --tool).  Bytecode is tied to the QuickJS version/flags.

Usage:
  python3 apps/browser/js/tools/precompile_runtime.py
  python3 apps/browser/js/tools/precompile_runtime.py --bytecode \
      --tool tests/browser/js/.build/neko_precompile
"""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
import zlib
from pathlib import Path


def c_escape(text: str) -> str:
    out = []
    for ch in text:
        o = ord(ch)
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        elif o < 32 or o == 127:
            out.append("\\%03o" % o)
        elif o > 126:
            # preserve UTF-8 bytes: emit as octal escapes (no absolute paths involved)
            for b in ch.encode("utf-8"):
                out.append("\\%03o" % b)
        else:
            out.append(ch)
    return "".join(out)


def read_manifest(manifest: Path):
    entries = []
    for raw in manifest.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(None, 1)
        if len(parts) != 2:
            continue
        name, rel = parts[0], parts[1].strip()
        src_path = (manifest.parent / rel)
        if not src_path.exists():
            print(f"precompile_runtime: skipping missing optional shim {name} ({rel})", file=sys.stderr)
            continue
        entries.append((name, rel, src_path.read_text(encoding="utf-8")))
    return entries


def generate_source(entries, out_path: Path):
    lines = []
    lines.append("/* Generated from runtime/manifest.txt by tools/precompile_runtime.py.")
    lines.append(" * DO NOT EDIT - edit the JS sources / manifest and re-run the tool.")
    lines.append(" * Sources are deflated to keep browser.pxe under the 8 MiB budget")
    lines.append(" * while still shipping base.js/intl.js/fake-indexeddb in the JS realm. */")
    lines.append('#include "neko_runtime_bytecode.h"')
    lines.append("")
    for i, (_name, _rel, src) in enumerate(entries):
        data = zlib.compress(src.encode("utf-8"), 9)
        lines.append(f"static const unsigned char neko_runtime_source_{i}[] = {{")
        for off in range(0, len(data), 16):
            row = ",".join(f"0x{b:02x}" for b in data[off:off + 16])
            lines.append(f"    {row},")
        lines.append("};")
        lines.append("")
    lines.append("const neko_runtime_script_t neko_runtime_scripts[] = {")
    for i, (name, rel, src) in enumerate(entries):
        lines.append(f'    {{ "{name}", "{rel}", 0, 0, 0, neko_runtime_source_{i}, '
                     f"(unsigned int)sizeof(neko_runtime_source_{i}), "
                     f"{len(src.encode('utf-8'))} }},")
    if not entries:
        lines.append('    { "", "", 0, 0, 0, 0, 0, 0 },')
    lines.append("};")
    lines.append(f"const size_t neko_runtime_scripts_count = {len(entries)};")
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"precompile_runtime: wrote {len(entries)} source shim(s) to {out_path}")


def generate_bytecode(root: Path, args, entries) -> int:
    tool = args.tool
    if tool is None:
        tool = args.build_dir / "neko_precompile"
        cc = args.cc or shutil.which("gcc") or shutil.which("cc") or shutil.which("clang")
        if not cc:
            print("precompile_runtime: no host C compiler found (pass --cc or --tool)", file=sys.stderr)
            return 1
        args.build_dir.mkdir(parents=True, exist_ok=True)
        here = Path(__file__).resolve().parent
        qjs = root / "apps/browser/third_party/quickjs"
        srcs = [here / "precompile_js.c", qjs / "quickjs.c", qjs / "libregexp.c",
                qjs / "libunicode.c", qjs / "dtoa.c"]
        cmd = [cc, "-O1", "-fno-strict-aliasing", "-I", str(qjs), "-o", str(tool)] + \
              [str(s) for s in srcs] + ["-lm"]
        print("precompile_runtime: building", tool.name, "...", file=sys.stderr)
        r = subprocess.run(cmd)
        if r.returncode != 0:
            print("precompile_runtime: failed to build helper", file=sys.stderr)
            return r.returncode
    out_c = args.out_dir / "neko_runtime_bytecode.c"
    out_h = args.out_dir / "neko_runtime_bytecode.h"
    r = subprocess.run([str(tool), str(args.manifest), str(out_c), str(out_h)])
    return r.returncode


def main(argv: list[str]) -> int:
    root = Path(__file__).resolve().parents[4]
    ap = argparse.ArgumentParser(description="Embed/precompile Neko JS runtime shims")
    ap.add_argument("--manifest", type=Path, default=root / "apps/browser/js/runtime/manifest.txt")
    ap.add_argument("--out-dir", type=Path, default=root / "apps/browser/js/runtime")
    ap.add_argument("--bytecode", action="store_true", help="also generate the QuickJS bytecode table")
    ap.add_argument("--tool", type=Path, default=None, help="prebuilt neko_precompile executable")
    ap.add_argument("--build-dir", type=Path, default=root / "tests/browser/js/.build")
    ap.add_argument("--cc", default=None, help="host C compiler for the bytecode helper")
    args = ap.parse_args(argv)

    entries = read_manifest(args.manifest)
    args.out_dir.mkdir(parents=True, exist_ok=True)
    generate_source(entries, args.out_dir / "neko_runtime_source.c")
    if args.bytecode:
        return generate_bytecode(root, args, entries)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
