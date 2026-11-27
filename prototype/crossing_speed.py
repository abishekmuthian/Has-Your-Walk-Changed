#!/usr/bin/env python3
"""Pooling test: walking speed per crossing without floor calibration.

Usage: crossing_speed.py [--fps 25] LANDMARKS.npz [LANDMARKS.npz ...]

Two speed measures over the side-on part of each crossing:
  picture speed  hip travel in picture widths per second (depends on distance to camera)
  body speed     hip travel divided by the walker's apparent size in the same frame, in
                 body lengths per second, where one body length is shoulder-to-hip plus
                 hip-to-knee plus knee-to-ankle measured in the picture. Dividing by the
                 apparent size cancels the distance to the camera.
Step length (body lengths) = body speed x mean step time of that crossing.
"""
import argparse, json
import numpy as np
import gait
from pool_crossings import find_crossings, analyse


def body_length_px(norm, w, h):
    px = lambda i: np.stack([norm[:, i, 0] * w, norm[:, i, 1] * h], axis=1)
    dist = lambda a, b: np.linalg.norm(px(a) - px(b), axis=1)
    torso = np.linalg.norm((px(gait.L_SHOULDER) + px(gait.R_SHOULDER)) / 2 - (px(gait.L_HIP) + px(gait.R_HIP)) / 2, axis=1)
    legs = (dist(gait.L_HIP, gait.L_KNEE) + dist(gait.L_KNEE, gait.L_ANKLE) + dist(gait.R_HIP, gait.R_KNEE) + dist(gait.R_KNEE, gait.R_ANKLE)) / 2
    return torso + legs


def smooth(x, k):
    k |= 1
    return np.convolve(np.pad(x, k // 2, mode="edge"), np.ones(k) / k, mode="valid")


def main():
    ap = argparse.ArgumentParser(); ap.add_argument("landmarks", nargs="+"); ap.add_argument("--fps", type=float, default=25.0)
    a = ap.parse_args()
    rows = []
    for path in a.landmarks:
        z = np.load(path); meta = json.loads(str(z["meta"])); norm = z["norm"].astype(np.float64); valid = z["valid"]
        w, h = meta["width"], meta["height"]; clip = meta["source"].rsplit(".", 1)[0][-6:]
        hip_px = (norm[:, gait.L_HIP, 0] + norm[:, gait.R_HIP, 0]) / 2 * w
        size = body_length_px(norm, w, h)
        print(f"\n== clip {clip}\n   #  dir  side-on(s)  seconds  body px start>end  picture speed  body speed  stride(s)  step length")
        for n, c in enumerate(find_crossings(norm, valid, a.fps), 1):
            if c["side_on"] is None or c["travel"] < 0.15 or c["leg_visibility"] < 0.5:
                continue
            p, q = c["side_on"]; ok = valid[p:q + 1]; idx = np.arange(p, q + 1)[ok]
            x = smooth(np.interp(np.arange(p, q + 1), idx, hip_px[idx]), int(0.4 * a.fps))
            s = smooth(np.interp(np.arange(p, q + 1), idx, size[idx]), int(0.5 * a.fps))
            secs = (q - p) / a.fps
            picture = abs(x[-1] - x[0]) / w / secs
            body = float(np.sum(np.abs(np.diff(x)) / ((s[1:] + s[:-1]) / 2)) / secs)
            r = analyse(norm, valid, a.fps, w, (p, q), c["direction"])
            cyc = r["cycles"] if r and r["summary"] else []
            stride = float(np.mean([k["stanceSeconds"] + k["swingSeconds"] for k in cyc])) if cyc else np.nan
            steps = [k["stepSeconds"] for k in cyc if k["stepSeconds"] is not None]
            step_len = body * float(np.mean(steps)) if steps else np.nan
            d = "L>R" if c["direction"][0] == "L" else "R>L"
            print(f"  {n:2d}  {d}  {p / a.fps:5.1f}-{q / a.fps:5.1f}  {secs:5.2f}    {s[0]:4.0f} > {s[-1]:4.0f}       {picture:.3f}        {body:.3f}      {stride:.3f}      {step_len:.3f}")
            rows.append(dict(clip=clip, d=d, picture=picture, body=body, stride=stride, step_len=step_len))

    print("\n==== repeatability (mean, and spread between crossings as % of the mean)")
    print(f"   {'group':12s} {'n':>2s}  {'picture speed':>16s}  {'body speed':>16s}  {'step length':>16s}  {'stride(s)':>16s}")
    def stat(rs, k):
        v = np.array([r[k] for r in rs]); v = v[np.isfinite(v)]
        return f"{v.mean():7.3f} ({v.std(ddof=1) / v.mean() * 100:4.1f}%)" if len(v) > 1 else f"{v.mean():7.3f} (  - )"
    groups = [("all", rows)] + [(f"{d} {c}", [r for r in rows if r["d"] == d and r["clip"] == c]) for d in ("L>R", "R>L") for c in sorted({r["clip"] for r in rows})]
    groups += [(d, [r for r in rows if r["d"] == d]) for d in ("L>R", "R>L")] + [(c, [r for r in rows if r["clip"] == c]) for c in sorted({r["clip"] for r in rows})]
    for name, rs in groups:
        print(f"   {name:12s} {len(rs):2d}  {stat(rs, 'picture'):>16s}  {stat(rs, 'body'):>16s}  {stat(rs, 'step_len'):>16s}  {stat(rs, 'stride'):>16s}")
    fin = [r for r in rows if np.isfinite(r["stride"])]
    for k in ("picture", "body"):
        print(f"   correlation of {k} speed with cadence (1/stride) over {len(fin)} crossings: {np.corrcoef([r[k] for r in fin], [1 / r['stride'] for r in fin])[0, 1]:+.2f}")


if __name__ == "__main__":
    main()
