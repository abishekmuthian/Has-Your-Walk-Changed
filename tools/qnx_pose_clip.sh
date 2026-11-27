#!/bin/bash
# Run the pose pipeline and the gait analysis over a recorded clip on the QNX image, and
# bring the results back to the host.
# Usage: tools/qnx_pose_clip.sh VIDEO OUT_PREFIX [--host-frames] [pose_clip options, e.g. --fps 30 --no-smoothing]
#   Writes OUT_PREFIX.poseclip (landmarks of every frame, from tests/pose_clip) and
#   OUT_PREFIX.gait.json (tests/gait_report on those landmarks). Both programs run on QNX.
#   Default: the clip is copied to the image and decoded there with our FFmpeg build.
#   --host-frames: the clip is decoded on the host with OpenCV instead (the decoder behind the
#   reference landmarks) and the frames are piped to QNX as raw RGB, so that the landmarks
#   can be compared with MediaPipe's without the decoder in the comparison. Needs uv.
#   FRAME_OPTIONS="--noise 0.00001 --seed 2" in the environment is passed to
#   `check_pose_clip.py frames` (sensitivity test: invisible changes to the input).
# Needs: the VM running (tools/qnx_vm.sh start), the models in /data/pose on the image, and
#        pose_clip and gait_report built (cmake --build --preset qnx-x86_64).
# Clips and landmarks show a home: write OUT_PREFIX outside the repository and synced folders.
set -u
video=${1:?usage: qnx_pose_clip.sh VIDEO OUT_PREFIX [--host-frames] [pose_clip options]}
out=${2:?usage: qnx_pose_clip.sh VIDEO OUT_PREFIX [--host-frames] [pose_clip options]}
shift 2
host_frames=0
if [ "${1:-}" = "--host-frames" ]; then host_frames=1; shift; fi
root=$(cd "$(dirname "$0")/.." && pwd)
bin=$root/build/qnx-x86_64/bin
[ -f "$video" ] || { echo "no such file: $video"; exit 1; }
[ -f "$bin/pose_clip" ] && [ -f "$bin/gait_report" ] || { echo "pose_clip or gait_report is not built in $bin"; exit 1; }
ip=$("$root/tools/qnx_vm.sh" ip < /dev/null)
[ -n "$ip" ] || { echo "QNX image is not running. Run: tools/qnx_vm.sh start"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
models=(/data/pose/pose_detector.tflite /data/pose/pose_landmarks_detector.tflite)
name=$(basename "$video")
cases=/data/clips/${name%.*}.gaitcase

ssh -n "${ssh_opts[@]}" "root@$ip" 'mkdir -p /data/clips' || exit 1
if [ "$host_frames" = 1 ]; then
    check=(uv run -q --python 3.12 --with opencv-python-headless --with numpy "$root/prototype/check_pose_clip.py")
    read -r size fps < <("${check[@]}" info "$video") || exit 1
    # shellcheck disable=SC2086
    "${check[@]}" frames "$video" ${FRAME_OPTIONS:-} |
        "$root/tools/qnx_run.sh" "$bin/pose_clip" "${models[@]}" - - --raw "$size" --fps "$fps" --gait-case "$cases" "$@" > "$out.poseclip"
    rc=${PIPESTATUS[1]}
else
    scp -q "${ssh_opts[@]}" "$video" "root@$ip:/data/clips/$name" < /dev/null || exit 1
    "$root/tools/qnx_run.sh" "$bin/pose_clip" "${models[@]}" "/data/clips/$name" - --gait-case "$cases" "$@" < /dev/null > "$out.poseclip"
    rc=$?
fi
[ "$rc" = 0 ] || { echo "pose_clip failed on QNX (exit $rc)"; exit 1; }
"$root/tools/qnx_run.sh" "$bin/gait_report" "$cases" < /dev/null > "$out.gait.json" || { echo "gait_report failed on QNX"; exit 1; }
echo "saved $out.poseclip and $out.gait.json"
