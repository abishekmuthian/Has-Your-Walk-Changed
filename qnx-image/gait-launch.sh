#!/bin/sh
# gait-launch.sh NAME: start one of the four programs for slm (qnx-image/snippets/slm.gait), with
# its options from /data/gait/run.conf (CAPTURE_ARGS, ANALYSE_ARGS, RESMGR_ARGS, DASHBOARD_ARGS).
# exec keeps the process ID, so slm's stop signal, its restart on a crash, and its security type
# and user (set by slm before this script runs) all belong to the program itself.
CAPTURE_ARGS=; ANALYSE_ARGS=; RESMGR_ARGS=; DASHBOARD_ARGS=
[ -f /data/gait/run.conf ] && . /data/gait/run.conf
umask 007   # segments are shared through group 600 (gait-setup.sh); nothing for other users
case "$1" in
    resmgr)
        # --group 600: /dev/gait's files get group rights, for gait-analyse and gait-dashboard
        exec /data/gait-resmgr --group 600 $RESMGR_ARGS ;;
    capture) exec /data/gait-capture $CAPTURE_ARGS ;;   # without a camera file it waits for one
    analyse) exec /data/gait-analyse $ANALYSE_ARGS ;;
    dashboard) exec /data/gait-dashboard $DASHBOARD_ARGS ;;
esac
echo "gait-launch.sh: unknown program '$1'" >&2
exit 2
