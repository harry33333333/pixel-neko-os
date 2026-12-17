#!/usr/bin/env python3
"""Compliance scanner for Pixel Neko OS third-party components (Phase H).

The project policy is:

  * no GPL / LGPL / AGPL / MPL / SSPL / CC-BY-SA / EUPL code in the tree;
  * permissive licenses (MIT, BSD-2/3-Clause, Apache-2.0, ISC, zlib, curl,
    0BSD, CC0, Unlicense), SIL OFL 1.1 fonts, Apache-2.0 WITH
    LLVM-exception and the FreeType License (FTL) are allowed.  FTL is an
    explicitly approved exception (2026-12-15): it covers only plutovg's
    optional FreeType-derived files source/plutovg-ft-*.{c,h} and
    source/FTL.TXT, which the lead decided to keep vendored.  FTL is
    permissive and non-copyleft; it is not GPL/LGPL/MPL;
  * every vendored component must have a row in docs/THIRD_PARTY_NOTICES.md whose
    path exists, and every component directory must be covered by a row;
  * every license text in system/licenses/ must be registered in
    system/licenses/MANIFEST.tsv with a permissive SPDX identifier.

What is scanned
---------------
All text files under:

  apps/*/third_party/**          (browser, player, ... vendored libraries)
  sdk/libc/**  sdk/libcxx/**     (picolibc, libc++/libc++abi/libunwind)
  drivers/acpi/uacpi/**
  apps/cpuz/libcpuid/**
  system/licenses/**  system/fonts/**

Binary files (fonts, images, archives, object files, ...) are skipped.

How the scan works
------------------
  * SPDX-License-Identifier expressions are parsed with SPDX semantics.  An
    ``OR`` expression is acceptable if the project documents that it selects
    the permissive option.  The only such case today is Mbed TLS:
    ``Apache-2.0 OR GPL-2.0-or-later``; docs/THIRD_PARTY_NOTICES.md records that
    only Apache-2.0 is used and the vendored mbedtls/LICENSE is Apache-2.0
    only.  Bare GPL or AND-combinations that require GPL are violations.
  * License-name keywords (GPL, LGPL, AGPL, MPL, SSPL, CC-BY-SA, EUPL, and the
    full license names) are rejected in every other line.  ``IMPLIED`` etc.
    do not match because the short tokens use word boundaries.
  * A small, explicit allowlist covers license/attribution documents that
    mention copyleft only to describe upstream files that were removed from
    the vendored tree (picolibc's Debian copyright index and its README).
    Each entry needs a reason in ALLOWLIST below.
  * docs/THIRD_PARTY_NOTICES.md is parsed as Markdown tables.  Paths in the first
    column (in backticks, with ``{a,b}`` and glob support) must exist, and
    every discovered component directory plus every font TTF must be covered.

Usage:
  python scripts/license_scan.py            # full scan, exit 1 on findings
  python scripts/license_scan.py --verbose  # also list roots and exceptions

CI integration (suggested):
  python scripts/license_scan.py

Exit codes: 0 = clean, 1 = compliance findings, 2 = usage/setup error.
"""

from __future__ import annotations

import argparse
import fnmatch
import glob
import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
THIRD_PARTY_FILE = "docs/THIRD_PARTY_NOTICES.md"
LICENSE_MANIFEST = "system/licenses/MANIFEST.tsv"

# Short tokens are matched case-insensitively with word boundaries so that
# ordinary words such as IMPLIED never match MPL.  Longer phrases catch the
# full license names used in headers.
DENY_TOKEN = re.compile(
    r"\b(?:A?L?GPL|MPL|SSPL|CC-BY-SA|EUPL)\b", re.IGNORECASE
)
KEYWORD = re.compile(
    r"\b(?:GPL|LGPL|AGPL|MPL|SSPL|CC-BY-SA|EUPL)\b"
    r"|GNU (?:Lesser |Library |Affero )?General Public License"
    r"|Mozilla Public License"
    r"|Server Side Public License"
    r"|Creative Commons Attribution-ShareAlike",
    re.IGNORECASE,
)
SPDX_RE = re.compile(r"SPDX-License-Identifier\s*:\s*([^\n\r*]+)")
SPDX_TOKEN_RE = re.compile(r"\(|\)|[^\s()]+")
DENY_FILENAME = re.compile(
    r"(^|[^A-Za-z])(A?L?GPL|MPL|SSPL|CC-BY-SA)([^A-Za-z]|$)", re.IGNORECASE
)

