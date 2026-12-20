#!/usr/bin/env python3
"""Pixel Neko OS - procedural system sound generator (Neko Crystal plan §6.5).

Pure standard library (`math`, `struct`, `wave`, `os`, `argparse`) additive
synthesis.  No third-party audio assets: every sample is computed from
integer/harmonic oscillators, ADSR envelopes and a small stereo delay line so
the resulting WAV files are 100% original project assets released under MIT
and can be regenerated bit-for-bit at any time.

Generated files (44.1 kHz, 16-bit signed PCM, stereo, each <= 700 KiB):

  system/sounds/startup.wav   ~3.0 s  bright ascending Cmaj9 / glass bell
                                      arpeggio + shimmer partials + stereo
                                      delay reverb tail
  system/sounds/shutdown.wav  ~2.0 s  soft descending resolution chord with a
                                      warm pad and a smooth fade-out

Usage:
  python3 scripts/gen_system_sounds.py
  python3 scripts/gen_system_sounds.py --out-dir system/sounds
  python3 scripts/gen_system_sounds.py --check
"""

import argparse
import math
import os
import struct
import sys
import wave

SAMPLE_RATE = 44100
CHANNELS = 2
SAMPLE_WIDTH = 2  # bytes (16-bit signed PCM)
MAX_FILE_BYTES = 700 * 1024
PEAK_TARGET = 0.89  # anti-clipping normalisation target (full scale = 1.0)

STARTUP_SECONDS = 3.0
SHUTDOWN_SECONDS = 2.0

# Duration acceptance windows used by --check (seconds).
EXPECTED_RANGE = {
    "startup.wav": (2.5, 3.2),
    "shutdown.wav": (1.6, 2.2),
}


# ---------------------------------------------------------------------------
# Small helpers
# ---------------------------------------------------------------------------

def midi(note):
    """MIDI note number -> frequency in Hz."""
    return 440.0 * (2.0 ** ((note - 69) / 12.0))


# Cmaj9 (C4 E4 G4 B4 D5) with a glass-bell octave shimmer on top.
NOTE_C4 = midi(60)
NOTE_E4 = midi(64)
NOTE_G4 = midi(67)
NOTE_B4 = midi(71)
NOTE_D5 = midi(74)
NOTE_G5 = midi(79)
NOTE_E6 = midi(88)
NOTE_A6 = midi(93)

# Warm descending resolution: G5 D5 B4 G4 E4 over a C3/G3 pad.
NOTE_G3 = midi(55)
NOTE_C3 = midi(48)


class Stereo:
    """Two float channel buffers of identical length."""

    def __init__(self, seconds):
        self.n = int(round(seconds * SAMPLE_RATE))
        self.left = [0.0] * self.n
        self.right = [0.0] * self.n


def adsr(i, n, attack, decay, sustain, release, sustain_level=0.72):
    """Sample-domain ADSR envelope for a note of `n` samples."""
    a = max(1, int(attack * SAMPLE_RATE))
    d = max(1, int(decay * SAMPLE_RATE))
    r = max(1, int(release * SAMPLE_RATE))
    s = max(0, n - a - d - r)
    if i < a:
        return i / a
    i -= a
    if i < d:
        t = i / d
        return 1.0 + (sustain_level - 1.0) * t
    i -= d
    if i < s:
        return sustain_level
    i -= s
    if i < r:
        t = i / r
        return sustain_level * (1.0 - t)
    return 0.0


