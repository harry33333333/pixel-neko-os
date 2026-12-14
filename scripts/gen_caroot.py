#!/usr/bin/env python3
"""Generate system/CAROOTS.PEM from Common CA Database (CCADB) public data.

The trust store contains root CA certificates that, at generation time:

  * have Certificate Record Type "Root Certificate" in CCADB,
  * are marked "Included" by at least one of the Apple, Google Chrome,
    Microsoft, or Mozilla root programs,
  * carry the "Server Authentication" trust bit,
  * are currently valid (Valid From <= generation date <= Valid To),
  * have a certificate PEM published in CCADB's AllCertificatePEMsCSVFormat
    report.

The output is a plain concatenation of deduplicated PEM certificate blocks
(no comments), suitable for mbedtls_x509_crt_parse().

CCADB data usage terms (https://www.ccadb.org/rootstores/usage): CCADB data is
licensed under CDLA-Permissive-2.0. Attribution to the Common CA Database
(CCADB) is required when redistributing or using this data in derived works.

Only the Python standard library is used. Network downloads are cached in the
system temporary directory by default; use --cache-dir/--refresh to control it.
"""

import argparse
import base64
import binascii
import csv
import datetime as dt
import hashlib
import os
import re
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path


CCADB_BASE = "https://ccadb.my.salesforce-sites.com"
METADATA_URLS = (
    CCADB_BASE + "/ccadb/AllCertificateRecordsCSVFormatV5",
    CCADB_BASE + "/ccadb/AllCertificateRecordsCSVFormatV4",
)
PEM_CSV_URL = CCADB_BASE + "/ccadb/AllCertificatePEMsCSVFormat?NotBeforeDecade={decade}"
USER_AGENT = "pixel-neko-os-gen_caroot/1.0 (CCADB root store generator)"
TRUST_STORES = ("Apple", "Google Chrome", "Microsoft", "Mozilla")
DEFAULT_MIN_ROOTS = 100
DEFAULT_MAX_BYTES = 512 * 1024

PEM_BLOCK_RE = re.compile(
    r"-----BEGIN CERTIFICATE-----\s*(.*?)\s*-----END CERTIFICATE-----",
    re.DOTALL,
)
KEY_CA_KEYWORDS = (
    "ISRG Root X1",
    "ISRG Root X2",
    "DigiCert",
    "GlobalSign",
    "Google Trust Services",
    "GTS Root",
    "Amazon Root",
    "Sectigo",
    "Microsoft",
)


def parse_ccadb_date(value):
    """Parse CCADB's YYYY.MM.DD dates (also accept ISO YYYY-MM-DD)."""
    text = (value or "").strip()
    for fmt in ("%Y.%m.%d", "%Y-%m-%d"):
        try:
            return dt.datetime.strptime(text, fmt).date()
        except ValueError:
            pass
    return None


def parse_as_of(value):
    parsed = parse_ccadb_date(value)
    if parsed is None:
        raise argparse.ArgumentTypeError("invalid date %r (expected YYYY-MM-DD)" % value)
    return parsed


def normalize_fingerprint(value):
    text = re.sub(r"[^0-9A-Fa-f]", "", value or "").upper()
    if len(text) != 64:
        return ""
    return text


def read_csv_rows(path):
    csv.field_size_limit(16 * 1024 * 1024)
    with open(path, "r", encoding="utf-8-sig", newline="") as handle:
        reader = csv.DictReader(handle)
        if reader.fieldnames is None:
            raise ValueError("CSV has no header: %s" % path)
        return reader.fieldnames, list(reader)


def download_cached(url, cache_path, refresh=False, retries=3):
    """Download *url* to *cache_path* once, retrying transient failures."""
    if cache_path.exists() and cache_path.stat().st_size > 0 and not refresh:
        return cache_path

    cache_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = cache_path.with_name(cache_path.name + ".tmp")
    last_error = None
    for attempt in range(1, retries + 1):
        try:
            request = urllib.request.Request(
                url,
                headers={
                    "User-Agent": USER_AGENT,
                    "Accept": "text/csv, application/octet-stream, */*",
                },
            )
            with urllib.request.urlopen(request, timeout=180) as response:
                status = getattr(response, "status", 200)
                if status != 200:
                    raise urllib.error.HTTPError(url, status, "unexpected HTTP status", response.headers, None)
                with open(tmp_path, "wb") as out:
                    while True:
                        chunk = response.read(1024 * 1024)
                        if not chunk:
                            break
                        out.write(chunk)
            if tmp_path.stat().st_size == 0:
                raise ValueError("empty download from %s" % url)
            os.replace(tmp_path, cache_path)
            return cache_path
        except (OSError, ValueError, urllib.error.URLError) as exc:
            last_error = exc
            try:
                tmp_path.unlink()
            except FileNotFoundError:
                pass
            if attempt < retries:
                time.sleep(attempt * 2)
    raise RuntimeError("failed to download %s: %s" % (url, last_error))