SKIP_EXTENSIONS = {
    ".ttf", ".otf", ".woff", ".woff2", ".ttc", ".pfb", ".pfa",
    ".png", ".jpg", ".jpeg", ".gif", ".webp", ".ico", ".bmp", ".svgz",
    ".pdf", ".ps", ".a", ".o", ".obj", ".so", ".dylib", ".dll", ".exe",
    ".zip", ".gz", ".tgz", ".bz2", ".xz", ".7z", ".tar", ".pyc", ".pyo",
    ".class", ".wasm", ".mp3", ".mp4", ".ogg", ".wav", ".bin", ".fnt",
    ".pny", ".pem", ".der", ".crt", ".p12", ".db", ".sqlite", ".dat",
    ".iso", ".img", ".efi", ".sys", ".raw",
}
SKIP_DIRS = {"__pycache__", "node_modules", ".git", ".svn", ".hg"}

# Documented cases where the project relies on SPDX "OR" to select a
# permissive license.  Keep this list as small as possible.
DUAL_LICENSE_SELECTION = {
    "apps/browser/third_party/mbedtls/": (
        "Mbed TLS 3.6.8 is dual-licensed upstream "
        "(Apache-2.0 OR GPL-2.0-or-later); Pixel Neko OS selects "
        "Apache-2.0 only.  apps/browser/third_party/mbedtls/LICENSE "
        "contains the Apache-2.0 text only; see docs/THIRD_PARTY_NOTICES.md 1.1."
    ),
}

# Files that legitimately mention copyleft licenses.  They are attribution /
# audit documents, not source files; the forbidden upstream files they
# describe are not present in the tree.
ALLOWLIST = {
    "sdk/libc/picolibc/COPYING.picolibc": (
        "Debian copyright index kept verbatim from picolibc 1.8.10.  Its "
        "AGPL3-1 / GPL2-1 stanzas refer to scripts/GeneratePicolibcCrossFile.sh, "
        "test/printf-tests.c and test/testcases.c, which are NOT vendored "
        "(see sdk/libc/README.md)."
    ),
    "sdk/libc/picolibc/COPYING.NEWLIB": (
        "Upstream newlib license index kept verbatim; the LGPL mentions are "
        "for Linux-only files that are not vendored."
    ),
    "sdk/libc/picolibc/README.md": (
        "Upstream README explains which GPL/AGPL test and helper files were "
        "removed from the picolibc distribution."
    ),
    "sdk/libc/picolibc/newlib/ChangeLog-2015": (
        "Historical newlib changelog entry mentions an LGPL typo fix; it is "
        "documentation only, not a license grant."
    ),
    "sdk/libc/README.md": (
        "Vendoring audit note that lists the removed GPL/AGPL picolibc files."
    ),
    "sdk/libcxx/README.md": (
        "Vendoring audit note stating that NO GPL/LGPL/AGPL/MPL files are "
        "present in the retained LLVM subtrees; keyword appears only in that "
        "negated sentence."
    ),
    "sdk/libc/picolibc/newlib/README": (
        "Upstream newlib README notes which optional files use the GNU GPL or "
        "LGPL; those files are not part of the retained picolibc tree."
    ),
    "sdk/libc/picolibc/newlib/libc/xdr/README": (
        "Historical note about the XDR code's license compatibility; no "
        "copyleft file is retained."
    ),
    "apps/browser/third_party/mbedtls/include/mbedtls/mbedtls_config.h": (
        "Configuration header comment explains that one option is incompatible "
        "with taking Mbed TLS under the alternative upstream license; Pixel "
        "Neko uses the Apache-2.0 option documented in DUAL_LICENSE_SELECTION."
    ),
    "system/licenses/picolibc.txt": (
        "Verbatim copy of sdk/libc/picolibc/COPYING.picolibc for ISO "
        "system/licenses (viewer-friendly name expected by neko://about); "
        "see that entry."
    ),
    "system/licenses/picolibc-COPYING.NEWLIB.txt": (
        "Verbatim copy of sdk/libc/picolibc/COPYING.NEWLIB for ISO "
        "system/licenses; see that entry."
    ),
    "system/licenses/README.md": (
        "Overview of the license directory that explains the policy, the "
        "Mbed TLS permissive choice and the removed picolibc files."
    ),
}

TEXT_SCAN_ROOTS = (
    "third_party/freetype",
    "sdk/libc",
    "sdk/libcxx",
    "drivers/acpi/uacpi",
    "apps/cpuz/libcpuid",
    "system/licenses",
    "system/fonts",
)