def render_voice(buf, start_s, seconds, freq, partials, gain, pan,
                 attack, decay, sustain, release, sustain_level=0.72):
    """Additive bell/glass voice.

    `partials` is a list of (ratio, amplitude, decay_tau_seconds).
    `pan` is -1.0 (hard left) .. +1.0 (hard right).
    """
    n = int(round(seconds * SAMPLE_RATE))
    start = int(round(start_s * SAMPLE_RATE))
    if start >= buf.n:
        return
    if start + n > buf.n:
        n = buf.n - start
    if n <= 0:
        return

    ang = (pan + 1.0) * 0.25 * math.pi  # equal-power pan
    gl = math.cos(ang) * gain
    gr = math.sin(ang) * gain

    # Per-partial phase increments and exponential decay factors.
    incs = []
    for ratio, amp, tau in partials:
        f = freq * ratio
        if f >= SAMPLE_RATE * 0.45:
            continue  # stay well below Nyquist
        incs.append((2.0 * math.pi * f / SAMPLE_RATE, amp, tau))

    for i in range(n):
        t = i / SAMPLE_RATE
        env = adsr(i, n, attack, decay, sustain, release, sustain_level)
        if env <= 0.0:
            continue
        s = 0.0
        for inc, amp, tau in incs:
            if tau > 0.0:
                s += amp * math.exp(-t / tau) * math.sin(inc * i)
            else:
                s += amp * math.sin(inc * i)
        s *= env
        buf.left[start + i] += s * gl
        buf.right[start + i] += s * gr


def stereo_delay(buf, tap_l, tap_r, feedback, mix):
    """Simple feedback delay network for a soft stereo reverb tail."""
    nl = int(round(tap_l * SAMPLE_RATE))
    nr = int(round(tap_r * SAMPLE_RATE))
    left = buf.left
    right = buf.right
    n = buf.n
    for i in range(n):
        # Cross-feed: the left tap feeds the right channel and vice versa so the
        # tail spreads across the stereo field instead of collapsing to mono.
        dl = left[i - nl] if i >= nl else 0.0
        dr = right[i - nr] if i >= nr else 0.0
        left[i] += mix * dr
        right[i] += mix * dl
        if i >= nl:
            left[i] += feedback * dl
        if i >= nr:
            right[i] += feedback * dr


def master_fade_and_normalize(buf, fade_in_s, fade_out_s, peak_target=PEAK_TARGET):
    """Apply master fades, then scale to a fixed peak (anti-clipping)."""
    n = buf.n
    fi = max(0, int(fade_in_s * SAMPLE_RATE))
    fo = max(0, int(fade_out_s * SAMPLE_RATE))

    peak = 0.0
    for i in range(n):
        g = 1.0
        if i < fi:
            g *= i / fi
        if i >= n - fo:
            g *= (n - 1 - i) / fo if fo > 0 else 0.0
        if g != 1.0:
            buf.left[i] *= g
            buf.right[i] *= g
        al = abs(buf.left[i])
        ar = abs(buf.right[i])
        if al > peak:
            peak = al
        if ar > peak:
            peak = ar

    if peak <= 0.0:
        raise ValueError("rendered buffer is silent")
    scale = peak_target / peak
    for i in range(n):
        buf.left[i] *= scale
        buf.right[i] *= scale
    return peak


def to_pcm16(buf):
    """Float stereo buffer -> interleaved little-endian 16-bit PCM bytes."""
    frames = bytearray()
    for i in range(buf.n):
        for v in (buf.left[i], buf.right[i]):
            s = int(round(v * 32767.0))
            if s > 32767:
                s = 32767
            elif s < -32768:
                s = -32768
            frames += struct.pack("<h", s)
    return bytes(frames)


def write_wav(path, pcm):
    with wave.open(path, "wb") as w:
        w.setnchannels(CHANNELS)
        w.setsampwidth(SAMPLE_WIDTH)
        w.setframerate(SAMPLE_RATE)
        w.writeframes(pcm)
    return os.path.getsize(path)


# ---------------------------------------------------------------------------
# Sound designs
# ---------------------------------------------------------------------------

