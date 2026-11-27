#!/bin/bash
# Give gait-capture on the QNX image the address of a camera.
# Usage: tools/qnx_set_camera.sh CAM1|CAM2
#
# Reads <CAM>_RTSP_URL from .env in the project root (any RTSP camera with H.264 works) and
# writes it to /data/gait/camera.conf on the image: owned by root, mode 600, the only place
# on the image that holds the address. The address travels on ssh's standard input, so it is
# never on a command line on either side, and it is never printed.
# The file is not part of the image build: rebuilding the image removes it; run this again.
# Needs: the VM running (tools/qnx_vm.sh start).
set -u
cam=${1:?usage: qnx_set_camera.sh CAM1|CAM2}
root=$(cd "$(dirname "$0")/.." && pwd)
[ -f "$root/.env" ] || { echo "no .env in $root (template: .env.example)"; exit 1; }
set -a; . "$root/.env"; set +a
url_var=${cam}_RTSP_URL; url=${!url_var:-}
if [ -z "$url" ] || [[ "$url" == *USERNAME:PASSWORD* ]]; then
    echo "$url_var is not set in .env (still the placeholder)"; exit 1
fi
[[ "$url" == rtsp://* ]] || { echo "$url_var must start with rtsp://"; exit 1; }
ip=$("$root/tools/qnx_vm.sh" ip < /dev/null)
[ -n "$ip" ] || { echo "QNX image is not running. Run: tools/qnx_vm.sh start"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
printf '%s\n' "$url" | ssh "${ssh_opts[@]}" "root@$ip" \
    'umask 077 && mkdir -p /data/gait &&
     if [ -e /dev/slm ] && slmctl listall 2> /dev/null | grep -q "^gait-resmgr "; then slm=1; else slm=0; chmod 700 /data/gait; fi &&
     cat > /data/gait/camera.conf.new && chmod 600 /data/gait/camera.conf.new &&
     mv -f /data/gait/camera.conf.new /data/gait/camera.conf &&
     if [ $slm = 1 ]; then /data/gait-setup.sh; fi && ls -l /data/gait/camera.conf' |
    sed -E 's#//[^/@ ]*@#//***:***@#g' || { echo "could not write the camera file"; exit 1; }
echo "camera $cam set for gait-capture"
