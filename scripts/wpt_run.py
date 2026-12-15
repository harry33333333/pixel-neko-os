#!/usr/bin/env python3
"""Run the selected web-platform-tests (WPT) subset for Neko Browse v3.

The subset is defined by tests/browser/wpt_manifest.txt and is pinned to a
WPT commit (see WPT_PINNED_COMMIT).  WPT itself is never committed to this
repository: the script accepts an existing checkout (--wpt / $WPT_ROOT) or
fetches a sparse checkout on demand (--fetch, into build/wpt/).
On Windows, if Git for Windows fails its schannel handshake, run --fetch with
``GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=http.sslBackend
GIT_CONFIG_VALUE_0=openssl`` in the environment (CI Linux needs no workaround).

Execution modes
---------------
1. Testharness mode (--runner CMD)
   For a JS/testharness-capable headless runner.  The command is invoked once
   per selected test with:
       WPT_ROOT       absolute path of the WPT checkout
       WPT_TEST       test path relative to the checkout (e.g. dom/nodes/x.html)
       WPT_TEST_ABS   absolute path of the test file
   The runner manages whatever local HTTP server / browser process it needs.
   Exit status: 0 = pass, 77 = skip, 1 = fail, anything else = error.
   pass_rate = passed / (passed + failed + errors).

2. Static render smoke (--renderer PATH, or auto-detected)
   Runs the Phase C/D host renderer (scripts/tests/build_renderer_host.sh ->
   build/renderer_host/renderer_selftest[.exe]) as:
       renderer_selftest --html <test> --url <file-uri> --width W --height H --out <png>
   A zero exit status + non-empty output image counts as "rendered".  This
   renderer has no JS/testharness bridge, so the result is a static-layout
   smoke baseline, NOT a WPT assertion pass rate.  It is stored separately in
   the baseline file.

If neither a testharness runner nor the host renderer is available, or if
no WPT checkout can be found, the script prints a clear explanation and
exits 2 (or 0 with --allow-skip).  Use --list to inspect the resolved test
selection without running anything; --list is informational, so a missing
WPT checkout prints the skip message and exits 0 (CI can therefore call
``python scripts/wpt_run.py --list`` before a checkout is configured).

Baseline: tests/browser/wpt_baseline.json stores the pass rate per mode;
pass_rate may only increase.  --update-baseline rewrites the entry for the
mode that actually ran.  A lower pass rate than the recorded baseline is a
failure (exit 1) as long as the WPT commit matches the baseline.

Baseline example:
  python scripts/wpt_run.py --fetch --list
  python scripts/wpt_run.py --runner "build/wpt-runner/neko-wpt-runner" \
      --update-baseline

Exit codes: 0 = success/skip allowed, 1 = test failure/baseline regression,
2 = missing WPT checkout/runner/renderer or configuration problem.
"""

from __future__ import annotations

import argparse
import glob
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from datetime import datetime, timezone
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
WPT_PINNED_COMMIT = "494eb53f1674159fe70f23bd63d29d443feca0e4"
WPT_REPO = "https://github.com/web-platform-tests/wpt.git"
DEFAULT_MANIFEST = REPO_ROOT / "tests" / "browser" / "wpt_manifest.txt"
DEFAULT_BASELINE = REPO_ROOT / "tests" / "browser" / "wpt_baseline.json"
DEFAULT_FETCH_DIR = REPO_ROOT / "build" / "wpt"

# Candidate checkout locations searched when --wpt / $WPT_ROOT are not set.
WPT_SEARCH_DIRS = (
    REPO_ROOT / "build" / "wpt",
    REPO_ROOT / "tests" / "browser" / "wpt",
    REPO_ROOT / ".build-tmp" / "wpt",
    REPO_ROOT.parent / "wpt",
)

# File-name based pre-filter.  Content-based filtering happens afterwards.
SKIP_NAME_MARKERS = (
    ".sub.",
    ".https.",
    ".window.",
    ".worker.",
    "-ref.html",
    "-notref.html",
    "-manual.html",
    "-crash.html",
    "-expected.html",
)


def log(message: str = "") -> None:
    print(message, flush=True)


