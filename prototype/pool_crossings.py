#!/usr/bin/env python3
"""Pooling test, step C: split recorded clips into single crossings, run the gait
algorithm on each crossing, pool the cycles and measure how repeatable each metric is.

Usage: pool_crossings.py [--fps 25] [--json OUT.json] LANDMARKS.npz [LANDMARKS.npz ...]

A crossing is a stretch where one tracked person moves steadily across the picture.
Each one is analysed in two ways: "whole" (everything tracked in that direction) and
"side-on" (trimmed to the part where the hips travel fast across the picture, which
drops the walk towards or away from the camera at the ends).
Timestamps are frame index / fps: the recorded container timestamps are unusable.
"""
import argparse, json
import numpy as np
import gait

MIN_FRAMES = gait.PAD_LENGTH + 1


def runs_of(mask, max_gap):
    idx = np.flatnonzero(mask)
    if len(idx) == 0:
        return []
    out, start, prev = [], idx[0], idx[0]
    for i in idx[1:]:
        if i - prev - 1 > max_gap:
            out.append((start, prev)); start = i
        prev = i
    out.append((start, prev))
    return out


def find_crossings(norm, valid, fps):
    """Return dicts with whole=(a,b), side_on=(a,b) or None, direction, travel, leg_visibility."""
    hip = (norm[:, gait.L_HIP, 0] + norm[:, gait.R_HIP, 0]) / 2.0
    half = max(1, int(round(0.2 * fps)))          # velocity over 0.4 s
    found = []
    for a, b in runs_of(valid, int(round(0.2 * fps))):
        if b - a + 1 < MIN_FRAMES:
            continue
        x = np.interp(np.arange(a, b + 1), np.flatnonzero(valid[a:b + 1]) + a, hip[a:b + 1][valid[a:b + 1]])
        k = 2 * half + 1
        smooth = np.convolve(np.pad(x, half, mode="edge"), np.ones(k) / k, mode="valid")
        vel = np.gradient(smooth) * fps                                   # picture widths per second
        moving = np.abs(vel) > 0.02
        sign = np.where(moving, np.sign(vel), 0.0)
        for s in (1.0, -1.0):                                             # one direction at a time
            for p, q in runs_of(sign == s, int(round(0.3 * fps))):
                if q - p + 1 < MIN_FRAMES:
                    continue
                travel = abs(smooth[q] - smooth[p])
                vis = float(np.nanmean(norm[a + p:a + q + 1, 25:33, 3]))
                speed = np.abs(vel[p:q + 1])
                fast = speed >= 0.5 * np.percentile(speed, 90)
                side = max(runs_of(fast, int(round(0.3 * fps))), key=lambda r: r[1] - r[0], default=None)
                found.append(dict(whole=(a + p, a + q), side_on=None if side is None else (a + p + side[0], a + p + side[1]),
                                  direction="LEFT_TO_RIGHT" if s > 0 else "RIGHT_TO_LEFT", travel=float(travel), leg_visibility=vis))
    found.sort(key=lambda c: c["whole"][0])
    return found


def analyse(norm, valid, fps, width, span, direction, clock=None):
    a, b = span
    if b - a + 1 < MIN_FRAMES:
        return None
    cfg = gait.Config(walking_direction=direction, minimum_cycles_per_side=1)
    return gait.analyze(norm[a:b + 1], valid[a:b + 1], np.arange(a, b + 1) / (clock or fps), width, frame_index=np.arange(a, b + 1), config=cfg)


def alternates(events):
    hs = [e["side"] for e in sorted(events, key=lambda e: e["frameIndex"]) if e["type"] == "HEEL_STRIKE"]
    return all(x != y for x, y in zip(hs, hs[1:]))


