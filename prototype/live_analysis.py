#!/usr/bin/env python3
"""Step 9 part 4: first analysis of the walks gait-capture and gait-analyse recorded on QNX.

Usage: live_analysis.py [--live testdata/live] [--segments LIST] [--capture-log LOG] [--reference NPZ ...] [--out DIR]

  --segments     one DAY/NAME per line; only these are used (default: LIVE/analysis/segments.txt,
                 or everything in LIVE/2026*/ if that does not exist)
  --capture-log  gait-capture's log, for the minutes really recorded per day
  --reference    landmarks of the deliberate walks of Nov 16, one known person
  --out          where crossings.csv and summary.json go (default LIVE/analysis, git-ignored)

Reads the reports (.json), frame times (.csv) and landmarks (.poseclip) that came from QNX; runs
no pose model and needs no video. Crossings, gate, events and speed are gait-analyse's own
(check_crossings.py segments shows that the Python gives the same). Days are India time.
There is no ground truth and nobody is identified: this measures repeatability, not accuracy.

Run with: uv run --python 3.12 --with scipy --with numpy prototype/live_analysis.py ...
"""
import argparse, csv, datetime, glob, json, os, re
from collections import Counter, defaultdict
import numpy as np
from scipy.stats import theilslopes
import gait
from check_crossings import body_speed
from check_pose_clip import read_poseclip
from crossing_speed import body_length_px
from pool_crossings import alternates, analyse, find_crossings, pooled

FPS = 25.0                    # what gait-analyse assumes
IST = datetime.timedelta(hours=5, minutes=30)
ENOUGH = 10                   # crossings below which a group is not reported as a value
BOUT_GAP = 60.0               # crossings closer than this belong to one bout of walking
METRICS = ["speed", "stride", "stance_pct", "double_support_pct"]
UNIT = {"speed": "body lengths/s", "stride": "s", "stance_pct": "%", "double_support_pct": "%"}
DIRS = {"L>R": "LEFT_TO_RIGHT", "R>L": "RIGHT_TO_LEFT"}
rng = np.random.default_rng(1)


def head(text):
    print(f"\n==== {text}")


# ---- reading -------------------------------------------------------------------------------

def load(a):
    names = [l.strip() for l in open(a.segments) if l.strip()] if a.segments else \
        [os.path.relpath(p, a.live)[:-5] for p in sorted(glob.glob(os.path.join(a.live, "2026*", "seg_*.json")))]
    segs, errors = [], []
    for n in names:
        base = os.path.join(a.live, n)
        g = json.load(open(base + ".json"))
        if "error" in g:
            errors.append((n, g["error"])); continue
        rows = list(csv.DictReader(open(base + ".csv")))
        stamp = datetime.datetime.strptime(re.search(r"seg_(\d{8}_\d{6})", n)[1], "%Y%m%d_%H%M%S")
        segs.append(dict(name=g["segment"], day=n.split("/")[0], base=base, g=g, start=stamp,
                         arrival=np.array([int(r["arrival_ns"]) for r in rows]) / 1e9,
                         packet=np.array([int(r["packet_index"]) for r in rows])))
    return segs, errors


# ---- frame timing --------------------------------------------------------------------------

def fit_clock(t):
    """Seconds per frame, from a robust line through arrival time against frame number (bursts
    at the start of a connection and stalls would tilt a least-squares line)."""
    i = np.arange(len(t))
    keep = i if len(i) <= 1500 else np.linspace(0, len(i) - 1, 1500).astype(int)
    slope, icept, _, _ = theilslopes(t[keep] - t[0], keep)
    return float(slope), t - t[0] - icept - slope * i


