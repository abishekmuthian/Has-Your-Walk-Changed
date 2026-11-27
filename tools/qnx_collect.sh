#!/bin/bash
# Bring the analysed walk segments from the QNX image to the host and remove them from the image.
# Usage: tools/qnx_collect.sh [--keep] [DEST]
#   Every segment that gait-analyse has finished (NAME.json present) is copied with all its files
#   (NAME.json, NAME.csv, NAME.poseclip, and NAME.mkv where the video was kept) to
#   DEST/YYYYMMDD/ (default testdata/live/, git-ignored), the day taken from the name (UTC).
#   Each file is checked against its CRC (cksum) on the image; only segments whose files all
#   arrived intact are removed from the image (unless --keep). Segments still waiting for
#   analysis are left alone. Safe to run while both programs are running, by hand or from a
#   host loop, e.g. hourly: while sleep 3600; do tools/qnx_collect.sh; done
# Needs: the VM running and the SDP environment loaded.
# The files show a home: keep DEST out of the repository's tracked files and of public places.
set -u
keep=0
if [ "${1:-}" = "--keep" ]; then keep=1; shift; fi
root=$(cd "$(dirname "$0")/.." && pwd)
dest=${1:-$root/testdata/live}
ip=$("$root/tools/qnx_vm.sh" ip < /dev/null)
[ -n "$ip" ] || { echo "QNX image is not running, or the SDP environment is not loaded (source ~/qnx800/qnxsdp-env.sh)"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)
on_qnx() { ssh "${ssh_opts[@]}" "root@$ip" "$@"; }
seg=/data/gait/segments

# CRC, size and name of every file of every finished segment.
list=$(on_qnx "cd $seg 2>/dev/null || exit 0
    for j in seg_*.json; do [ -f \"\$j\" ] || continue; n=\${j%.json}
        for e in json csv poseclip mkv; do if [ -f \$n.\$e ]; then cksum \$n.\$e || exit 1; fi; done
    done; exit 0" < /dev/null) || { echo "cannot list segments on the image"; exit 1; }
[ -n "$list" ] || { echo "nothing to collect"; exit 0; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/qnx_collect.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
awk '{print $3}' <<< "$list" > "$tmp/files"
on_qnx "cd $seg && tar -cf - -T -" < "$tmp/files" | tar -xf - -C "$tmp" || echo "warning: tar reported an error; checking what arrived"

# A segment counts as collected only if each of its files arrived with the same CRC and size.
declare -A bad=()
while read -r crc size name; do
    got=$(cd "$tmp" && cksum "$name" 2>/dev/null | awk '{print $1, $2}')
    [ "$got" = "$crc $size" ] || bad[${name%.*}]=1
done <<< "$list"
names=$(awk '{print $3}' <<< "$list" | sed 's/\.[a-z]*$//' | sort -u)
ok=(); failed=0; bytes=0
for n in $names; do
    if [ -n "${bad[$n]:-}" ]; then failed=$((failed + 1)); echo "not collected (copy did not match): $n"; continue; fi
    day=${n#seg_}; day=${day%%_*}
    mkdir -p "$dest/$day" || exit 1
    for f in "$tmp/$n".*; do bytes=$((bytes + $(stat -c %s "$f"))); mv -f "$f" "$dest/$day/" || exit 1; done
    ok+=("$n")
done
if [ "$keep" = 0 ] && [ ${#ok[@]} -gt 0 ]; then
    # Remove the JSON last: without it a leftover video would just be analysed again. sync makes
    # the freed space visible at once (qnx6 shows it only after its next snapshot).
    printf '%s\n' "${ok[@]}" | on_qnx "cd $seg && while read -r n; do rm -f \$n.mkv \$n.poseclip \$n.csv; rm -f \$n.json; done; sync" || {
        echo "copied, but could not remove the segments from the image"; exit 1; }
fi
echo "collected ${#ok[@]} segments ($((bytes / 1000000)) MB) into $dest$([ "$keep" = 1 ] && echo ', left on the image (--keep)' || echo ', removed from the image')$([ $failed -gt 0 ] && echo "; $failed not collected")"
[ $failed = 0 ]