# License identifiers that are allowed even though they are not in the plan's
# original permissive list.  They must stay tightly scoped and documented.
APPROVED_LICENSE_EXCEPTIONS = {
    "FTL": (
        "FreeType License for FreeType 2 (third_party/freetype/) and plutovg "
        "FreeType-derived files (source/plutovg-ft-*.{c,h}, source/FTL.TXT); "
        "permissive, non-copyleft. License texts: system/licenses/freetype-FTL.txt "
        "and system/licenses/plutovg-FTL.TXT."
    ),
}


class Report:
    def __init__(self, verbose: bool = False):
        self.verbose = verbose
        self.violations: list[str] = []
        self.warnings: list[str] = []
        self.notes: list[str] = []
        self.scanned_files = 0
        self.scanned_bytes = 0
        self.allow_hits = 0
        self.dual_choice_files = 0

    def fail(self, message: str) -> None:
        self.violations.append(message)

    def warn(self, message: str) -> None:
        self.warnings.append(message)

    def note(self, message: str) -> None:
        self.notes.append(message)


def rel(path: Path, root: Path) -> str:
    return path.relative_to(root).as_posix()


def read_text(path: Path) -> str | None:
    try:
        data = path.read_bytes()
    except OSError:
        return None
    if b"\x00" in data[:8192]:
        return None
    return data.decode("utf-8", errors="replace")


def eval_spdx(expr: str) -> tuple[bool, bool]:
    """Evaluate an SPDX expression for the banned-token policy.

    Returns (can_satisfy_without_banned_license, mentions_banned_license).
    Operators follow SPDX precedence: WITH > AND > OR.
    """
    tokens = SPDX_TOKEN_RE.findall(expr)
    pos = 0
    denied_seen = False

    def factor() -> bool:
        nonlocal pos, denied_seen
        if pos >= len(tokens):
            raise ValueError("unexpected end of expression")
        token = tokens[pos]
        pos += 1
        if token == "(":
            value = parse_or()
            if pos < len(tokens) and tokens[pos] == ")":
                pos += 1
            return value
        if token == ")":
            raise ValueError("unexpected )")
        # IDENT [WITH exception]
        if pos < len(tokens) and tokens[pos].upper() == "WITH":
            pos += 1
            if pos < len(tokens):
                pos += 1
        denied = bool(DENY_TOKEN.search(token))
        if denied:
            denied_seen = True
        return not denied

    def parse_and() -> bool:
        value = factor()
        nonlocal pos
        while pos < len(tokens) and tokens[pos].upper() == "AND":
            pos += 1
            rhs = factor()
            value = value and rhs
        return value

    def parse_or() -> bool:
        value = parse_and()
        nonlocal pos
        while pos < len(tokens) and tokens[pos].upper() == "OR":
            pos += 1
            rhs = parse_and()
            value = value or rhs
        return value

    try:
        result = parse_or()
        return result, denied_seen
    except ValueError:
        denied = bool(DENY_TOKEN.search(expr))
        return (not denied), denied


def expand_braces(pattern: str) -> list[str]:
    """Expand the first {a,b} group recursively (good enough for license tables)."""
    start = pattern.find("{")
    if start < 0:
        return [pattern]
    depth = 0
    end = -1
    for index in range(start, len(pattern)):
        if pattern[index] == "{":
            depth += 1
        elif pattern[index] == "}":
            depth -= 1
            if depth == 0:
                end = index
                break
    if end < 0:
        return [pattern]
    inner = pattern[start + 1 : end]
    parts: list[str] = []
    level = 0
    current = ""
    for ch in inner:
        if ch == "{":
            level += 1
        elif ch == "}":
            level -= 1
        if ch == "," and level == 0:
            parts.append(current)
            current = ""
        else:
            current += ch
    parts.append(current)
    result: list[str] = []
    for part in parts:
        result.extend(expand_braces(pattern[:start] + part + pattern[end + 1 :]))
    return result


def parse_third_party(root: Path, report: Report) -> list[str]:
    """Return all first-column path patterns from docs/THIRD_PARTY_NOTICES.md tables."""
    path = root / THIRD_PARTY_FILE
    if not path.is_file():
        report.fail(f"{THIRD_PARTY_FILE} is missing")
        return []
    patterns: list[str] = []
    for line_no, line in enumerate(
        path.read_text(encoding="utf-8").splitlines(), start=1
    ):
        stripped = line.strip()
        if not stripped.startswith("|"):
            continue
        cells = [cell.strip() for cell in stripped.strip("|").split("|")]
        if len(cells) < 7 or "`" not in cells[0]:
            continue
        for token in re.findall(r"`([^`]+)`", cells[0]):
            token = token.strip()
            if not token or token.startswith("$"):
                continue
            if not any(p for p in [token]):
                continue
            patterns.append(token)
    return patterns


