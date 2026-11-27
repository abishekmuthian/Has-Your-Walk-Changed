#!/bin/bash
# Probe one camera's RTSP stream on the host: reachability, codec, resolution, frame rate.
# Usage: tools/probe_camera.sh CAM1|CAM2
# Reads <CAM>_RTSP_URL from .env in the project root. Credentials are never printed:
# all output is passed through a filter that masks the user:password part of any URL.
set -u
cam=${1:?usage: probe_camera.sh CAM1|CAM2}
root=$(cd "$(dirname "$0")/.." && pwd)
set -a; . "$root/.env"; set +a
url_var=${cam}_RTSP_URL; name_var=${cam}_NAME
url=${!url_var:-}; name=${!name_var:-$cam}

mask() { sed -E 's#//[^/@ ]*@#//***:***@#g'; }

if [ -z "$url" ] || [[ "$url" == *USERNAME:PASSWORD* ]]; then
    echo "$url_var is not set in .env (still the placeholder)"; exit 1
fi

hostport=$(sed -E 's#^rtsp://([^@/]*@)?([^/]*).*#\2#' <<<"$url")
host=${hostport%%:*}; port=554; [[ "$hostport" == *:* ]] && port=${hostport##*:}
path=$(sed -E 's#^rtsp://[^/]*##' <<<"$url")
echo "camera: $name   host: $host   port: $port   path: $path"

echo "--- ping"
ping -c 2 -W 2 "$host" 2>&1 | tail -2
echo "--- tcp port $port"
if timeout 5 bash -c "exec 3<>/dev/tcp/$host/$port" 2>/dev/null; then echo open; else echo "closed or unreachable"; fi

echo "--- ffprobe (RTSP over TCP)"
timeout 40 ffprobe -hide_banner -v error -rtsp_transport tcp -timeout 10000000 \
    -show_entries stream=index,codec_type,codec_name,profile,level,width,height,pix_fmt,r_frame_rate,avg_frame_rate,sample_rate,channels \
    -of default=noprint_wrappers=1 "$url" 2>&1 | mask
echo "ffprobe exit: ${PIPESTATUS[0]}"

echo "--- measured over 10 s of video packets"
timeout 60 ffprobe -hide_banner -v error -rtsp_transport tcp -timeout 10000000 -select_streams v:0 \
    -show_entries packet=pts_time,size,flags -of csv=p=0 -read_intervals "%+10" "$url" 2>/dev/null |
awk -F, '$1 ~ /^-?[0-9.]+$/ { n++; t[n] = $1; bytes += $2; if ($3 ~ /K/) { k++; if (lastk) kgap = n - lastk; lastk = n } }
         END { if (n < 3) { print "no packets read"; exit 1 }
               for (i = 2; i <= n; i++) g[i - 1] = t[i] - t[i - 1]
               m = asort(g); med = g[int((m + 1) / 2)]
               for (i = 1; i <= m; i++) if (g[i] < med * 0.5 || g[i] > med * 1.5) odd++
               printf "packets: %d   median frame gap: %.1f ms   frame rate from median gap: %.2f fps\n", n, med * 1000, 1 / med
               printf "gaps outside +/-50%% of median: %d of %d   smallest/largest gap: %.1f / %.1f ms\n", odd, m, g[1] * 1000, g[m] * 1000
               printf "keyframes: %d   frames between keyframes: %d   bitrate: %.0f kbit/s\n", k, kgap, bytes * 8 / (n * med) / 1000 }'