def timing(segs):
    head("Frame timing (QNX arrival times)")
    stalls = []
    for s in segs:
        s["period"], res = fit_clock(s["arrival"])
        s["jitter_ms"] = float(np.median(np.abs(res)) * 1.4826 * 1000)
        gaps = np.diff(s["arrival"])
        for k in np.flatnonzero(gaps > 0.2):
            before, after = res[max(0, k - 24):k + 1], res[k + 15:k + 40]
            # a stall is followed by a burst that brings the line back; lost frames leave a step
            step = float(np.median(after) - np.median(before)) if len(after) >= 10 and len(before) >= 10 else None
            stalls.append(dict(seg=s["name"], frame=int(k), gap=float(gaps[k]), step=step))
    rate = np.array([1 / s["period"] for s in segs])
    q = np.percentile(rate, [0, 5, 50, 95, 100])
    print(f"   {len(segs)} segments, {sum(len(s['arrival']) for s in segs)} frames; segments with a hole in the packet numbers: "
          f"{sum(bool((np.diff(s['packet']) != 1).any()) for s in segs)}")
    print(f"   frame rate per segment: min {q[0]:.2f}, 5% {q[1]:.2f}, median {q[2]:.2f}, 95% {q[3]:.2f}, max {q[4]:.2f} fps")
    print(f"   segments more than 0.5% from 25 fps: {int((np.abs(rate / FPS - 1) > 0.005).sum())}; more than 2%: {int((np.abs(rate / FPS - 1) > 0.02).sum())}")
    print(f"   arrival jitter around the line (robust SD): median {np.median([s['jitter_ms'] for s in segs]):.0f} ms, worst segment {max(s['jitter_ms'] for s in segs):.0f} ms")
    known = [x for x in stalls if x["step"] is not None]
    lost = [x for x in known if x["step"] > 0.06]
    print(f"   gaps over 200 ms: {len(stalls)} in {len({x['seg'] for x in stalls})} segments, longest {max(x['gap'] for x in stalls):.2f} s; "
          f"{len(known) - len(lost)} followed by a catching-up burst, {len(lost)} leave a lasting step over 60 ms, {len(stalls) - len(known)} too close to an end to tell")
    for x in lost:
        print(f"      step {x['step'] * 1000:.0f} ms after a gap of {x['gap'] * 1000:.0f} ms: {x['seg']} frame {x['frame']}")
    return dict(rate_percentiles=q.tolist(), stalls=len(stalls), lasting_steps=lost), lost


# ---- crossings -----------------------------------------------------------------------------

def crossing_rows(segs):
    rows = []
    for s in segs:
        clip = None
        for n, c in enumerate(s["g"]["crossings"], 1):
            mid = sum(c["sideOn"] or c["whole"]) / 2
            when = s["start"] + datetime.timedelta(seconds=mid / FPS)
            r = dict(seg=s, n=n, c=c, passes=c["passes"], direction="L>R" if c["direction"][0] == "L" else "R>L",
                     when=when, day=(when + IST).strftime("%m-%d"), hour=(when + IST).hour, speed=c["bodySpeed"],
                     cycles=c["report"]["cycles"] if c["report"] else [])
            if c["passes"]:
                if clip is None:
                    clip = read_poseclip(s["base"] + ".poseclip")
                p = pooled(r["cycles"])
                r.update(stride=p["stride"], stance_pct=p["stance_pct"], double_support_pct=p["double_support_pct"], body=proportions(clip, c["sideOn"]))
            rows.append(r)
    bout, last = -1, None
    for r in sorted((r for r in rows if r["passes"]), key=lambda r: r["when"]):
        if last is None or (r["when"] - last).total_seconds() > BOUT_GAP:
            bout += 1
        r["bout"], last = bout, r["when"]
    return rows


def proportions(clip, span):
    """Body measures over the side-on part that do not depend on pace."""
    a, b = span; ok = np.flatnonzero(clip["valid"][a:b + 1]) + a
    n = clip["norm"][ok].astype(np.float64); w = clip["world"][ok].astype(np.float64)
    d = lambda i, j: np.linalg.norm(w[:, i, :3] - w[:, j, :3], axis=1)
    torso = np.linalg.norm((w[:, 11, :3] + w[:, 12, :3]) / 2 - (w[:, 23, :3] + w[:, 24, :3]) / 2, axis=1)
    thigh, shank = (d(23, 25) + d(24, 26)) / 2, (d(25, 27) + d(26, 28)) / 2
    med = lambda x: float(np.median(x))
    hip_x = (n[:, 23, 0] + n[:, 24, 0]) / 2
    mid = np.abs(hip_x - np.median(hip_x)) <= 0.05
    return dict(torso_to_leg=med(torso / (thigh + shank)), thigh_to_shank=med(thigh / shank),
                shoulders_to_leg=med(d(11, 12) / (thigh + shank)), size_px=med(body_length_px(n, clip["width"], clip["height"])[mid]),
                foot_y=med(np.maximum(n[:, 31, 1], n[:, 32, 1])))


# ---- clock comparison ----------------------------------------------------------------------

def reanalyse(s, c, clip, period):
    """The crossing's side-on part again, frame i at i * period. Frame spans and smoothing windows
    stay as gait-analyse had them, so only the clock changes."""
    a, b = c["sideOn"]
    norm, valid = clip["norm"].astype(np.float64), clip["valid"]
    cfg = gait.Config(walking_direction=c["direction"], minimum_cycles_per_side=1)
    r = gait.analyze(norm[a:b + 1], valid[a:b + 1], np.arange(a, b + 1) * period, clip["width"], frame_index=np.arange(a, b + 1), config=cfg)
    cyc = r["cycles"]; L = sum(k["side"] == "LEFT" for k in cyc); R = len(cyc) - L
    speed = body_speed(norm, valid, FPS, clip["width"], clip["height"], (a, b)) / (period * FPS)
    return r, cyc, min(L, R) >= 1 and alternates(r["events"]), speed