def check_third_party(root: Path, report: Report) -> None:
    patterns = parse_third_party(root, report)
    if not patterns:
        report.fail("no path entries found in docs/THIRD_PARTY_NOTICES.md")
        return
    expanded: list[str] = []
    for pattern in patterns:
        variants = expand_braces(pattern)
        for variant in variants:
            expanded.append(variant)
            if any(ch in variant for ch in "*?["):
                matches = glob.glob(str(root / variant), recursive=True)
                if not matches:
                    report.fail(
                        f"{THIRD_PARTY_FILE}: path pattern does not match anything: "
                        f"`{pattern}` (expanded `{variant}`)"
                    )
            elif not (root / variant).exists():
                report.fail(
                    f"{THIRD_PARTY_FILE}: listed path does not exist: `{pattern}` "
                    f"(expanded `{variant}`)"
                )
    report.note(
        f"{THIRD_PARTY_FILE}: {len(patterns)} path pattern(s) parsed and checked"
    )

    # Discover component directories that must be documented.
    components: list[str] = []
    for third_party in sorted((root / "apps").glob("*/third_party")):
        if not third_party.is_dir():
            continue
        for child in sorted(third_party.iterdir()):
            if child.is_dir():
                components.append(rel(child, root))
    for fixed in (
        "third_party/freetype",
        "drivers/acpi/uacpi",
        "apps/cpuz/libcpuid",
        "sdk/libc/picolibc",
    ):
        if (root / fixed).is_dir():
            components.append(fixed)
    llvm = root / "sdk/libcxx/llvm"
    if llvm.is_dir():
        for child in sorted(llvm.iterdir()):
            if child.is_dir():
                components.append(rel(child, root))

    covered = 0
    for component in components:
        prefix = component.rstrip("/") + "/"
        matched = any(
            variant.rstrip("/") == component or variant.startswith(prefix)
            for variant in expanded
        )
        if matched:
            covered += 1
        else:
            report.fail(
                f"component directory is not registered in {THIRD_PARTY_FILE}: "
                f"{component}/"
            )
    report.note(
        f"{THIRD_PARTY_FILE}: {covered}/{len(components)} component directories covered"
    )

    # Every shipped TTF must be attributed.
    fonts_dir = root / "system/fonts"
    if fonts_dir.is_dir():
        for font in sorted(fonts_dir.glob("*.ttf")):
            font_rel = rel(font, root)
            if not any(
                fnmatch.fnmatch(font_rel, variant) for variant in expanded
            ):
                report.fail(
                    f"font is not registered in {THIRD_PARTY_FILE}: {font_rel}"
                )


def validate_license_manifest(root: Path, report: Report) -> None:
    manifest = root / LICENSE_MANIFEST
    if not manifest.is_file():
        report.fail(f"{LICENSE_MANIFEST} is missing")
        return
    listed: set[str] = set()
    for line_no, line in enumerate(
        manifest.read_text(encoding="utf-8").splitlines(), start=1
    ):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split("\t")
        if line_no == 1 and fields and fields[0].lower() == "component":
            continue
        if len(fields) < 6:
            report.fail(f"{LICENSE_MANIFEST}:{line_no}: expected 6 tab-separated fields")
            continue
        component, license_file, spdx = fields[0].strip(), fields[1].strip(), fields[2].strip()
        if not license_file:
            report.fail(f"{LICENSE_MANIFEST}:{line_no}: empty license_file")
            continue
        listed.add(license_file)
        if not (root / "system/licenses" / license_file).is_file():
            report.fail(
                f"{LICENSE_MANIFEST}:{line_no}: license file is missing on disk: "
                f"system/licenses/{license_file}"
            )
        if DENY_TOKEN.search(spdx):
            report.fail(
                f"{LICENSE_MANIFEST}:{line_no}: {component} has banned SPDX "
                f"identifier `{spdx}`"
            )
        for exception in APPROVED_LICENSE_EXCEPTIONS:
            if re.search(rf"\b{re.escape(exception)}\b", spdx):
                report.note(
                    f"{LICENSE_MANIFEST}:{line_no}: {component} uses approved "
                    f"license exception {exception}"
                )
    licenses_dir = root / "system/licenses"
    if licenses_dir.is_dir():
        for item in sorted(licenses_dir.iterdir()):
            if not item.is_file() or item.name in ("README.md", "MANIFEST.tsv"):
                continue
            if item.name not in listed:
                report.fail(
                    f"system/licenses/{item.name} is not registered in {LICENSE_MANIFEST}"
                )
    report.note(
        f"{LICENSE_MANIFEST}: {len(listed)} license file(s) registered"
    )


