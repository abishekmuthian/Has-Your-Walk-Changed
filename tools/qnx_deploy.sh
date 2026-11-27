#!/bin/bash
# Install gait-resmgr, gait-capture, gait-analyse, gait-dashboard and the start script on the running QNX image,
# and (re)start them (under slm on an image built by tools/qnx_vm.sh build, else under the start script's loops).
# Usage: tools/qnx_deploy.sh [--no-start]
#   Copies build/qnx-x86_64/bin/gait-resmgr, gait-capture, gait-analyse, gait-dashboard, apps/gait-run.sh and
#   qnx-image/gait-launch.sh and gait-setup.sh to /data (under slm, gait-setup.sh then sets the owners again),
#   stopping the programs first if they run (gait-capture finishes its open segment), then runs
#   `/data/gait-run.sh start` unless --no-start is given. A gait-capture started by hand
#   (outside the loops) is stopped too. Also copies the pose models from models/pose
#   (tools/fetch_pose_models.sh) and the face models, each only when it differs from the image's.
# Needs: the VM running (tools/qnx_vm.sh start), the SDP environment loaded, the programs built
# (cmake --build --preset qnx-x86_64), the pose models and, for a live camera,
# /data/gait/camera.conf (tools/qnx_set_camera.sh CAM2).
set -u
start=1
[ "${1:-}" = "--no-start" ] && start=0
root=$(cd "$(dirname "$0")/.." && pwd)
bin=$root/build/qnx-x86_64/bin
for f in "$bin/gait-resmgr" "$bin/gait-capture" "$bin/gait-analyse" "$bin/gait-dashboard" "$root/apps/gait-run.sh" \
         "$root/qnx-image/gait-launch.sh" "$root/qnx-image/gait-setup.sh"; do
    [ -f "$f" ] || { echo "missing: $f"; exit 1; }
done
ip=$("$root/tools/qnx_vm.sh" ip < /dev/null)
[ -n "$ip" ] || { echo "QNX image is not running, or the SDP environment is not loaded (source ~/qnx800/qnxsdp-env.sh)"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
on_qnx() { ssh -n "${ssh_opts[@]}" "root@$ip" "$@"; }

on_qnx '[ -f /data/gait/camera.conf ] || echo "note: no /data/gait/camera.conf; gait-capture needs it unless run.conf sets --replay"'
# Stop whatever runs: the loops if present, else programs started by hand.
on_qnx 'if [ -f /data/gait-run.sh ]; then /data/gait-run.sh stop; fi
        for p in gait-capture gait-analyse gait-dashboard gait-resmgr; do
            if [ "$(pidin -P $p 2>/dev/null | wc -l)" -gt 1 ]; then slay -s TERM $p; echo "stopped $p (started by hand)"; fi
        done
        n=0; while [ $n -lt 30 ] && [ "$(pidin -P gait-capture 2>/dev/null | wc -l)" -gt 1 ]; do sleep 1; n=$((n + 1)); done' || exit 1
# Copy under another name, then rename: QNX refuses to overwrite a program file for a second
# or so after the program exits ("Resource busy").
scp -q "${ssh_opts[@]}" "$bin/gait-resmgr" "root@$ip:/data/gait-resmgr.new" < /dev/null &&
scp -q "${ssh_opts[@]}" "$bin/gait-capture" "root@$ip:/data/gait-capture.new" < /dev/null &&
scp -q "${ssh_opts[@]}" "$bin/gait-analyse" "root@$ip:/data/gait-analyse.new" < /dev/null &&
scp -q "${ssh_opts[@]}" "$bin/gait-dashboard" "root@$ip:/data/gait-dashboard.new" < /dev/null &&
scp -q "${ssh_opts[@]}" "$root/apps/gait-run.sh" "root@$ip:/data/gait-run.sh.new" < /dev/null &&
scp -q "${ssh_opts[@]}" "$root/qnx-image/gait-launch.sh" "root@$ip:/data/gait-launch.sh.new" < /dev/null &&
scp -q "${ssh_opts[@]}" "$root/qnx-image/gait-setup.sh" "root@$ip:/data/gait-setup.sh.new" < /dev/null || { echo "copy failed"; exit 1; }
on_qnx 'chmod 755 /data/gait-run.sh.new && mv -f /data/gait-resmgr.new /data/gait-resmgr && mv -f /data/gait-capture.new /data/gait-capture && mv -f /data/gait-analyse.new /data/gait-analyse &&
        mv -f /data/gait-dashboard.new /data/gait-dashboard &&
        mv -f /data/gait-run.sh.new /data/gait-run.sh &&
        chmod 755 /data/gait-launch.sh.new /data/gait-setup.sh.new && mv -f /data/gait-launch.sh.new /data/gait-launch.sh &&
        mv -f /data/gait-setup.sh.new /data/gait-setup.sh' || exit 1
# Pose models (tools/fetch_pose_models.sh): copied when they differ from the image's.
pose=$root/models/pose
if [ -f "$pose/pose_detector.tflite" ] && [ -f "$pose/pose_landmarks_detector.tflite" ]; then
    on_qnx 'mkdir -p /data/pose'
    for m in pose_detector pose_landmarks_detector; do
        here=$(cksum < "$pose/$m.tflite" | awk '{print $1, $2}')
        there=$(on_qnx "[ -f /data/pose/$m.tflite ] && cksum < /data/pose/$m.tflite; exit 0" | awk '{print $1, $2}')
        [ "$here" = "$there" ] && continue
        { scp -q "${ssh_opts[@]}" "$pose/$m.tflite" "root@$ip:/data/pose/$m.new" < /dev/null && on_qnx "mv -f /data/pose/$m.new /data/pose/$m.tflite"; } || { echo "copying $m failed"; exit 1; }
        echo "installed /data/pose/$m.tflite"
    done
else
    echo "note: no pose models in $pose (tools/fetch_pose_models.sh)"
fi
# Face models (tools/fetch_face_models.sh): optional; without them gait-analyse tells nobody apart.
faces=${QNX_WORKSPACE:-$HOME/qnx_workspace}/face_models
if [ -f "$faces/face_detector.tflite" ] && [ -f "$faces/face_recogniser.tflite" ]; then
    on_qnx 'mkdir -p /data/face'
    for m in face_detector face_recogniser; do
        here=$(cksum < "$faces/$m.tflite" | awk '{print $1, $2}')
        there=$(on_qnx "[ -f /data/face/$m.tflite ] && cksum < /data/face/$m.tflite; exit 0" | awk '{print $1, $2}')
        [ "$here" = "$there" ] && continue
        { scp -q "${ssh_opts[@]}" "$faces/$m.tflite" "root@$ip:/data/face/$m.new" < /dev/null && on_qnx "mv -f /data/face/$m.new /data/face/$m.tflite"; } || { echo "copying $m failed"; exit 1; }
        echo "installed /data/face/$m.tflite"
    done
else
    echo "note: no face models in $faces (tools/fetch_face_models.sh); people are not told apart"
fi
echo "installed gait-resmgr, gait-capture, gait-analyse, gait-dashboard and gait-run.sh in /data"
on_qnx '[ -f /data/gait/dashboard.pass ] || echo "note: the dashboard is closed until you choose: tools/qnx_set_dashboard_password.sh [--none]"; exit 0'
# Under slm the programs run as their own users: put the owners right (new files arrive as root).
on_qnx 'if [ -e /dev/slm ] && slmctl listall 2> /dev/null | grep -q "^gait-resmgr "; then /data/gait-setup.sh; fi'
[ "$start" = 1 ] && on_qnx '/data/gait-run.sh start'
exit 0
