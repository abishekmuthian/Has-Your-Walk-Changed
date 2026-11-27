#!/usr/bin/env python3
"""Step 10 part 3: the per-person score in Python, the reference for gait-core's baseline.hpp.

  compute [--live testdata/live] [--people-run DIR] [--out DIR] [--store CROSSINGS.txt]
           Reads the frozen segments (LIVE/analysis/segments.txt) and the person ids of the check
           run of step 10 part 2 (PEOPLE_RUN/*.json), applies the rules of PLAN.md ("Rules for the
           score") and writes OUT/score_reference.json. With --store also the rows in the format of
           people/crossing_store.hpp, so that the C++ can be run on the host on the same walks.
  compare REFERENCE.json SCORE.json [--person p3]
           SCORE.json is what `score_report` printed. Same cells, counts, states and changes;
           every value and range within 1e-9. Exit status 0 only if all agree.
  store   CROSSINGS.txt SCORE.json [--person p3] [--settled-until MS] [--height METRES]
           The same comparison with the Python run on a crossings store (from QNX).
  trend   CROSSINGS.txt TREND.json [--person p3] [--settled-until MS] [--height METRES]
           TREND.json is what `score_report --trend` printed (or /dev/gait/ID.trend in a list):
           per cell the speed of baseline and recent, the changes, one point per bout and part.

Rules used here and in baseline.cpp:
  clock    frame i at i * the period fitted to the segment's arrival times (fit_clock, reanalyse)
  stance   a cycle with a stance share below 0.5 - 1e-9 is left out and the gate checked again;
           the tolerance keeps a cycle of exactly 50% in, whatever the rounding of its times
  company  the person's own crossings and those without a face
  spell    at least 10 crossings of the company, itself included, within +-10 minutes
  bout     ends when the company has no passing crossing for more than 60 s
  baseline the first 20 crossings, or more until they lie in 3 bouts
  recent   the latest 20 after the baseline, or more until they lie in 3 bouts
  range    2.5 to 97.5% of 1000 resamples of whole bouts (splitmix64, seed 1), from 3 bouts

Run with: uv run --python 3.12 --with scipy --with numpy prototype/score_reference.py ...
"""
import argparse, glob, json, os, sys
from collections import Counter, defaultdict
from types import SimpleNamespace
import numpy as np
import live_analysis as live
from check_pose_clip import read_poseclip

METRICS = ["speed", "stride", "stancePercent", "doubleSupportPercent"]
SPELL_MS, SPELL_COUNT, BOUT_MS = 600_000, 10, 60_000
PROVISIONAL, FULL, BOUTS, REPS = 10, 20, 3, 1000
SPEED_LIMIT, STRIDE_LIMIT, LIMIT = 0.20, 0.15, 1e-9
EPOCH = __import__("datetime").datetime(1970, 1, 1)


class SplitMix64:
    def __init__(self, seed): self.s = seed
    def next(self):
        m = (1 << 64) - 1
        self.s = (self.s + 0x9E3779B97F4A7C15) & m
        z = self.s
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & m
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & m
        return z ^ (z >> 31)


# ---- rows --------------------------------------------------------------------------------------

def below_half(c):
    return c["stanceSeconds"] / (c["stanceSeconds"] + c["swingSeconds"]) < 0.5 - 1e-9


