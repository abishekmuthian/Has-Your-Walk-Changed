#!/bin/bash
# Decode live camera video on the QNX image: QNX itself connects to the camera over RTSP,
# decodes H.264 with our FFmpeg build, and the last frame comes back to the host as a PPM.
# Usage: tools/qnx_grab_frame.sh CAM1|CAM2 output.ppm [rtsp_frame options, e.g. --frames 250 --quiet]
# Needs: the VM running (tools/qnx_vm.sh start) and rtsp_frame built (tools/build_ffmpeg_qnx.sh,
#        then cmake --build --preset qnx-x86_64).
# Reads <CAM>_RTSP_URL from .env in the project root. The address goes to the program on its
# standard input, so it is not on a command line and not stored on the image; credentials are
# masked in all output. The picture shows the inside of a home: write it outside the
# repository and synced folders.
set -u
cam=${1:?usage: qnx_grab_frame.sh CAM1|CAM2 output.ppm [rtsp_frame options]}
out=${2:?usage: qnx_grab_frame.sh CAM1|CAM2 output.ppm [rtsp_frame options]}
shift 2
root=$(cd "$(dirname "$0")/.." && pwd)
prog=$root/build/qnx-x86_64/bin/rtsp_frame
[ -f "$prog" ] || { echo "rtsp_frame is not built: $prog"; exit 1; }
set -a; . "$root/.env"; set +a
url_var=${cam}_RTSP_URL; url=${!url_var:-}
if [ -z "$url" ] || [[ "$url" == *USERNAME:PASSWORD* ]]; then
    echo "$url_var is not set in .env (still the placeholder)"; exit 1
fi
ip=$("$root/tools/qnx_vm.sh" ip)
[ -n "$ip" ] || { echo "QNX image is not running. Run: tools/qnx_vm.sh start"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
mask() { sed -E 's#//[^/@ ]*@#//***:***@#g'; }

# copy under another name, then rename: QNX refuses to overwrite a program file for a second
# or so after the program has exited ("Resource busy")
scp -q "${ssh_opts[@]}" "$prog" "root@$ip:/data/rtsp_frame.new" || exit 1
ssh "${ssh_opts[@]}" "root@$ip" 'mv -f /data/rtsp_frame.new /data/rtsp_frame' || exit 1
printf -v args ' %q' "$@"
[ $# -gt 0 ] || args=
printf '%s\n' "$url" | ssh "${ssh_opts[@]}" "root@$ip" "/data/rtsp_frame - /data/live_frame.ppm$args" 2>&1 | mask
rc=${PIPESTATUS[1]}
[ "$rc" = 0 ] || { echo "failed on QNX (exit $rc)"; exit 1; }
scp -q "${ssh_opts[@]}" "root@$ip:/data/live_frame.ppm" "$out" || exit 1
ssh "${ssh_opts[@]}" "root@$ip" 'rm -f /data/live_frame.ppm'
echo "saved $out"