def parse_manifest(path: Path) -> tuple[list[str], list[str]]:
    includes: list[str] = []
    excludes: list[str] = []
    for lineno, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        if line.startswith("!"):
            pattern = line[1:].strip()
            if pattern:
                excludes.append(pattern)
        else:
            includes.append(line)
        if line.startswith("/"):
            raise SystemExit(f"{path}:{lineno}: paths must be relative to the WPT root")
    if not includes:
        raise SystemExit(f"{path}: no include patterns")
    return includes, excludes


def expand_pattern(wpt: Path, pattern: str) -> list[str]:
    matches = glob.glob(str(wpt / pattern), recursive=True)
    result = []
    for match in matches:
        path = Path(match)
        if path.is_file():
            result.append(path.relative_to(wpt).as_posix())
    return sorted(result)


def find_wpt(args) -> tuple[Path | None, str]:
    candidates: list[tuple[Path, str]] = []
    if args.wpt:
        candidates.append((Path(args.wpt).resolve(), "--wpt"))
    env_root = os.environ.get("WPT_ROOT")
    if env_root:
        candidates.append((Path(env_root).resolve(), "WPT_ROOT"))
    if not args.wpt and not env_root:
        for candidate in WPT_SEARCH_DIRS:
            candidates.append((candidate.resolve(), "auto"))
    for candidate, source in candidates:
        if candidate.is_dir() and (candidate / "resources" / "testharness.js").is_file():
            return candidate, source
        if source in ("--wpt", "WPT_ROOT"):
            return None, f"{source} does not look like a WPT checkout: {candidate} (missing resources/testharness.js)"
    return None, "no WPT checkout found"


def sparse_patterns(includes: list[str]) -> list[str]:
    """Choose WPT subtrees to fetch for the manifest's include patterns."""
    roots: set[str] = {"/resources/", "/css/support/", "/interfaces/"}
    for pattern in includes:
        parts = pattern.split("/")
        if len(parts) >= 3 and parts[0] == "css":
            roots.add(f"/css/{parts[1]}/")
        elif len(parts) >= 3 and parts[0] == "dom":
            roots.add(f"/dom/{parts[1]}/")
        elif len(parts) >= 4 and parts[0] == "html":
            roots.add(f"/html/{parts[1]}/{parts[2]}/")
        elif parts[0] == "cookies":
            roots.add("/cookies/")
        elif len(parts) >= 2:
            roots.add(f"/{parts[0]}/{parts[1]}/")
        elif parts:
            roots.add(f"/{parts[0]}/")
    return sorted(roots)


def run_git(args: list[str], cwd: Path | None = None) -> None:
    env = os.environ.copy()
    env.setdefault("GIT_TERMINAL_PROMPT", "0")
    command = ["git"] + args
    log(f"[fetch] {' '.join(command)}")
    completed = subprocess.run(command, cwd=str(cwd) if cwd else None, env=env)
    if completed.returncode != 0:
        raise RuntimeError(f"git command failed with exit code {completed.returncode}")


def fetch_wpt(dest: Path, commit: str, includes: list[str]) -> Path:
    """Create a sparse, blob-filtered WPT checkout at the pinned commit."""
    if shutil.which("git") is None:
        raise RuntimeError("git is required for --fetch")
    if (dest / "resources" / "testharness.js").is_file():
        log(f"[fetch] WPT checkout already present at {dest}")
        return dest
    if not (dest / ".git").exists():
        if dest.exists() and any(dest.iterdir()):
            raise RuntimeError(f"{dest} exists, is not empty and is not a WPT checkout")
        dest.parent.mkdir(parents=True, exist_ok=True)
        # A blob-filtered, no-checkout clone keeps the tree metadata small while
        # still giving sparse-checkout a valid HEAD to work from.
        run_git([
            "clone", "--filter=blob:none", "--no-checkout", "--depth", "1",
            "--branch", "master", WPT_REPO, str(dest),
        ])
    log(f"[fetch] fetching WPT {commit} with blob filter (this can take a while)")
    run_git(["-C", str(dest), "fetch", "--depth", "1", "--filter=blob:none", "origin", commit])
    patterns = sparse_patterns(includes)
    run_git(["-C", str(dest), "sparse-checkout", "set", "--no-cone"] + patterns)
    run_git(["-C", str(dest), "checkout", commit])
    if not (dest / "resources" / "testharness.js").is_file():
        raise RuntimeError("sparse checkout completed but resources/testharness.js is missing")
    return dest


