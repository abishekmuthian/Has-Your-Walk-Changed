#!/bin/bash
# Start, stop or query the QNX QEMU image in image/.
# Usage: tools/qnx_vm.sh start|stop|ip|build
#   build  creates or rebuilds the image (needs an SSH public key for root login).
#          /data gets DATA_SIZE MB of free space (default 512; mkqnximage's own default of 60
#          does not hold the pose models). Rebuilding recreates /data: files copied there are lost.
#   start  boots it headless and waits until SSH answers; console log: image/output/qemu.out
# Needs: source ~/qnx800/qnxsdp-env.sh, qemu-system-x86_64, bridge-utils (brctl), libvirt's virbr0.
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$root/image" && cd "$root/image" || exit 1
command -v mkqnximage >/dev/null || { echo "mkqnximage not found. Run: source ~/qnx800/qnxsdp-env.sh"; exit 1; }
ssh_opts=(-o BatchMode=yes -o ConnectTimeout=5 -o StrictHostKeyChecking=accept-new -o UserKnownHostsFile="$root/image/known_hosts" -o LogLevel=ERROR)

case "${1:-}" in
build)
    key=${SSH_IDENT:-$HOME/.ssh/id_ed25519.pub}
    [ -f "$key" ] || { echo "No SSH public key at $key (set SSH_IDENT=/path/to/key.pub)"; exit 1; }
    mkqnximage --type=qemu --arch=x86_64 --ssh-ident="$key" --hostname=gaitqnx \
        --data-size="${DATA_SIZE:-512}" --noprompt ;;
start)
    [ -d output ] || { echo "No image yet. Run: tools/qnx_vm.sh build"; exit 1; }
    # all output is redirected: QEMU keeps the caller's stderr open otherwise
    mkqnximage --run=-h --noprompt > "$root/image/run.log" 2>&1 || { tail -5 "$root/image/run.log"; exit 1; }
    for _ in $(seq 1 30); do
        ip=$(timeout 20 mkqnximage --getip 2>/dev/null | grep -E '^[0-9.]+$' | tail -1)
        if [ -n "$ip" ] && ssh "${ssh_opts[@]}" "root@$ip" true 2>/dev/null; then echo "QNX is up at $ip"; exit 0; fi
    done
    echo "QNX did not answer over SSH; see image/output/qemu.out"; exit 1 ;;
stop)
    mkqnximage --stop > /dev/null 2>&1; echo "stopped" ;;
ip)
    timeout 20 mkqnximage --getip 2>/dev/null | grep -E '^[0-9.]+$' | tail -1 ;;
*)
    echo "usage: qnx_vm.sh start|stop|ip|build"; exit 1 ;;
esac
