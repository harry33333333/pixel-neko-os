#!/usr/bin/env python3
"""Build the Pixel Neko OS system fonts (Phase A5).

Outputs written to ``system/fonts/``:

  * NotoSansSC-Regular.ttf   Noto Sans SC wght=400, CJK subset (SIL OFL 1.1)
  * NotoSansSC-Bold.ttf      Noto Sans SC wght=700, CJK subset (SIL OFL 1.1)
  * NotoSans-Bold.ttf        Noto Sans Bold (Latin), upstream static, unmodified
  * NotoSansMono-Regular.ttf Noto Sans Mono Regular, upstream static, unmodified
  * NotoSansSC-OFL.txt       full SIL OFL 1.1 text for Noto Sans SC
  * NotoSansMono-OFL.txt     full SIL OFL 1.1 text for Noto Sans Mono
  * gb8105-chars.txt         the exact 8105-character input list (for audit)

The existing ``NotoSans-Regular.ttf`` / ``NotoSans-OFL.txt`` are left untouched.

Noto Sans SC is derived from the Google Fonts variable TTF
(``NotoSansSC[wght].ttf``, upstream version 2.004-H2).  We subset the
variable font first and then instantiate static wght=400 / wght=700
instances, which is much faster than instancing all 31,036 glyphs twice.

Character repertoire of the SC subsets:

  * all 8105 characters of the Table of General Standard Chinese
    Characters (《通用规范汉字表》, 2013) from a pinned commit;
  * all 7445 GB2312 characters (6763 hanzi + 682 symbols), derived with
    Python's built-in ``gb2312`` codec so no extra data file is needed;
  * printable ASCII U+0020..U+007E and Latin-1 U+00A0..U+00FF;
  * General Punctuation U+2000..U+206F;
  * CJK Symbols and Punctuation U+3000..U+303F;
  * Halfwidth and Fullwidth Forms U+FF00..U+FFEF;
  * a few extra common symbols (arrows, stars, units, currency).

All 8105 + 7445 characters are present in the upstream Noto Sans SC font.
The only requested code points that upstream lacks are 94 unassigned /
unencoded punctuation slots inside the blocks above (e.g. U+2000..U+200A
spaces, bidi controls).  fontTools also adds 2 recommended glyphs, so the
resulting cmap covers 9286 code points.

Requirements: Python 3.9+ and fontTools >= 4.48 (MIT), i.e.
``python -m pip install "fonttools>=4.48"``.  On Windows, the CI/dev
machine already has it in ``C:\\Python312\\python.exe``.

Usage:
  python scripts/subset_fonts.py                 # download (cached) + rebuild
  python scripts/subset_fonts.py --check         # verify committed outputs
  python scripts/subset_fonts.py --force         # ignore cache and rebuild
  python scripts/subset_fonts.py --cache-dir DIR --output-dir DIR

The downloads are pinned to exact upstream commits and SHA-256 hashes, so
the resulting files are reproducible (modulo fontTools serialization).
No network access is needed for ``--check``.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import shutil
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_OUT_DIR = REPO_ROOT / "system" / "fonts"
DEFAULT_CACHE_DIR = REPO_ROOT / "build" / "font-src"

# --- Pinned upstream sources -------------------------------------------------

GOOGLE_FONTS_SC_COMMIT = "a85815a42757630ce188fdad368c2dfc444d4773"
NOTO_FONTS_SANS_COMMIT = "c971829a87e7920f960e7277c3dafd9bedd3c601"
NOTO_FONTS_MONO_COMMIT = "326a408bd3657d082c9af9ebd63e9e1bed599d10"
GOOGLE_FONTS_MONO_COMMIT = "097bc1b8c04c3224087c2ae95f7a923859b778cf"
GSC_COMMIT = "441408987c2c334bc8399d7790283c0426a318d8"

GSC_URL = (
    "https://raw.githubusercontent.com/iDvel/"
    "The-Table-of-General-Standard-Chinese-Characters/"
    f"{GSC_COMMIT}/"
    "1-8105%E7%BA%AF%E6%B1%89%E5%AD%97%EF%BC%88%E6%8C%89%E9%A1%BA%E5%BA%8F%E6%8E%92%E5%88%97%EF%BC%89.txt"
)

# name -> (url, sha256, note)
SOURCES = {
    "NotoSansSC-VF.ttf": (
        "https://raw.githubusercontent.com/google/fonts/"
        f"{GOOGLE_FONTS_SC_COMMIT}/ofl/notosanssc/NotoSansSC%5Bwght%5D.ttf",
        "a3041811a78c361b1de50f953c805e0244951c21c5bd412f7232ef0d899af0da",
        "Noto Sans SC variable TTF 2.004-H2 (31,036 glyphs, wght 100..900)",
    ),
    "NotoSansSC-OFL.txt": (
        "https://raw.githubusercontent.com/google/fonts/"
        f"{GOOGLE_FONTS_SC_COMMIT}/ofl/notosanssc/OFL.txt",
        "1c05c68c34f9708415aada51f17e1b0092d2cea709bf4a94cd38114f9e73d7d9",
        "SIL OFL 1.1, Copyright 2014-2021 Adobe (Source Han Sans based)",
    ),
    "NotoSans-Bold.ttf": (
        "https://raw.githubusercontent.com/googlefonts/noto-fonts/"
        f"{NOTO_FONTS_SANS_COMMIT}/hinted/ttf/NotoSans/NotoSans-Bold.ttf",
        "c976e4b1b99edc88775377fcc21692ca4bfa46b6d6ca6522bfda505b28ff9d6a",
        "Noto Sans Bold, hinted static 2.008 (same upstream as NotoSans-Regular.ttf)",
    ),
    "NotoSansMono-Regular.ttf": (
        "https://raw.githubusercontent.com/googlefonts/noto-fonts/"
        f"{NOTO_FONTS_MONO_COMMIT}/hinted/ttf/NotoSansMono/NotoSansMono-Regular.ttf",
        "d9e2b23d19f8230be7146f409a52b1d23117e635e28f2e2892cf91b7382f325b",
        "Noto Sans Mono Regular, hinted static 2.007",
    ),
    "NotoSansMono-OFL.txt": (
        "https://raw.githubusercontent.com/google/fonts/"
        f"{GOOGLE_FONTS_MONO_COMMIT}/ofl/notosansmono/OFL.txt",
        "cee9892f9f0cc8fe882c9e9537ee6a89621d86ee7ceaf70b02e2b2b1c25c061a",
        "SIL OFL 1.1, Copyright 2022 The Noto Project Authors",
    ),
    "gb8105.txt": (
        GSC_URL,
        "d307c7ceddbbdffe3fc97c81d330ae46816f84eff1de7c9d435f6afe2d74f6f0",
        "通用规范汉字表 (2013) 8105 characters, one per line, in official order",
    ),
}

# Expected output hashes recorded from the reference build with fontTools 4.59.0.
# Differences are reported as warnings by --check (serialization can vary
# between fontTools versions); use --strict-hash to turn them into failures.
EXPECTED_OUTPUT_SHA256 = {
    "NotoSansSC-Regular.ttf": "fbf2c4d0ee5d9e7b26e5bdb6f72ba31d49070620e4c7b45f16f7fbca8d1fd158",
    "NotoSansSC-Bold.ttf": "0d473abfdbcda32fe328deef1a97c7b5932b901f59de891295becdcdad2327d1",
    "NotoSans-Bold.ttf": "c976e4b1b99edc88775377fcc21692ca4bfa46b6d6ca6522bfda505b28ff9d6a",
    "NotoSansMono-Regular.ttf": "d9e2b23d19f8230be7146f409a52b1d23117e635e28f2e2892cf91b7382f325b",
    "NotoSansSC-OFL.txt": "1c05c68c34f9708415aada51f17e1b0092d2cea709bf4a94cd38114f9e73d7d9",
    "NotoSansMono-OFL.txt": "cee9892f9f0cc8fe882c9e9537ee6a89621d86ee7ceaf70b02e2b2b1c25c061a",
    "gb8105-chars.txt": "d307c7ceddbbdffe3fc97c81d330ae46816f84eff1de7c9d435f6afe2d74f6f0",
}

PUNCTUATION_RANGES = (
    (0x0020, 0x007E),  # Basic Latin
    (0x00A0, 0x00FF),  # Latin-1 Supplement
    (0x2000, 0x206F),  # General Punctuation
    (0x3000, 0x303F),  # CJK Symbols and Punctuation
    (0xFF00, 0xFFEF),  # Halfwidth and Fullwidth Forms
)
EXTRA_SYMBOLS = "←↑→↓↔↕★☆℃№℡㎡㈱…—–·•¥€£©®™°±×÷≈≠≤≥∞√"

SC_INSTANCES = {
    "NotoSansSC-Regular.ttf": {"wght": 400, "family": "Noto Sans SC", "style": "Regular"},
    "NotoSansSC-Bold.ttf": {"wght": 700, "family": "Noto Sans SC", "style": "Bold"},
}


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def fetch_source(name: str, cache_dir: Path, force: bool = False) -> Path:
    """Download a pinned source into the cache (or reuse a verified copy)."""
    url, expected, note = SOURCES[name]
    dest = cache_dir / name
    if dest.is_file() and not force:
        actual = sha256_file(dest)
        if actual == expected:
            return dest
        print(f"[fonts] cache hash mismatch for {name}; re-downloading")
    cache_dir.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_suffix(dest.suffix + ".part")
    last_error: Exception | None = None
    for attempt in range(1, 4):
        try:
            req = urllib.request.Request(
                url, headers={"User-Agent": "pixel-neko-os-subset-fonts/1.0"}
            )
            with urllib.request.urlopen(req, timeout=180) as resp:
                data = resp.read()
            actual = sha256_bytes(data)
            if actual != expected:
                raise RuntimeError(
                    f"sha256 mismatch for {name}: expected {expected}, got {actual}"
                )
            tmp.write_bytes(data)
            tmp.replace(dest)
            print(f"[fonts] fetched {name} ({len(data)} bytes, {note})")
            return dest
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            last_error = exc
            print(f"[fonts] download attempt {attempt} for {name} failed: {exc}")
            time.sleep(2 * attempt)
    raise RuntimeError(
        f"cannot download {name} from {url} ({last_error}). "
        "Download it manually into the cache directory "
        f"({cache_dir}) with the exact name; expected sha256 {expected}."
    )


def load_charset(cache_dir: Path) -> tuple[set[str], dict[str, int]]:
    """Return the requested character set and statistics."""
    raw = fetch_source("gb8105.txt", cache_dir).read_text(encoding="utf-8-sig")
    gsc = [ch for ch in raw if not ch.isspace()]
    if len(gsc) != 8105 or len(set(gsc)) != 8105:
        raise RuntimeError(
            f"通用规范汉字表 list must contain 8105 unique characters, got "
            f"{len(gsc)} ({len(set(gsc))} unique)"
        )
    gb2312: set[str] = set()
    for hi in range(0xA1, 0xF8):
        for lo in range(0xA1, 0xFF):
            try:
                gb2312.add(bytes([hi, lo]).decode("gb2312"))
            except UnicodeDecodeError:
                continue
    if len(gb2312) != 7445:
        raise RuntimeError(f"GB2312 derivation returned {len(gb2312)} chars, expected 7445")

    chars = set(gsc) | gb2312 | set(EXTRA_SYMBOLS)
    for lo, hi in PUNCTUATION_RANGES:
        chars.update(chr(cp) for cp in range(lo, hi + 1))
    stats = {
        "requested": len(chars),
        "gsc_8105": len(set(gsc)),
        "gb2312": len(gb2312),
        "hanzi_in_request": sum(1 for ch in chars if 0x4E00 <= ord(ch) <= 0x9FFF),
    }
    return chars, stats


def _require_fonttools():
    try:
        import fontTools
        from fontTools import subset  # noqa: F401
        from fontTools.varLib.instancer import instantiateVariableFont  # noqa: F401
    except ImportError as exc:  # pragma: no cover - environment dependent
        raise SystemExit(
            "fontTools is required: python -m pip install 'fonttools>=4.48' "
            f"({exc})"
        ) from exc
    version = tuple(int(x) for x in fontTools.version.split(".")[:2])
    if version < (4, 48):
        raise SystemExit(
            f"fontTools >= 4.48 is required for updateFontNames support, found {fontTools.version}"
        )
    return fontTools


def build_noto_sans_sc(
    cache_dir: Path, out_dir: Path, force: bool
) -> list[dict]:
    """Subset the variable Noto Sans SC and emit static Regular/Bold TTFs."""
    _require_fonttools()
    from fontTools import subset
    from fontTools.ttLib import TTFont
    from fontTools.varLib.instancer import instantiateVariableFont

    chars, stats = load_charset(cache_dir)
    vf_path = fetch_source("NotoSansSC-VF.ttf", cache_dir, force=force)
    t0 = time.time()
    font = TTFont(str(vf_path))
    options = subset.Options()
    options.layout_features = ["*"]  # keep GSUB/GPOS alternates for punctuation
    options.name_IDs = ["*"]
    options.name_languages = ["*"]
    options.notdef_outline = True
    subsetter = subset.Subsetter(options=options)
    subsetter.populate(text="".join(sorted(chars)))
    subsetter.subset(font)
    retained_glyphs = len(font.getGlyphOrder())
    cmap = font.getBestCmap() or {}
    missing = sorted(ch for ch in chars if ord(ch) not in cmap)
    requested = stats["requested"]
    if len(missing) > 94:
        raise RuntimeError(
            f"unexpected missing glyphs after subset: {len(missing)} (expected <= 94)"
        )
    print(
        f"[fonts] subset Noto Sans SC: {requested} chars requested, "
        f"{len(cmap)} mapped, {len(missing)} unencoded block slots missing, "
        f"{retained_glyphs} glyphs retained ({time.time() - t0:.1f}s)"
    )

    reports = []
    for filename, instance in SC_INSTANCES.items():
        dest = out_dir / filename
        tmp = dest.with_suffix(".tmp.ttf")
        t1 = time.time()
        static = instantiateVariableFont(
            font,
            {"wght": instance["wght"]},
            inplace=False,
            updateFontNames=True,
        )
        static.save(str(tmp))
        static.close()
        tmp.replace(dest)
        report = inspect_font(dest)
        if report["weight"] != instance["wght"]:
            raise RuntimeError(f"{filename}: weight {report['weight']} != {instance['wght']}")
        if report["family"] != instance["family"] or report["style"] != instance["style"]:
            raise RuntimeError(
                f"{filename}: unexpected name {report['family']}/{report['style']}"
            )
        if report["cmap"] != len(cmap):
            raise RuntimeError(f"{filename}: cmap changed while instancing")
        report.update(
            {
                "requested": requested,
                "missing": len(missing),
                "source": "NotoSansSC-VF.ttf (wght=%d)" % instance["wght"],
                "build_seconds": round(time.time() - t1, 1),
            }
        )
        reports.append(report)
    font.close()
    return reports


def inspect_font(path: Path) -> dict:
    """Load a TTF with fontTools and return validated basic properties."""
    from fontTools.ttLib import TTFont

    font = TTFont(str(path), lazy=False)
    try:
        names = {}
        for record in font["name"].names:
            if record.nameID in (1, 2, 4, 6, 16, 17):
                try:
                    names.setdefault(record.nameID, record.toUnicode())
                except UnicodeDecodeError:
                    continue
        cmap = font.getBestCmap() or {}
        # Touch the glyf table so every glyph's outlines are parsed.
        glyf = font["glyf"]
        _ = len(glyf.keys())
        # Re-serialize into memory to make sure all tables compile.
        font.save(io.BytesIO())
        return {
            "file": path.name,
            "bytes": path.stat().st_size,
            "sha256": sha256_file(path),
            "family": names.get(1, ""),
            "style": names.get(2, ""),
            "full_name": names.get(4, ""),
            "postscript_name": names.get(6, ""),
            "weight": font["OS/2"].usWeightClass,
            "glyphs": font["maxp"].numGlyphs,
            "cmap": len(cmap),
        }
    finally:
        font.close()


def copy_static_assets(cache_dir: Path, out_dir: Path, force: bool) -> list[dict]:
    reports = []
    for src_name, dest_name in (
        ("NotoSans-Bold.ttf", "NotoSans-Bold.ttf"),
        ("NotoSansMono-Regular.ttf", "NotoSansMono-Regular.ttf"),
    ):
        src = fetch_source(src_name, cache_dir, force=force)
        dest = out_dir / dest_name
        shutil.copyfile(src, dest)
        report = inspect_font(dest)
        reports.append(report)
    for src_name, dest_name in (
        ("NotoSansSC-OFL.txt", "NotoSansSC-OFL.txt"),
        ("NotoSansMono-OFL.txt", "NotoSansMono-OFL.txt"),
    ):
        src = fetch_source(src_name, cache_dir, force=force)
        shutil.copyfile(src, out_dir / dest_name)
    # The 8105 list is kept next to the fonts so an offline audit can verify
    # which characters were included without downloading anything.
    shutil.copyfile(fetch_source("gb8105.txt", cache_dir, force=force), out_dir / "gb8105-chars.txt")
    return reports


def check_outputs(out_dir: Path, cache_dir: Path, strict_hash: bool) -> int:
    """Verify committed fonts/licenses. Returns process exit code."""
    failures: list[str] = []
    warnings: list[str] = []
    gsc_file = out_dir / "gb8105-chars.txt"
    if gsc_file.is_file():
        gsc_text = gsc_file.read_text(encoding="utf-8-sig")
        gsc = [ch for ch in gsc_text if not ch.isspace()]
        if len(gsc) != 8105 or len(set(gsc)) != 8105:
            failures.append("gb8105-chars.txt does not contain 8105 unique characters")
    else:
        failures.append("gb8105-chars.txt is missing")
        gsc = []

    gb2312: set[str] = set()
    for hi in range(0xA1, 0xF8):
        for lo in range(0xA1, 0xFF):
            try:
                gb2312.add(bytes([hi, lo]).decode("gb2312"))
            except UnicodeDecodeError:
                continue

    expected_files = [
        "NotoSans-Regular.ttf",
        "NotoSans-OFL.txt",
        "NotoSans-Bold.ttf",
        "NotoSansSC-Regular.ttf",
        "NotoSansSC-Bold.ttf",
        "NotoSansSC-OFL.txt",
        "NotoSansMono-Regular.ttf",
        "NotoSansMono-OFL.txt",
        "gb8105-chars.txt",
    ]
    for name in expected_files:
        path = out_dir / name
        if not path.is_file() or path.stat().st_size == 0:
            failures.append(f"missing or empty: {name}")
            continue
        expected_hash = EXPECTED_OUTPUT_SHA256.get(name, "")
        if expected_hash:
            actual = sha256_file(path)
            if actual != expected_hash:
                message = (
                    f"{name}: sha256 {actual} differs from recorded {expected_hash} "
                    "(fontTools version difference?)"
                )
                (failures if strict_hash else warnings).append(message)

    for name, spec in SC_INSTANCES.items():
        path = out_dir / name
        if not path.is_file():
            continue
        try:
            report = inspect_font(path)
        except Exception as exc:  # noqa: BLE001 - report any parse failure
            failures.append(f"{name}: fontTools cannot load: {exc}")
            continue
        if report["family"] != spec["family"] or report["style"] != spec["style"]:
            failures.append(
                f"{name}: name table is {report['family']}/{report['style']}, "
                f"expected {spec['family']}/{spec['style']}"
            )
        if report["weight"] != spec["wght"]:
            failures.append(f"{name}: OS/2 weight {report['weight']} != {spec['wght']}")
        from fontTools.ttLib import TTFont

        font = TTFont(str(path))
        try:
            cmap = font.getBestCmap() or {}
            miss_gsc = [ch for ch in gsc if ord(ch) not in cmap]
            miss_gb = [ch for ch in gb2312 if ord(ch) not in cmap]
            if miss_gsc:
                failures.append(f"{name}: missing {len(miss_gsc)} 通用规范汉字表 chars")
            if miss_gb:
                failures.append(f"{name}: missing {len(miss_gb)} GB2312 chars")
            expected_cmap = 9286
            if len(cmap) != expected_cmap:
                warnings.append(
                    f"{name}: cmap has {len(cmap)} code points (recorded {expected_cmap})"
                )
            print(
                f"[check] {name}: {report['bytes']} bytes, glyphs={report['glyphs']}, "
                f"cmap={len(cmap)}, weight={report['weight']}, "
                f"sha256={report['sha256']}"
            )
        finally:
            font.close()
    for name in ("NotoSans-Bold.ttf", "NotoSansMono-Regular.ttf"):
        path = out_dir / name
        if path.is_file():
            try:
                report = inspect_font(path)
                print(
                    f"[check] {name}: {report['bytes']} bytes, glyphs={report['glyphs']}, "
                    f"weight={report['weight']}, sha256={report['sha256']}"
                )
            except Exception as exc:  # noqa: BLE001
                failures.append(f"{name}: fontTools cannot load: {exc}")

    for warning in warnings:
        print(f"[check] WARNING: {warning}", file=sys.stderr)
    for failure in failures:
        print(f"[check] FAIL: {failure}", file=sys.stderr)
    if failures:
        print(f"[check] {len(failures)} failure(s)", file=sys.stderr)
        return 1
    print("[check] OK: all font assets and OFL texts are present and loadable")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build or verify the Pixel Neko OS Noto font subsets."
    )
    parser.add_argument("--check", action="store_true", help="verify existing outputs only")
    parser.add_argument("--strict-hash", action="store_true", help="treat recorded hash mismatches as errors")
    parser.add_argument("--force", action="store_true", help="re-download sources and rebuild")
    parser.add_argument("--output-dir", type=Path, default=DEFAULT_OUT_DIR)
    parser.add_argument("--cache-dir", type=Path, default=DEFAULT_CACHE_DIR)
    args = parser.parse_args(argv)

    out_dir = args.output_dir.resolve()
    cache_dir = args.cache_dir.resolve()
    if args.check:
        return check_outputs(out_dir, cache_dir, args.strict_hash)

    out_dir.mkdir(parents=True, exist_ok=True)
    reports = []
    reports.extend(build_noto_sans_sc(cache_dir, out_dir, args.force))
    reports.extend(copy_static_assets(cache_dir, out_dir, args.force))
    for report in reports:
        print(
            f"[fonts] {report['file']}: {report['bytes']} bytes, "
            f"{report['glyphs']} glyphs, {report['cmap']} cmap entries, "
            f"weight={report['weight']}, {report['family']} {report['style']}, "
            f"sha256={report['sha256']}"
        )
    print(
        f"[fonts] wrote {len(reports)} TrueType fonts and OFL texts to {out_dir}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
