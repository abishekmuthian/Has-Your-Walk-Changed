#!/bin/sh
# gait-setup.sh: owners and modes for running the four programs as their own users. Run as root by
# slm at every boot, before the programs (qnx-image/snippets/slm.gait), and by the host scripts after
# they write a file as root (tools/qnx_set_camera.sh, qnx_set_dashboard_password.sh, qnx_deploy.sh).
#   group 600 is shared by all four; gait-resmgr 601, gait-capture 602, gait-analyse 603, gait-dashboard 604.
#   /data/gait            root:600  0770   logs and status files
#   /data/gait/people     601       0700   faces, names, heights, crossings: gait-resmgr only
#   /data/gait/segments   602:600   2770   written by gait-capture and gait-analyse, read by gait-resmgr
#   camera.conf           602       0600   gait-capture only (it refuses anything else)
#   dashboard.pass        604       0600   gait-dashboard only
# Also removes run.stop: a boot always starts the monitor (slm starts every component).
G=600; RESMGR=601; CAPTURE=602; ANALYSE=603; DASHBOARD=604
D=/data/gait
mkdir -p $D/people $D/segments
chown 0:$G $D && chmod 770 $D
chown -R $RESMGR:$G $D/people && chmod 700 $D/people
chown $CAPTURE:$G $D/segments && chmod 2770 $D/segments
[ -f $D/camera.conf ] && chown $CAPTURE:$G $D/camera.conf && chmod 600 $D/camera.conf
[ -f $D/dashboard.pass ] && chown $DASHBOARD:$G $D/dashboard.pass && chmod 600 $D/dashboard.pass
[ -f $D/status ] && chown $CAPTURE:$G $D/status
[ -f $D/analyse.status ] && chown $ANALYSE:$G $D/analyse.status
[ "${1:-}" = boot ] && rm -f $D/run.stop
exit 0