def rows_of(a):
    segs, _ = live.load(SimpleNamespace(live=a.live, segments=os.path.join(a.live, "analysis", "segments.txt")))
    person = {}
    for p in glob.glob(os.path.join(a.people_run, "*.json")):
        g = json.load(open(p)); person[g["segment"]] = (g.get("person") or {}).get("id") or ""
    rows, n = [], Counter()
    for s in segs:
        period, _ = live.fit_clock(s["arrival"]); clip = None
        for k, c in enumerate(s["g"]["crossings"], 1):
            if not c["passes"]:
                continue
            clip = clip or read_poseclip(s["base"] + ".poseclip")
            rep, cyc, ok, speed = live.reanalyse(s, c, clip, period)
            keep = [x for x in cyc if not below_half(x)]
            left = sum(x["side"] == "LEFT" for x in keep)
            n["passing before"] += 1; n["cycles"] += len(cyc); n["left out"] += len(cyc) - len(keep)
            if not ok or min(left, len(keep) - left) < 1:
                n["crossings lost"] += 1; continue
            mid = (c["sideOn"][0] + c["sideOn"][1]) / 2
            ms = int((s["start"] - EPOCH).total_seconds()) * 1000 + int(np.floor(mid * period * 1000 + 0.5))
            rows.append(dict(segment=s["name"], n=k, ms=ms, person=person.get(s["name"], ""), direction="L>R" if c["direction"][0] == "L" else "R>L", speed=speed,
                             cycles=[dict(side=x["side"], hs=x["heelStrikeSeconds"], stance=x["stanceSeconds"], swing=x["swingSeconds"], ds=x["doubleSupportSeconds"], step=x["stepSeconds"]) for x in keep]))
    return rows, n


def write_store(path, rows):
    with open(path, "w") as f:
        f.write("GAITCROSSINGS 1\n")
        for r in rows:
            f.write(f"row {r['segment']} {r['n']} {r['ms']} {r['person'] or '-'} {r['direction'][0]} {r['speed'].hex()} {len(r['cycles'])}")
            for c in r["cycles"]:
                f.write(f" {c['side'][0]} {c['hs'].hex()} {c['stance'].hex()} {c['swing'].hex()} " + ("-" if c["ds"] is None else c["ds"].hex()))
            f.write("\n")
        f.write("end\n")


def read_store(path):
    rows = []
    lines = open(path).read().splitlines()
    assert lines[0] == "GAITCROSSINGS 1" and lines[-1] == "end"
    for l in lines[1:-1]:
        t = l.split(); assert t[0] == "row"
        cyc = [t[8 + 5 * k:13 + 5 * k] for k in range(int(t[7]))]
        rows.append(dict(segment=t[1], n=int(t[2]), ms=int(t[3]), person="" if t[4] == "-" else t[4], direction="L>R" if t[5] == "L" else "R>L", speed=float.fromhex(t[6]),
                         cycles=[dict(side="LEFT" if c[0] == "L" else "RIGHT", hs=float.fromhex(c[1]), stance=float.fromhex(c[2]), swing=float.fromhex(c[3]), ds=None if c[4] == "-" else float.fromhex(c[4])) for c in cyc]))
    return rows


# ---- score -------------------------------------------------------------------------------------

def values(rs):
    cyc = [c for r in rs for c in r["cycles"]]
    out = dict(speed=float(np.mean([r["speed"] for r in rs])))
    m = lambda v: float(np.mean(v)) if v else np.nan
    side = {}
    for s in ("LEFT", "RIGHT"):
        cs = [c for c in cyc if c["side"] == s]
        side[s] = (m([c["stance"] + c["swing"] for c in cs]), m([c["stance"] for c in cs]), m([c["ds"] for c in cs if c["ds"] is not None]))
    with np.errstate(all="ignore"):
        stride, stance, ds = (float(np.nanmean(x)) if np.isfinite(x).any() else np.nan for x in np.array([side["LEFT"], side["RIGHT"]]).T)
    out.update(stride=stride, stancePercent=stance / stride * 100, doubleSupportPercent=ds / stride * 100)
    return out


def bouts(rs):
    return len({r["bout"] for r in rs})


