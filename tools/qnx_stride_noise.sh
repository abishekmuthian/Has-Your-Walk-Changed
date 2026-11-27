#!/bin/bash
# How much of the stride-to-stride variability is our own error: run gait-analyse several times
# over the same recorded segments on QNX, each run with invisible noise on the frames
# (gait-analyse --noise P --seed S), and fetch the reports. prototype/stride_noise.py compares them.
# PLAN.md, "Stride-to-stride variability: our error".
#
# Usage: tools/qnx_stride_noise.sh run [SEEDS]    (default SEEDS "0 1 2 3"; seed 0 has no noise)
#        tools/qnx_stride_noise.sh ab N           A/B: the installed /data/gait-analyse against the new
#                                                 build with --noise 0, on the first N segments
#   Segments: every testdata/live/*/seg_*.mkv whose report has a passing crossing. They are copied
#   to /data/gait-noise/segments in batches of about 20 MB (after tools/qnx_collect.sh, so the live
#   recording keeps its room), analysed with --once --keep-all-video --gait none at priority 7
#   (below the live gait-analyse), and each NAME.json is fetched to testdata/live/noise/seedS/
#   (git-ignored). Resumable: segments already fetched are skipped. /data/gait-noise is removed
#   at the end. The program runs as /data/gait-noise/noise-analyse, a name of its own, so that
#   gait-run.sh never takes it for a gait-analyse outside its loops; nothing here stops a process
#   by name. No people data is read: --gait none.
# Needs: the VM running, the SDP environment loaded, gait-analyse built (cmake --build --preset qnx-x86_64).
set -u
noise=0.00001
batch_bytes=$((20 * 1024 * 1024))
min_free_kb=$((110 * 1024))
root=$(cd "$(dirname "$0")/.." && pwd)
out=$root/testdata/live/noise
bin=$root/build/qnx-x86_64/bin/gait-analyse
[ -f "$bin" ] || { echo "not built: $bin"; exit 1; }
ip=$("$root/tools/qnx_vm.sh" ip < /dev/null)
[ -n "$ip" ] || { echo "QNX image is not running, or the SDP environment is not loaded (source ~/qnx800/qnxsdp-env.sh)"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o ServerAliveInterval=30 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
on_qnx() { ssh -n "${ssh_opts[@]}" "root@$ip" "$@"; }
W=/data/gait-noise
log() { echo "$(date -u '+%Y-%m-%d %H:%M:%S') $*"; }

# The segments: NAME (full host path without extension), in order of time.
segments() {
    for j in "$root"/testdata/live/2*/seg_*.json; do
        n=${j%.json}
        [ -f "$n.mkv" ] && [ -f "$n.csv" ] && grep -q '"crossingsPassing":[1-9]' "$j" && echo "$n"
    done
}

install() {
    on_qnx "mkdir -p $W/segments && chmod 700 $W" || exit 1
    scp -q "${ssh_opts[@]}" "$bin" "root@$ip:$W/noise-analyse.new" < /dev/null && on_qnx "chmod 755 $W/noise-analyse.new && mv -f $W/noise-analyse.new $W/noise-analyse" || { echo "copy failed"; exit 1; }
}

free_kb() { on_qnx "df -k /data | tail -1" | awk '{print $4}'; }

# Copy the batch's segments ($@: host paths without extension) to the image.
upload() {
    local files=()
    for n in "$@"; do files+=("$n.mkv" "$n.csv"); done
    scp -q "${ssh_opts[@]}" "${files[@]}" "root@$ip:$W/segments/" < /dev/null
}

# Analyse what is in $W/segments with program $1 and options $2, fetch the reports to $3.
analyse() {
    local prog=$1 opts=$2 dest=$3
    mkdir -p "$dest"
    on_qnx "cd $W && ./$prog --dir $W --once --keep-all-video --gait none --priority 7 $opts >> $W/run.log 2>&1; exit 0"
    on_qnx "cd $W/segments && ls seg_*.json 2>/dev/null | tar -cf - -T -" | tar -xf - -C "$dest" || log "warning: fetching reports failed"
    on_qnx "rm -f $W/segments/*.json $W/segments/*.poseclip $W/analyse.status"
}

live_ok() {
    local n
    n=$(on_qnx '/data/gait-run.sh status' | grep -c '^gait-.*: running')
    [ "$n" = 4 ] || log "warning: only $n of 4 live programs running"
}

case "${1:-}" in
    ab)
        count=${2:-3}
        install
        on_qnx "cp /data/gait-analyse $W/noise-analyse-old"
        mapfile -t list < <(segments | head -n "$count")
        upload "${list[@]}" || exit 1
        analyse noise-analyse-old "" "$out/ab-old"
        analyse noise-analyse "--noise 0" "$out/ab-new"
        on_qnx "rm -rf $W"
        log "A/B reports in $out/ab-old and $out/ab-new"
        ;;
    run)
        seeds=${2:-0 1 2 3}
        log "collecting first, so that the live recording keeps its room"
        "$root/tools/qnx_collect.sh" | tail -2
        install
        live_ok
        mapfile -t all < <(segments)
        log "${#all[@]} segments, seeds: $seeds"
        i=0
        while [ $i -lt ${#all[@]} ]; do
            # the next batch: segments not fetched for every seed, up to batch_bytes
            batch=(); bytes=0
            while [ $i -lt ${#all[@]} ]; do
                n=${all[$i]}; name=$(basename "$n"); missing=0
                for s in $seeds; do [ -f "$out/seed$s/$name.json" ] || missing=1; done
                size=$(stat -c %s "$n.mkv")
                if [ $missing = 1 ]; then
                    [ ${#batch[@]} -gt 0 ] && [ $((bytes + size)) -gt $batch_bytes ] && break
                    batch+=("$n"); bytes=$((bytes + size))
                fi
                i=$((i + 1))
            done
            [ ${#batch[@]} -eq 0 ] && continue
            free=$(free_kb)
            if [ "${free:-0}" -lt $((min_free_kb + bytes / 1024)) ]; then
                log "only ${free:-?} kB free on /data; stopping (run again later, it resumes)"; on_qnx "rm -rf $W"; exit 1
            fi
            log "batch of ${#batch[@]} segments ($((bytes / 1048576)) MB), up to $(basename "${batch[-1]}"); ${free} kB free"
            upload "${batch[@]}" || { log "upload failed"; exit 1; }
            for s in $seeds; do
                if [ "$s" = 0 ]; then opts="--noise 0"; else opts="--noise $noise --seed $s"; fi
                analyse noise-analyse "$opts" "$out/seed$s"
            done
            on_qnx "rm -f $W/segments/*"
            live_ok
        done
        on_qnx "tail -3 $W/run.log; rm -rf $W"
        log "done; reports in $out/seed*"
        ;;
    *)
        echo "usage: tools/qnx_stride_noise.sh run [SEEDS] | ab N"; exit 2 ;;
esac
