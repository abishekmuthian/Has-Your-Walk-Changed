"""How much of the stride-to-stride variability is our own measurement error.

PLAN.md, "Stride-to-stride variability: our error". tools/qnx_stride_noise.sh runs gait-analyse on
QNX over the same recorded segments several times: seed 0 without noise, seeds 1.. with an
invisible change to the frames (one colour value in 100,000 moved by one step). The walk is the
same in every run, so whatever changes between runs is the pipeline's own error.

Pairs of strides are taken exactly as the score takes them (gait-core/src/baseline.cpp,
describe()): the cycles the store keeps (stance share at least 50%), one side at a time, a cycle
and the next one when it starts where the first ended; d = the difference of their stride times;
the measure is sqrt(mean(d^2) / 2).

Per walking direction it prints:
  measured        the measure on the clean run (seed 0), all its pairs
  pipeline noise  sqrt(mean over pairs found in every run of var_runs(d) / 2)
  frame rounding  heel strikes lie on whole frames: each is off by up to half a frame, uniformly
                  (variance T^2/12); d = HS3 - 2 HS2 + HS1 has variance 6 T^2/12, so the measure
                  gets sqrt(T^2/4) = T/2 (20 ms at 25 frames per second)
  estimated real  sqrt(max(0, measured^2 - noise^2 - rounding^2)), with a 95% range from
                  resampling whole segments
and how unstable the runs are: pairs not found in every run (left out of the noise, so the noise
is a lower bound) and crossings that pass in one run and not in another.

Usage: uv run --python 3.12 --with numpy prototype/stride_noise.py [testdata/live/noise]
"""
import glob
import json
import os
import sys

import numpy as np

MIN_STANCE_SHARE = 0.5      # apps/analyse/analyse.cpp, kMinimumStanceShare
MATCH_FRAMES = 2            # a pair in another run is the same pair if its first heel strike is this close
RESAMPLES = 1000


def kept_cycles(crossing):
    out = []
    for c in crossing["report"]["cycles"]:
        total = c["stanceSeconds"] + c["swingSeconds"]
        if total > 0 and c["stanceSeconds"] / total >= MIN_STANCE_SHARE - 1e-9:
            out.append(c)
    return out


def pairs(crossing):
    """(side, first heel strike in seconds, d in seconds) for each pair, as describe() pairs them."""
    out = []
    cycles = kept_cycles(crossing)
    for side in ("LEFT", "RIGHT"):
        before = None
        for c in cycles:
            if c["side"] != side:
                continue
            if before is not None:
                end = before["heelStrikeSeconds"] + before["stanceSeconds"] + before["swingSeconds"]
                if abs(end - c["heelStrikeSeconds"]) < 1e-4:
                    d = (c["stanceSeconds"] + c["swingSeconds"]) - (before["stanceSeconds"] + before["swingSeconds"])
                    out.append((side, before["heelStrikeSeconds"], d))
            before = c
    return out


def overlap(a, b):
    return max(0, min(a[1], b[1]) - max(a[0], b[0]) + 1)