def pooled(cycles):
    """Pooled metrics from a list of cycle dicts. Asymmetry = |L-R| / mean(L,R) * 100 on pooled means."""
    m = {}
    for side in ("LEFT", "RIGHT"):
        cs = [c for c in cycles if c["side"] == side]
        get = lambda k: [c[k] for c in cs if c.get(k) is not None]
        s = side[0]
        m[f"cycles_{s}"] = len(cs)
        for name, key in (("stance", "stanceSeconds"), ("swing", "swingSeconds"), ("step", "stepSeconds"), ("double_support", "doubleSupportSeconds")):
            v = get(key); m[f"{name}_{s}"] = float(np.mean(v)) if v else np.nan
        stride = [c["stanceSeconds"] + c["swingSeconds"] for c in cs]
        m[f"stride_{s}"] = float(np.mean(stride)) if stride else np.nan
        m[f"stride_sd_{s}"] = float(np.std(stride, ddof=1)) if len(stride) > 1 else np.nan
    asym = lambda l, r: abs(l - r) / ((l + r) / 2) * 100 if np.isfinite(l) and np.isfinite(r) and l + r > 0 else np.nan
    for name in ("stance", "swing", "step"):
        m[f"{name}_asym_pct"] = asym(m[f"{name}_L"], m[f"{name}_R"])
    stride = np.nanmean([m["stride_L"], m["stride_R"]])
    m["stride"] = float(stride)
    m["cadence_steps_per_min"] = 120.0 / stride if stride > 0 else np.nan
    m["double_support_pct"] = np.nanmean([m["double_support_L"], m["double_support_R"]]) / stride * 100
    m["stance_pct"] = np.nanmean([m["stance_L"], m["stance_R"]]) / stride * 100
    m["stride_cv_pct"] = np.nanmean([m["stride_sd_L"], m["stride_sd_R"]]) / stride * 100
    return m


