#!/usr/bin/env python3
"""Step 9 check: does the C++ crossing finder and gate (gait-core, gait/crossings.hpp) give
what the pooling test's Python gives (pool_crossings.py, crossing_speed.py)?

  export   CASES.bin LANDMARKS.npz [LANDMARKS.npz ...]
           One case per file: the whole recording, frame i at i / fps.
  segments DIR
           For every NAME.json from gait-analyse in DIR (with its NAME.poseclip): run the
           Python on the landmarks gait-analyse saved and compare with the crossings in
           NAME.json, with the same limits as compare. Checks gait-analyse on QNX end to end.
           Reports with a clockFramesPerSecond (step 10 part 3) are compared with that clock, which
           must be the one the Python fits to NAME.csv, and with the stance rule; older ones without.
  compare  CASES.bin CPP.json [OTHER.json]
           CPP.json is what `gait_report --crossings CASES.bin` printed. Every crossing must
           match: same frame spans, direction and gate result; travel, leg visibility and body
           speed within 1e-9; the side-on analysis with the same cycles per side and the same
           heel-strike alternation. With OTHER.json (the same program on another machine) the
           two outputs are compared with each other as well. Exit status 0 only if all agree.

Run with:
  uv run --python 3.12 --with scipy --with numpy prototype/check_crossings.py export ...
  uv run --python 3.12 --with scipy --with numpy prototype/check_crossings.py compare ...
"""
import argparse, csv, glob, json, os, sys
import numpy as np
import gait
from check_cpp_port import write_cases, read_cases
from pool_crossings import find_crossings, analyse, alternates
from crossing_speed import body_length_px, smooth

LIMIT = 1e-9
CYCLE = ["stanceSeconds", "swingSeconds", "stepSeconds", "doubleSupportSeconds"]


def export(a):
    cases = []
    for path in a.landmarks:
        z = np.load(path); meta = json.loads(str(z["meta"])); n = len(z["valid"])
        idx = np.arange(n)
        cases.append(dict(name=meta["source"], direction="AUTO", min_cycles=1, width=meta["width"], height=meta["height"],
                          norm=z["norm"], world=z["world"], valid=z["valid"], t=idx / float(meta["fps"]), frame_index=idx))
    write_cases(a.out, cases)
    print(f"{len(cases)} cases -> {a.out}")


def body_speed(norm, valid, fps, w, h, span):
    p, q = span
    if q <= p:
        return None
    hip_px = (norm[:, gait.L_HIP, 0] + norm[:, gait.R_HIP, 0]) / 2 * w
    size = body_length_px(norm, w, h)
    ok = valid[p:q + 1]
    if not ok.any():
        return None
    idx = np.arange(p, q + 1)[ok]
    x = smooth(np.interp(np.arange(p, q + 1), idx, hip_px[idx]), int(0.4 * fps))
    s = smooth(np.interp(np.arange(p, q + 1), idx, size[idx]), int(0.5 * fps))
    return float(np.sum(np.abs(np.diff(x)) / ((s[1:] + s[:-1]) / 2)) / ((q - p) / fps))


def scaled(speed, fps, clock):
    return speed if speed is None or clock is None else speed * clock / fps


