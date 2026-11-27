#!/bin/bash
# Download the two pose models (MediaPipe Pose Landmarker, heavy, float16; Apache 2.0) and check them.
# Usage: tools/fetch_pose_models.sh [DEST]        (default models/pose in the repository, git-ignored)
# Makes pose_detector.tflite and pose_landmarks_detector.tflite. They come out of MediaPipe's
# pose_landmarker_heavy.task, which is a zip archive; version 1 is pinned (the same file as
# "latest" on Nov 27, 2026) so that the checksums below stay valid. An existing download is checked
# again and reused. Install them on a running image with tools/qnx_deploy.sh.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
dest=${1:-$root/models/pose}
url=https://storage.googleapis.com/mediapipe-models/pose_landmarker/pose_landmarker_heavy/float16/1/pose_landmarker_heavy.task
mkdir -p "$dest"; cd "$dest"
[ -f pose_landmarker_heavy.task ] || curl -fSL -o pose_landmarker_heavy.task.part "$url"
[ -f pose_landmarker_heavy.task.part ] && mv -f pose_landmarker_heavy.task.part pose_landmarker_heavy.task
echo "64437af838a65d18e5ba7a0d39b465540069bc8aae8308de3e318aad31fcbc7b  pose_landmarker_heavy.task" | sha256sum -c -
python3 -I -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(".")' pose_landmarker_heavy.task
sha256sum -c - <<'EOF'
04f5a96483f8ce5913f8730ad2aa0c4c999c80a4b75653bc0e4712de18e104b2  pose_detector.tflite
a0fe0e6cbaeb36b6075fe520cfca38b0e212b258b6c4c6caf407c7ef5e3ff55c  pose_landmarks_detector.tflite
EOF
ls -l "$dest"/*.tflite
