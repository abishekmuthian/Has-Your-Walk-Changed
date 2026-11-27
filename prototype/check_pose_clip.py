#!/usr/bin/env python3
"""Step 8 check: does the pose pipeline on QNX (pose/, tests/pose_clip) give the landmarks
MediaPipe gives on the host, and do the gait events computed from them match the reference reports?

  frames     VIDEO [--count N]
             Decode VIDEO with OpenCV (the decoder used for testdata/landmarks/*.npz) and write
             the frames as raw 8-bit RGB to standard output, for `pose_clip - --raw WxH`.
             The size, frame rate and frame count go to standard error. --noise P changes
             the share P of all colour values by one step out of 255, to measure how much
             the landmarks move when the input changes invisibly.
  info       VIDEO          print "WIDTHxHEIGHT FPS" as OpenCV reports them
  landmarks  OUT.poseclip REFERENCE.npz [--save OURS.npz] [--per-frame]
             OUT.poseclip is what pose_clip wrote on QNX; REFERENCE.npz is host MediaPipe in
             video mode on the same clip (extract_landmarks.py). Compares which frames have a
             pose and how far each landmark is from MediaPipe's, in pixels. --save writes our
             landmarks in the reference's layout, for the other prototype scripts.
             REFERENCE may also be a second .poseclip, to compare two runs of pose_clip.
  events     GAIT.json REPORT.json [--host HOST_GAIT.json]
             GAIT.json is what `gait_report` printed for the case pose_clip wrote
             (--gait-case), all computed on QNX. REPORT.json is the reference report for the
             same video (not in this repository). Events are matched by side and type and
             compared in frames, against these limits: all matched, median at most 2 frames, 95th
             percentile at most 4. With --host, the same comparison for gait_report's output
             on host MediaPipe landmarks is shown next to it.

Run with:
  uv run --python 3.12 --with opencv-python-headless --with numpy prototype/check_pose_clip.py frames ...
  uv run --python 3.12 --with numpy prototype/check_pose_clip.py landmarks ...
"""
import argparse, json, struct, sys
import numpy as np

NAMES = ["nose", "left eye inner", "left eye", "left eye outer", "right eye inner", "right eye", "right eye outer", "left ear",
         "right ear", "mouth left", "mouth right", "left shoulder", "right shoulder", "left elbow", "right elbow", "left wrist",
         "right wrist", "left pinky", "right pinky", "left index", "right index", "left thumb", "right thumb", "left hip",
         "right hip", "left knee", "right knee", "left ankle", "right ankle", "left heel", "right heel", "left toe", "right toe"]
GAIT = [11, 12, 23, 24, 25, 26, 27, 28, 31, 32]   # the landmarks gait-core reads: shoulders, hips, knees, ankles, toes
LEGS = list(range(23, 33))


def open_video(path):
    import cv2
    cap = cv2.VideoCapture(path)
    if not cap.isOpened():
        sys.exit(f"cannot open {path}")
    return cv2, cap, int(cap.get(cv2.CAP_PROP_FRAME_WIDTH)), int(cap.get(cv2.CAP_PROP_FRAME_HEIGHT)), cap.get(cv2.CAP_PROP_FPS)


def info(a):
    _, cap, w, h, fps = open_video(a.video)
    print(f"{w}x{h} {fps!r}")


def frames(a):
    cv2, cap, w, h, fps = open_video(a.video)
    out, n = sys.stdout.buffer, 0
    rng = np.random.default_rng(a.seed)
    while a.count < 0 or n < a.count:
        ok, bgr = cap.read()
        if not ok:
            break
        rgb = cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)
        if a.noise > 0:
            # Sensitivity test: change a share of the colour values by one step out of 255.
            hit = rng.random(rgb.shape) < a.noise
            step = np.where(rng.random(rgb.shape) < 0.5, -1, 1)
            rgb = np.clip(rgb.astype(np.int16) + hit * step, 0, 255).astype(np.uint8)
        out.write(rgb.tobytes()); n += 1
    print(f"{a.video.split('/')[-1]}: {n} frames, {w}x{h}, {fps!r} frames per second", file=sys.stderr)