def reference(c, fps, clock=None, stance_rule=False):
    norm, valid = c["norm"].astype(np.float64), c["valid"]
    out = []
    for x in find_crossings(norm, valid, fps):
        side = x["side_on"]
        r = analyse(norm, valid, fps, c["width"], side, x["direction"], clock) if side else None
        good = r is not None and r["summary"] is not None
        cyc = r["cycles"] if good else []
        left_out = [i for i, k in enumerate(cyc) if stance_rule and k["stanceSeconds"] / (k["stanceSeconds"] + k["swingSeconds"]) < 0.5 - 1e-9]
        cyc = [k for i, k in enumerate(cyc) if i not in left_out]
        L = sum(k["side"] == "LEFT" for k in cyc); R = len(cyc) - L
        alt = bool(good and alternates(r["events"]))
        passes = side is not None and x["travel"] >= 0.15 and x["leg_visibility"] >= 0.5 and min(L, R) >= 1 and alt
        out.append(dict(whole=list(x["whole"]), sideOn=list(side) if side else None, direction=x["direction"], travel=x["travel"],
                        legVisibility=x["leg_visibility"], bodySpeed=scaled(body_speed(norm, valid, fps, c["width"], c["height"], side), fps, clock) if side else None,
                        leftOutCycles=left_out, cycles=[[k[f] for f in CYCLE] for k in (r["cycles"] if good else [])],
                        cyclesLeft=L, cyclesRight=R, heelStrikesAlternate=alt, passes=passes,
                        events=[(e["frameIndex"], e["side"], e["type"]) for e in r["events"]] if good else []))
    return out


def close(a, b):
    if a is None or b is None:
        return a is None and b is None
    return abs(a - b) <= LIMIT


def compare_one(name, ref, got):
    bad = []
    if len(ref) != len(got):
        return [f"{name}: {len(ref)} crossings in Python, {len(got)} in C++"]
    for k, (r, g) in enumerate(zip(ref, got), 1):
        g = g["assessment"]
        for key in ("whole", "sideOn", "direction", "cyclesLeft", "cyclesRight", "heelStrikesAlternate", "passes"):
            if r[key] != g[key]:
                bad.append(f"{name} crossing {k}: {key} {r[key]} (Python) against {g[key]} (C++)")
        for key in ("travel", "legVisibility", "bodySpeed"):
            if not close(r[key], g[key]):
                bad.append(f"{name} crossing {k}: {key} {r[key]} (Python) against {g[key]} (C++)")
        ev = [(e["frameIndex"], e["side"], e["type"]) for e in g["report"]["events"]] if g["report"] and g["report"]["summary"] else []
        if ev != r["events"]:
            bad.append(f"{name} crossing {k}: side-on events differ")
        if "leftOutCycles" in g:
            if g["leftOutCycles"] != r["leftOutCycles"]:
                bad.append(f"{name} crossing {k}: left out cycles {r['leftOutCycles']} (Python) against {g['leftOutCycles']} (C++)")
            cyc = [[x[f] for f in CYCLE] for x in g["report"]["cycles"]] if g["report"] and g["report"]["summary"] else []
            if len(cyc) != len(r["cycles"]) or not all(close(x, y) for a, b in zip(cyc, r["cycles"]) for x, y in zip(a, b)):
                bad.append(f"{name} crossing {k}: cycle times differ")
    return bad


def compare(a):
    cases = read_cases(a.cases)
    got = json.load(open(a.cpp))
    other = json.load(open(a.other)) if a.other else None
    bad, total, passed = [], 0, 0
    for i, c in enumerate(cases):
        fps = got[i]["framesPerSecond"]
        ref = reference(c, fps)
        total += len(ref); passed += sum(r["passes"] for r in ref)
        bad += compare_one(c["name"], ref, got[i]["crossings"])
        print(f"{c['name']}: {len(ref)} crossings, {sum(r['passes'] for r in ref)} pass the gate; frame rate {fps}")
        for k, r in enumerate(ref, 1):
            g = got[i]["crossings"][k - 1]["assessment"] if k <= len(got[i]["crossings"]) else None
            speed = f"{g['bodySpeed']:.3f}" if g and g["bodySpeed"] is not None else "-"
            print(f"  {k:2d} {r['direction'][:1]}>{'R' if r['direction'][0] == 'L' else 'L'} side-on {r['sideOn']} travel {r['travel']:.2f} legs {r['legVisibility']:.2f}"
                  f" cycles {r['cyclesLeft']}/{r['cyclesRight']} alt {'y' if r['heelStrikesAlternate'] else 'n'} speed {speed} {'pass' if r['passes'] else 'reject: ' + ', '.join(g['rejectedBecause']) if g else ''}")
        if other is not None:
            o, mine = other[i]["crossings"], got[i]["crossings"]
            if len(o) != len(mine):
                bad.append(f"{c['name']}: {len(mine)} crossings in {a.cpp}, {len(o)} in {a.other}")
            for k, (x, y) in enumerate(zip(mine, o), 1):
                x, y = x["assessment"], y["assessment"]
                for key in ("whole", "sideOn", "direction", "cyclesLeft", "cyclesRight", "heelStrikesAlternate", "passes"):
                    if x[key] != y[key]:
                        bad.append(f"{c['name']} crossing {k}: {key} differs between the two C++ outputs")
                for key in ("travel", "legVisibility", "bodySpeed"):
                    if not close(x[key], y[key]):
                        bad.append(f"{c['name']} crossing {k}: {key} differs between the two C++ outputs")
    print(f"\n{total} crossings, {passed} pass the gate.")
    for b in bad:
        print("MISMATCH", b)
    print("all agree" if not bad else f"{len(bad)} differences")
    return 0 if not bad else 1


