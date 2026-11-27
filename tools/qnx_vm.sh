#!/bin/bash
# Start, stop or query the QNX QEMU image in image/.
# Usage: tools/qnx_vm.sh start|stop|ip|build [--rebuild]
#   build  creates the image (needs an SSH public key for root login), built to boot straight into
#          the monitor: the four programs, the start scripts and the pose models go onto /data
#          (qnx-image/snippets/data_files.gait), slm starts and watches over them
#          (qnx-image/snippets/slm.gait), each runs as its own user and security type, and the
#          security policy qnx-image/policy.txt is enforced (--secpol=secure). SECPOL=no builds it
#          without the policy (the programs then run as root). Needs the programs built
#          (cmake --build --preset qnx-x86_64) and the pose models (tools/fetch_pose_models.sh).
#          /data gets DATA_SIZE MB of free space (default 512). An existing image is rebuilt only
#          with --rebuild: that recreates /data, and everything on it is lost (recordings, and the
#          people folder: faces, names, heights, crossings).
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
    if [ -d output ] && [ "${2:-}" != "--rebuild" ]; then
        echo "image/ already holds an image. Rebuilding recreates /data and deletes everything on it,"
        echo "including /data/gait/people (faces, names, heights, crossings). To do it anyway:"
        echo "  tools/qnx_vm.sh stop && tools/qnx_vm.sh build --rebuild"; exit 1
    fi
    for f in gait-resmgr gait-capture gait-analyse gait-dashboard; do
        [ -f "$root/build/qnx-x86_64/bin/$f" ] || { echo "missing build/qnx-x86_64/bin/$f: cmake --preset qnx-x86_64 && cmake --build --preset qnx-x86_64"; exit 1; }
    done
    for m in pose_detector pose_landmarks_detector; do
        [ -f "$root/models/pose/$m.tflite" ] || { echo "missing models/pose/$m.tflite: tools/fetch_pose_models.sh"; exit 1; }
    done
    case "${SECPOL:-secure}" in
        secure) secpol=(--secpol=secure --policy="$root/qnx-image/policy.txt") ;;
        no) secpol=(--secpol=no --policy=none) ;;
        *) echo "SECPOL must be secure or no"; exit 1 ;;
    esac
    # --clean: mkqnximage keeps a snippet that was removed from qnx-image/ until the next clean build.
    mkqnximage --type=qemu --arch=x86_64 --ssh-ident="$key" --hostname=gaitqnx \
        --data-size="${DATA_SIZE:-512}" --extra-dirs="$root/qnx-image" --slm=yes "${secpol[@]}" \
        --clean --build --noprompt ;;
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
    echo "usage: qnx_vm.sh start|stop|ip|build [--rebuild]"; exit 1 ;;
esac
