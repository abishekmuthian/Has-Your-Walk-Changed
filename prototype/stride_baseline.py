"""Could stride-to-stride variability be shown as a change against the person's own baseline?

PLAN.md, "Stride-to-stride variability: our error", "Against the person's own baseline". Our own
error (61 to 63 ms) is too large to read the value against published figures. Against the
person's own baseline a steady error cancels in part (measured^2 = real^2 + error^2), but only if

  1. the error is steady: the same in different conditions, and
  2. the baseline's 95% range is narrow enough to let a change of a size that matters through.

Measurement 1 uses the noise runs (tools/qnx_stride_noise.sh; people were off) and
stride_noise.collect(); the error per walking direction is split by local time of day (IST), by the
segment's fitted clock rate and by recording period, each with a 95% range from resampling whole
segments, and the difference between the two halves of each split.

Measurement 2 uses the frozen recordings and the score's own rules (score_reference.py: rows_of,
score): per person and cell with a full baseline, the variability of the baseline and of the recent
window, with a 95% range from resampling whole bouts as the speed's range is made (splitmix64,
seed 1, 1000 resamples); the smallest real change the range lets through, given the error of
measurement 1; and how the range narrows when the baseline takes more crossings.

Ids and numbers only.

Usage: uv run --python 3.12 --with scipy --with numpy prototype/stride_baseline.py
           [--noise testdata/live/noise] [--live testdata/live] [--people-run DIR]
"""
import argparse
import datetime
from types import SimpleNamespace

import numpy as np

import score_reference as sr
import stride_noise as sn

RESAMPLES = 1000
FPS_SPLIT = 24.92           # the C110 runs at about 24.8 to 24.9 or about 25.0 fps
REFERENCE = (0.049, 0.106)  # non-fallers, later fallers (Hausdorff 2001, search summary): +116%


# ---- measurement 1: is our error steady? --------------------------------------------------------

def ist_hour(name):
    """seg_YYYYMMDD_HHMMSS_N.json, UTC, to the local hour in India (UTC+5:30)."""
    t = datetime.datetime.strptime(name[4:19], "%Y%m%d_%H%M%S") + datetime.timedelta(hours=5, minutes=30)
    return t.hour + t.minute / 60


SPLITS = [
    ("time of day (IST)", "day 06-17", "evening and night 17-06", lambda name, fps: 6 <= ist_hour(name) < 17),
    ("clock rate", f"under {FPS_SPLIT} fps", f"{FPS_SPLIT} fps or more", lambda name, fps: fps < FPS_SPLIT),
    ("recording period", "Nov 17-18", "Nov 24-26", lambda name, fps: name[4:12] <= "20261118"),
]


def error_of(segs, rounding):
    _, noise, _, _, matched = sn.stats(segs, rounding)
    return np.sqrt(noise ** 2 + rounding ** 2) if matched else np.nan


def resampled_errors(segs, rounding, rng):
    out = []
    for _ in range(RESAMPLES):
        out.append(error_of([segs[k] for k in rng.integers(0, len(segs), len(segs))], rounding))
    return np.array(out)


def measurement_1(base):
    data, _, frame, rate = sn.collect(base)
    period = {name: 1.0 / fps for name, fps in rate.items()}
    errors = {}
    print("\n=== 1. Is our error steady? (noise runs, everybody's walks; ms) ===")
    for direction, by_segment in data.items():
        rng = np.random.default_rng(1)
        names = [n for n, v in by_segment.items() if v]
        rounding = float(np.median(frame)) / 2
        segs = [by_segment[n] for n in names]
        e = error_of(segs, rounding)
        errors[direction] = e
        low, high = np.nanpercentile(resampled_errors(segs, rounding, rng), [2.5, 97.5])
        matched = sum(f is not None for s in segs for _, f in s)
        print(f"\n{direction}: all {len(segs)} segments, {matched} pairs found in every run: our error {e * 1000:.1f} (95% {low * 1000:.1f} to {high * 1000:.1f})")
        for title, a_name, b_name, is_a in SPLITS:
            halves = []
            for label, want in ((a_name, True), (b_name, False)):
                part = [n for n in names if is_a(n, rate[n]) == want]
                ps = [by_segment[n] for n in part]
                r = float(np.median([period[n] for n in part])) / 2 if part else np.nan
                m = sum(f is not None for s in ps for _, f in s)
                halves.append((label, ps, r, m))
            print(f"  {title}:")
            draws = []
            for label, ps, r, m in halves:
                if not m:
                    print(f"    {label:24s} {len(ps):3d} segments, no pair found in every run")
                    draws.append(None)
                    continue
                e_part = error_of(ps, r)
                d = resampled_errors(ps, r, rng)
                lo, hi = np.nanpercentile(d, [2.5, 97.5])
                print(f"    {label:24s} {len(ps):3d} segments, {m:3d} pairs: {e_part * 1000:6.1f} (95% {lo * 1000:5.1f} to {hi * 1000:5.1f}), frame rounding {r * 1000:.1f}")
                draws.append((e_part, d))
            if all(draws):
                diff = draws[0][1] - draws[1][1]
                lo, hi = np.nanpercentile(diff, [2.5, 97.5])
                print(f"    difference {(draws[0][0] - draws[1][0]) * 1000:+.1f} (95% {lo * 1000:+.1f} to {hi * 1000:+.1f})")
    return errors


# ---- measurement 2: how wide is the baseline's range? -------------------------------------------

def pair_ds(rs):
    """The differences between neighbouring strides of a side, exactly as score_reference.describe()."""
    return [b["stance"] + b["swing"] - a["stance"] - a["swing"] for r in rs for s in ("LEFT", "RIGHT")
            for cs in [[c for c in r["cycles"] if c["side"] == s]] for a, b in zip(cs, cs[1:]) if abs(a["hs"] + a["stance"] + a["swing"] - b["hs"]) < 1e-6]