def build_startup():
    """Ascending Cmaj9 glass-chime arpeggio with a shimmering reverb tail."""
    buf = Stereo(STARTUP_SECONDS)

    # Bright glass/bell partials: fundamental + octave + bell inharmonic
    # overtones.  Higher partials decay faster, which reads as "crystal".
    glass = [
        (1.0, 1.00, 0.90),
        (2.0, 0.42, 0.55),
        (3.0, 0.20, 0.38),
        (4.2, 0.11, 0.26),
        (5.4, 0.06, 0.18),
    ]
    # Softer, rounder partials for the lower chord voices.
    warm = [
        (1.0, 1.00, 1.10),
        (2.0, 0.30, 0.70),
        (3.0, 0.10, 0.45),
    ]

    # Ascending arpeggio: C4 -> E4 -> G4 -> B4 -> D5 -> G5.
    voices = [
        (0.00, NOTE_C4, warm, 0.62, -0.28),
        (0.13, NOTE_E4, glass, 0.58, 0.24),
        (0.26, NOTE_G4, glass, 0.55, -0.14),
        (0.39, NOTE_B4, glass, 0.52, 0.30),
        (0.52, NOTE_D5, glass, 0.50, -0.22),
        (0.68, NOTE_G5, glass, 0.40, 0.18),
    ]
    for start, freq, partials, gain, pan in voices:
        render_voice(buf, start, STARTUP_SECONDS - start, freq, partials, gain, pan,
                     attack=0.012, decay=0.22, sustain=0.55, release=0.95,
                     sustain_level=0.62)

    # High wind-chime shimmer (soft, late, quiet).
    shimmer = [
        (1.0, 1.00, 0.42),
        (2.0, 0.28, 0.26),
    ]
    render_voice(buf, 0.80, 1.60, NOTE_E6, shimmer, 0.16, 0.42,
                 attack=0.020, decay=0.18, sustain=0.35, release=0.80,
                 sustain_level=0.45)
    render_voice(buf, 0.96, 1.45, NOTE_A6, shimmer, 0.12, -0.40,
                 attack=0.020, decay=0.16, sustain=0.30, release=0.75,
                 sustain_level=0.40)

    stereo_delay(buf, tap_l=0.117, tap_r=0.181, feedback=0.28, mix=0.30)
    master_fade_and_normalize(buf, fade_in_s=0.004, fade_out_s=0.55)
    return to_pcm16(buf)


def build_shutdown():
    """Soft descending resolution chord that answers the startup arpeggio."""
    buf = Stereo(SHUTDOWN_SECONDS)

    warm = [
        (1.0, 1.00, 0.85),
        (2.0, 0.32, 0.52),
        (3.0, 0.12, 0.32),
        (4.0, 0.05, 0.20),
    ]
    pad = [
        (1.0, 1.00, 1.20),
        (2.0, 0.22, 0.80),
        (3.0, 0.07, 0.50),
    ]

    # Descending line: G5 -> D5 -> B4 -> G4 -> E4.
    voices = [
        (0.00, NOTE_G5, warm, 0.42, 0.22),
        (0.11, NOTE_D5, warm, 0.50, -0.26),
        (0.22, NOTE_B4, warm, 0.54, 0.16),
        (0.34, NOTE_G4, warm, 0.56, -0.18),
        (0.46, NOTE_E4, warm, 0.52, 0.12),
    ]
    for start, freq, partials, gain, pan in voices:
        render_voice(buf, start, SHUTDOWN_SECONDS - start, freq, partials, gain, pan,
                     attack=0.030, decay=0.26, sustain=0.50, release=1.05,
                     sustain_level=0.58)

    # Warm low pad grounding the fall (C3 + G3).
    render_voice(buf, 0.02, 1.98, NOTE_C3, pad, 0.40, -0.06,
                 attack=0.090, decay=0.40, sustain=0.60, release=1.15,
                 sustain_level=0.60)
    render_voice(buf, 0.06, 1.94, NOTE_G3, pad, 0.30, 0.08,
                 attack=0.090, decay=0.38, sustain=0.58, release=1.10,
                 sustain_level=0.58)

    stereo_delay(buf, tap_l=0.132, tap_r=0.203, feedback=0.22, mix=0.24)
    master_fade_and_normalize(buf, fade_in_s=0.008, fade_out_s=0.85)
    return to_pcm16(buf)


# ---------------------------------------------------------------------------
# Verification (--check)
# ---------------------------------------------------------------------------

