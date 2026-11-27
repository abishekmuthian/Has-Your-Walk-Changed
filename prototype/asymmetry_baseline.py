"""Could left/right asymmetry be shown as a change against the person's own baseline?

PLAN.md, "Asymmetry: our error and the baseline's range". The rule since the pooling test is to show
asymmetry only as a change from the same person's same-direction baseline, never as a value: the
direction bias is large (step asymmetry 24 to 28% left to right, 0 to 4% right to left). A change
can be read only if

  1. our own error (what changes between runs on the same walk) is small and steady, and
  2. the baseline's 95% range is narrow enough to let a change of a size that matters through.

The measures are those of gait-core (gait_analyzer.cpp, asymmetry()): the side means of stance,
swing and step time over a window's cycles, |L - R| / mean(L, R) * 100. The signed version,
(L - R) / mean * 100, is given next to it: noise pushes the absolute value up (it cannot go below
zero), the signed one it only spreads. Windows pool their cycles; a single crossing has 2 to 3 cycles
per side. Cycles are those the store keeps (stance share at least 50%).

Measurement 1 uses the noise runs (tools/qnx_stride_noise.sh; people were off): crossings that pass
in every run, matched as stride_noise.collect() matches them; the spread between runs of one
crossing, and of a window of 20 crossings drawn from them (the size of a baseline), with 95% ranges
from resampling segments; split as stride_baseline.SPLITS splits.

Measurement 2 uses the frozen recordings and the score's own rules (score_reference.py: rows_of,
score; stride_baseline.split): per person and cell with a full baseline, the value of baseline and
recent with a 95% range from resampling whole bouts (splitmix64, seed 1, 1000 resamples), the
smallest change that leaves the range, and how the range narrows with a longer baseline; and the two
directions of the same person side by side.

Ids and numbers only.

Usage: uv run --python 3.12 --with scipy --with numpy prototype/asymmetry_baseline.py
           [--noise testdata/live/noise] [--live testdata/live] [--people-run DIR]
"""
import argparse
import glob
import json
import os
from types import SimpleNamespace

import numpy as np

import score_reference as sr
import stride_baseline as sb
import stride_noise as sn

RESAMPLES = 1000
WINDOW = sr.FULL            # crossings in a baseline
MEASURES = ("stance", "swing", "step")
LIMIT = 1e-9


# ---- the measure --------------------------------------------------------------------------------

def side_means(cycles, measure):
    """Mean of one measure per side; cycles are dicts with side, stance, swing, step (None allowed)."""
    out = {}
    for side in ("LEFT", "RIGHT"):
        v = [c[measure] for c in cycles if c["side"] == side and c[measure] is not None]
        out[side] = float(np.mean(v)) if v else None
    return out


def asymmetry(cycles, measure, signed=False):
    """gait-core's asymmetry() in percent; signed: (L - R) / mean. NaN when a side has no value."""
    m = side_means(cycles, measure)
    if m["LEFT"] is None or m["RIGHT"] is None:
        return np.nan
    mean = (m["LEFT"] + m["RIGHT"]) / 2
    if abs(mean) < 1e-12:
        return np.nan
    d = m["LEFT"] - m["RIGHT"]
    return (d if signed else abs(d)) / mean * 100


def of_rows(rs, measure, signed=False):
    return asymmetry([c for r in rs for c in r["cycles"]], measure, signed)


def report_cycles(crossing):
    """The kept cycles of a crossing in a gait-analyse report, in the rows' shape."""
    return [dict(side=c["side"], stance=c["stanceSeconds"], swing=c["swingSeconds"], step=c.get("stepSeconds"))
            for c in sn.kept_cycles(crossing)]


# ---- check: the formula and the step field ------------------------------------------------------

def check_against_reports(rows, live):
    """Every crossing whose cycles the stance rule left alone: the asymmetries from the row's cycles
    against the report's *AsymmetryPercent (written by gait-core on QNX)."""
    path = {os.path.basename(p)[:-5]: p for p in glob.glob(os.path.join(live, "2026*", "seg_*.json"))}
    checked = differ = skipped = 0
    worst = 0.0
    for r in rows:
        g = json.load(open(path[r["segment"]]))
        rep = g["crossings"][r["n"] - 1]["report"]
        if len(rep["cycles"]) != len(r["cycles"]):
            skipped += 1
            continue
        for measure in MEASURES:
            want = rep["summary"][measure + "AsymmetryPercent"]
            got = of_rows([r], measure)
            checked += 1
            if want is None or not np.isfinite(got):
                differ += (want is None) != (not np.isfinite(got))
                continue
            worst = max(worst, abs(got - want))
            differ += abs(got - want) > LIMIT
    print(f"check against the reports of gait-core on QNX: {checked} values in {len(rows) - skipped} crossings "
          f"({skipped} left out, the stance rule removed a cycle): " + ("all equal" if not differ else f"{differ} differ")
          + f", largest difference {worst:.1e} points")
    return differ


