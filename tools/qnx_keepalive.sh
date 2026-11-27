#!/bin/bash
# Keep the unattended recording going for days: stop the host from sleeping, and start the QNX
# image and its recording again whenever they are down. Runs on the host, in the foreground.
# Usage: tools/qnx_keepalive.sh [--interval SECONDS] [--collect-hours H] [--min-free-mb MB]
#   --interval       how often to check (default 300)
#   --collect-hours  run tools/qnx_collect.sh this often (default 24), and once at start
#   --min-free-mb    collect early when /data on the image has less free space (default 120)
# What it does:
#   - Holds a systemd-inhibit lock (sleep, idle, lid switch; no sudo) for as long as it runs,
#     visible in `systemd-inhibit --list` as gait-qnx. It cannot stop a shutdown or reboot:
#     after one, start this script again.
#   - Each check: makes libvirt bring up virbr0 if it is missing (after a host reboot it appears
#     only once something talks to libvirt); boots the image if QEMU is not running, or restarts
#     it if QEMU runs but SSH has failed 3 checks in a row; starts /data/gait-run.sh if its loops
#     are not running, unless /data/gait/run.stop says someone stopped them on purpose.
#   - Logs actions and changes of state (and one line an hour) to testdata/live/keepalive.log.
# Ctrl-C or SIGTERM ends the script and releases the lock; the VM and the recording keep running.
# Prints no camera address: nothing here reads .env or camera.conf.
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
self="$root/tools/$(basename "$0")"

if [ "${1:-}" != "--inner" ]; then
    command -v systemd-inhibit > /dev/null || { echo "systemd-inhibit not found"; exit 1; }
    exec systemd-inhibit --what=sleep:idle:handle-lid-switch --who=gait-qnx \
        --why="QNX gait recording (tools/qnx_keepalive.sh)" --mode=block "$self" --inner "$@"
fi
shift

interval=300; collect_hours=24; min_free_mb=120
while [ $# -gt 0 ]; do
    case "$1" in
        --interval) interval=$2; shift 2 ;;
        --collect-hours) collect_hours=$2; shift 2 ;;
        --min-free-mb) min_free_mb=$2; shift 2 ;;
        *) echo "unknown option: $1"; exit 2 ;;
    esac
done

if ! command -v mkqnximage > /dev/null; then
    # shellcheck disable=SC1090
    source "${QNX_SDP_ENV:-$HOME/qnx800/qnxsdp-env.sh}" > /dev/null || { echo "cannot load the QNX SDP environment"; exit 1; }
fi

logdir="$root/testdata/live"
mkdir -p "$logdir"
logfile="$logdir/keepalive.log"
# One watchdog at a time. A pid file, not flock: an inherited lock descriptor would stay held
# by the QEMU this script boots, long after the script has ended.
pidf="$logdir/.keepalive.pid"
if [ -f "$pidf" ] && grep -q "qnx_keepalive.sh" "/proc/$(cat "$pidf")/cmdline" 2> /dev/null; then
    echo "another qnx_keepalive.sh is already running (pid $(cat "$pidf"))"; exit 1
fi
echo $$ > "$pidf"
rm -f "$logdir/.keepalive.lock"

