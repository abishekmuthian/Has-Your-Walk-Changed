#!/bin/bash
# Cut the QNX image off from its cameras for a while, to test gait-capture's reconnect handling.
# Usage: tools/qnx_cut_camera.sh drop|refuse SECONDS
#   drop    packets from TCP port 554 (RTSP) vanish: the stream stalls silently and new connection
#           attempts hang until they time out, like Wi-Fi going away. (Blocking the outgoing
#           packets as well would not do: QNX then fails connect() at once with EACCES.)
#   refuse  new connection attempts fail at once (pf's "block return out"; QNX reports EACCES, not
#           a reset from the camera), like a camera that is down; the open stream stalls as in drop
#
# Times printed are the image's clock, to match gait-capture's log.
#
# Uses pf in the image's io-sock. The rules name only the port, never a camera address, so SSH
# and everything else keep working. The undo is started on the image before pf is switched on
# (sleep SECONDS, then pfctl -d and flush the rules), so the block lifts even if this script or
# its SSH session dies. On exit the script switches pf off itself as well and reports pf's state.
# Assumes pf is not used for anything else on the image (it refuses to run if pf is already on).
# Needs: the VM running (tools/qnx_vm.sh start) and the SDP environment (for tools/qnx_vm.sh ip).
set -u
usage() { echo "usage: qnx_cut_camera.sh drop|refuse SECONDS"; exit 1; }
mode=${1:-}; secs=${2:-}
case "$mode" in
drop)   rules=$'block drop in quick proto tcp from any port 554\n' ;;
refuse) rules=$'block return out quick proto tcp to any port 554\nblock drop in quick proto tcp from any port 554\n' ;;
*)      usage ;;
esac
nrules=$(printf '%s' "$rules" | grep -c .)
[[ "$secs" =~ ^[0-9]+$ ]] && [ "$secs" -ge 1 ] && [ "$secs" -le 3600 ] || usage
root=$(cd "$(dirname "$0")/.." && pwd)
ip=$("$root/tools/qnx_vm.sh" ip < /dev/null)
[ -n "$ip" ] || { echo "QNX image is not running. Run: tools/qnx_vm.sh start"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
now() { ssh -n "${ssh_opts[@]}" "root@$ip" 'date -u +%H:%M:%S'; }

pf_off() {
    ssh -n "${ssh_opts[@]}" "root@$ip" 'pfctl -d >/dev/null 2>&1; pfctl -F rules >/dev/null 2>&1; pfctl -s info | head -1'
}

# Load the rules (pf still off), start the undo, then switch pf on.
printf '%s' "$rules" |
    ssh "${ssh_opts[@]}" "root@$ip" "
        pfctl -s info | grep -q 'Status: Enabled' && { echo 'pf is already enabled on the image; not touching it'; exit 3; }
        # The image has no /etc/pf.os (OS fingerprints): pfctl warns and exits 1 but loads the
        # rules all the same, so check that they are there instead of trusting the exit status.
        pfctl -f - 2>&1 | grep -v '/etc/pf.os'
        [ \$(pfctl -s rules 2>/dev/null | grep -cE 'port = (rtsp|554)') = $nrules ] || { echo 'rules not loaded'; pfctl -F rules; exit 4; }
        nohup sh -c 'sleep $secs; pfctl -d; pfctl -F rules' </dev/null >/dev/null 2>&1 &
        pfctl -e 2>&1 || { pfctl -F rules; exit 5; }
        pfctl -s rules
        echo \"\$(date -u +%H:%M:%S) port 554 blocked ($mode) for $secs s\"" || { rc=$?; echo "$(now) could not start the cut (exit $rc)"; [ "$rc" = 3 ] || pf_off; exit 1; }
trap 'echo; echo "$(now) interrupted: switching pf off now"; pf_off; exit 1' INT TERM
sleep "$secs"
sleep 2  # give the undo on the image a moment
trap - INT TERM
state=$(pf_off)
echo "$(now) cut over; pf: $state"
[[ "$state" == *Disabled* ]] || { echo "pf is NOT off; run on the image: pfctl -d; pfctl -F rules"; exit 1; }
