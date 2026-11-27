#!/usr/bin/env python3
"""Step 7 check: does the C++ port of gait-core compute what the Python prototype computes?

  export   CASES.bin LANDMARKS.npz [LANDMARKS.npz ...]
           Write test cases for tests/gait_report from host-extracted landmarks
           (testdata/landmarks/*.npz, see extract_landmarks.py):
             - each file as one recording, direction found automatically, 2 cycles per side;
             - the reference videos again with pose frames removed (single frames and gaps of
               up to 0.2 s), so the spline has work to do;
             - every crossing found by pool_crossings.py, whole and trimmed to its side-on
               part, with the direction given and 1 cycle per side, as in the pooling test.
  compare  CASES.bin CPP.json [OTHER.json]
           CPP.json is what `gait_report CASES.bin` printed. The same cases are run through
           prototype/gait.py (SciPy's sosfiltfilt and CubicSpline) and the two are compared:
           status, direction, analysed frames, events, cycles, summary and the foot-hip
           signals. gait.py has no hip and knee angles, so those are recomputed here with
           NumPy from the definitions of Hii et al. 2023. With OTHER.json (the same program's output on another
           machine, such as QNX against the host) the two outputs are compared with each
           other as well. Exit status 0 only if everything agrees within the limits below.

Run with:
  uv run --python 3.12 --with scipy --with numpy prototype/check_cpp_port.py export ...
  uv run --python 3.12 --with scipy --with numpy prototype/check_cpp_port.py compare ...
"""
import argparse, json, struct, sys
import numpy as np
import gait
import pool_crossings

DIRECTIONS = ["AUTO", "LEFT_TO_RIGHT", "RIGHT_TO_LEFT"]
# Largest differences accepted. Events and cycle pairing must be identical.
LIMIT_PIXELS = 1e-9      # foot-hip signals; they span a few hundred pixels
LIMIT_DEGREES = 1e-9     # hip and knee angles
LIMIT_SECONDS = 1e-9     # times, means, standard deviations
LIMIT_PERCENT = 1e-6     # asymmetries
LIMIT_FRACTION = 1e-12   # frame rate (relative), low-visibility share


# ---------------------------------------------------------------- case file

def write_cases(path, cases):
    with open(path, "wb") as f:
        f.write(b"GAITCASE" + struct.pack("<ii", 1, len(cases)))
        for c in cases:
            name = c["name"].encode()
            n = len(c["valid"])
            f.write(struct.pack("<i", len(name)) + name)
            f.write(struct.pack("<iiiii", DIRECTIONS.index(c["direction"]), c["min_cycles"], n, c["width"], c["height"]))
            norm = c["norm"].astype("<f8"); world = c["world"].astype("<f8")   # float32 to float64 is exact
            for i in range(n):
                f.write(struct.pack("<iid", int(c["frame_index"][i]), int(c["valid"][i]), float(c["t"][i])))
                if c["valid"][i]:
                    # per landmark: normalised x y z, world x y z, visibility, presence
                    f.write(np.concatenate([norm[i, :, 0:3], world[i, :, 0:3], norm[i, :, 3:5]], axis=1).tobytes())


def read_cases(path):
    data = open(path, "rb").read()
    if data[:8] != b"GAITCASE":
        sys.exit(f"{path}: not a gait case file")
    version, count = struct.unpack_from("<ii", data, 8); pos = 16
    cases = []
    for _ in range(count):
        (length,) = struct.unpack_from("<i", data, pos); pos += 4
        name = data[pos:pos + length].decode(); pos += length
        direction, min_cycles, n, width, height = struct.unpack_from("<iiiii", data, pos); pos += 20
        norm = np.full((n, 33, 5), np.nan); world = np.full((n, 33, 3), np.nan)
        valid = np.zeros(n, bool); t = np.zeros(n); frame_index = np.zeros(n, int)
        for i in range(n):
            frame_index[i], has_pose, t[i] = struct.unpack_from("<iid", data, pos); pos += 16
            if has_pose:
                v = np.frombuffer(data, "<f8", 33 * 8, pos).reshape(33, 8); pos += 33 * 8 * 8
                norm[i, :, 0:3], world[i], norm[i, :, 3:5], valid[i] = v[:, 0:3], v[:, 3:6], v[:, 6:8], True
        cases.append(dict(name=name, direction=DIRECTIONS[direction], min_cycles=min_cycles, width=width, height=height,
                          norm=norm, world=world, valid=valid, t=t, frame_index=frame_index))
    return cases


