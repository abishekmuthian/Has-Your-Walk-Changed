#!/bin/bash
# Save one still frame from a camera's RTSP stream, to check the framing.
# Usage: tools/grab_frame.sh CAM1|CAM2 output.jpg
# Reads <CAM>_RTSP_URL from .env in the project root; credentials are masked in all output.
# The picture shows the inside of a home: write it outside the repository and synced folders.
set -u
cam=${1:?usage: grab_frame.sh CAM1|CAM2 output.jpg}
out=${2:?usage: grab_frame.sh CAM1|CAM2 output.jpg}
root=$(cd "$(dirname "$0")/.." && pwd)
set -a; . "$root/.env"; set +a
url_var=${cam}_RTSP_URL; url=${!url_var:-}
if [ -z "$url" ] || [[ "$url" == *USERNAME:PASSWORD* ]]; then
    echo "$url_var is not set in .env (still the placeholder)"; exit 1
fi
timeout 40 ffmpeg -hide_banner -loglevel error -y -rtsp_transport tcp -timeout 10000000 \
    -i "$url" -an -frames:v 1 -q:v 3 "$out" 2>&1 | sed -E 's#//[^/@ ]*@#//***:***@#g'
rc=${PIPESTATUS[0]}
[ "$rc" = 0 ] && [ -s "$out" ] && echo "saved $out" || { echo "failed (ffmpeg exit $rc)"; exit 1; }
