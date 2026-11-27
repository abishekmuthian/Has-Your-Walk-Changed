#!/usr/bin/env python3
"""Host-side helper for tests/pose_still (step 5): export one video frame as a PPM for the
QNX program, and check what the QNX program computed.

  export   VIDEO INDEX OUT.ppm
           Decode frame INDEX with OpenCV (the decoder used for testdata/landmarks/*.npz)
           and write it as binary PPM.
  compare  DUMP_DIR --detector pose_detector.tflite --landmarks pose_landmarks_detector.tflite
                    [--ref LANDMARKS.npz --frame INDEX] [--image FRAME.ppm --task MODEL.task]
           DUMP_DIR holds the tensors written by `pose_still --dump`. The same input tensors
           are run through the same model files with LiteRT (TFLite) on this host, and the
           outputs are compared: that tests the QNX build of TFLite, nothing else. With --ref,
           the final landmarks are also compared with host MediaPipe's video-mode result
           for that frame (which tracks from the previous frame, so some difference is
           expected). With --image and --task, MediaPipe is run on the same PPM in
           single-image mode: that is the like-for-like test of our code around the models.

Run with:
  uv run --python 3.12 --with opencv-python-headless --with numpy prototype/still_frame_check.py export ...
  uv run --python 3.12 --with ai-edge-litert --with numpy [--with mediapipe] prototype/still_frame_check.py compare ...
"""
import argparse, json, sys
import numpy as np


def export(a):
    import cv2
    cap = cv2.VideoCapture(a.video)
    if not cap.isOpened():
        sys.exit(f"cannot open {a.video}")
    bgr = None
    for _ in range(a.index + 1):  # decode in order: seeking is not frame-exact in every container
        ok, bgr = cap.read()
        if not ok:
            sys.exit(f"video ended before frame {a.index}")
    rgb = cv2.cvtColor(bgr, cv2.COLOR_BGR2RGB)
    h, w = rgb.shape[:2]
    with open(a.out, "wb") as f:
        f.write(f"P6\n{w} {h}\n255\n".encode())
        f.write(rgb.tobytes())
    print(f"frame {a.index} of {a.video.split('/')[-1]}: {w}x{h} -> {a.out}")


def run_model(path, tensor):
    from ai_edge_litert.interpreter import Interpreter
    it = Interpreter(model_path=path)
    it.allocate_tensors()
    it.set_tensor(it.get_input_details()[0]["index"], tensor)
    it.invoke()
    return {int(np.prod(d["shape"])): it.get_tensor(d["index"]).ravel() for d in it.get_output_details()}


def report(name, qnx, host):
    diff = np.abs(qnx - host)
    print(f"  {name:<28} {qnx.size:>6} values, range {host.min():9.3f} .. {host.max():9.3f}, "
          f"largest difference {diff.max():.2e}, mean {diff.mean():.2e}")
    return float(diff.max())


def compare(a):
    load = lambda n: np.fromfile(f"{a.dump}/{n}", dtype=np.float32)
    print("QNX TFLite against host LiteRT, same model files, same input tensors:")
    host = run_model(a.detector, load("det_input.f32").reshape(1, 224, 224, 3))
    worst = [report("detector boxes", load("det_boxes.f32"), host[2254 * 12]),
             report("detector scores", load("det_scores.f32"), host[2254])]
    host = run_model(a.landmarks, load("lmk_input.f32").reshape(1, 256, 256, 3))
    worst += [report("landmarks (39 x 5, crop px)", load("lmk_landmarks.f32"), host[195]),
              report("pose presence", load("lmk_presence.f32"), host[1]),
              report("world landmarks (39 x 3, m)", load("lmk_world.f32"), host[117])]
    print(f"  largest difference overall: {max(worst):.2e}")

    ours = load("landmarks_norm.f32").reshape(33, 5)
    if a.ref:
        d = np.load(a.ref, allow_pickle=True)
        meta = json.loads(str(d["meta"]))
        if not d["valid"][a.frame]:
            sys.exit(f"reference has no pose at frame {a.frame}")
        landmark_report(ours, d["norm"][a.frame], meta["width"], meta["height"],
                        f"MediaPipe {meta['mediapipe']} video mode (tracking), frame {a.frame} of {meta['source']}")
    if a.image:
        import mediapipe as mp
        from mediapipe.tasks import python as mp_python
        from mediapipe.tasks.python import vision
        with open(a.image, "rb") as f:
            assert f.readline().strip() == b"P6"
            w, h = map(int, f.readline().split()); f.readline()
            rgb = np.frombuffer(f.read(), dtype=np.uint8).reshape(h, w, 3).copy()
        opts = vision.PoseLandmarkerOptions(base_options=mp_python.BaseOptions(model_asset_path=a.task),
                                            running_mode=vision.RunningMode.IMAGE, num_poses=1)
        with vision.PoseLandmarker.create_from_options(opts) as landmarker:
            res = landmarker.detect(mp.Image(image_format=mp.ImageFormat.SRGB, data=rgb))
        if not res.pose_landmarks:
            sys.exit("MediaPipe found no pose in the image")
        ref = np.array([[p.x, p.y, p.z, p.visibility, p.presence] for p in res.pose_landmarks[0]], dtype=np.float32)
        landmark_report(ours, ref, w, h, f"MediaPipe {mp.__version__} single-image mode, {a.image.split('/')[-1]}")


def landmark_report(ours, ref, w, h, title):
    dist = np.hypot((ours[:, 0] - ref[:, 0]) * w, (ours[:, 1] - ref[:, 1]) * h)
    legs = list(range(23, 33))
    height_px = (np.nanmax(ref[:, 1]) - np.nanmin(ref[:, 1])) * h
    print(f"\nOur landmarks on QNX against {title} ({w}x{h}, person about {height_px:.0f} px tall):")
    print(f"  all 33 landmarks: median {np.median(dist):.1f} px, largest {dist.max():.1f} px (landmark {int(dist.argmax())})")
    print(f"  hips to feet (10): median {np.median(dist[legs]):.1f} px, largest {dist[legs].max():.1f} px")
    print(f"  largest difference in visibility {np.abs(ours[:, 3] - ref[:, 3]).max():.3f}, in z {np.abs(ours[:, 2] - ref[:, 2]).max():.3f}")
    for i, name in ((23, "left hip"), (24, "right hip"), (27, "left ankle"), (28, "right ankle"),
                    (29, "left heel"), (30, "right heel"), (31, "left toe"), (32, "right toe")):
        print(f"    {name:<12} ours ({ours[i,0]*w:7.1f}, {ours[i,1]*h:7.1f})  MediaPipe ({ref[i,0]*w:7.1f}, {ref[i,1]*h:7.1f})  off by {dist[i]:5.1f} px")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    e = sub.add_parser("export"); e.add_argument("video"); e.add_argument("index", type=int); e.add_argument("out")
    c = sub.add_parser("compare"); c.add_argument("dump")
    c.add_argument("--detector", required=True); c.add_argument("--landmarks", required=True)
    c.add_argument("--ref"); c.add_argument("--frame", type=int, default=0)
    c.add_argument("--image"); c.add_argument("--task")
    a = ap.parse_args()
    export(a) if a.cmd == "export" else compare(a)


if __name__ == "__main__":
    main()