def export(a):
    cases = []
    for path in a.landmarks:
        z = np.load(path); meta = json.loads(str(z["meta"]))
        clip = meta["source"].rsplit(".", 1)[0]; fps = float(meta["fps"])
        norm, world, valid = z["norm"], z["world"], z["valid"].copy()
        n = len(valid)

        def case(name, a_, b_, direction, min_cycles, valid_=valid):
            idx = np.arange(a_, b_ + 1)
            return dict(name=f"{clip}: {name}", direction=direction, min_cycles=min_cycles, width=meta["width"], height=meta["height"],
                        norm=norm[a_:b_ + 1], world=world[a_:b_ + 1], valid=valid_[a_:b_ + 1], t=idx / fps, frame_index=idx)

        cases.append(case("whole recording", 0, n - 1, "AUTO", 2))
        crossings = pool_crossings.find_crossings(norm.astype(np.float64), valid, fps)
        if clip.startswith("me_"):
            # Reference videos: take pose frames away inside the walk. Every 11th frame with
            # a pose, and one gap of 5 frames (0.17 s at 30 frames per second).
            v = np.flatnonzero(valid); holes = valid.copy()
            holes[v[7:-7:11]] = False
            holes[v[40:45]] = False
            cases.append(case(f"whole recording with {int(valid.sum() - holes.sum())} poses removed", 0, n - 1, "AUTO", 2, holes))
        else:
            for k, c in enumerate(crossings, 1):
                for variant in ("whole", "side_on"):
                    if c[variant] is not None:
                        cases.append(case(f"crossing {k} {variant.replace('_', '-')}", c[variant][0], c[variant][1], c["direction"], 1))
    write_cases(a.out, cases)
    frames = sum(len(c["valid"]) for c in cases)
    print(f"{len(cases)} cases, {frames} frames -> {a.out}")


# ---------------------------------------------------------------- reference (Python)

def angle_series(c, first, last, sign):
    """Hip and knee angles (experimental) from filtered coordinates."""
    seg_n, seg_w = c["norm"][first:last + 1], c["world"][first:last + 1]
    f = lambda series: gait.zero_phase(gait.spline_fill(series))
    out = {}
    for side, (sh, hip, knee, ankle) in (("left", (11, 23, 25, 27)), ("right", (12, 24, 26, 28))):
        w = {lm: np.stack([f(seg_w[:, lm, k]) for k in range(3)], axis=1) for lm in (hip, knee, ankle)}
        p = {lm: np.stack([f(seg_n[:, lm, k]) for k in range(2)], axis=1) for lm in (sh, hip, knee)}
        u, v = w[hip] - w[knee], w[ankle] - w[knee]
        den = np.linalg.norm(u, axis=1) * np.linalg.norm(v, axis=1)
        with np.errstate(invalid="ignore", divide="ignore"):
            cos = np.clip((u * v).sum(axis=1) / den, -1.0, 1.0)
        out[f"{side}KneeFlexionDegrees"] = np.where(den < 1e-12, np.nan, 180.0 - np.degrees(np.arccos(cos)))
        trunk_x, trunk_y = sign * (p[hip][:, 0] - p[sh][:, 0]), p[hip][:, 1] - p[sh][:, 1]
        thigh_x, thigh_y = sign * (p[knee][:, 0] - p[hip][:, 0]), p[knee][:, 1] - p[hip][:, 1]
        out[f"{side}HipAngleDegrees"] = np.degrees(np.arctan2(-(trunk_x * thigh_y - trunk_y * thigh_x), trunk_x * thigh_x + trunk_y * thigh_y))
    return out


def reference(c):
    cfg = gait.Config(walking_direction=c["direction"], minimum_cycles_per_side=c["min_cycles"])
    r = gait.analyze(c["norm"], c["valid"], c["t"], c["width"], frame_index=c["frame_index"], config=cfg)
    if r["summary"] is not None:
        first = int(np.flatnonzero(c["frame_index"] == r["firstAnalyzedFrame"])[0]); last = first + r["analyzedFrames"] - 1
        r["angles"] = angle_series(c, first, last, 1.0 if r["direction"] == "LEFT_TO_RIGHT" else -1.0)
    return r


# ---------------------------------------------------------------- comparison

class Tally:
    """Largest difference seen per kind of quantity, and a list of mismatches."""
    def __init__(self):
        self.worst = {}; self.problems = []

    def number(self, kind, a, b, what):
        if a is None or b is None:
            if a is not b:
                self.problems.append(f"{what}: {a} against {b}")
            return
        d = abs(a - b)
        if not d == d:                                   # one side is NaN
            self.problems.append(f"{what}: {a} against {b}")
            return
        self.worst[kind] = max(self.worst.get(kind, 0.0), d)

    def same(self, a, b, what):
        if a != b:
            self.problems.append(f"{what}: {a} against {b}")