log() { echo "$(date -u '+%Y-%m-%d %H:%M:%S') $*" | tee -a "$logfile"; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
on_qnx() { timeout 60 ssh -n "${ssh_opts[@]}" "root@$ip" "$@"; }

pidfile="$root/image/output/qemu.pid"
# QEMU of this image, by its pid file or, since mkqnximage's stop removes the pid file even when
# the process does not exit, by its command line. Never boot a second QEMU on the same disk.
# The disk path on the command line is relative (output/disk-qemu.vmdk), so a second image built
# elsewhere matches it too: keep only QEMUs whose working directory is this image's.
qemu_pids() {
    local p
    { [ -f "$pidfile" ] && kill -0 "$(cat "$pidfile")" 2> /dev/null && cat "$pidfile"
      pgrep -f 'qemu-system-x86_64 .*file=output/disk-qemu.vmdk'; } | sort -u |
    while read -r p; do
        [ "$(readlink "/proc/$p/cwd" 2> /dev/null)" = "$root/image" ] && echo "$p"
    done
}
qemu_alive() { [ -n "$(qemu_pids)" ]; }

# Stop QEMU and make sure it is gone: SIGTERM through mkqnximage, then SIGKILL after 15 s
# (a stopped or hung QEMU does not act on SIGTERM).
stop_vm() {
    local pids; pids=$(qemu_pids)
    "$root/tools/qnx_vm.sh" stop < /dev/null > /dev/null 2>&1
    for _ in $(seq 1 15); do qemu_alive || return 0; sleep 1; done
    log "QEMU did not exit on SIGTERM: killing it (pid $(echo $pids))"
    for p in $pids; do kill -CONT "$p"; kill -KILL "$p"; done 2> /dev/null
    sleep 2
    rm -f "$pidfile"
    qemu_alive && { log "QEMU still running after SIGKILL; not starting another"; return 1; }
    return 0
}

ensure_bridge() {
    ip link show virbr0 > /dev/null 2>&1 && return 0
    log "virbr0 missing: asking libvirt to start its default network"
    timeout 30 virsh -c qemu:///system net-list > /dev/null 2>&1
    ip link show virbr0 > /dev/null 2>&1 && return 0
    timeout 30 virsh -c qemu:///system net-start default > /dev/null 2>&1
    ip link show virbr0 > /dev/null 2>&1 && { log "virbr0 is up"; return 0; }
    log "virbr0 still missing; cannot start the image (check libvirt: virsh -c qemu:///system net-list --all)"
    return 1
}

start_vm() {
    qemu_alive && { log "QEMU is still running; not starting another"; return 1; }
    ensure_bridge || return 1
    local out
    out=$("$root/tools/qnx_vm.sh" start < /dev/null 2>&1)
    log "image start: $(echo "$out" | tail -1)"
}

trap 'rm -f "$pidf"; log "keepalive stopped (lock released; the VM is left as it is)"; exit 0' INT TERM
log "keepalive started: check every ${interval} s, collect every ${collect_hours} h or below ${min_free_mb} MB free; lock held: $(systemd-inhibit --list --no-legend 2> /dev/null | grep -c gait-qnx) inhibitor(s) named gait-qnx"

ssh_failures=0; last_state=""; last_collect=0; last_ok_log=0
while true; do
    now=$(date +%s)
    state=""
    if ! qemu_alive; then
        state="vm-down"
        log "QEMU is not running: booting the image"
        start_vm
        ssh_failures=0
    fi
    ip=$("$root/tools/qnx_vm.sh" ip < /dev/null 2> /dev/null)
    if [ -n "$ip" ] && on_qnx true 2> /dev/null; then
        ssh_failures=0
        run=$(on_qnx 'if [ ! -x /data/gait-run.sh ]; then echo missing;
                      elif [ -f /data/gait/run.stop ]; then echo stopped;
                      else /data/gait-run.sh status | grep "^loop for " | awk "/: running/ {r++} /: not running/ {n++} END {print (n ? \"part\" : r + 0)}"; fi;
                      df -k /data | tail -1' 2> /dev/null)
        loops=$(echo "$run" | head -1)
        free_mb=$(echo "$run" | tail -1 | awk '{print int($4 / 1024)}')
        case "$loops" in
            missing) state="no-run-script"; [ "$last_state" != "$state" ] && log "/data/gait-run.sh is not installed (tools/qnx_deploy.sh); nothing started" ;;
            stopped) state="stopped"; [ "$last_state" != "$state" ] && log "recording stopped on purpose (/data/gait/run.stop present): not restarting it" ;;
            0) state="started"; log "recording loops not running: $(on_qnx '/data/gait-run.sh start' 2>&1 | grep -E '^(gait-|already|loop)' | tr '\n' ';')" ;;
            [1-9]*) state="ok" ;;   # all of gait-run.sh's loops, or under slm all four programs (same status lines)
            # part: some not running (under slm: also ones slm gave up on; restart brings them back)
            *) state="restarted"; log "not all recording loops running ($loops): $(on_qnx '/data/gait-run.sh restart' 2>&1 | grep -E '^(gait-|loop)' | tr '\n' ';')" ;;
        esac
        [ "$state" = ok ] && [ "$last_state" != ok ] && [ -n "$last_state" ] && log "recording running again (image at $ip, ${free_mb} MB free)"
        if [ "$state" = ok ] && [ $((now - last_ok_log)) -ge 3600 ]; then
            log "ok: image at $ip, all $loops loops running, ${free_mb:-?} MB free"; last_ok_log=$now
        fi
        if [ $((now - last_collect)) -ge $((collect_hours * 3600)) ] || { [ -n "$free_mb" ] && [ "$free_mb" -lt "$min_free_mb" ]; }; then
            reason="due"; [ -n "$free_mb" ] && [ "$free_mb" -lt "$min_free_mb" ] && reason="only ${free_mb} MB free"
            out=$("$root/tools/qnx_collect.sh" < /dev/null 2>&1)
            log "collect ($reason): $(echo "$out" | tail -1)"
            last_collect=$now
        fi
    else
        ssh_failures=$((ssh_failures + 1))
        state="no-ssh"
        log "image not answering over SSH (${ip:-no address}), check $ssh_failures of 3"
        if [ "$ssh_failures" -ge 3 ]; then
            log "restarting the image (QEMU runs but QNX does not answer)"
            stop_vm && start_vm
            ssh_failures=0
        fi
    fi
    last_state=$state
    sleep "$interval" & wait $!
done