def wpt_commit(wpt: Path) -> str | None:
    if not (wpt / ".git").exists() or shutil.which("git") is None:
        return None
    try:
        completed = subprocess.run(
            ["git", "-C", str(wpt), "rev-parse", "HEAD"],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            timeout=15,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    return completed.stdout.strip() or None if completed.returncode == 0 else None


def is_pure_testharness(path: Path) -> str | None:
    """Return None for a pure testharness test, else the exclusion reason."""
    rel = path.as_posix().lower()
    if "/crashtests/" in f"/{rel}":
        return "crashtest"
    name = path.name.lower()
    for marker in SKIP_NAME_MARKERS:
        if marker in name:
            return f"name-{marker.strip('.')}"
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return "unreadable"
    low = text.lower()
    if "testharness.js" not in low:
        return "no-testharness.js"
    if re.search(r"testdriver(?:-vendor)?\.js\b", low):
        return "uses-testdriver"
    if re.search(r"<link\b[^>]*\brel\s*=\s*[\"']?(?:match|mismatch)\b", low):
        return "reftest"
    return None


def select_tests(wpt: Path, includes: list[str], excludes: list[str]) -> tuple[list[str], list[str]]:
    warnings: list[str] = []
    candidates: set[str] = set()
    for pattern in includes:
        matches = expand_pattern(wpt, pattern)
        if not matches:
            warnings.append(f"manifest pattern matched no files: {pattern}")
        candidates.update(matches)
    for pattern in excludes:
        matches = expand_pattern(wpt, pattern)
        candidates.difference_update(matches)

    reasons: dict[str, int] = {}
    selected: list[str] = []
    for rel in sorted(candidates):
        if not rel.lower().endswith((".html", ".htm", ".xhtml")):
            continue
        reason = is_pure_testharness(wpt / rel)
        if reason is None:
            selected.append(rel)
        else:
            reasons[reason] = reasons.get(reason, 0) + 1
    if reasons:
        breakdown = ", ".join(f"{k}={v}" for k, v in sorted(reasons.items()))
        log(f"[select] filtered out {sum(reasons.values())} non-pure-testharness file(s): {breakdown}")
    return selected, warnings


def split_command(command: str) -> list[str]:
    if Path(command).is_file() and " " not in command:
        return [command]
    return shlex.split(command)


def run_process(command: list[str], *, env: dict | None, timeout: float, cwd: Path | None = None):
    """subprocess.run with a few retries for transient Windows file locks.

    A renderer binary can be briefly locked while it is being relinked (e.g.
    during local development); on Windows that surfaces as PermissionError
    (WinError 32).  Retry a few times before giving up.
    """
    last_error: OSError | None = None
    for attempt in range(3):
        try:
            return subprocess.run(
                command,
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=timeout,
                cwd=str(cwd) if cwd else None,
            )
        except PermissionError as exc:
            last_error = exc
            time.sleep(0.5 * (attempt + 1))
    raise last_error  # type: ignore[misc]


def find_renderer(args) -> Path | None:
    if args.renderer:
        path = Path(args.renderer).resolve()
        return path if path.is_file() else None
    env_path = os.environ.get("NEKO_RENDERER_SELFTEST")
    if env_path and Path(env_path).is_file():
        return Path(env_path).resolve()
    for rel in (
        "build/renderer_host/renderer_selftest.exe",
        "build/renderer_host/renderer_selftest",
        "scripts/tests/renderer_selftest.exe",
        "scripts/tests/renderer_selftest",
    ):
        candidate = REPO_ROOT / rel
        if candidate.is_file():
            return candidate
    return None


def execute_runner(command: list[str], wpt: Path, tests: list[str], timeout: float, verbose: bool) -> dict:
    counts = {"passed": 0, "failed": 0, "skipped": 0, "errors": 0}
    failed_details: list[str] = []
    for rel in tests:
        env = os.environ.copy()
        env["WPT_ROOT"] = str(wpt)
        env["WPT_TEST"] = rel
        env["WPT_TEST_ABS"] = str((wpt / rel).resolve())
        try:
            completed = run_process(command, env=env, timeout=timeout)
        except FileNotFoundError:
            raise RuntimeError(f"runner command not found: {command[0]}")
        except PermissionError as exc:
            counts["errors"] += 1
            failed_details.append(f"{rel}: runner locked/unreadable ({exc})")
            continue
        except subprocess.TimeoutExpired:
            counts["errors"] += 1
            failed_details.append(f"{rel}: timeout after {timeout:g}s")
            if verbose:
                log(f"[timeout] {rel}")
            continue
        if completed.returncode == 0:
            counts["passed"] += 1
            if verbose:
                log(f"[pass] {rel}")
        elif completed.returncode == 77:
            counts["skipped"] += 1
            if verbose:
                log(f"[skip] {rel}")
        elif completed.returncode == 1:
            counts["failed"] += 1
            tail = (completed.stdout or "").strip().splitlines()[-3:]
            failed_details.append(f"{rel}: fail" + ((" — " + " | ".join(tail)) if tail else ""))
            log(f"[fail] {rel}")
        else:
            counts["errors"] += 1
            tail = (completed.stdout or "").strip().splitlines()[-3:]
            failed_details.append(
                f"{rel}: runner exit {completed.returncode}" + ((" — " + " | ".join(tail)) if tail else "")
            )
            log(f"[error] {rel} (exit {completed.returncode})")
    if failed_details:
        log("[detail] failures:")
        for detail in failed_details[:40]:
            log(f"  - {detail}")
        if len(failed_details) > 40:
            log(f"  ... and {len(failed_details) - 40} more")
    return counts


def renderer_command(renderer: Path) -> list[str]:
    suffix = renderer.suffix.lower()
    if suffix == ".sh":
        return ["bash", str(renderer)]
    if suffix == ".py":
        return [sys.executable, str(renderer)]
    return [str(renderer)]


def execute_renderer(renderer: Path, wpt: Path, tests: list[str], timeout: float, width: int, height: int, verbose: bool) -> dict:
    counts = {"passed": 0, "failed": 0, "skipped": 0, "errors": 0}
    failed_details: list[str] = []
    tmp = Path(tempfile.mkdtemp(prefix="neko-wpt-render-"))
    base = renderer_command(renderer)
    try:
        for index, rel in enumerate(tests):
            test_path = wpt / rel
            out_png = tmp / f"render-{index:04d}.png"
            command = base + [
                "--html", str(test_path),
                "--url", test_path.resolve().as_uri(),
                "--width", str(width),
                "--height", str(height),
                "--out", str(out_png),
            ]
            try:
                completed = run_process(command, env=None, timeout=timeout, cwd=REPO_ROOT)
            except FileNotFoundError:
                raise RuntimeError(f"renderer not executable: {renderer}")
            except PermissionError as exc:
                counts["errors"] += 1
                failed_details.append(f"{rel}: renderer locked/unreadable ({exc})")
                continue
            except subprocess.TimeoutExpired:
                counts["errors"] += 1
                failed_details.append(f"{rel}: renderer timeout after {timeout:g}s")
                continue
            if completed.returncode == 0 and out_png.is_file() and out_png.stat().st_size > 0:
                counts["passed"] += 1
                if verbose:
                    log(f"[rendered] {rel}")
            elif completed.returncode == 0:
                counts["errors"] += 1
                failed_details.append(f"{rel}: renderer exited 0 but wrote no image")
            else:
                counts["failed"] += 1
                tail = (completed.stdout or "").strip().splitlines()[-2:]
                failed_details.append(
                    f"{rel}: renderer exit {completed.returncode}"
                    + ((" — " + " | ".join(tail)) if tail else "")
                )
                log(f"[render-fail] {rel} (exit {completed.returncode})")
            if out_png.exists():
                out_png.unlink()
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if failed_details:
        log("[detail] render failures:")
        for detail in failed_details[:40]:
            log(f"  - {detail}")
        if len(failed_details) > 40:
            log(f"  ... and {len(failed_details) - 40} more")
    return counts


def compute_pass_rate(counts: dict) -> float | None:
    denominator = counts["passed"] + counts["failed"] + counts["errors"]
    if denominator <= 0:
        return None
    return round(counts["passed"] / denominator, 6)


def load_baseline(path: Path) -> dict:
    if not path.is_file():
        return {}
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        log(f"[baseline] warning: cannot read {path}: {exc}")
        return {}


def write_baseline(path: Path, mode: str, result: dict) -> None:
    data = load_baseline(path)
    data.setdefault("schema", 1)
    data["description"] = (
        "Pass-rate baseline for the WPT pure-testharness subset. pass_rate may only "
        "increase; update with scripts/wpt_run.py --update-baseline after an actual run. "
        "null means no run has been recorded for that mode yet."
    )
    data["wpt_repo"] = "https://github.com/web-platform-tests/wpt"
    data["wpt_commit"] = result["wpt_commit"]
    data["manifest"] = "tests/browser/wpt_manifest.txt"
    data["updated"] = result["generated"][:10]
    modes = data.setdefault("modes", {})
    previous = modes.get(mode, {})
    entry = {key: value for key, value in result.items() if key not in ("mode",)}
    entry["mode"] = mode
    if "note" in previous:
        entry["note"] = previous["note"]
    modes[mode] = entry
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
    log(f"[baseline] updated {path} ({mode}: pass_rate={result['pass_rate']})")


def check_baseline(path: Path, mode: str, result: dict) -> bool:
    data = load_baseline(path)
    entry = data.get("modes", {}).get(mode)
    if not entry or entry.get("pass_rate") is None:
        log(f"[baseline] no recorded pass rate for mode {mode}; skipping comparison")
        return True
    if data.get("wpt_commit") and result.get("wpt_commit") and data["wpt_commit"] != result["wpt_commit"]:
        log(
            f"[baseline] WPT commit differs (baseline {data['wpt_commit'][:12]}, "
            f"current {result['wpt_commit'][:12]}); skipping comparison"
        )
        return True
    if result["pass_rate"] is None:
        log("[baseline] no tests produced a pass rate; skipping comparison")
        return True
    if result["pass_rate"] + 1e-9 < entry["pass_rate"]:
        log(
            f"[baseline] REGRESSION: {mode} pass_rate {result['pass_rate']} < "
            f"recorded baseline {entry['pass_rate']}"
        )
        return False
    log(f"[baseline] {mode} pass_rate {result['pass_rate']} >= recorded {entry['pass_rate']}")
    return True


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Run the curated WPT testharness subset or a static render smoke in the host renderer."
    )
    parser.add_argument("--wpt", type=Path, help="path to an existing WPT checkout")
    parser.add_argument("--fetch", action="store_true", help="fetch a sparse WPT checkout at the pinned commit")
    parser.add_argument("--fetch-dir", type=Path, default=DEFAULT_FETCH_DIR, help="where --fetch stores the checkout (default build/wpt)")
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE)
    parser.add_argument("--list", action="store_true", help="resolve and print the selected tests, then exit")
    parser.add_argument("--runner", help="external testharness runner command (see module docstring)")
    parser.add_argument("--renderer", help="path to renderer_selftest (static render smoke mode)")
    parser.add_argument("--timeout", type=float, default=30.0, help="per-test timeout in seconds (default 30)")
    parser.add_argument("--width", type=int, default=1280)
    parser.add_argument("--height", type=int, default=800)
    parser.add_argument("--limit", type=int, default=0, help="run at most N tests (0 = all); useful for smoke runs")
    parser.add_argument("--update-baseline", action="store_true", help="write the measured pass rate to the baseline file")
    parser.add_argument("--no-baseline-check", action="store_true", help="do not fail on a pass-rate regression")
    parser.add_argument("--allow-skip", action="store_true", help="exit 0 instead of 2 when WPT/runner/renderer is missing")
    parser.add_argument("--verbose", action="store_true")
    args = parser.parse_args(argv)

    if args.fetch and args.wpt:
        log("error: --fetch and --wpt are mutually exclusive")
        return 2
    try:
        includes, excludes = parse_manifest(args.manifest)
    except OSError as exc:
        log(f"error: cannot read manifest {args.manifest}: {exc}")
        return 2

    wpt, source = find_wpt(args)
    if wpt is None and args.fetch:
        try:
            wpt = fetch_wpt(args.fetch_dir.resolve(), WPT_PINNED_COMMIT, includes)
        except (OSError, RuntimeError) as exc:
            log(f"[fetch] FAILED: {exc}")
            return 2
    if wpt is None:
        log("[wpt] No web-platform-tests checkout available.")
        log(f"      {source}")
        log("      Options: --wpt DIR, WPT_ROOT=DIR, or --fetch (sparse checkout at")
        log(f"      pinned commit {WPT_PINNED_COMMIT}). WPT files are never committed to the repo.")
        if args.list:
            log("[list] nothing to list without a WPT checkout; treating --list as a no-op")
        return 0 if (args.allow_skip or args.list) else 2

    commit = wpt_commit(wpt)
    if commit and commit != WPT_PINNED_COMMIT:
        log(f"[wpt] note: checkout is at {commit}, manifest pin is {WPT_PINNED_COMMIT}")
    log(f"[wpt] root: {wpt}")
    log(f"[wpt] commit: {commit or 'unknown (no git metadata)'}")

    selected, warnings = select_tests(wpt, includes, excludes)
    for warning in warnings:
        log(f"[select] warning: {warning}")
    if args.limit and args.limit > 0:
        selected = selected[: args.limit]
    log(f"[select] {len(selected)} pure testharness test(s) selected from {args.manifest}")
    if not selected:
        log("[select] nothing to run (check the manifest patterns and WPT checkout)")
        return 0 if args.allow_skip else 2
    if args.list:
        for rel in selected:
            log(rel)
        return 0

    runner_cmd: list[str] | None = None
    renderer: Path | None = None
    mode = ""
    if args.runner:
        runner_cmd = split_command(args.runner)
        mode = "testharness"
    else:
        renderer = find_renderer(args)
        if renderer:
            mode = "static_render_smoke"

    if not mode:
        log("[skip] No testharness runner or static host renderer available.")
        log("       * Pure testharness tests need a JS-capable headless runner:")
        log('         python scripts/wpt_run.py --runner "<command>"')
        log("         (env WPT_ROOT/WPT_TEST/WPT_TEST_ABS; exit 0 pass, 77 skip, 1 fail)")
        log("       * Build the Phase C/D static host renderer and pass --renderer PATH")
        log("         (or let this script auto-detect build/renderer_host/renderer_selftest[.exe]).")
        log("       * The static renderer has no JS/testharness bridge, so it only gives a smoke baseline.")
        return 0 if args.allow_skip else 2

    started = time.time()
    try:
        if mode == "testharness":
            log(f"[run] mode=testharness runner={args.runner!r} tests={len(selected)}")
            counts = execute_runner(runner_cmd, wpt, selected, args.timeout, args.verbose)
        else:
            log(f"[run] mode=static_render_smoke renderer={renderer} tests={len(selected)}")
            log("[run] NOTE: renderer_selftest is static-only; 'rendered' is NOT a WPT testharness assertion pass.")
            counts = execute_renderer(renderer, wpt, selected, args.timeout, args.width, args.height, args.verbose)
    except RuntimeError as exc:
        log(f"[run] FAILED: {exc}")
        return 0 if args.allow_skip else 2
    elapsed = time.time() - started
    pass_rate = compute_pass_rate(counts)
    result = {
        "mode": mode,
        "generated": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "wpt_commit": commit or "unknown",
        "selected": len(selected),
        "passed": counts["passed"],
        "failed": counts["failed"],
        "skipped": counts["skipped"],
        "errors": counts["errors"],
        "pass_rate": pass_rate,
    }
    rate_text = "n/a" if pass_rate is None else f"{pass_rate * 100:.2f}%"
    log(
        f"[result] mode={mode} selected={result['selected']} passed={result['passed']} "
        f"failed={result['failed']} skipped={result['skipped']} errors={result['errors']} "
        f"pass_rate={rate_text} elapsed={elapsed:.1f}s"
    )
    if mode == "static_render_smoke":
        log("[result] static render smoke only — WPT assertion pass rate has NOT been measured.")

    baseline_ok = True
    if args.update_baseline:
        write_baseline(args.baseline, mode, result)
    elif not args.no_baseline_check:
        baseline_ok = check_baseline(args.baseline, mode, result)

    if result["failed"] or result["errors"] or not baseline_ok:
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
