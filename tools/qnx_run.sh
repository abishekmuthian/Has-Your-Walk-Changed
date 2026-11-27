#!/bin/bash
# Copy a cross-built program to the running QNX image and run it there.
# Usage: tools/qnx_run.sh path/to/program [arguments...]
# The exit status is the program's exit status on QNX. Start the VM first: tools/qnx_vm.sh start
# Standard input goes to the program on QNX, so data can be piped in:
#   tools/qnx_run.sh build/qnx-x86_64/bin/gait_report - < cases.bin > report.json
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
prog=${1:?usage: qnx_run.sh path/to/program [arguments...]}; shift
[ -f "$prog" ] || { echo "no such file: $prog"; exit 1; }
ip=$("$root/tools/qnx_vm.sh" ip < /dev/null)
[ -n "$ip" ] || { echo "QNX image is not running. Run: tools/qnx_vm.sh start"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
name=$(basename "$prog")
# Copy under another name, then rename. For a second or so after a program exits, QNX still
# refuses to open its file for writing ("Resource busy"), so a quick re-run cannot overwrite it.
scp -q "${ssh_opts[@]}" "$prog" "root@$ip:/data/$name.new" < /dev/null || exit 1
ssh -n "${ssh_opts[@]}" "root@$ip" "mv -f /data/$name.new /data/$name" || exit 1
printf -v args ' %q' "$@"
ssh "${ssh_opts[@]}" "root@$ip" "/data/$name$args"