SUMMARY_SECONDS = ("meanStanceSeconds", "meanSwingSeconds", "meanStepSeconds", "meanDoubleSupportSeconds", "stanceStandardDeviation", "swingStandardDeviation")
CYCLE_SECONDS = ("heelStrikeSeconds", "toeOffSeconds", "nextHeelStrikeSeconds", "stanceSeconds", "swingSeconds", "stepSeconds", "doubleSupportSeconds")
ANGLES = ("leftKneeFlexionDegrees", "rightKneeFlexionDegrees", "leftHipAngleDegrees", "rightHipAngleDegrees")
ASYMMETRIES = ("stanceAsymmetryPercent", "swingAsymmetryPercent", "stepAsymmetryPercent")


def against_reference(cpp, ref, tally):
    """cpp: one report printed by gait_report. ref: gait.analyze's result for the same case."""
    q = cpp["quality"]
    tally.same(q["status"], ref["status"], "status")
    tally.same(cpp["direction"], ref["direction"], "direction")
    if ref["framesPerSecond"]:
        tally.number("frame rate (relative)", cpp["framesPerSecond"] / ref["framesPerSecond"], 1.0, "frame rate")
    tally.same(cpp["summary"] is None, ref["summary"] is None, "has a summary")
    if ref["summary"] is None or cpp["summary"] is None:
        tally.same((len(cpp["events"]), len(cpp["cycles"]), len(cpp["frames"])), (0, 0, 0), "events, cycles, frames of a failed analysis")
        return
    for k in ("firstAnalyzedFrame", "lastAnalyzedFrame", "analyzedFrames", "interpolatedPoseFrames"):
        tally.same(q[k], ref[k], k)
    tally.number("low-visibility share", q["lowVisibilityFraction"], ref["lowVisibilityFraction"], "lowVisibilityFraction")

    key = lambda e: (e["frameIndex"], e["side"], e["type"])
    tally.same([key(e) for e in cpp["events"]], [key(e) for e in ref["events"]], "events")
    for a, b in zip(cpp["events"], ref["events"]):
        tally.number("event time (s)", a["timestampSeconds"], b["timestampSeconds"], "event time")
        tally.number("foot-hip signal (px)", a["signalPixels"], b["signalPixels"], "event signal")

    tally.same([(c["side"], c["cycleIndex"]) for c in cpp["cycles"]], [(c["side"], c["cycleIndex"]) for c in ref["cycles"]], "cycles")
    frame_of_time = {e["timestampSeconds"]: e["frameIndex"] for e in ref["events"]}
    local = {f["frameIndex"]: i for i, f in enumerate(ref["frames"])}
    for a, b in zip(cpp["cycles"], ref["cycles"]):
        for k in CYCLE_SECONDS:
            tally.number("cycle time (s)", a[k], b[k], f"cycle {k}")
        lo, hi = local[frame_of_time[b["heelStrikeSeconds"]]], local[frame_of_time[b["nextHeelStrikeSeconds"]]]
        side = a["side"].lower()
        for name, series in (("kneeFlexion", f"{side}KneeFlexionDegrees"), ("hipAngle", f"{side}HipAngleDegrees")):
            part = ref["angles"][series][lo:hi + 1]; part = part[np.isfinite(part)]
            tally.number("angle (deg)", a[f"{name}MinDegrees"], float(part.min()) if len(part) else None, f"cycle {name} min")
            tally.number("angle (deg)", a[f"{name}MaxDegrees"], float(part.max()) if len(part) else None, f"cycle {name} max")

    tally.same([f["frameIndex"] for f in cpp["frames"]], [f["frameIndex"] for f in ref["frames"]], "frame indices")
    events_on = {}
    for e in ref["events"]:
        events_on.setdefault(e["frameIndex"], set()).add(e["type"])
    for i, (a, b) in enumerate(zip(cpp["frames"], ref["frames"])):
        tally.number("event time (s)", a["timestampSeconds"], b["timestampSeconds"], "frame time")
        for k in ("leftSignalPixels", "rightSignalPixels"):
            tally.number("foot-hip signal (px)", a[k], b[k], k)
        for k in ANGLES:
            expected = float(ref["angles"][k][i])
            tally.number("angle (deg)", a[k], expected if np.isfinite(expected) else None, k)
        tally.same(set(a["events"]), events_on.get(a["frameIndex"], set()), "event types on a frame")

    for side in ("left", "right"):
        a, b = cpp["summary"][side], ref["summary"][side]
        tally.same(a["validCycles"], b["validCycles"], f"{side} validCycles")
        for k in SUMMARY_SECONDS:
            tally.number("summary time (s)", a[k], b[k], f"{side} {k}")
    for k in ASYMMETRIES:
        tally.number("asymmetry (%)", cpp["summary"][k], ref["summary"][k], k)