def discover_roots(root: Path) -> list[Path]:
    roots: list[Path] = []
    for third_party in sorted((root / "apps").glob("*/third_party")):
        if third_party.is_dir():
            roots.append(third_party)
    for fixed in TEXT_SCAN_ROOTS:
        path = root / fixed
        if path.is_dir():
            roots.append(path)
    return roots


def iter_files(root: Path, scan_root: Path):
    for dirpath, dirnames, filenames in __import__("os").walk(scan_root):
        dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
        for filename in filenames:
            path = Path(dirpath) / filename
            if path.suffix.lower() in SKIP_EXTENSIONS:
                continue
            yield path


def scan_text_file(path: Path, root: Path, report: Report) -> None:
    relpath = rel(path, root).replace("\\", "/")
    if DENY_FILENAME.search(path.name):
        report.fail(
            f"{relpath}: file name suggests a banned license "
            f"(GPL/LGPL/AGPL/MPL/SSPL/CC-BY-SA)"
        )
    text = read_text(path)
    if text is None:
        return
    report.scanned_files += 1
    report.scanned_bytes += len(text.encode("utf-8", errors="replace"))
    allowed = relpath in ALLOWLIST
    file_hits = 0
    dual_hits = 0

    for line_no, line in enumerate(text.splitlines(), start=1):
        if "SPDX-License-Identifier" in line:
            for match in SPDX_RE.finditer(line):
                expr = match.group(1).strip()
                allowed_expr, denied = eval_spdx(expr)
                if allowed_expr and denied:
                    if any(relpath.startswith(prefix) for prefix in DUAL_LICENSE_SELECTION):
                        dual_hits += 1
                    else:
                        report.fail(
                            f"{relpath}:{line_no}: SPDX `{expr}` offers a banned "
                            "license alternative without a documented license choice"
                        )
                elif not allowed_expr:
                    report.fail(
                        f"{relpath}:{line_no}: SPDX requires a banned license: `{expr}`"
                    )
            continue
        for match in KEYWORD.finditer(line):
            if allowed:
                file_hits += 1
            else:
                report.fail(
                    f"{relpath}:{line_no}: banned license keyword "
                    f"`{match.group(0)}`: {line.strip()[:160]}"
                )
    if allowed and file_hits:
        report.allow_hits += file_hits
        report.note(
            f"allowlisted copyleft mention(s): {relpath} ({file_hits} hit(s))"
        )
    if dual_hits:
        report.dual_choice_files += 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Scan Pixel Neko OS for banned third-party licenses and stale license metadata."
    )
    parser.add_argument("--root", type=Path, default=REPO_ROOT)
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    if not (root / THIRD_PARTY_FILE).is_file():
        print(f"error: {root} does not look like the repository root", file=sys.stderr)
        return 2
    report = Report(args.verbose)

    check_third_party(root, report)
    validate_license_manifest(root, report)

    roots = discover_roots(root)
    if not roots:
        print("error: no scan roots found (is the repository populated?)", file=sys.stderr)
        return 2
    for scan_root in roots:
        for path in iter_files(root, scan_root):
            scan_text_file(path, root, report)

    print("=== Pixel Neko OS license scan ===")
    if args.verbose:
        for scan_root in roots:
            print(f"[scan] {rel(scan_root, root)}/")
    print(
        f"[scan] {report.scanned_files} text files, "
        f"{report.scanned_bytes / (1024 * 1024):.1f} MiB inspected "
        f"in {len(roots)} roots"
    )
    print(
        f"[scan] {len(DUAL_LICENSE_SELECTION)} documented dual-license choice "
        f"({report.dual_choice_files} file(s) using it)"
    )
    print(f"[scan] {report.allow_hits} allowlisted keyword hit(s)")
    for exception, description in APPROVED_LICENSE_EXCEPTIONS.items():
        print(f"[scan] approved license exception: {exception} — {description}")
    for note in report.notes:
        print(f"[note] {note}")
    for warning in report.warnings:
        print(f"[warn] {warning}")
    if report.violations:
        for violation in report.violations:
            print(f"[FAIL] {violation}")
        print(f"[result] FAILED: {len(report.violations)} violation(s)")
        return 1
    print("[result] OK: no GPL/LGPL/AGPL/MPL/SSPL/CC-BY-SA/EUPL issue detected")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