def describe(rs):
    out = dict(crossings=len(rs), bouts=bouts(rs), state="full" if len(rs) >= FULL and bouts(rs) >= BOUTS else "provisional" if len(rs) >= PROVISIONAL else "not enough walks")
    v = values(rs) if rs else {}
    lo = {k: None for k in METRICS}; hi = dict(lo)
    if bouts(rs) >= BOUTS:
        units, order = defaultdict(list), []
        for r in rs:
            if r["bout"] not in units: order.append(r["bout"])
            units[r["bout"]].append(r)
        rnd = SplitMix64(1); all_ = {k: [] for k in METRICS}
        for _ in range(REPS):
            pick = [r for _ in order for r in units[order[rnd.next() % len(order)]]]
            w = values(pick)
            for k in METRICS:
                if np.isfinite(w[k]): all_[k].append(w[k])
        for k in METRICS:
            if all_[k]: lo[k], hi[k] = (float(x) for x in np.percentile(all_[k], [2.5, 97.5]))
    for k in METRICS:
        out[k] = dict(value=v[k] if rs and np.isfinite(v[k]) else None, low=lo[k], high=hi[k])
    # spread of the stride time between neighbouring strides of a side: sqrt(mean d^2 / 2)
    d = [b["stance"] + b["swing"] - a["stance"] - a["swing"] for r in rs for s in ("LEFT", "RIGHT")
         for cs in [[c for c in r["cycles"] if c["side"] == s]] for a, b in zip(cs, cs[1:]) if abs(a["hs"] + a["stance"] + a["swing"] - b["hs"]) < 1e-6]
    out["stridePairs"] = len(d); out["strideToStrideSeconds"] = float(np.sqrt(np.mean(np.square(d)) / 2)) if d else None
    return out


def score(rows, person, settled=None, height=0.0):
    company = sorted((r for r in rows if r["person"] in (person, "")), key=lambda r: (r["ms"], r["segment"], r["n"]))
    b, last = 0, None
    ms = np.array([r["ms"] for r in company])
    for r in company:
        if last is not None and r["ms"] - last > BOUT_MS: b += 1
        r["bout"], last = b, r["ms"]
        r["spell"] = int((np.abs(ms - r["ms"]) <= SPELL_MS).sum()) >= SPELL_COUNT
    own = [r for r in company if r["person"] == person]
    ready = [r for r in own if settled is None or r["ms"] + SPELL_MS <= settled]
    out = dict(id=person, crossings=len(own), waiting=len(own) - len(ready), cells=[])
    for dr in ("L>R", "R>L"):
        for kind in ("spell", "single"):
            rs = [r for r in ready if r["direction"] == dr and r["spell"] == (kind == "spell")]
            n = min(FULL, len(rs))
            while n < len(rs) and bouts(rs[:n]) < BOUTS: n += 1
            base, after = rs[:n], rs[n:]
            m = min(FULL, len(after))
            while m < len(after) and bouts(after[len(after) - m:]) < BOUTS: m += 1
            recent = after[len(after) - m:]
            cell = dict(direction=dr, kind=kind, baseline=describe(base), recent=describe(recent), changes=[], points=[])
            # one point per bout and part (a bout can straddle the end of the baseline), at its
            # first crossing, with the mean speed; the C++ sums in the same order
            for i, r in enumerate(rs):
                part = "baseline" if i < n else "recent" if i >= n + len(after) - m else "between"
                if not cell["points"] or r["bout"] != rs[i - 1]["bout"] or part != cell["points"][-1]["part"]:
                    cell["points"].append(dict(ms=r["ms"], crossings=0, speed=0.0, part=part))
                t = cell["points"][-1]; t["crossings"] += 1; t["speed"] += r["speed"]
            for t in cell["points"]: t["speed"] /= t["crossings"]
            B, R = cell["baseline"], cell["recent"]
            if B["state"] == R["state"] == "full":
                for k, limit in (("speed", SPEED_LIMIT), ("stride", STRIDE_LIMIT)):
                    x, y = B[k], R[k]
                    if x["value"] is None or y["value"] is None or x["low"] is None or x["low"] <= y["value"] <= x["high"]: continue
                    diff = y["value"] - x["value"]
                    metres = 0.78 * height * diff
                    big = abs(metres) >= 0.10 if k == "speed" and height > 0 else abs(diff / x["value"]) >= limit
                    if big: cell["changes"].append(dict(metric=k, percent=diff / x["value"] * 100))
            out["cells"].append(cell)
    return out


def without_points(p):
    return dict(p, cells=[{k: v for k, v in c.items() if k != "points"} for c in p["cells"]])


def trend_of(p):
    """The score as /dev/gait/ID.trend gives it: speed only, and the points."""
    g = lambda d: dict(crossings=d["crossings"], bouts=d["bouts"], state=d["state"], speed=d["speed"])
    return dict(id=p["id"], crossings=p["crossings"], waiting=p["waiting"],
                cells=[dict(direction=c["direction"], kind=c["kind"], baseline=g(c["baseline"]), recent=g(c["recent"]), changes=c["changes"], points=c["points"]) for c in p["cells"]])