# ---- measurement 1: our error -------------------------------------------------------------------

def collect(base):
    """Per direction: per segment, a list of crossings, each the kept cycles in every run (seed0
    first); only crossings that pass in every run. Also the clock rate of each segment."""
    runs = sorted((d for d in glob.glob(os.path.join(base, "seed*")) if os.path.isdir(d)), key=lambda d: int(os.path.basename(d)[4:]))
    names = sorted(set.intersection(*(set(os.listdir(r)) for r in runs)))
    data = {"LEFT_TO_RIGHT": {}, "RIGHT_TO_LEFT": {}}
    rate = {}
    for name in names:
        reports = [json.load(open(os.path.join(r, name))) for r in runs]
        if any("error" in r for r in reports):
            continue
        rate[name] = reports[0].get("clockFramesPerSecond") or reports[0]["framesPerSecond"]
        for c0 in reports[0]["crossings"]:
            if not (c0.get("sideOn") and c0["passes"]) or c0["direction"] not in data:
                continue
            same = []
            for r in reports[1:]:
                best = max((c for c in r["crossings"] if c.get("sideOn")), key=lambda c: sn.overlap(c["sideOn"], c0["sideOn"]), default=None)
                same.append(best if best is not None and sn.overlap(best["sideOn"], c0["sideOn"]) > 0 else None)
            if all(c is not None and c["passes"] for c in same):
                data[c0["direction"]].setdefault(name, []).append([report_cycles(c) for c in [c0] + same])
    print(f"noise runs: {', '.join(os.path.basename(r) for r in runs)}; segments in every run: {len(names)}")
    return data, rate


def crossing_noise(crossings, measure):
    """sqrt(mean over crossings of the variance between runs) of the signed asymmetry of one crossing."""
    v = []
    for runs in crossings:
        a = [asymmetry(cs, measure, signed=True) for cs in runs]
        if np.all(np.isfinite(a)):
            v.append(np.var(a, ddof=1))
    return float(np.sqrt(np.mean(v))) if v else np.nan, len(v)


def window_noise(crossings, measure, rng, draws=200):
    """The spread between runs of a window of WINDOW crossings drawn from these: sqrt(mean variance)."""
    if not crossings:
        return np.nan
    v = []
    for _ in range(draws):
        pick = [crossings[k] for k in rng.integers(0, len(crossings), WINDOW)]
        a = [asymmetry([c for runs in pick for c in runs[k]], measure, signed=True) for k in range(len(pick[0]))]
        if np.all(np.isfinite(a)):
            v.append(np.var(a, ddof=1))
    return float(np.sqrt(np.mean(v))) if v else np.nan


