#!/bin/bash
# How the unattended recording on the QNX image is doing: are the programs running, the last
# heartbeat of gait-capture, status of gait-analyse and gait-resmgr (/dev/gait), disk use, segments on the image, and the
# latest log lines that are not heartbeats.
# Usage: tools/qnx_status.sh [LINES]     (LINES of each log, default 5)
# Needs: the VM running and the SDP environment loaded. Prints no camera address: the programs
# never log one.
set -u
lines=${1:-5}
root=$(cd "$(dirname "$0")/.." && pwd)
ip=$("$root/tools/qnx_vm.sh" ip < /dev/null)
[ -n "$ip" ] || { echo "QNX image is not running, or the SDP environment is not loaded (source ~/qnx800/qnxsdp-env.sh)"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
ssh -n "${ssh_opts[@]}" "root@$ip" "L=$lines"'
D=/data/gait; S=$D/segments
echo "== QNX time $(date -u "+%Y-%m-%d %H:%M:%S") UTC, up: $(uptime 2>/dev/null || echo ?)"
if [ -x /data/gait-run.sh ]; then /data/gait-run.sh status; else echo "gait-run.sh is not installed (tools/qnx_deploy.sh)"; fi
echo "== disk"
df -h /data | tail -1
echo "== segments on the image"
mkv=0; done_=0; waiting=0; kept=0; failed=0
for f in $S/seg_*.mkv; do [ -f "$f" ] && mkv=$((mkv + 1)); done
for f in $S/seg_*.json; do
    [ -f "$f" ] || continue
    done_=$((done_ + 1))
    grep -q "\"error\"" "$f" && failed=$((failed + 1))
    [ -f "${f%.json}.mkv" ] && kept=$((kept + 1))
done
waiting=$((mkv - kept))
passing=0
for f in $S/seg_*.json; do [ -f "$f" ] && grep -q "\"crossingsPassing\":[1-9]" "$f" && passing=$((passing + 1)); done
echo "analysed $done_ ($passing with a crossing that passes the gate, $failed not analysable), video kept $kept, waiting for analysis $waiting; $(du -sh $S 2>/dev/null | cut -f1) in $S"
for log in capture analyse resmgr dashboard run; do
    [ -f $D/$log.log ] || continue
    echo "== $log.log (last $L lines without heartbeats)"
    grep -v "heartbeat:" $D/$log.log | grep -v "Created TensorFlow Lite" | tail -n $L
done'