def variability(rs):
    d = pair_ds(rs)
    return float(np.sqrt(np.mean(np.square(d)) / 2)) if d else np.nan


def bout_range(rs):
    """2.5 to 97.5% of 1000 resamples of whole bouts, as describe() makes the speed's range."""
    units, order = {}, []
    for r in rs:
        if r["bout"] not in units:
            order.append(r["bout"])
            units[r["bout"]] = []
        units[r["bout"]].append(r)
    rnd = sr.SplitMix64(1)
    out = []
    for _ in range(RESAMPLES):
        w = variability([r for _ in order for r in units[order[rnd.next() % len(order)]]])
        if np.isfinite(w):
            out.append(w)
    return tuple(float(x) for x in np.percentile(out, [2.5, 97.5])) if out else (np.nan, np.nan)


def real(measured, error):
    return np.sqrt(max(0.0, measured ** 2 - error ** 2))


def split(rs):
    """Baseline and recent of one cell, as score_reference.score() splits them."""
    n = min(sr.FULL, len(rs))
    while n < len(rs) and sr.bouts(rs[:n]) < sr.BOUTS:
        n += 1
    base, after = rs[:n], rs[n:]
    m = min(sr.FULL, len(after))
    while m < len(after) and sr.bouts(after[len(after) - m:]) < sr.BOUTS:
        m += 1
    return base, after[len(after) - m:]


def measurement_2(a, errors):
    rows, _ = sr.rows_of(SimpleNamespace(live=a.live, people_run=a.people_run))
    ids = sorted({r["person"] for r in rows} - {""})
    print("\n=== 2. How wide is the baseline's range? (frozen recordings, own baseline per cell; ms) ===")
    print(f"for scale: {REFERENCE[0] * 1000:.0f} -> {REFERENCE[1] * 1000:.0f} ms (non-fallers -> later fallers) is {REFERENCE[1] / REFERENCE[0] - 1:+.0%}")
    checked = mismatches = 0
    for person in ids:
        scored = sr.score(rows, person)      # also labels bouts and spells on the rows
        own = sorted((r for r in rows if r["person"] == person), key=lambda r: (r["ms"], r["segment"], r["n"]))
        for cell in scored["cells"]:
            rs = [r for r in own if r["direction"] == cell["direction"] and r["spell"] == (cell["kind"] == "spell")]
            base, recent = split(rs)
            for part, got in (("baseline", base), ("recent", recent)):
                want = cell[part]
                checked += 1
                v = variability(got)
                same = len(pair_ds(got)) == want["stridePairs"] and (want["strideToStrideSeconds"] is None if not np.isfinite(v) else v == want["strideToStrideSeconds"])
                mismatches += not same
            if cell["baseline"]["state"] != "full":
                continue
            e = errors["LEFT_TO_RIGHT" if cell["direction"] == "L>R" else "RIGHT_TO_LEFT"]
            m = variability(base)
            low, high = bout_range(base)
            print(f"\n{person} {cell['direction']} {cell['kind']}: {len(rs)} crossings in the cell, our error {e * 1000:.1f}")
            print(f"  baseline  {len(base):3d} crossings, {sr.bouts(base)} bouts, {len(pair_ds(base)):3d} pairs: {m * 1000:6.1f} (95% {low * 1000:.1f} to {high * 1000:.1f}, "
                  f"{(low - m) / m:+.0%} to {(high - m) / m:+.0%})")
            rb = real(m, e)
            up = real(high, e) / rb - 1 if rb > 0 else np.nan
            down = f"or {real(low, e) / rb - 1:+.0%} downwards" if low > e else "downwards none can (the range's bottom is under our error)"
            print(f"            real, our error taken out: {rb * 1000:.1f}; a real change must exceed {up:+.0%} upwards to leave the range, {down}")
            if recent:
                rv = variability(recent)
                rl, rh = bout_range(recent)
                inside = low <= rv <= high if np.isfinite(rv) else None
                print(f"  recent    {len(recent):3d} crossings, {sr.bouts(recent)} bouts, {len(pair_ds(recent)):3d} pairs: {rv * 1000:6.1f} (95% {rl * 1000:.1f} to {rh * 1000:.1f}); "
                      + ("inside the baseline's range" if inside else "outside the baseline's range" if inside is False else "no pairs"))
            print("  a longer baseline (the cell's first N crossings):")
            for n in [20, 40, 60, 80, 100, len(rs)]:
                if n > len(rs) or (n == len(rs) and n in (20, 40, 60, 80, 100)):
                    continue
                part = rs[:n]
                if sr.bouts(part) < sr.BOUTS:
                    continue
                v = variability(part)
                lo, hi = bout_range(part)
                rv = real(v, e)
                up_n = real(hi, e) / rv - 1 if rv > 0 else np.nan
                print(f"    N={n:3d}: {sr.bouts(part):2d} bouts, {len(pair_ds(part)):3d} pairs: {v * 1000:6.1f} (95% {lo * 1000:.1f} to {hi * 1000:.1f}, {(hi - lo) / 2 / v:.0%} half-width); "
                      f"smallest real rise to leave it {up_n:+.0%}")
    print(f"\ncheck against score_reference.score(): {checked} baseline and recent windows, " + ("all equal" if not mismatches else f"{mismatches} differ"))
    return mismatches


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--noise", default="testdata/live/noise")
    ap.add_argument("--live", default="testdata/live")
    ap.add_argument("--people-run", default="testdata/live/analysis/people_run")
    a = ap.parse_args()
    errors = measurement_1(a.noise)
    return 1 if measurement_2(a, errors) else 0


if __name__ == "__main__":
    raise SystemExit(main())
