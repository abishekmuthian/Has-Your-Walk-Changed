#!/bin/bash
# Install gait-resmgr, gait-capture, gait-analyse, gait-dashboard and the start script on the running QNX image,
# and (re)start them under the start script's loops.
# Usage: tools/qnx_deploy.sh [--no-start]
#   Copies build/qnx-x86_64/bin/gait-resmgr, gait-capture, gait-analyse, gait-dashboard and apps/gait-run.sh to /data,
#   stopping the programs first if they run (gait-capture finishes its open segment), then runs
#   `/data/gait-run.sh start` unless --no-start is given. A gait-capture started by hand
#   (outside the loops) is stopped too.
# Needs: the VM running (tools/qnx_vm.sh start), the SDP environment loaded, the programs built
# (cmake --build --preset qnx-x86_64), the models in /data/pose and, for a live camera,
# /data/gait/camera.conf (tools/qnx_set_camera.sh CAM2).
set -u
start=1
[ "${1:-}" = "--no-start" ] && start=0
root=$(cd "$(dirname "$0")/.." && pwd)
bin=$root/build/qnx-x86_64/bin
for f in "$bin/gait-resmgr" "$bin/gait-capture" "$bin/gait-analyse" "$bin/gait-dashboard" "$root/apps/gait-run.sh"; do
    [ -f "$f" ] || { echo "missing: $f"; exit 1; }
done
ip=$("$root/tools/qnx_vm.sh" ip < /dev/null)
[ -n "$ip" ] || { echo "QNX image is not running, or the SDP environment is not loaded (source ~/qnx800/qnxsdp-env.sh)"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
on_qnx() { ssh -n "${ssh_opts[@]}" "root@$ip" "$@"; }

on_qnx 'for m in pose_detector pose_landmarks_detector; do [ -f /data/pose/$m.tflite ] || echo "warning: /data/pose/$m.tflite is missing"; done
        [ -f /data/gait/camera.conf ] || echo "note: no /data/gait/camera.conf; gait-capture needs it unless run.conf sets --replay"'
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
scp -q "${ssh_opts[@]}" "$root/apps/gait-run.sh" "root@$ip:/data/gait-run.sh.new" < /dev/null || { echo "copy failed"; exit 1; }
on_qnx 'chmod 755 /data/gait-run.sh.new && mv -f /data/gait-resmgr.new /data/gait-resmgr && mv -f /data/gait-capture.new /data/gait-capture && mv -f /data/gait-analyse.new /data/gait-analyse &&
        mv -f /data/gait-dashboard.new /data/gait-dashboard &&
        mv -f /data/gait-run.sh.new /data/gait-run.sh' || exit 1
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
[ "$start" = 1 ] && on_qnx '/data/gait-run.sh start'
exit 0
