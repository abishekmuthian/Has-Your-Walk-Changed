#!/bin/bash
# Set the dashboard's password on the running QNX image (/data/gait/dashboard.pass, mode 600), or
# choose to have none.
# Usage: tools/qnx_set_dashboard_password.sh [--none]
#   --none  no password: the dashboard opens without asking, at the image's IP address only
#           (http://IMAGE:8080/, not a host name, which keeps other web sites out). Anyone who can
#           reach the image (normally only this host) then sees the faces and names. Running the
#           script again without --none turns the password back on.
#   Asks for the password twice (not shown) and hands it to `gait-dashboard --set-password` on the
#   image over SSH, on standard input: never on a command line, never in a file on the host. The
#   image keeps only a salted hash. Counts at once; gait-dashboard need not be restarted.
#   At least 8 characters. Log in at http://IMAGE:8080/ with any user name and this password
#   (IMAGE: tools/qnx_vm.sh ip).
# Needs: the VM running, the SDP environment loaded, gait-dashboard installed (tools/qnx_deploy.sh).
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
ip=$("$root/tools/qnx_vm.sh" ip < /dev/null)
[ -n "$ip" ] || { echo "QNX image is not running, or the SDP environment is not loaded (source ~/qnx800/qnxsdp-env.sh)"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
if [ "${1:-}" = "--none" ]; then
    ssh "${ssh_opts[@]}" -n "root@$ip" '/data/gait-dashboard --no-password /data/gait/dashboard.pass && { if [ -e /dev/slm ] && slmctl listall 2> /dev/null | grep -q "^gait-resmgr "; then /data/gait-setup.sh; fi; }' || exit 1
    echo "dashboard: http://$ip:8080/ (no password)"
    exit 0
fi
[ $# -eq 0 ] || { echo "usage: tools/qnx_set_dashboard_password.sh [--none]"; exit 2; }
[ -t 0 ] || { echo "run this in a terminal: it asks for the password"; exit 1; }
read -r -s -p "New dashboard password: " one; echo
read -r -s -p "Again: " two; echo
[ "$one" = "$two" ] || { echo "the two do not match; nothing changed"; exit 1; }
[ ${#one} -ge 8 ] || { echo "at least 8 characters, please; nothing changed"; exit 1; }
printf '%s\n' "$one" | ssh "${ssh_opts[@]}" "root@$ip" '/data/gait-dashboard --set-password /data/gait/dashboard.pass && { if [ -e /dev/slm ] && slmctl listall 2> /dev/null | grep -q "^gait-resmgr "; then /data/gait-setup.sh; fi; }' || exit 1
unset one two
echo "dashboard: http://$ip:8080/ (any user name, this password)"