def segments(a):
    from check_pose_clip import read_poseclip
    from live_analysis import fit_clock
    bad, total, passed, n, fitted = [], 0, 0, 0, 0
    for path in sorted(glob.glob(os.path.join(a.dir, "seg_*.json"))):
        got = json.load(open(path))
        if "error" in got:
            print(f"{got['segment']}: not analysed ({got['error']})"); continue
        clip = read_poseclip(path[:-5] + ".poseclip")
        c = dict(norm=clip["norm"], valid=clip["valid"], width=clip["width"], height=clip["height"])
        clock = got.get("clockFramesPerSecond")
        if clock is not None:
            rows = list(csv.DictReader(open(path[:-5] + ".csv")))
            period, _ = fit_clock(np.array([int(x["arrival_ns"]) for x in rows]) / 1e9)
            if got["clockFitted"] and abs(1 / period - clock) > 1e-6:
                bad.append(f"{got['segment']}: clock {1 / period} (Python) against {clock} (C++)")
            fitted += got["clockFitted"]
        ref = reference(c, got["framesPerSecond"], clock, clock is not None)
        bad += compare_one(got["segment"], ref, [{"assessment": x} for x in got["crossings"]])
        if len(clip["valid"]) != got["frames"] or got["frames"] != got["csvRows"]:
            bad.append(f"{got['segment']}: {got['frames']} frames, {len(clip['valid'])} in the pose clip, {got['csvRows']} CSV rows")
        if got["videoKept"] != (got["crossingsPassing"] > 0) and os.path.exists(path[:-5] + ".mkv") != got["videoKept"]:
            bad.append(f"{got['segment']}: video kept {got['videoKept']} but {got['crossingsPassing']} crossings pass")
        n += 1; total += len(ref); passed += sum(r["passes"] for r in ref)
        print(f"{got['segment']}: {got['frames']} frames, {len(ref)} crossings, {sum(r['passes'] for r in ref)} pass")
    print(f"\n{n} segments ({fitted} with a fitted clock), {total} crossings, {passed} pass the gate.")
    for b in bad:
        print("MISMATCH", b)
    print("all agree" if not bad else f"{len(bad)} differences")
    return 0 if not bad else 1


def main():
    ap = argparse.ArgumentParser(); sub = ap.add_subparsers(dest="cmd", required=True)
    e = sub.add_parser("export"); e.add_argument("out"); e.add_argument("landmarks", nargs="+")
    g = sub.add_parser("segments"); g.add_argument("dir")
    c = sub.add_parser("compare"); c.add_argument("cases"); c.add_argument("cpp"); c.add_argument("other", nargs="?")
    a = ap.parse_args()
    sys.exit({"export": export, "compare": compare, "segments": segments}[a.cmd](a))


if __name__ == "__main__":
    main()