def read_poseclip(path):
    data = open(path, "rb").read()
    if data[:8] != b"POSECLIP":
        sys.exit(f"{path}: not a pose clip file")
    version, n, width, height, fps = struct.unpack_from("<iiiid", data, 8)
    rec = np.dtype([("index", "<i4"), ("flags", "<i4"), ("t", "<f8"), ("detection", "<f4"), ("presence", "<f4"),
                    ("roi", "<f4", 4), ("ms", "<f4", 4), ("norm", "<f4", (33, 5)), ("world", "<f4", (33, 5))])
    r = np.frombuffer(data, rec, n, 32)
    return dict(width=width, height=height, fps=fps, index=r["index"], valid=(r["flags"] & 1) != 0, detector=(r["flags"] & 2) != 0,
                model=(r["flags"] & 4) != 0, t=r["t"], detection=r["detection"], presence=r["presence"], roi=r["roi"], ms=r["ms"],
                norm=np.where(((r["flags"] & 1) != 0)[:, None, None], r["norm"], np.nan).astype(np.float32),
                world=np.where(((r["flags"] & 1) != 0)[:, None, None], r["world"], np.nan).astype(np.float32))


def runs(mask):
    """[(first, last)] of consecutive True values."""
    out, start = [], None
    for i, m in enumerate(list(mask) + [False]):
        if m and start is None: start = i
        if not m and start is not None: out.append((start, i - 1)); start = None
    return out


def pct(v, q):
    return float(np.percentile(v, q)) if len(v) else float("nan")