def clock(rows, lost):
    head("Clock: frame number / 25 against the rate fitted to the arrival times")
    ev = lambda events: [(e["frameIndex"], e["side"], e["type"]) for e in events]
    use = [r for r in rows if r["passes"]]
    zero = 0.0; changed_gate = changed_events = 0; shift = defaultdict(list); groups = defaultdict(lambda: ([], []))
    for r in use:
        s, c = r["seg"], r["c"]
        clip = read_poseclip(s["base"] + ".poseclip")
        _, cyc, _, speed = reanalyse(s, c, clip, 1 / FPS)                         # control: must reproduce the report
        p0 = pooled(cyc)
        zero = max([zero, abs(speed - r["speed"])] + [abs(p0[k] - r[k]) for k in METRICS[1:]])
        rep, cyc, ok, speed = reanalyse(s, c, clip, s["period"])
        changed_gate += not ok; changed_events += ev(rep["events"]) != ev(c["report"]["events"])
        if not ok:
            continue
        p = pooled(cyc); new = dict(speed=speed, **{k: p[k] for k in METRICS[1:]})
        for k in METRICS:
            shift[k].append((new[k] - r[k]) / r[k] * 100 if np.isfinite(r[k]) and r[k] else np.nan)
        r["fitted"] = new
        groups[(r["day"], r["direction"])][0].append(r["speed"]); groups[(r["day"], r["direction"])][1].append(speed)
    print(f"   control, 25 fps forced: largest difference from the QNX reports {zero:.1e}")
    print(f"   {len(use)} passing crossings: gate changes for {changed_gate}, events change for {changed_events}")
    out = {}
    for k in METRICS:
        v = np.array(shift[k]); v = v[np.isfinite(v)]; out[k] = [float(x) for x in np.percentile(v, [0, 5, 50, 95, 100])]
        print(f"   {k:20s} change per crossing: min {v.min():+.2f}%, median {np.median(v):+.2f}%, max {v.max():+.2f}%")
    for (d, dr), (x, y) in sorted(groups.items()):
        print(f"   {d} {dr}: mean speed {np.mean(x):.4f} -> {np.mean(y):.4f} ({(np.mean(y) / np.mean(x) - 1) * 100:+.2f}%)")
    names = {x["seg"] for x in lost}
    hit = [r for r in use if r["seg"]["name"] in names and any(x["seg"] == r["seg"]["name"] and r["c"]["sideOn"][0] - 5 <= x["frame"] <= r["c"]["sideOn"][1] + 5 for x in lost)]
    print(f"   passing crossings with a lasting time step inside their side-on part: {len(hit)}")
    # the test must be able to see a fault: the same walk as if the camera had sent 29.8 fps
    r = use[len(use) // 2]; s = r["seg"]; clip = read_poseclip(s["base"] + ".poseclip")
    period, _ = fit_clock(s["arrival"][0] + (s["arrival"] - s["arrival"][0]) * (25 / 29.8))
    _, cyc, _, _ = reanalyse(s, r["c"], clip, period)
    st = np.mean([k["stanceSeconds"] + k["swingSeconds"] for k in cyc]) if cyc else np.nan
    st0 = np.mean([k["stanceSeconds"] + k["swingSeconds"] for k in r["cycles"]])
    print(f"   seeded fault, {s['name']} with arrival times as if at 29.8 fps: fitted {1 / period:.2f} fps, stride {st0:.3f} -> {st:.3f} s ({(st / st0 - 1) * 100:+.1f}%, expected about -16%)")
    return dict(control=zero, gate_changes=changed_gate, event_changes=changed_events, change_pct=out, seeded_fault_pct=float((st / st0 - 1) * 100))


# ---- counts --------------------------------------------------------------------------------

def recorded_minutes(path):
    out = Counter()
    if path:
        seen = set()
        for l in open(path, errors="replace"):
            m = re.match(r"(\d{4}-\d\d-\d\d \d\d:\d\d).*heartbeat.*last minute (\d+)", l)
            if m and int(m[2]) > 1000 and m[1] not in seen:
                seen.add(m[1]); t = datetime.datetime.strptime(m[1], "%Y-%m-%d %H:%M") + IST
                out[t.strftime("%m-%d")] += 1
    return out


def counts(rows, segs, minutes):
    head("Crossings per day (India time) and per recorded hour")
    days = sorted({r["day"] for r in rows}); out = {}
    print("   day    recorded  crossings  pass  pass rate  L>R  R>L  bouts  passing per recorded hour  passing by hour of day")
    for d in days:
        rs = [r for r in rows if r["day"] == d]; ps = [r for r in rs if r["passes"]]
        h = minutes[d] / 60
        hours = Counter(r["hour"] for r in ps)
        out[d] = dict(hours=h, crossings=len(rs), passing=len(ps))
        print(f"   {d}  {h:6.1f} h  {len(rs):9d}  {len(ps):4d}  {len(ps) / len(rs) * 100:8.0f}%  {sum(r['direction'] == 'L>R' for r in ps):3d}  {sum(r['direction'] == 'R>L' for r in ps):3d}"
              f"  {len({r['bout'] for r in ps}):5d}  {len(ps) / h if h else float('nan'):25.1f}  " + " ".join(f"{k:02d}h:{v}" for k, v in sorted(hours.items())))
    n = len(rows); p = sum(r["passes"] for r in rows)
    print(f"   total  {sum(minutes.values()) / 60:6.1f} h  {n:9d}  {p:4d}  {p / n * 100:8.0f}%")
    why = Counter(x for r in rows for x in r["c"]["rejectedBecause"]); only = Counter(r["c"]["rejectedBecause"][0] for r in rows if len(r["c"]["rejectedBecause"]) == 1)
    for k, v in why.most_common():
        print(f"   rejected: {k}: {v} (the only reason for {only[k]})")
    return out


# ---- pooled values -------------------------------------------------------------------------

def value(rs, k):
    if k == "speed":
        return float(np.mean([r["speed"] for r in rs]))
    return float(pooled([c for r in rs for c in r["cycles"]])[k])


def interval(rs, k, by_bout, reps=1000):
    if by_bout:
        g = defaultdict(list)
        for r in rs: g[r["bout"]].append(r)
        units = list(g.values())
    else:
        units = [[r] for r in rs]
    with np.errstate(all="ignore"):
        v = [value([r for i in rng.integers(0, len(units), len(units)) for r in units[i]], k) for _ in range(reps)]
    return tuple(float(x) for x in np.nanpercentile(v, [2.5, 97.5]))


def pooled_values(rows, reference):
    head(f"Pooled per day and direction (95% range from resampling crossings; a group under {ENOUGH} crossings is 'not enough walks')")
    out = {}
    for dr in DIRS:
        for d in sorted({r["day"] for r in rows}) + ["11-16*"]:
            rs = [r for r in (reference if d == "11-16*" else rows) if r["passes"] and r["direction"] == dr and (d == "11-16*" or r["day"] == d)]
            if not rs:
                continue
            if len(rs) < ENOUGH and d != "11-16*":
                print(f"   {dr} {d}: {len(rs)} crossings, not enough walks"); continue
            cells = []
            for k in METRICS:
                v = value(rs, k); lo, hi = interval(rs, k, False); out[f"{dr} {d} {k}"] = [v, lo, hi, len(rs)]
                cells.append(f"{v:.3f} ({lo:.3f}-{hi:.3f})" if abs(v) < 10 else f"{v:.1f} ({lo:.1f}-{hi:.1f})")
            print(f"   {dr} {d} n={len(rs):3d}  speed {cells[0]}  stride {cells[1]} s  stance {cells[2]} %  double support {cells[3]} %")
    print("   * 11-16: deliberate test walks of one known person (host landmarks), shown for scale only")
    return out


def how_many(rows):
    head("How many crossings a value needs: 95% half-width, % of the value")
    out = {}
    big = []
    for dr in DIRS:
        for d in sorted({r["day"] for r in rows}):
            rs = sorted((r for r in rows if r["passes"] and r["direction"] == dr and r["day"] == d), key=lambda r: r["when"])
            if len(rs) >= 20: big.append((dr, d, rs))
    print("   'random' draws crossings from the whole day; 'in a row' takes neighbouring ones, as a short spell of walking would")
    for k in METRICS:
        for mode in ("random", "in a row"):
            cells = []
            for n in (5, 10, 20, 30):
                hw = []
                for dr, d, rs in big:
                    if mode == "in a row" and len(rs) < 2.5 * n: continue     # else every window is nearly the same crossings
                    full = value(rs, k); vals = []
                    for _ in range(400):
                        if mode == "random":
                            pick = [rs[i] for i in rng.integers(0, len(rs), n)]
                        else:
                            o = rng.integers(0, len(rs) - n + 1); pick = rs[o:o + n]
                        with np.errstate(all="ignore"):
                            vals.append(value(pick, k))
                    hw.append(1.96 * np.nanstd(vals) / full * 100)
                cells.append(f"{np.median(hw):5.1f}%" if hw else "    - "); out[f"{k} {mode} {n}"] = float(np.median(hw)) if hw else None
            print(f"   {k:20s} {mode:9s} n=5 {cells[0]}  n=10 {cells[1]}  n=20 {cells[2]}  n=30 {cells[3]}   (median of {len(big)} day/direction groups)")
    return out


def day_to_day(rows):
    head("Day-to-day change against the spread inside a day")
    out = {}
    for dr in DIRS:
        days = [d for d in sorted({r["day"] for r in rows}) if sum(r["passes"] and r["direction"] == dr and r["day"] == d for r in rows) >= ENOUGH]
        for k in METRICS:
            g = {d: [r for r in rows if r["passes"] and r["direction"] == dr and r["day"] == d] for d in days}
            v = {d: value(g[d], k) for d in days}
            odd = [(value(g[d][::2], k) - value(g[d][1::2], k)) / v[d] * 100 for d in days]
            spread = (max(v.values()) - min(v.values())) / np.mean(list(v.values())) * 100
            ci = np.mean([(hi - lo) / 2 / v[d] * 100 for d in days for lo, hi in [interval(g[d], k, False)]])
            cb = np.mean([(hi - lo) / 2 / v[d] * 100 for d in days for lo, hi in [interval(g[d], k, True)]])
            sd = np.std([v[d] for d in days], ddof=1) / np.mean(list(v.values())) * 100
            out[f"{dr} {k}"] = dict(largest_day_difference_pct=float(spread), between_day_sd_pct=float(sd), half_width_crossings_pct=float(ci), half_width_bouts_pct=float(cb), odd_even_pct=[float(x) for x in odd])
            print(f"   {dr} {k:20s} " + " ".join(f"{d} {v[d]:.3f}" for d in days) + f" | largest difference {spread:4.1f}%, between-day SD {sd:4.1f}% | 95% half-width in a day: {ci:4.1f}% (crossings), {cb:4.1f}% (bouts) | odd-even: " + " ".join(f"{x:+.1f}%" for x in odd))
    return out


# ---- plausibility --------------------------------------------------------------------------

def plausibility(rows, reference):
    head("Plausibility")
    use = [r for r in rows if r["passes"]]; out = {}
    from scipy.stats import spearmanr
    for name, rs in (("live", use), ("live L>R", [r for r in use if r["direction"] == "L>R"]), ("live R>L", [r for r in use if r["direction"] == "R>L"]), ("Nov 16", [r for r in reference if r["passes"]])):
        cells = []
        for k, sign in (("cadence", "+"), ("stance_pct", "-"), ("double_support_pct", "-")):
            y = np.array([120 / r["stride"] if k == "cadence" else r[k] for r in rs]); x = np.array([r["speed"] for r in rs]); ok = np.isfinite(y)
            c = spearmanr(x[ok], y[ok]); out[f"{name} {k}"] = [float(c[0]), float(c[1])]
            cells.append(f"{k} {c[0]:+.2f} (p {c[1]:.3f}, expected {sign})")
        print(f"   rank correlation with speed, {name}, n={len(rs)}: " + ", ".join(cells))
    cyc = [(r, c) for r in use for c in r["cycles"]]
    share = np.array([c["stanceSeconds"] / (c["stanceSeconds"] + c["swingSeconds"]) * 100 for _, c in cyc])
    bad = (share < 50) | (share > 80); stride = np.array([c["stanceSeconds"] + c["swingSeconds"] for _, c in cyc])
    crossings_bad = {id(r) for (r, _), b in zip(cyc, bad) if b}
    print(f"   cycles with stance share outside 50-80%: {int(bad.sum())} of {len(cyc)} ({bad.mean() * 100:.0f}%), in {len(crossings_bad)} of {len(use)} passing crossings; below 50: {int((share < 50).sum())}, above 80: {int((share > 80).sum())}")
    print(f"      by day and direction: " + ", ".join(f"{d} {dr} {sum(b for (r, _), b in zip(cyc, bad) if r['day'] == d and r['direction'] == dr)}/{sum(r['day'] == d and r['direction'] == dr for r, _ in cyc)}" for d in sorted({r['day'] for r in use}) for dr in DIRS))
    print(f"      mean stance share {share.mean():.1f}% with them, {share[~bad].mean():.1f}% without; median {np.median(share):.1f}%. Stride outside 0.8-2.2 s: {int(((stride < 0.8) | (stride > 2.2)).sum())}")
    keep = [r for r in use if id(r) not in crossings_bad]
    for dr in DIRS:
        a, b = [r for r in use if r["direction"] == dr], [r for r in keep if r["direction"] == dr]
        print(f"      dropping those crossings, {dr}: " + ", ".join(f"{k} {value(a, k):.3f} -> {value(b, k):.3f}" for k in METRICS) + f" (n {len(a)} -> {len(b)})")
    for k in METRICS:
        v = np.array([r[k] for r in use]); v = v[np.isfinite(v)]
        print(f"      per crossing {k:20s} mean {v.mean():.3f}, median {np.median(v):.3f}, SD {v.std(ddof=1) / v.mean() * 100:.0f}% of the mean")
    ds = [c["doubleSupportSeconds"] for _, c in cyc]
    print(f"   cycles without a double-support value: {sum(x is None for x in ds)} of {len(ds)}; passing crossings without any: {sum(not np.isfinite(r['double_support_pct']) for r in use)}")
    out["implausible_cycles"] = int(bad.sum()); out["cycles"] = len(cyc)
    return out


# ---- what else moves the speed -------------------------------------------------------------

def confounders(rows, reference):
    head("What else moves the speed value")
    from scipy.stats import spearmanr
    use = [r for r in rows if r["passes"]]; out = {}
    feats = {"apparent size (px)": lambda r: r["body"]["size_px"], "foot height in picture": lambda r: r["body"]["foot_y"],
             "hip travel": lambda r: r["c"]["travel"], "side-on seconds": lambda r: (r["c"]["sideOn"][1] - r["c"]["sideOn"][0]) / FPS}
    for dr in DIRS:
        rs = [r for r in use if r["direction"] == dr]; x = np.array([r["speed"] for r in rs]); st = np.array([r["stride"] for r in rs])
        for name, f in feats.items():
            y = np.array([f(r) for r in rs]); c, c2 = spearmanr(x, y), spearmanr(st, y); out[f"{dr} {name}"] = [float(c[0]), float(c2[0])]
            print(f"   {dr} rank correlation with {name:24s} speed {c[0]:+.2f} (p {c[1]:.3f})   stride {c2[0]:+.2f} (p {c2[1]:.3f})")
    print("   does the gate prefer slow walkers? speed of side-on crossings (enough travel, legs visible) by outcome:")
    for dr in DIRS:
        cand = [r for r in rows if r["direction"] == dr and r["speed"] is not None and r["c"]["travel"] >= 0.15 and r["c"]["legVisibility"] >= 0.5]
        g = {"pass": [r for r in cand if r["passes"]], "too few cycles only": [r for r in cand if r["c"]["rejectedBecause"] == ["too few complete cycles on a side"]]}
        for k, rs in g.items():
            v = np.array([r["speed"] for r in rs]); d = np.array([(r["c"]["sideOn"][1] - r["c"]["sideOn"][0]) / FPS for r in rs]); out[f"{dr} {k}"] = [len(v), float(np.median(v)), float(np.median(d))]
            print(f"      {dr} {k:20s} n={len(v):3d}  median speed {np.median(v):.3f} (quartiles {np.percentile(v, 25):.3f}-{np.percentile(v, 75):.3f}), median side-on part {np.median(d):.1f} s")
    print("   same hours only (11:00-12:59 India time, the one spell present on two days):")
    for dr in DIRS:
        cells = []
        for k in METRICS:
            v = {}
            for d in ("11-18", "11-25"):
                rs = [r for r in use if r["direction"] == dr and r["day"] == d and r["hour"] in (11, 12)]; v[d] = (value(rs, k),) + interval(rs, k, False) + (len(rs),)
            a, b = v["11-18"], v["11-25"]; out[f"{dr} same hours {k}"] = [a, b]
            g = [[r for r in use if r["direction"] == dr and r["day"] == d and r["hour"] in (11, 12)] for d in ("11-18", "11-25")]
            def change(by_bout, reps=1000):
                w = []
                for _ in range(reps):
                    vals = []
                    for rs in g:
                        u = defaultdict(list)
                        for i, r in enumerate(rs): u[r["bout"] if by_bout else i].append(r)
                        u = list(u.values()); vals.append(value([r for i in rng.integers(0, len(u), len(u)) for r in u[i]], k))
                    w.append((vals[1] / vals[0] - 1) * 100)
                return np.nanpercentile(w, [2.5, 97.5])
            with np.errstate(all="ignore"):
                c, bt = change(False), change(True)
            out[f"{dr} change {k}"] = [list(map(float, c)), list(map(float, bt))]
            cells.append(f"\n         {k} {a[0]:.3f} -> {b[0]:.3f} ({(b[0] / a[0] - 1) * 100:+.1f}%; 95% range {c[0]:+.1f} to {c[1]:+.1f} by crossings, {bt[0]:+.1f} to {bt[1]:+.1f} by bouts; {len({r['bout'] for r in g[0]})}/{len({r['bout'] for r in g[1]})} bouts)")
        print(f"      {dr} n={a[3]}/{b[3]}:" + "".join(cells))
    return out


# ---- spells and single crossings ------------------------------------------------------------

def spells(rows):
    """Found while looking at this data, not a hypothesis set beforehand."""
    head("Long spells of walking against single crossings (spell: at least 10 passing crossings within +-10 minutes)")
    from scipy.stats import mannwhitneyu
    use = [r for r in rows if r["passes"]]; out = {}
    for r in use:
        r["spell"] = sum(abs((q["when"] - r["when"]).total_seconds()) <= 600 for q in use) >= 10
    for dr in DIRS:
        g = {k: [r for r in use if r["direction"] == dr and r["spell"] == k] for k in (True, False)}
        for k in ("speed", "stride", "stance_pct", "double_support_pct", "torso_to_leg", "thigh_to_shank", "shoulders_to_leg"):
            a, b = (np.array([r[k] if k in METRICS else r["body"][k] for r in g[x]]) for x in (True, False))
            a, b = a[np.isfinite(a)], b[np.isfinite(b)]
            u = mannwhitneyu(a, b); auc = u[0] / len(a) / len(b); out[f"{dr} {k}"] = [float(np.median(a)), float(np.median(b)), float(auc), float(u[1])]
            print(f"   {dr} {k:18s} spell n={len(a):2d} median {np.median(a):7.3f}   single n={len(b):2d} median {np.median(b):7.3f}   separation (AUC) {max(auc, 1 - auc):.2f}, p {u[1]:.1e}")
    print("   spells only, by day: " + "; ".join(f"{dr} {k} " + " ".join(f"{d} {value(rs, k):.3f} (n {len(rs)})" for d in sorted({r['day'] for r in use}) for rs in [[r for r in use if r['spell'] and r['day'] == d and r['direction'] == dr]] if len(rs) >= ENOUGH) for k in ("speed", "stride") for dr in DIRS))
    return out


# ---- one walker or several -----------------------------------------------------------------

def bic(x, k):
    """BIC of a one-dimensional mixture of k normals (EM, several starts)."""
    best = -np.inf
    for start in range(10 if k > 1 else 1):
        m = np.quantile(x, (np.arange(k) + 0.5) / k) if start == 0 else rng.choice(x, k, replace=False)
        v = np.full(k, x.var()); w = np.full(k, 1 / k)
        for _ in range(300):
            lp = np.log(w) - 0.5 * np.log(2 * np.pi * v) - (x[:, None] - m) ** 2 / (2 * v)
            ll = np.logaddexp.reduce(lp, axis=1); g = np.exp(lp - ll[:, None]); nk = g.sum(0) + 1e-9
            w, m = nk / nk.sum(), (g * x[:, None]).sum(0) / nk
            v = np.maximum((g * (x[:, None] - m) ** 2).sum(0) / nk, (0.1 * x.std()) ** 2)
        best = max(best, ll.sum())
    return (3 * k - 1) * np.log(len(x)) - 2 * best


def icc(groups):
    """Share of the variance that lies between groups (one-way, unequal sizes)."""
    groups = [np.array(g) for g in groups if len(g) >= 2]
    n = sum(map(len, groups)); k = len(groups)
    if k < 3: return float("nan"), k
    gm = np.concatenate(groups).mean()
    msb = sum(len(g) * (g.mean() - gm) ** 2 for g in groups) / (k - 1); msw = sum(((g - g.mean()) ** 2).sum() for g in groups) / (n - k)
    n0 = (n - sum(len(g) ** 2 for g in groups) / n) / (k - 1)
    return float((msb - msw) / (msb + (n0 - 1) * msw)), k


def walkers(rows, reference):
    head("One walker or several? (per crossing; Nov 16 is one known person)")
    use = [r for r in rows if r["passes"]]; ref = [r for r in reference if r["passes"]]; out = {}
    print("   measure            dir    n  live mean (SD%)    Nov 16 mean (SD%)   BIC(1)-BIC(2)   share of variance between bouts")
    for k in ("torso_to_leg", "thigh_to_shank", "shoulders_to_leg", "size_px", "foot_y", "speed"):
        for dr in DIRS:
            get = lambda r: r["speed"] if k == "speed" else r["body"][k]
            x = np.array([get(r) for r in use if r["direction"] == dr]); y = np.array([get(r) for r in ref if r["direction"] == dr])
            b = defaultdict(list)
            for r in use:
                if r["direction"] == dr: b[r["bout"]].append(get(r))
            d = bic(x, 1) - bic(x, 2); i, nb = icc(list(b.values()))
            out[f"{dr} {k}"] = dict(mean=float(x.mean()), sd_pct=float(x.std(ddof=1) / x.mean() * 100), ref_sd_pct=float(y.std(ddof=1) / y.mean() * 100), bic_gain=float(d), icc_bouts=i)
            print(f"   {k:18s} {dr}  {len(x):3d}  {x.mean():7.3f} ({x.std(ddof=1) / x.mean() * 100:4.1f}%)   {y.mean():7.3f} ({y.std(ddof=1) / y.mean() * 100:4.1f}%)      {d:+7.1f}         {i:+.2f} over {nb} bouts")
    print("   BIC(1)-BIC(2) above about +10 favours two groups, below 0 one. A share near 0 means bouts do not differ.")
    print("   by day (median): " + "; ".join(f"{d}: " + ", ".join(f"{k} {np.median([r['body'][k] for r in use if r['day'] == d]):.3f}" for k in ("torso_to_leg", "thigh_to_shank", "size_px")) for d in sorted({r['day'] for r in use})))
    return out


# ---- Nov 16 reference ----------------------------------------------------------------------

def load_reference(paths):
    rows, old = [], []
    for path in paths:
        z = np.load(path); meta = json.loads(str(z["meta"]))
        norm, valid, w, h = z["norm"].astype(np.float64), z["valid"], meta["width"], meta["height"]
        clip = dict(norm=z["norm"], world=z["world"], valid=valid, width=w, height=h)
        for c in find_crossings(norm, valid, FPS):
            if c["side_on"] is None: continue
            r = analyse(norm, valid, FPS, w, c["side_on"], c["direction"])
            good = r is not None and r["summary"] is not None; cyc = r["cycles"] if good else []
            L = sum(k["side"] == "LEFT" for k in cyc); speed = body_speed(norm, valid, FPS, w, h, c["side_on"])
            row = dict(direction="L>R" if c["direction"][0] == "L" else "R>L", speed=speed, cycles=cyc, day="11-16*", bout=0,
                       passes=bool(c["travel"] >= 0.15 and c["leg_visibility"] >= 0.5 and min(L, len(cyc) - L) >= 1 and good and alternates(r["events"])))
            if c["travel"] >= 0.15 and c["leg_visibility"] >= 0.5: old.append(row)
            if row["passes"]:
                p = pooled(cyc); row.update(stride=p["stride"], stance_pct=p["stance_pct"], double_support_pct=p["double_support_pct"], body=proportions(clip, c["side_on"]))
            rows.append(row)
    if old:
        p = pooled([c for r in old for c in r["cycles"]])
        head("Control: the pooling test's 18 crossings of Nov 16 through this script")
        print(f"   {len(old)} crossings ({sum(r['passes'] for r in rows)} pass the whole gate), speed {np.mean([r['speed'] for r in old]):.3f} (published 0.615), stride {p['stride']:.3f} s (1.15), "
              f"stance {p['stance_pct']:.1f}% (62), double support {p['double_support_pct']:.1f}% (12)")
    return rows


def main():
    ap = argparse.ArgumentParser(); ap.add_argument("--live", default="testdata/live"); ap.add_argument("--segments"); ap.add_argument("--capture-log")
    ap.add_argument("--reference", nargs="*", default=[]); ap.add_argument("--out")
    a = ap.parse_args()
    a.out = a.out or os.path.join(a.live, "analysis")
    if not a.segments and os.path.exists(os.path.join(a.live, "analysis", "segments.txt")):
        a.segments = os.path.join(a.live, "analysis", "segments.txt")
    segs, errors = load(a)
    print(f"{len(segs)} segments ({a.segments or 'all'}), {len(errors)} with an error report; " + ", ".join(f"{d}: {n}" for d, n in sorted(Counter(s['day'] for s in segs).items())))
    S = dict(segments=len(segs))
    reference = load_reference(a.reference)
    S["timing"], lost = timing(segs)
    rows = crossing_rows(segs)
    S["counts"] = counts(rows, segs, recorded_minutes(a.capture_log))
    S["clock"] = clock(rows, lost)
    S["pooled"] = pooled_values(rows, reference)
    S["how_many"] = how_many(rows)
    S["day_to_day"] = day_to_day(rows)
    if reference:
        S["plausibility"] = plausibility(rows, reference)
        S["confounders"] = confounders(rows, reference)
        S["spells"] = spells(rows)
        S["walkers"] = walkers(rows, reference)
    os.makedirs(a.out, exist_ok=True)
    with open(os.path.join(a.out, "crossings.csv"), "w", newline="") as f:
        w = csv.writer(f); w.writerow(["segment", "crossing", "utc", "day_ist", "direction", "passes", "rejected_because", "bout", "fitted_fps", "cycles"] + METRICS + ["torso_to_leg", "thigh_to_shank", "shoulders_to_leg", "size_px", "foot_y"])
        for r in rows:
            b = r.get("body", {})
            w.writerow([r["seg"]["name"], r["n"], r["when"].strftime("%Y-%m-%dT%H:%M:%SZ"), r["day"], r["direction"], int(r["passes"]), "; ".join(r["c"]["rejectedBecause"]), r.get("bout", ""),
                        f"{1 / r['seg']['period']:.3f}", len(r["cycles"])] + [r.get(k, "") for k in METRICS] + [b.get(k, "") for k in ("torso_to_leg", "thigh_to_shank", "shoulders_to_leg", "size_px", "foot_y")])
    json.dump(S, open(os.path.join(a.out, "summary.json"), "w"), indent=1)
    print(f"\nwritten: {a.out}/crossings.csv ({len(rows)} crossings), {a.out}/summary.json")


if __name__ == "__main__":
    main()
