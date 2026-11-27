#!/usr/bin/env python3
"""Do the face models on QNX (face/, tests/face_clip) give what OpenCV gives on the host?

  reference  OUT.npz MODELS VIDEO POSECLIP [VIDEO POSECLIP ...]
             The original ONNX models (MODELS holds face_detection_yunet_2023mar.onnx and
             face_recognition_sface_2021dec.onnx) run by OpenCV on the same head region.
  compare    QNX.faces OUT.npz
             Frame by frame: the same faces found, points, usable faces, signatures.

OUT.npz and QNX.faces hold face signatures: personal data, keep them in /tmp. No pictures are
written. Run with:
  uv run --python 3.12 --with 'opencv-python-headless<5' --with numpy prototype/check_faces.py ...
"""
import argparse, sys
from multiprocessing import Pool
import numpy as np
from check_pose_clip import read_poseclip

REC = np.dtype([("video", "<i4"), ("frame", "<i4"), ("score", "<f4"), ("eye", "<f4"), ("turn", "<f4"), ("width", "<f4"),
                ("points", "<f4", (5, 2)), ("sig", "<f4", 128)])


def usable(r):
    return (r["eye"] >= 12) & (r["turn"] <= 0.35) & (r["score"] >= 0.85)


def one(job):
    import cv2
    cv2.setNumThreads(1)
    k, models, video, poseclip = job
    det = cv2.FaceDetectorYN.create(models + "/face_detection_yunet_2023mar.onnx", "", (320, 320), 0.7)
    rec = cv2.FaceRecognizerSF.create(models + "/face_recognition_sface_2021dec.onnx", "")
    c = read_poseclip(poseclip); cap = cv2.VideoCapture(video); out = []
    for i in range(len(c["valid"])):
        ok, f = cap.read()
        if not ok: break
        if not c["valid"][i]: continue
        n = c["norm"][i].astype(np.float64); h, w = f.shape[:2]
        cx, cy = n[:11, 0].mean() * w, n[:11, 1].mean() * h
        side = 2 * max(40.0, 0.75 * abs((n[11, 1] + n[12, 1]) - (n[23, 1] + n[24, 1])) / 2 * h)
        s = side / 320
        crop = cv2.warpAffine(f, np.array([[s, 0, cx - side / 2], [0, s, cy - side / 2]]), (320, 320), flags=cv2.INTER_LINEAR | cv2.WARP_INVERSE_MAP)
        _, fs = det.detect(crop)
        if fs is None: continue
        q = max(fs, key=lambda q: q[14]).copy()
        q[:4] *= s; q[4:14] *= s; q[0] += cx - side / 2; q[1] += cy - side / 2; q[4:14:2] += cx - side / 2; q[5:14:2] += cy - side / 2
        r = np.zeros(1, REC)[0]; p = q[4:14].reshape(5, 2)
        r["video"], r["frame"], r["score"], r["width"], r["points"] = k, i, q[14], q[2], p
        r["eye"] = np.linalg.norm(p[1] - p[0]); r["turn"] = abs(p[2, 0] - (p[0, 0] + p[1, 0]) / 2) / max(r["eye"], 1e-3)
        if usable(r):
            e = rec.feature(rec.alignCrop(f, q)).ravel(); r["sig"] = e / np.linalg.norm(e)
        out.append(r)
    return np.array(out, REC)


def reference(a):
    jobs = [(k, a.models, a.files[2 * k], a.files[2 * k + 1]) for k in range(len(a.files) // 2)]
    with Pool(8) as pool:
        np.save(open(a.out, "wb"), np.concatenate(pool.map(one, jobs, chunksize=1)))


def compare(a):
    q, h = np.fromfile(a.qnx, REC), np.load(a.host)
    key = lambda r: {(int(x["video"]), int(x["frame"])): x for x in r}
    Q, H = key(q), key(h); both = sorted(set(Q) & set(H))
    print(f"frames with a face: QNX {len(Q)}, host {len(H)}, both {len(both)}")
    pct = lambda v: "median %.4g, 95%% %.4g, 99%% %.4g, max %.4g" % tuple(np.percentile(v, [50, 95, 99, 100]))
    print("score difference:", pct([abs(Q[k]["score"] - H[k]["score"]) for k in both]))
    print("point distance (px):", pct([np.linalg.norm(Q[k]["points"] - H[k]["points"], axis=1).max() for k in both]))
    uq, uh = {k for k in Q if usable(Q[k])}, {k for k in H if usable(H[k])}
    print(f"usable faces: QNX {len(uq)}, host {len(uh)}, both {len(uq & uh)}, only one {len(uq ^ uh)}")
    cos = np.array([float(Q[k]["sig"] @ H[k]["sig"]) for k in sorted(uq & uh)])
    print("signature similarity, QNX against host: min %.4f, 1%% %.4f, 5%% %.4f, median %.4f" % (cos.min(), *np.percentile(cos, [1, 5, 50])))
    good = len(uq ^ uh) <= 0.02 * len(uq | uh) and np.percentile(cos, 1) >= 0.99
    print("agree" if good else "DISAGREE", "(limits: at most 2% of usable faces in one only; 99% of signatures at least 0.99 alike)")
    return 0 if good else 1


def main():
    ap = argparse.ArgumentParser(); sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("reference"); r.add_argument("out"); r.add_argument("models"); r.add_argument("files", nargs="+")
    c = sub.add_parser("compare"); c.add_argument("qnx"); c.add_argument("host")
    a = ap.parse_args(); sys.exit({"reference": reference, "compare": compare}[a.cmd](a))


if __name__ == "__main__":
    main()