def landmarks(a):
    ours = read_poseclip(a.clip)
    if a.reference.endswith(".poseclip"):      # another run of pose_clip instead of MediaPipe
        ref = read_poseclip(a.reference)
        meta = dict(source="another pose_clip run", mediapipe="not used,", width=ref["width"], height=ref["height"])
    else:
        ref = np.load(a.reference); meta = json.loads(str(ref["meta"]))
    w, h = ours["width"], ours["height"]
    n = min(len(ours["valid"]), len(ref["valid"]))
    print(f"{a.clip} against {a.reference} ({meta['source']}, MediaPipe {meta['mediapipe']} video mode)")
    if (w, h) != (meta["width"], meta["height"]) or len(ours["valid"]) != len(ref["valid"]):
        print(f"   NOTE: ours {len(ours['valid'])} frames {w}x{h}, reference {len(ref['valid'])} frames {meta['width']}x{meta['height']}; comparing the first {n}")
    ov, rv = ours["valid"][:n], ref["valid"][:n]
    both = ov & rv
    print(f"   frames {n}; with a pose: ours {int(ov.sum())}, MediaPipe {int(rv.sum())}, both {int(both.sum())}, only ours {int((ov & ~rv).sum())}, only MediaPipe {int((~ov & rv).sum())}")
    print(f"   our runs of frames with a pose:  {' '.join(f'{x}..{y}' for x, y in runs(ov)) or 'none'}")
    print(f"   MediaPipe's:                     {' '.join(f'{x}..{y}' for x, y in runs(rv)) or 'none'}")
    print(f"   detector ran on {int(ours['detector'][:n].sum())} frames")
    if not both.any():
        sys.exit("no frame has a pose in both")
    on, rn = ours["norm"][:n][both].astype(np.float64), ref["norm"][:n][both].astype(np.float64)
    dist = np.hypot((on[:, :, 0] - rn[:, :, 0]) * w, (on[:, :, 1] - rn[:, :, 1]) * h)        # (frames, 33) pixels
    height_px = np.nanmedian((np.nanmax(rn[:, :, 1], axis=1) - np.nanmin(rn[:, :, 1], axis=1)) * h)
    print(f"   distance from MediaPipe's landmark, pixels (person about {height_px:.0f} px tall, {int(both.sum())} frames):")
    for label, idx in (("all 33 landmarks", list(range(33))), ("the 10 used for gait", GAIT), ("hips to feet (10)", LEGS)):
        d = dist[:, idx].ravel()
        print(f"      {label:<22} median {np.median(d):5.2f}, mean {d.mean():5.2f}, 95% under {pct(d, 95):5.2f}, largest {d.max():6.2f}")
    per = np.median(dist, axis=0)
    worst = np.argsort(-dist.max(axis=0))[:4]
    print("      per landmark (median / largest): " + ", ".join(f"{NAMES[i]} {per[i]:.2f}/{dist[:, i].max():.1f}" for i in (23, 24, 25, 26, 27, 28, 31, 32)))
    print("      largest anywhere: " + ", ".join(f"{NAMES[i]} {dist[:, i].max():.1f} px at frame {int(np.flatnonzero(both)[dist[:, i].argmax()])}" for i in worst))
    frame_med = np.median(dist[:, GAIT], axis=1)
    print(f"      per frame (median over the 10 gait landmarks): median {np.median(frame_med):.2f}, worst frame {frame_med.max():.2f} (frame {int(np.flatnonzero(both)[frame_med.argmax()])})")
    for k, name in ((2, "z (fraction of width)"), (3, "visibility"), (4, "presence")):
        d = np.abs(on[:, :, k] - rn[:, :, k])
        print(f"   {name:<22} difference: median {np.median(d):.4f}, 95% under {pct(d.ravel(), 95):.4f}, largest {d.max():.4f}")
    ow, rw = ours["world"][:n][both].astype(np.float64), ref["world"][:n][both].astype(np.float64)
    dw = np.linalg.norm(ow[:, :, :3] - rw[:, :, :3], axis=2) * 1000
    print(f"   world landmarks, millimetres: median {np.median(dw):.1f}, 95% under {pct(dw.ravel(), 95):.1f}, largest {dw.max():.1f}; hips to feet median {np.median(dw[:, LEGS]):.1f}")
    ms = ours["ms"]
    if a.per_frame:
        idx = np.flatnonzero(both)
        for k, i in enumerate(idx):
            print(f"      frame {i:4d}  gait landmarks median {frame_med[k]:6.2f} px, largest {dist[k, GAIT].max():6.2f}  presence {ours['presence'][i]:.3f}  detector {'yes' if ours['detector'][i] else 'no '}")
    if a.save:
        np.savez_compressed(a.save, norm=ours["norm"], world=ours["world"], valid=ours["valid"], t=ours["t"],
                            pts=np.full(len(ours["valid"]), np.nan),
                            meta=json.dumps(dict(source=meta["source"], frames=int(len(ours["valid"])), fps=ours["fps"], width=w, height=h,
                                                 pipeline="pose_clip on QNX")))
        print(f"   saved {a.save}")


def match_events(mine, theirs):
    """Pair each of their events with the nearest unused one of mine with the same side and type."""
    pool, diffs, unmatched = list(mine), [], 0
    for e in theirs:
        c = [m for m in pool if m["side"] == e["side"] and m["type"] == e["type"]]
        if not c:
            unmatched += 1; continue
        best = min(c, key=lambda m: abs(m["frameIndex"] - e["frameIndex"])); pool.remove(best)
        diffs.append(abs(best["frameIndex"] - e["frameIndex"]))
    return np.array(diffs, dtype=int), unmatched, len(pool)


def load_case(path, wanted):
    """The report of the case whose name contains `wanted` (or of the only case)."""
    out = json.load(open(path))
    picked = [o for o in out if o["name"] == wanted] if len(out) > 1 else out
    if len(picked) != 1 or "report" not in picked[0]:
        sys.exit(f"{path}: expected exactly one analysed case" + (f" named like '{wanted}'" if len(out) > 1 else ""))
    return picked[0]["report"]


