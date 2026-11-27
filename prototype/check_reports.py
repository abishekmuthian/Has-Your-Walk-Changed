#!/usr/bin/env python3
"""Check prototype/gait.py against reference gait reports (not in this repository).

Usage: check_reports.py LANDMARKS.npz REPORT.json [LANDMARKS.npz REPORT.json ...]

Check 1 (must pass, sets the exit status): feed the report's own filtered foot-hip
signals into the event detection, cycle pairing and summary. Events, cycles and summary
must come out identical to the report. This tests everything after the filter.

Check 2 (informative): run the whole algorithm on landmarks extracted on the host from
the same video and show how far events and signals are from the report. Differences
here come from the landmarks (host MediaPipe against the reference's), since the reports
do not contain the reference's landmarks.
"""
import json, sys
import numpy as np
import gait

CYCLE_KEYS = ("stanceSeconds", "swingSeconds", "stepSeconds", "doubleSupportSeconds")
ok = True
for npz_path, report_path in zip(sys.argv[1::2], sys.argv[2::2]):
    z = np.load(npz_path); meta = json.loads(str(z["meta"]))
    ref = json.load(open(report_path))["analysis"]
    fps, fr = ref["framesPerSecond"], ref["frames"]
    print(f"== {meta['source']}")

    idx = np.array([f["frameIndex"] for f in fr]); t = np.array([f["timestampSeconds"] for f in fr])
    sig = {"LEFT": np.array([f["leftSignalPixels"] for f in fr]), "RIGHT": np.array([f["rightSignalPixels"] for f in fr])}
    ev, cy, su = gait.events_and_cycles(sig, idx, t, fps)
    key = lambda e: (e["frameIndex"], e["side"], e["type"])
    same_events = [key(e) for e in ev] == [key(e) for e in ref["events"]]
    ref_cycles = sorted(ref["cycles"], key=lambda c: c["heelStrikeSeconds"])
    same_cycles = len(cy) == len(ref_cycles) and all(
        a["side"] == b["side"] and all((a[k] is None and b.get(k) is None) or abs(a[k] - b[k]) < 1e-9 for k in CYCLE_KEYS)
        for a, b in zip(cy, ref_cycles))
    worst = 0.0
    for side in ("left", "right"):
        for k, v in ref["summary"][side].items():
            if isinstance(v, float): worst = max(worst, abs(v - su[side][k]))
            elif v != su[side][k]: worst = float("inf")
    for k in ("stanceAsymmetryPercent", "swingAsymmetryPercent", "stepAsymmetryPercent"):
        worst = max(worst, abs(ref["summary"][k] - su[k]))
    passed = same_events and same_cycles and worst < 1e-9
    ok &= passed
    print(f"   check 1, from the report's signals: {'PASS' if passed else 'FAIL'} "
          f"({len(ev)} events identical: {same_events}; {len(cy)} cycles identical: {same_cycles}; largest summary difference {worst:.1e})")

    out = gait.analyze(z["norm"], z["valid"], np.arange(len(z["valid"])) / fps, meta["width"])
    q = ref["quality"]
    print(f"   check 2, from host landmarks: status {out['status']} (report {q['status']}), direction {out['direction']} (report {ref['direction']}), "
          f"frames {out['firstAnalyzedFrame']}..{out['lastAnalyzedFrame']} (report {q['firstAnalyzedFrame']}..{q['lastAnalyzedFrame']})")
    pool, diffs, unmatched = list(out["events"]), [], 0
    for e in ref["events"]:
        cands = [m for m in pool if m["side"] == e["side"] and m["type"] == e["type"]]
        if not cands:
            unmatched += 1; continue
        best = min(cands, key=lambda m: abs(m["frameIndex"] - e["frameIndex"])); pool.remove(best)
        diffs.append(abs(best["frameIndex"] - e["frameIndex"]))
    d = np.array(diffs)
    print(f"      events {len(out['events'])} (report {len(ref['events'])}); unmatched {unmatched}, extra {len(pool)}; "
          f"same frame {int((d == 0).sum())}, 1 frame off {int((d == 1).sum())}, 2 or more {int((d >= 2).sum())}, largest {int(d.max())} frames")
    mine = {f["frameIndex"]: f for f in out["frames"]}
    for name, side in (("leftSignalPixels", "LEFT"), ("rightSignalPixels", "RIGHT")):
        a = np.array([mine[i][name] for i in idx if i in mine]); b = np.array([s for i, s in zip(idx, sig[side]) if i in mine])
        print(f"      {side.lower()} foot-hip signal: report range {b.min():.0f}..{b.max():.0f} px, mean abs difference {np.mean(np.abs(a - b)):.1f} px, correlation {np.corrcoef(a, b)[0, 1]:.3f}")
    for side in ("left", "right"):
        a, b = out["summary"][side], ref["summary"][side]
        row = ", ".join(f"{k[4:-7].lower()} {a[k]:.3f}/{b[k]:.3f}" for k in ("meanStanceSeconds", "meanSwingSeconds", "meanStepSeconds", "meanDoubleSupportSeconds") if a[k] is not None and b[k] is not None)
        print(f"      {side}: cycles {a['validCycles']}/{b['validCycles']}; seconds host/report: {row}")
    print("      asymmetry % host/report: " + ", ".join(f"{k[:-16]} {out['summary'][k]:.1f}/{ref['summary'][k]:.1f}" for k in ("stanceAsymmetryPercent", "swingAsymmetryPercent", "stepAsymmetryPercent")))
sys.exit(0 if ok else 1)