def load_metadata(cache_dir, refresh, metadata_url=None):
    urls = (metadata_url,) if metadata_url else METADATA_URLS
    errors = []
    required = {
        "CA Owner",
        "Certificate Name",
        "Certificate Record Type",
        "Status of Root Cert",
        "Revocation Status",
        "SHA-256 Fingerprint",
        "Valid From (GMT)",
        "Valid To (GMT)",
        "Trust Bits for Root Cert",
    }
    for url in urls:
        cache_path = cache_dir / (url.rstrip("/").rsplit("/", 1)[-1] + ".csv")
        try:
            path = download_cached(url, cache_path, refresh=refresh)
            fieldnames, rows = read_csv_rows(path)
            missing = sorted(required - set(fieldnames))
            if missing:
                raise ValueError("metadata CSV lacks columns: %s" % ", ".join(missing))
            if not rows:
                raise ValueError("metadata CSV has no data rows")
            return url, rows
        except Exception as exc:  # try the next report version
            errors.append("%s: %s" % (url, exc))
    raise RuntimeError("could not load CCADB metadata:\n  " + "\n  ".join(errors))


def root_is_included(row):
    status_text = row.get("Status of Root Cert", "")
    states = {}
    for part in status_text.split(";"):
        if ":" not in part:
            continue
        name, state = part.split(":", 1)
        states[name.strip()] = state.strip().lower()
    return any(states.get(store) == "included" for store in TRUST_STORES)


def select_roots(rows, as_of):
    """Return {fingerprint: metadata row} for current TLS-trusted roots."""
    selected = {}
    duplicates = 0
    for row in rows:
        if (row.get("Certificate Record Type") or "").strip() != "Root Certificate":
            continue
        trust_bits = {
            bit.strip().lower()
            for bit in (row.get("Trust Bits for Root Cert") or "").split(";")
        }
        if "server authentication" not in trust_bits:
            continue
        if not root_is_included(row):
            continue
        revoked = (row.get("Revocation Status") or "").strip().lower()
        if revoked and "revoked" in revoked and "not revoked" not in revoked:
            continue
        valid_from = parse_ccadb_date(row.get("Valid From (GMT)"))
        valid_to = parse_ccadb_date(row.get("Valid To (GMT)"))
        if valid_from is None or valid_to is None:
            continue
        if not (valid_from <= as_of <= valid_to):
            continue
        fingerprint = normalize_fingerprint(row.get("SHA-256 Fingerprint"))
        if not fingerprint:
            continue
        if fingerprint in selected:
            duplicates += 1
            continue
        selected[fingerprint] = row
    return selected, duplicates


def extract_der_blocks(pem_text):
    for match in PEM_BLOCK_RE.finditer(pem_text or ""):
        compact = re.sub(r"\s+", "", match.group(1))
        try:
            der = base64.b64decode(compact, validate=True)
        except (ValueError, binascii.Error):
            continue
        if der:
            yield der


def format_pem(der):
    encoded = base64.b64encode(der).decode("ascii")
    body = "\n".join(encoded[i:i + 64] for i in range(0, len(encoded), 64))
    return "-----BEGIN CERTIFICATE-----\n%s\n-----END CERTIFICATE-----\n" % body