REPORTED = ["stride", "cadence_steps_per_min", "stance_pct", "double_support_pct", "step_L", "step_R",
            "step_asym_pct", "stance_asym_pct", "swing_asym_pct", "stride_cv_pct"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("landmarks", nargs="+"); ap.add_argument("--fps", type=float, default=25.0); ap.add_argument("--json")
    a = ap.parse_args()
    rng = np.random.default_rng(1)
    rows = []
    for path in a.landmarks:
        z = np.load(path); meta = json.loads(str(z["meta"])); norm = z["norm"].astype(np.float64); valid = z["valid"]
        clip = meta["source"].rsplit(".", 1)[0]
        print(f"\n== {clip}: {meta['frames']} frames, {int(valid.sum())} with a pose")
        print("   #  dir  whole(s)     side-on(s)   travel legvis | whole: HS alt cyc L/R | side-on: HS alt cyc L/R | gate")
        for n, c in enumerate(find_crossings(norm, valid, a.fps), 1):
            ok = c["travel"] >= 0.15 and c["leg_visibility"] >= 0.5 and c["side_on"] is not None
            row = dict(clip=clip, n=n, direction=c["direction"], ok=ok, travel=c["travel"], leg_visibility=c["leg_visibility"])
            cells = []
            for variant in ("whole", "side_on"):
                span = c[variant]
                r = analyse(norm, valid, a.fps, meta["width"], span, c["direction"]) if span else None
                good = r is not None and r["summary"] is not None
                cyc = r["cycles"] if good else []
                hs = sum(e["type"] == "HEEL_STRIKE" for e in r["events"]) if good else 0
                row[variant] = dict(span=[span[0] / a.fps, span[1] / a.fps] if span else None, heel_strikes=hs,
                                    alternates=bool(good and alternates(r["events"])), cycles=cyc,
                                    events=r["events"] if good else [])
                L = sum(x["side"] == "LEFT" for x in cyc); R = len(cyc) - L
                cells.append(f"{hs:2d} {'y' if row[variant]['alternates'] else 'n'}   {L}/{R}")
            sp = lambda s: f"{s[0] / a.fps:5.1f}-{s[1] / a.fps:5.1f}" if s else "     -     "
            print(f"  {n:2d}  {'L>R' if c['direction'][0] == 'L' else 'R>L'}  {sp(c['whole'])}  {sp(c['side_on'])}  {c['travel']:.2f}   {c['leg_visibility']:.2f}  |        {cells[0]}     |          {cells[1]}     | {'ok' if ok else 'rejected'}")
            rows.append(row)

    for variant in ("whole", "side_on"):
        use = [r for r in rows if r["ok"]]
        print(f"\n==== pooled, variant: {variant.replace('_', '-')}  ({len(use)} crossings passed the gate)")
        per = [len(r[variant]["cycles"]) for r in use]
        both = sum(1 for r in use if {"LEFT", "RIGHT"} <= {c["side"] for c in r[variant]["cycles"]})
        two = sum(1 for r in use if min(sum(c["side"] == s for c in r[variant]["cycles"]) for s in ("LEFT", "RIGHT")) >= 2)
        print(f"   complete cycles per crossing: mean {np.mean(per):.1f}, min {min(per)}, max {max(per)}; crossings with at least 1 cycle on both sides: {both}; with at least 2 on both sides (original gate): {two}; heel strikes alternate L/R in {sum(r[variant]['alternates'] for r in use)} of {len(use)}")
        groups = {"all": use}
        for clip in sorted({r["clip"] for r in use}):
            groups[clip[-6:]] = [r for r in use if r["clip"] == clip]
        groups["L>R"] = [r for r in use if r["direction"][0] == "L"]; groups["R>L"] = [r for r in use if r["direction"][0] == "R"]
        # balanced halves: alternate pairs of crossings so both halves hold both directions
        groups["half A"] = [r for i, r in enumerate(use) if (i // 2) % 2 == 0]; groups["half B"] = [r for i, r in enumerate(use) if (i // 2) % 2 == 1]
        table = {g: pooled([c for r in rs for c in r[variant]["cycles"]]) for g, rs in groups.items()}
        boot = []
        for _ in range(2000):
            pick = rng.integers(0, len(use), len(use))
            boot.append(pooled([c for i in pick for c in use[i][variant]["cycles"]]))
        names = list(groups)
        print("   " + f"{'metric':24s}" + "".join(f"{g:>9s}" for g in names) + "   95% range over resampled crossings")
        print("   " + f"{'cycles L/R':24s}" + "".join(f"{str(table[g]['cycles_L']) + '/' + str(table[g]['cycles_R']):>9s}" for g in names))
        for k in REPORTED:
            lo, hi = np.nanpercentile([b[k] for b in boot], [2.5, 97.5])
            print("   " + f"{k:24s}" + "".join(f"{table[g][k]:9.3f}" if abs(table[g][k]) < 10 else f"{table[g][k]:9.1f}" for g in names) + f"   {lo:.3g} to {hi:.3g}")
        # same direction, different clip: the direction bias is held constant here
        cells = {}
        for d in ("L>R", "R>L"):
            for clip in sorted({r["clip"] for r in use}):
                cells[f"{d} {clip[-6:]}"] = [r for r in use if r["direction"][0] == d[0] and r["clip"] == clip]
        t2 = {g: pooled([c for r in rs for c in r[variant]["cycles"]]) for g, rs in cells.items()}
        print("   by direction and clip:")
        print("   " + f"{'metric':24s}" + "".join(f"{g:>12s}" for g in cells))
        print("   " + f"{'crossings, cycles L/R':24s}" + "".join(f"{str(len(cells[g])) + ', ' + str(t2[g]['cycles_L']) + '/' + str(t2[g]['cycles_R']):>12s}" for g in cells))
        for k in REPORTED:
            print("   " + f"{k:24s}" + "".join(f"{t2[g][k]:12.3f}" if abs(t2[g][k]) < 10 else f"{t2[g][k]:12.1f}" for g in cells))
    if a.json:
        json.dump(rows, open(a.json, "w"), indent=1)


if __name__ == "__main__":
    main()