def events(a):
    report = json.load(open(a.report))["analysis"]
    fps = report["framesPerSecond"]
    stem = a.report.split("/")[-1].rsplit(".", 1)[0]
    sets = [("QNX: pose pipeline, then gait-core", a.gait)] + ([("host MediaPipe landmarks, then gait-core", a.host)] if a.host else [])
    theirs = {f["frameIndex"]: f for f in report["frames"]}
    ok = True
    print(f"reference report {stem}: {len(report['events'])} events, direction {report['direction']}, frames "
          f"{report['quality']['firstAnalyzedFrame']}..{report['quality']['lastAnalyzedFrame']}, {fps:g} frames per second")
    for label, path in sets:
        r = load_case(path, f"{stem}: whole recording"); q = r["quality"]
        d, unmatched, extra = match_events(r["events"], report["events"])
        within = bool(len(d) > 0 and unmatched == 0 and extra == 0 and np.median(d) <= 2 and pct(d, 95) <= 4)
        if path == a.gait:
            ok = within and q["status"] == report["quality"]["status"] and r["direction"] == report["direction"]
        print(f"== {label}")
        print(f"   status {q['status']}, direction {r['direction']}, frames {q['firstAnalyzedFrame']}..{q['lastAnalyzedFrame']}, "
              f"interpolated {q['interpolatedPoseFrames']}, low visibility {q['lowVisibilityFraction']:.3f}")
        if len(d):
            print(f"   events {len(r['events'])}; unmatched {unmatched}, extra {extra}; same frame {int((d == 0).sum())}, 1 frame off {int((d == 1).sum())}, "
                  f"2 off {int((d == 2).sum())}, more {int((d > 2).sum())}; median {np.median(d):g}, 95th percentile {pct(d, 95):g}, largest {int(d.max())} frames "
                  f"({d.max() / fps * 1000:.0f} ms)")
        print(f"   within the limits (all matched, median <= 2, 95th percentile <= 4): {'yes' if within else 'NO'}")
        common = [f for f in r["frames"] if f["frameIndex"] in theirs]
        for key in ("leftSignalPixels", "rightSignalPixels"):
            x = np.array([f[key] for f in common]); y = np.array([theirs[f["frameIndex"]][key] for f in common])
            if len(x) > 2:
                print(f"   {key[:-12]} foot-hip signal over {len(x)} frames: reference range {y.min():.0f}..{y.max():.0f} px, mean abs difference {np.mean(np.abs(x - y)):.1f} px, "
                      f"largest {np.abs(x - y).max():.1f}, correlation {np.corrcoef(x, y)[0, 1]:.4f}")
        if r["summary"]:
            for side in ("left", "right"):
                s, t = r["summary"][side], report["summary"][side]
                row = ", ".join(f"{k[4:-7].lower()} {s[k]:.3f}/{t[k]:.3f}" for k in ("meanStanceSeconds", "meanSwingSeconds", "meanStepSeconds", "meanDoubleSupportSeconds")
                                if s[k] is not None and t.get(k) is not None)
                print(f"   {side}: cycles {s['validCycles']}/{t['validCycles']}; seconds here/reference: {row}")
            print("   asymmetry % here/reference: " + ", ".join(f"{k[:-16]} {r['summary'][k]:.1f}/{report['summary'][k]:.1f}" for k in ("stanceAsymmetryPercent", "swingAsymmetryPercent", "stepAsymmetryPercent")
                                                                if r["summary"][k] is not None))
    print("PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    p = sub.add_parser("frames"); p.add_argument("video"); p.add_argument("--count", type=int, default=-1)
    p.add_argument("--noise", type=float, default=0.0, help="share of colour values changed by one step (sensitivity test)")
    p.add_argument("--seed", type=int, default=1); p.set_defaults(run=frames)
    p = sub.add_parser("info"); p.add_argument("video"); p.set_defaults(run=info)
    p = sub.add_parser("landmarks"); p.add_argument("clip"); p.add_argument("reference"); p.add_argument("--save")
    p.add_argument("--per-frame", action="store_true"); p.set_defaults(run=landmarks)
    p = sub.add_parser("events"); p.add_argument("gait"); p.add_argument("report"); p.add_argument("--host"); p.set_defaults(run=events)
    a = ap.parse_args()
    a.run(a)


if __name__ == "__main__":
    main()