def numbers_in(x, path=""):
    if isinstance(x, dict):
        for k, v in x.items():
            yield from numbers_in(v, f"{path}/{k}")
    elif isinstance(x, list):
        for i, v in enumerate(x):
            yield from numbers_in(v, f"{path}/{i}")
    else:
        yield path, x


LIMITS = {"foot-hip signal (px)": LIMIT_PIXELS, "angle (deg)": LIMIT_DEGREES, "event time (s)": LIMIT_SECONDS, "cycle time (s)": LIMIT_SECONDS,
          "summary time (s)": LIMIT_SECONDS, "asymmetry (%)": LIMIT_PERCENT, "frame rate (relative)": LIMIT_FRACTION, "low-visibility share": LIMIT_FRACTION}


def compare(a):
    cases = read_cases(a.cases)
    outputs = [json.load(open(p)) for p in [a.cpp] + ([a.other] if a.other else [])]
    ok = True
    for label, out in zip([a.cpp, a.other], outputs):
        if len(out) != len(cases) or [o["name"] for o in out] != [c["name"] for c in cases]:
            sys.exit(f"{label}: cases do not match {a.cases}")
    refs = [reference(c) for c in cases]

    for label, out in zip([a.cpp, a.other], outputs):
        print(f"== {label} against prototype/gait.py (SciPy), {len(cases)} cases")
        total = Tally(); counts = dict(events=0, cycles=0, frames=0); by_status = {}
        for c, o, ref in zip(cases, out, refs):
            t = Tally()
            if "report" not in o:
                t.problems.append(f"the program refused the case: {o.get('error')}")
            else:
                against_reference(o["report"], ref, t)
                for k in counts:
                    counts[k] += len(o["report"][k])
            by_status[ref["status"]] = by_status.get(ref["status"], 0) + 1
            for kind, d in t.worst.items():
                total.worst[kind] = max(total.worst.get(kind, 0.0), d)
            total.problems += [f"{c['name']}: {p}" for p in t.problems]
            if a.verbose or t.problems:
                r = o.get("report", {})
                sig = t.worst.get("foot-hip signal (px)")
                print(f"   {'ok  ' if not t.problems else 'DIFF'} {c['name']:<58} {ref['status']:<19} {len(c['valid']):5d} frames, "
                      f"{len(r.get('events', [])):2d} events, {len(r.get('cycles', [])):2d} cycles" + (f", signal diff {sig:.1e} px" if sig is not None else ""))
        print(f"   reference results: " + ", ".join(f"{n} {s}" for s, n in sorted(by_status.items())))
        print(f"   compared: {counts['events']} events, {counts['cycles']} cycles, {counts['frames']} analysed frames")
        for kind in LIMITS:
            if kind in total.worst:
                over = total.worst[kind] > LIMITS[kind]; ok &= not over
                print(f"   largest difference, {kind:<22} {total.worst[kind]:.2e}   (limit {LIMITS[kind]:.0e}){'  OVER THE LIMIT' if over else ''}")
        print(f"   mismatches (status, direction, frames, events, cycle pairing, missing values): {len(total.problems)}")
        for p in total.problems[:20]:
            print(f"      {p}")
        ok &= not total.problems

    if a.other:
        same_bytes = open(a.cpp, "rb").read() == open(a.other, "rb").read()
        x, y = list(numbers_in(outputs[0])), list(numbers_in(outputs[1]))
        differing = [(p, u, v) for (p, u), (_, v) in zip(x, y) if u != v]
        structure = len(x) == len(y) and [p for p, _ in x] == [p for p, _ in y]
        print(f"== {a.cpp} against {a.other}")
        print(f"   files byte-identical: {same_bytes}; same structure: {structure}; values compared: {len(x)}; differing: {len(differing)}")
        numeric = [(p, u, v) for p, u, v in differing if isinstance(u, (int, float)) and isinstance(v, (int, float))]
        if numeric:
            p, u, v = max(numeric, key=lambda d: abs(d[1] - d[2]))
            kinds = sorted({q.rsplit("/", 1)[-1] for q, _, _ in differing})
            print(f"   largest difference {abs(u - v):.2e} at {p} ({u!r} against {v!r}); fields that differ: {', '.join(kinds)}")
        ok &= structure and len(numeric) == len(differing)
    print("PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    e = sub.add_parser("export"); e.add_argument("out"); e.add_argument("landmarks", nargs="+"); e.set_defaults(run=export)
    c = sub.add_parser("compare"); c.add_argument("cases"); c.add_argument("cpp"); c.add_argument("other", nargs="?")
    c.add_argument("--verbose", action="store_true", help="one line per case"); c.set_defaults(run=compare)
    a = ap.parse_args()
    a.run(a)


if __name__ == "__main__":
    main()