def segment_range(by_segment, names, measure, rng, f):
    """2.5 to 97.5% of f over resamples of whole segments."""
    out = []
    for _ in range(RESAMPLES // 5):
        pick = [c for k in rng.integers(0, len(names), len(names)) for c in by_segment[names[k]]]
        out.append(f(pick))
    return tuple(np.nanpercentile(out, [2.5, 97.5]))


def measurement_1(base):
    data, rate = collect(base)
    print("\n=== 1. Our error (noise runs, everybody's walks; signed asymmetry, percentage points) ===")
    out = {}
    for direction, by_segment in data.items():
        names = [n for n, v in by_segment.items() if v]
        crossings = [c for n in names for c in by_segment[n]]
        clean = [c for runs in crossings for c in runs[0]]
        print(f"\n{direction}: {len(names)} segments, {len(crossings)} crossings passing in every run")
        for measure in MEASURES:
            rng = np.random.default_rng(1)
            one, n = crossing_noise(crossings, measure)
            win = window_noise(crossings, measure, rng)
            lo, hi = segment_range(by_segment, names, measure, rng, lambda p: window_noise(p, measure, np.random.default_rng(2), 50))
            out[(direction, measure)] = win
            print(f"  {measure:6s} clean run, all crossings pooled: {asymmetry(clean, measure):5.1f} (signed {asymmetry(clean, measure, True):+5.1f}); "
                  f"between runs: one crossing {one:5.1f} ({n} crossings), a window of {WINDOW} {win:4.1f} (95% {lo:.1f} to {hi:.1f})")
        for title, a_name, b_name, is_a in sb.SPLITS:
            print(f"  {title}:")
            halves = []
            for label, want in ((a_name, True), (b_name, False)):
                part = [n for n in names if is_a(n, rate[n]) == want]
                halves.append((label, part))
            for measure in MEASURES:
                vals = []
                for label, part in halves:
                    cs = [c for n in part for c in by_segment[n]]
                    vals.append((label, len(part), len(cs), window_noise(cs, measure, np.random.default_rng(1))))
                print(f"    {measure:6s} " + "; ".join(f"{label} {ns} segments, {nc} crossings: {w:4.1f}" for label, ns, nc, w in vals))
    return out


# ---- measurement 2: the baseline's range --------------------------------------------------------

def bout_range(rs, f):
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
        w = f([r for _ in order for r in units[order[rnd.next() % len(order)]]])
        if np.isfinite(w):
            out.append(w)
    return tuple(float(x) for x in np.percentile(out, [2.5, 97.5])) if out else (np.nan, np.nan)


def cycles_per_side(rs, measure):
    cyc = [c for r in rs for c in r["cycles"] if c[measure] is not None]
    return sum(c["side"] == "LEFT" for c in cyc), sum(c["side"] == "RIGHT" for c in cyc)


def line(label, rs, measure, signed):
    f = lambda p: of_rows(p, measure, signed)
    v = f(rs)
    lo, hi = bout_range(rs, f)
    nl, nr = cycles_per_side(rs, measure)
    return v, lo, hi, (f"{label:9s} {len(rs):3d} crossings, {sr.bouts(rs):2d} bouts, {nl:3d}/{nr:3d} cycles L/R: "
                       f"{v:+6.1f} (95% {lo:+.1f} to {hi:+.1f}; {lo - v:+.1f} to {hi - v:+.1f} points)")


def measurement_2(a, noise):
    rows, _ = sr.rows_of(SimpleNamespace(live=a.live, people_run=a.people_run))
    differ = check_against_reports(rows, a.live)
    ids = sorted({r["person"] for r in rows} - {""})
    print("\n=== 2. The baseline's range (frozen recordings, own baseline per cell; percentage points) ===")
    checked = mismatches = 0
    for person in ids:
        scored = sr.score(rows, person)      # also labels bouts and spells on the rows
        own = sorted((r for r in rows if r["person"] == person), key=lambda r: (r["ms"], r["segment"], r["n"]))
        full = {}
        for cell in scored["cells"]:
            rs = [r for r in own if r["direction"] == cell["direction"] and r["spell"] == (cell["kind"] == "spell")]
            base, recent = sb.split(rs)
            for part, got in (("baseline", base), ("recent", recent)):
                checked += 1
                mismatches += bool(len(got) != cell[part]["crossings"] or (got and sr.bouts(got) != cell[part]["bouts"]))
            if cell["baseline"]["state"] != "full":
                continue
            full[cell["direction"]] = rs
            d = "LEFT_TO_RIGHT" if cell["direction"] == "L>R" else "RIGHT_TO_LEFT"
            print(f"\n{person} {cell['direction']} {cell['kind']}: {len(rs)} crossings in the cell")
            for measure in MEASURES:
                print(f"  {measure} (signed, L - R; absolute as gait-core: baseline {of_rows(base, measure):.1f}, recent {of_rows(recent, measure):.1f})"
                      f"; our error in a window of {WINDOW}: {noise[(d, measure)]:.1f}")
                v, lo, hi, text = line("baseline", base, measure, True)
                print("    " + text)
                if recent:
                    rv, _, _, rtext = line("recent", recent, measure, True)
                    print("    " + rtext + ("; inside the baseline's range" if lo <= rv <= hi else "; outside the baseline's range"))
                print("    a longer baseline (the cell's first N crossings), half-width of the range:")
                parts = []
                for n in [20, 40, 60, 80, 100]:
                    if n >= len(rs) or sr.bouts(rs[:n]) < sr.BOUTS:
                        continue
                    lo_n, hi_n = bout_range(rs[:n], lambda p: of_rows(p, measure, True))
                    parts.append(f"N={n} {(hi_n - lo_n) / 2:.1f}")
                lo_a, hi_a = bout_range(rs, lambda p: of_rows(p, measure, True))
                parts.append(f"all {len(rs)} {(hi_a - lo_a) / 2:.1f}")
                print("      " + ", ".join(parts))
        if len(full) == 2:
            print(f"\n{person}: the two directions, all crossings of each spell cell (signed, L - R)")
            for measure in MEASURES:
                texts = [f"{d} " + line("", full[d], measure, True)[3].strip() for d in ("L>R", "R>L")]
                print(f"  {measure:6s} " + "\n         ".join(texts))
    print(f"\ncheck against score_reference.score(): {checked} baseline and recent windows, " + ("all equal" if not mismatches else f"{mismatches} differ"))
    return differ + mismatches


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--noise", default="testdata/live/noise")
    ap.add_argument("--live", default="testdata/live")
    ap.add_argument("--people-run", default="testdata/live/analysis/people_run")
    a = ap.parse_args()
    noise = measurement_1(a.noise)
    return 1 if measurement_2(a, noise) else 0


if __name__ == "__main__":
    raise SystemExit(main())
