#!/bin/bash
# Record a clip from a camera's RTSP stream without re-encoding (video only).
# Usage: tools/record_clip.sh CAM1|CAM2 seconds output.mkv
# Reads <CAM>_RTSP_URL from .env in the project root; credentials are masked in all output.
set -u
usage="usage: record_clip.sh CAM1|CAM2 seconds output.mkv"
cam=${1:?$usage}; secs=${2:?$usage}; out=${3:?$usage}
root=$(cd "$(dirname "$0")/.." && pwd)
set -a; . "$root/.env"; set +a
url_var=${cam}_RTSP_URL; url=${!url_var:-}
if [ -z "$url" ] || [[ "$url" == *USERNAME:PASSWORD* ]]; then
    echo "$url_var is not set in .env (still the placeholder)"; exit 1
fi
echo "$cam: recording ${secs}s from $(date +%H:%M:%S)"
timeout $((secs + 30)) ffmpeg -hide_banner -loglevel error -y -rtsp_transport tcp -timeout 10000000 \
    -i "$url" -map 0:v:0 -c copy -t "$secs" "$out" 2>&1 | sed -E 's#//[^/@ ]*@#//***:***@#g'
rc=${PIPESTATUS[0]}
[ "$rc" = 0 ] && [ -s "$out" ] && echo "$cam: saved $out" || { echo "$cam: failed (ffmpeg exit $rc)"; exit 1; }