def collect_pem_certificates(needed, cache_dir, refresh):
    """Fetch the PEM CSV reports for every needed NotBefore decade."""
    found = {}
    decades = sorted({parse_ccadb_date(row["Valid From (GMT)"]).year // 10 * 10 for row in needed.values()})
    downloaded = []
    row_mismatches = 0
    for decade in decades:
        url = PEM_CSV_URL.format(decade=decade)
        cache_path = cache_dir / ("AllCertificatePEMsCSVFormat-%d.csv" % decade)
        path = download_cached(url, cache_path, refresh=refresh)
        fieldnames, rows = read_csv_rows(path)
        if "X.509 Certificate (PEM)" not in fieldnames:
            raise ValueError("PEM CSV lacks 'X.509 Certificate (PEM)' column: %s" % path)
        downloaded.append(decade)
        for row in rows:
            row_fp = normalize_fingerprint(row.get("SHA-256 Fingerprint", ""))
            for der in extract_der_blocks(row.get("X.509 Certificate (PEM)", "")):
                actual_fp = hashlib.sha256(der).hexdigest().upper()
                if row_fp and row_fp != actual_fp:
                    row_mismatches += 1
                if actual_fp in needed and actual_fp not in found:
                    found[actual_fp] = format_pem(der)
    return found, downloaded, row_mismatches


def validate_store(pem_text, expected_count):
    blocks = PEM_BLOCK_RE.findall(pem_text)
    if len(blocks) != expected_count:
        raise ValueError("PEM block count %d != expected %d" % (len(blocks), expected_count))
    fingerprints = set()
    for body in blocks:
        der = base64.b64decode(re.sub(r"\s+", "", body), validate=True)
        fingerprint = hashlib.sha256(der).hexdigest()
        if fingerprint in fingerprints:
            raise ValueError("duplicate certificate in generated store")
        fingerprints.add(fingerprint)
    # Ask the host TLS library to parse the whole bundle when available.
    # This catches truncated/corrupt DER even though the SHA-256 check above
    # already guards against mixing up records.
    try:
        import ssl
    except ImportError:
        return
    try:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        context.load_verify_locations(cadata=pem_text)
    except ssl.SSLError as exc:
        raise ValueError("host TLS library rejected generated store: %s" % exc)


def coverage_report(selected):
    names = [
        (row.get("Certificate Name", "") + " " + row.get("CA Owner", "")).lower()
        for row in selected.values()
    ]
    print("Key CA coverage (root records):")
    for keyword in KEY_CA_KEYWORDS:
        count = sum(1 for name in names if keyword.lower() in name)
        print("  %-24s %d" % (keyword, count))


def parse_args(argv):
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument(
        "--output",
        type=Path,
        default=repo_root / "system" / "CAROOTS.PEM",
        help="output PEM path (default: system/CAROOTS.PEM in this repository)",
    )
    parser.add_argument(
        "--cache-dir",
        type=Path,
        default=Path(tempfile.gettempdir()) / "pixel-neko-caroot-cache",
        help="download cache directory (default: system temporary directory)",
    )
    parser.add_argument("--refresh", action="store_true", help="ignore cached downloads")
    parser.add_argument(
        "--metadata-url",
        default=None,
        help="explicit AllCertificateRecordsCSV URL (default: try V5, then V4)",
    )
    parser.add_argument(
        "--as-of",
        type=parse_as_of,
        default=None,
        help="validity cutoff date YYYY-MM-DD (default: current UTC date)",
    )
    parser.add_argument(
        "--min-roots",
        type=int,
        default=DEFAULT_MIN_ROOTS,
        help="fail if fewer roots are generated (default: %d)" % DEFAULT_MIN_ROOTS,
    )
    parser.add_argument(
        "--max-bytes",
        type=int,
        default=DEFAULT_MAX_BYTES,
        help="fail if output exceeds this size (default: %d)" % DEFAULT_MAX_BYTES,
    )
    return parser.parse_args(argv)


def main(argv=None):
    try:
        sys.stdout.reconfigure(errors="replace")
    except (AttributeError, ValueError):
        pass
    args = parse_args(argv)
    as_of = args.as_of or dt.datetime.now(dt.timezone.utc).date()

    metadata_url, rows = load_metadata(args.cache_dir, args.refresh, args.metadata_url)
    print("CCADB metadata: %s (%d rows)" % (metadata_url, len(rows)))
    selected, duplicate_rows = select_roots(rows, as_of)
    print(
        "Selected current TLS roots: %d (cutoff %s, %d duplicate rows ignored)"
        % (len(selected), as_of.isoformat(), duplicate_rows)
    )
    if not selected:
        raise SystemExit("gen_caroot: no roots selected")

    found, decades, row_mismatches = collect_pem_certificates(
        selected, args.cache_dir, args.refresh
    )
    print("PEM reports downloaded for NotBefore decades: %s" % ", ".join(str(d) for d in decades))
    if row_mismatches:
        print("Warning: %d PEM CSV fingerprint mismatches ignored" % row_mismatches)

    missing = sorted(set(selected) - set(found))
    if missing:
        print("Warning: %d selected roots had no PEM in CCADB reports:" % len(missing))
        for fingerprint in missing:
            row = selected[fingerprint]
            name = row.get("Certificate Name", "<unnamed>")
            print("  - %s (%s)" % (name.encode("ascii", "replace").decode("ascii"), fingerprint))
    if len(found) < args.min_roots:
        raise SystemExit(
            "gen_caroot: only %d roots generated, below --min-roots %d"
            % (len(found), args.min_roots)
        )

    ordered = sorted(
        found.items(),
        key=lambda item: (
            (selected[item[0]].get("Certificate Name") or "").lower(),
            item[0],
        ),
    )
    pem_text = "".join(pem for _, pem in ordered)
    size = len(pem_text.encode("ascii"))
    if size > args.max_bytes:
        raise SystemExit(
            "gen_caroot: output is %d bytes, above --max-bytes %d" % (size, args.max_bytes)
        )
    if PEM_BLOCK_RE.sub("", pem_text).strip():
        raise SystemExit("gen_caroot: unexpected non-PEM content in output")
    validate_store(pem_text, len(ordered))

    args.output.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = args.output.with_name(args.output.name + ".tmp")
    with open(tmp_path, "w", encoding="ascii", newline="\n") as out:
        out.write(pem_text)
    os.replace(tmp_path, args.output)

    digest = hashlib.sha256(pem_text.encode("ascii")).hexdigest()
    print(
        "Wrote %d roots, %d bytes to %s"
        % (len(ordered), size, args.output)
    )
    print("SHA-256 (file): %s" % digest)
    print("Data source: Common CA Database (CCADB), https://ccadb.org")
    coverage_report({fp: selected[fp] for fp, _ in ordered})
    return 0


if __name__ == "__main__":
    sys.exit(main())