def collect(base):
    """Per direction: per segment, the list of (d0, [d in every run] or None); crossings that flip
    at the gate; the frame periods; the frame rate of each segment."""
    runs = sorted(d for d in glob.glob(os.path.join(base, "seed*")) if os.path.isdir(d))
    runs.sort(key=lambda d: int(os.path.basename(d)[4:]))
    if len(runs) < 2 or not runs[0].endswith("seed0"):
        sys.exit("need seed0 and at least one other seed in " + base)
    names = sorted(set.intersection(*(set(os.listdir(r)) for r in runs)))
    print(f"runs: {', '.join(os.path.basename(r) for r in runs)}; segments in every run: {len(names)}")
    if not names:
        sys.exit("no segment is in every run yet")

    data = {"LEFT_TO_RIGHT": {}, "RIGHT_TO_LEFT": {}}
    flips = {"LEFT_TO_RIGHT": [0, 0], "RIGHT_TO_LEFT": [0, 0]}
    frame = []
    rate = {}
    for name in names:
        reports = [json.load(open(os.path.join(r, name))) for r in runs]
        if any("error" in r for r in reports):
            continue
        fps = reports[0].get("clockFramesPerSecond") or reports[0]["framesPerSecond"]
        frame.append(1.0 / fps)
        rate[name] = fps
        for c0 in reports[0]["crossings"]:
            if not c0.get("sideOn"):
                continue
            direction = c0["direction"]
            if direction not in data:
                continue
            # the same crossing in every other run: the one whose side-on part overlaps most
            same = []
            for r in reports[1:]:
                best = max((c for c in r["crossings"] if c.get("sideOn")), key=lambda c: overlap(c["sideOn"], c0["sideOn"]), default=None)
                same.append(best if best is not None and overlap(best["sideOn"], c0["sideOn"]) > 0 else None)
            if c0["passes"] or any(c is not None and c["passes"] for c in same):
                flips[direction][1] += 1
                if not (c0["passes"] and all(c is not None and c["passes"] for c in same)):
                    flips[direction][0] += 1
            if not c0["passes"]:
                continue
            rows = data[direction].setdefault(name, [])
            for side, t0, d0 in pairs(c0):
                found = [d0]
                for c in same:
                    if c is None or not c["passes"]:
                        found = None
                        break
                    near = [(abs(t - t0), d) for s, t, d in pairs(c) if s == side and abs(t - t0) <= MATCH_FRAMES / fps + 1e-9]
                    if not near:
                        found = None
                        break
                    found.append(min(near)[1])
                rows.append((d0, found))
    return data, flips, frame, rate


def stats(segs, rounding):
    """measured, pipeline noise, estimated real, pairs in the clean run, pairs found in every run."""
    d0 = np.array([d for s in segs for d, _ in s])
    matched = np.array([f for s in segs for _, f in s if f is not None])
    measured = np.sqrt(np.mean(d0 ** 2) / 2) if len(d0) else np.nan
    noise = np.sqrt(np.mean(np.var(matched, axis=1, ddof=1)) / 2) if len(matched) else np.nan
    real = np.sqrt(max(0.0, measured ** 2 - noise ** 2 - rounding ** 2)) if len(d0) and len(matched) else np.nan
    return measured, noise, real, len(d0), len(matched)


def main():
    base = sys.argv[1] if len(sys.argv) > 1 else "testdata/live/noise"
    data, flips, frame, _ = collect(base)

    t = float(np.median(frame))
    rounding = t / 2
    print(f"frame period {t * 1000:.1f} ms (median of the clock rates); frame rounding adds {rounding * 1000:.1f} ms (T/2)")
    print()
    rng = np.random.default_rng(1)

    def stats_(segs):
        return stats(segs, rounding)

    for direction, segs in data.items():
        segs = [v for v in segs.values() if v]
        if not segs:
            print(f"{direction}: no passing crossing with a pair of strides\n")
            continue
        measured, noise, real, n0, nm = stats_(segs)
        reals = []
        for _ in range(RESAMPLES):
            pick = [segs[k] for k in rng.integers(0, len(segs), len(segs))]
            reals.append(stats_(pick)[2])
        low, high = np.nanpercentile(reals, [2.5, 97.5])
        d0 = np.array([d for s in segs for d, _ in s])
        robust = 1.4826 * np.median(np.abs(d0 - np.median(d0))) / np.sqrt(2)
        error = np.sqrt(noise ** 2 + rounding ** 2)
        print(f"{direction}: {len(segs)} segments, {n0} pairs in the clean run, {nm} found in every run ({nm / n0:.0%})")
        print(f"  measured            {measured * 1000:6.1f} ms   (robust, from the median absolute deviation: {robust * 1000:.1f} ms; largest |d| {np.max(np.abs(d0)) * 1000:.0f} ms)")
        print(f"  pipeline noise      {noise * 1000:6.1f} ms   (lower bound: pairs not found in every run are left out)")
        print(f"  frame rounding      {rounding * 1000:6.1f} ms")
        print(f"  our error together  {error * 1000:6.1f} ms   = {error ** 2 / measured ** 2:.0%} of measured squared")
        print(f"  estimated real      {real * 1000:6.1f} ms   (95% range {low * 1000:.1f} to {high * 1000:.1f} ms, resampling segments)")
        f, n = flips[direction]
        print(f"  crossings passing in some run but not every run: {f} of {n}")
        print()


if __name__ == "__main__":
    main()