def show(p):
    print(f"{p['id']}: {p['crossings']} crossings, {p['waiting']} waiting")
    for c in p["cells"]:
        for part in ("baseline", "recent"):
            d = c[part]
            if not d["crossings"]: continue
            f = lambda x: "-" if x["value"] is None else f"{x['value']:.3f}" + ("" if x["low"] is None else f" ({x['low']:.3f}-{x['high']:.3f})")
            print(f"   {c['direction']} {c['kind']:6s} {part:8s} n={d['crossings']:3d} bouts {d['bouts']:2d} {d['state']:16s} " + "  ".join(f"{k} {f(d[k])}" for k in METRICS)
                  + f"  stride-to-stride {d['strideToStrideSeconds'] or 0:.3f} s ({d['stridePairs']} pairs)")
        if c["changes"]: print("      CHANGE", c["changes"])


# ---- commands ----------------------------------------------------------------------------------

def compute(a):
    rows, n = rows_of(a)
    print(dict(n), "rows", len(rows), dict(Counter(r["person"] or "no face" for r in rows)))
    ids = sorted({r["person"] for r in rows} - {""})
    out = [without_points(score(rows, i)) for i in ids]
    for p in out: show(p)
    json.dump(out, open(os.path.join(a.out, "score_reference.json"), "w"), indent=1)
    if a.store: write_store(a.store, rows)
    return 0


def differences(x, y, where=""):
    if isinstance(x, dict) and isinstance(y, dict):
        bad = [f"{where}: keys {sorted(set(x) ^ set(y))}"] if set(x) != set(y) else []
        return bad + [d for k in x if k in y for d in differences(x[k], y[k], f"{where}/{k}")]
    if isinstance(x, list) and isinstance(y, list):
        if len(x) != len(y): return [f"{where}: {len(x)} against {len(y)} entries"]
        return [d for i, (p, q) in enumerate(zip(x, y)) for d in differences(p, q, f"{where}[{i}]")]
    if isinstance(x, (int, float)) and isinstance(y, (int, float)) and not isinstance(x, bool):
        return [] if abs(x - y) <= LIMIT else [f"{where}: {x!r} against {y!r}"]
    return [] if x == y else [f"{where}: {x!r} against {y!r}"]


def report(ref, got, person):
    if person: ref, got = ([p for p in v if p["id"] == person] for v in (ref, got))
    if not ref: print("nothing to compare"); return 1
    bad = differences(ref, got)
    for b in bad[:40]: print("MISMATCH", b)
    print(f"{len(ref)} people, {sum(len(p['cells']) for p in ref)} cells: " + ("all agree" if not bad else f"{len(bad)} differences"))
    return 0 if not bad else 1


def main():
    ap = argparse.ArgumentParser(); sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("compute"); c.add_argument("--live", default="testdata/live"); c.add_argument("--people-run", default="testdata/live/analysis/people_run")
    c.add_argument("--out", default="testdata/live/analysis"); c.add_argument("--store")
    d = sub.add_parser("compare"); d.add_argument("reference"); d.add_argument("score"); d.add_argument("--person")
    for name in ("store", "trend"):
        s = sub.add_parser(name); s.add_argument("store"); s.add_argument("score"); s.add_argument("--person"); s.add_argument("--settled-until", type=int)
        s.add_argument("--height", type=float, default=0.0, help="metres, for a person with one (use with --person)")
    a = ap.parse_args()
    if a.cmd == "compute": return compute(a)
    if a.cmd == "compare": return report(json.load(open(a.reference)), json.load(open(a.score)), a.person)
    rows = read_store(a.store); got = json.load(open(a.score))
    if isinstance(got, dict): got = [got]  # one /dev/gait/ID.trend
    shape = trend_of if a.cmd == "trend" else without_points
    return report([shape(score(rows, p["id"], a.settled_until, a.height)) for p in got], got, a.person)


if __name__ == "__main__":
    sys.exit(main())
