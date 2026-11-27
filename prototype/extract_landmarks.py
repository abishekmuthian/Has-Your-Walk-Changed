#!/usr/bin/env python3
"""Host-side prototype: run MediaPipe Pose Landmarker (heavy) over a video and save the
landmarks of every frame (video mode, detection/presence/tracking confidence 0.5, one pose).

This is a reference and experiment tool for the Linux host. It is not part of the QNX
build: MediaPipe has no QNX port, and the QNX pose pipeline is written separately.

Run with:
  uv run --python 3.12 --with mediapipe --with numpy prototype/extract_landmarks.py \
      --model /path/to/pose_landmarker_heavy.task VIDEO OUT.npz

Output arrays (N = decoded frames, 33 landmarks, NaN where no pose was found):
  norm   (N,33,5)  x, y, z, visibility, presence in normalised image coordinates
  world  (N,33,5)  x, y, z, visibility, presence in metres, hip-centred
  valid  (N,)      True where a pose was returned
  t      (N,)      frame_index / fps, the timestamp given to MediaPipe
  pts    (N,)      presentation timestamp from the container (seconds), NaN if unknown
"""
import argparse, hashlib, json, subprocess, sys, time
import numpy as np
import cv2
import mediapipe as mp
from mediapipe.tasks import python as mp_python
from mediapipe.tasks.python import vision


def container_pts(path):
    try:
        out = subprocess.run(
            ["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "frame=pts_time",
             "-of", "csv=p=0", path], capture_output=True, text=True, check=True).stdout
        return [float(x.strip().strip(",")) for x in out.split() if x.strip().strip(",") not in ("", "N/A")]
    except Exception as exc:  # pts are optional
        print(f"warning: could not read container timestamps: {exc}", file=sys.stderr)
        return []


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("video"); ap.add_argument("out")
    ap.add_argument("--model", required=True)
    ap.add_argument("--fps", type=float, default=0.0, help="override the nominal frame rate")
    ap.add_argument("--noise", type=float, default=0.0,
                    help="sensitivity test: change this share of all colour values by one step out of 255 "
                         "(same changes as check_pose_clip.py frames --noise with the same --seed)")
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()

    cap = cv2.VideoCapture(a.video)
    if not cap.isOpened():
        sys.exit(f"cannot open {a.video}")
    fps = a.fps or cap.get(cv2.CAP_PROP_FPS)
    width, height = int(cap.get(cv2.CAP_PROP_FRAME_WIDTH)), int(cap.get(cv2.CAP_PROP_FRAME_HEIGHT))

    opts = vision.PoseLandmarkerOptions(
        base_options=mp_python.BaseOptions(model_asset_path=a.model),
        running_mode=vision.RunningMode.VIDEO, num_poses=1,
        min_pose_detection_confidence=0.5, min_pose_presence_confidence=0.5, min_tracking_confidence=0.5)

    norm, world, valid = [], [], []
    empty = np.full((33, 5), np.nan, dtype=np.float32)
    rng = np.random.default_rng(a.seed)
    start = time.time()
    with vision.PoseLandmarker.create_from_options(opts) as landmarker:
        i = 0
        while True:
            ok, bgr = cap.read()
            if not ok:
                break
            rgb = cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)
            if a.noise > 0:
                hit = rng.random(rgb.shape) < a.noise
                step = np.where(rng.random(rgb.shape) < 0.5, -1, 1)
                rgb = np.clip(rgb.astype(np.int16) + hit * step, 0, 255).astype(np.uint8)
            res = landmarker.detect_for_video(mp.Image(image_format=mp.ImageFormat.SRGB, data=rgb),
                                              int(round(i * 1000.0 / fps)))
            if res.pose_landmarks:
                norm.append(np.array([[p.x, p.y, p.z, p.visibility, p.presence] for p in res.pose_landmarks[0]], dtype=np.float32))
                world.append(np.array([[p.x, p.y, p.z, p.visibility, p.presence] for p in res.pose_world_landmarks[0]], dtype=np.float32))
                valid.append(True)
            else:
                norm.append(empty); world.append(empty); valid.append(False)
            i += 1
    cap.release()
    n = len(valid)
    if n == 0:
        sys.exit("no frames decoded")
    pts = container_pts(a.video)
    pts_arr = np.array(pts, dtype=np.float64) if len(pts) == n else np.full(n, np.nan)
    sha = hashlib.sha256(open(a.model, "rb").read()).hexdigest()
    meta = dict(source=a.video.split("/")[-1], frames=n, fps=fps, width=width, height=height,
                model_sha256=sha, mediapipe=mp.__version__, pts_available=len(pts) == n)
    np.savez_compressed(a.out, norm=np.stack(norm), world=np.stack(world), valid=np.array(valid),
                        t=np.arange(n) / fps, pts=pts_arr, meta=json.dumps(meta))
    took = time.time() - start
    print(json.dumps(dict(meta, poses=int(np.sum(valid)), seconds=round(took, 1), frames_per_second=round(n / took, 1))))


if __name__ == "__main__":
    main()