def check_file(path, lo_seconds, hi_seconds):
    if not os.path.isfile(path):
        return ["missing file: %s" % path]
    errors = []
    size = os.path.getsize(path)
    if size > MAX_FILE_BYTES:
        errors.append("%s: size %d bytes exceeds %d byte limit" %
                      (os.path.basename(path), size, MAX_FILE_BYTES))
    try:
        with wave.open(path, "rb") as w:
            nch = w.getnchannels()
            sw = w.getsampwidth()
            rate = w.getframerate()
            nframes = w.getnframes()
            raw = w.readframes(nframes)
    except Exception as exc:  # pragma: no cover - defensive
        return ["%s: cannot open WAV (%s)" % (os.path.basename(path), exc)]

    name = os.path.basename(path)
    if nch != CHANNELS:
        errors.append("%s: channels=%d expected %d" % (name, nch, CHANNELS))
    if sw != SAMPLE_WIDTH:
        errors.append("%s: sample width=%d expected %d" % (name, sw, SAMPLE_WIDTH))
    if rate != SAMPLE_RATE:
        errors.append("%s: rate=%d expected %d" % (name, rate, SAMPLE_RATE))

    seconds = nframes / float(rate) if rate else 0.0
    if not (lo_seconds <= seconds <= hi_seconds):
        errors.append("%s: duration %.3fs outside [%.1f, %.1f]s" %
                      (name, seconds, lo_seconds, hi_seconds))
    if len(raw) != nframes * nch * sw:
        errors.append("%s: truncated PCM payload" % name)

    peak = 0
    clipping = 0
    total = len(raw) // 2
    if total:
        samples = struct.unpack("<%dh" % total, raw)
        for s in samples:
            a = -s if s < 0 else s
            if a > peak:
                peak = a
            if s == 32767 or s == -32768:
                clipping += 1
    if peak < 32767 * 0.20:
        errors.append("%s: almost silent (peak=%d)" % (name, peak))
    if clipping > 0:
        errors.append("%s: %d clipped samples" % (name, clipping))

    if not errors:
        print("OK   %-14s %7d bytes  %.3fs  %dHz/%dbit/%dch  peak=%d" %
              (name, size, seconds, rate, sw * 8, nch, peak))
    return errors


def run_check(out_dir):
    failed = False
    for name, (lo, hi) in EXPECTED_RANGE.items():
        path = os.path.join(out_dir, name)
        errs = check_file(path, lo, hi)
        for e in errs:
            print("FAIL %s" % e, file=sys.stderr)
            failed = True
    if failed:
        print("[check] FAILED", file=sys.stderr)
        return 1
    print("[check] OK: %s verified" % out_dir)
    return 0


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------

def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Generate Pixel Neko OS startup/shutdown WAV sounds "
                    "(pure standard library additive synthesis).")
    parser.add_argument("--out-dir", default=os.path.join("system", "sounds"),
                        help="output directory (default: system/sounds)")
    parser.add_argument("--check", action="store_true",
                        help="verify existing WAV files instead of generating")
    parser.add_argument("--quiet", action="store_true",
                        help="suppress generation progress output")
    args = parser.parse_args(argv)

    if args.check:
        return run_check(args.out_dir)

    os.makedirs(args.out_dir, exist_ok=True)

    builders = (
        ("startup.wav", build_startup),
        ("shutdown.wav", build_shutdown),
    )
    for name, fn in builders:
        pcm = fn()
        path = os.path.join(args.out_dir, name)
        size = write_wav(path, pcm)
        if size > MAX_FILE_BYTES:
            print("error: %s is %d bytes (> %d byte limit)" %
                  (name, size, MAX_FILE_BYTES), file=sys.stderr)
            return 1
        if not args.quiet:
            seconds = (len(pcm) // (CHANNELS * SAMPLE_WIDTH)) / float(SAMPLE_RATE)
            print("wrote %-28s %7d bytes  %.3fs  %dHz/16bit/stereo" %
                  (path, size, seconds, SAMPLE_RATE))
    return 0


if __name__ == "__main__":
    sys.exit(main())
