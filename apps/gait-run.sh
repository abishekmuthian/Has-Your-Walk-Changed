#!/bin/sh
# gait-run.sh: start, stop and watch over gait-resmgr, gait-capture, gait-analyse and gait-dashboard
# on the QNX image. Step 9 of PLAN.md, part 3 ("a plain loop now; slm in week 3"); gait-resmgr
# (/dev/gait) since step 11, gait-dashboard (port 8080) since the dashboard. Installed as /data/gait-run.sh by tools/qnx_deploy.sh.
#
# Usage: /data/gait-run.sh start|stop|restart|status
#   start    runs each program in its own loop, detached (nohup): when a program exits, it is
#            started again after 5 s; if it keeps exiting within a minute, the pause doubles
#            up to 5 minutes. gait-resmgr first (up to 10 s for /dev/gait to appear). Refuses if
#            the loops are already running.
#   stop     tells the loops to stop and sends SIGTERM to gait-capture, gait-analyse and gait-dashboard
#            (gait-capture finishes the open segment; gait-analyse leaves an unfinished segment
#            for next time), waits up to 30 s for them to exit, then stops gait-resmgr.
#   status   whether the loops and programs are running, and their last status lines.
#
# Files in /data/gait: run.log (this script's log: starts, exits, restarts), capture.log,
# analyse.log, resmgr.log and dashboard.log (the programs' output, appended), run.stop (present
# while stopped), and run-capture.pid, run-analyse.pid, run-resmgr.pid, run-dashboard.pid (the
# loops' process IDs). The dashboard's password is in dashboard.pass (tools/qnx_set_dashboard_password.sh).
# Optional /data/gait/run.conf may set CAPTURE_ARGS, ANALYSE_ARGS, RESMGR_ARGS and DASHBOARD_ARGS, for example
#   CAPTURE_ARGS="--replay /data/clips/walk.mp4 --loop"   (no camera: replay a recording)
# Never put a camera address here: gait-capture reads it from /data/gait/camera.conf.
# (Functions are do_start, do_stop, ...: "stop" is a built-in alias of QNX's ksh, kill -STOP.)
#
# On an image built by tools/qnx_vm.sh build, slm starts the four programs at boot and restarts
# them (qnx-image/snippets/slm.gait); there are no loops. The same commands then drive slm:
#   start    slmctl start for all four (gait-resmgr first, as its dependents need it)
#   stop     slmctl stop in the same order as above (SIGTERM, SIGKILL after 30 s), waiting for each
#   status   the same "loop for X:" lines (running = the program runs under slm), for the host scripts
# run.stop still marks a deliberate stop for the host watchdog; a reboot starts everything again
# (gait-setup.sh removes run.stop at boot).
DIR=/data/gait
BIN=/data
STOP=$DIR/run.stop
CAPTURE_ARGS=
ANALYSE_ARGS=
RESMGR_ARGS=
DASHBOARD_ARGS=
LOOPS="resmgr capture analyse dashboard"
PROGS="gait-resmgr gait-capture gait-analyse gait-dashboard"
[ -f $DIR/run.conf ] && . $DIR/run.conf

log() { echo "$(date -u '+%Y-%m-%d %H:%M:%S') $*" >> $DIR/run.log; }

# slm runs the programs: it is there and knows our components.
slm_mode() { [ -e /dev/slm ] && slmctl "listall" 2> /dev/null | grep -q '^gait-resmgr '; }
pid_of() { pidin -F "%a %N" 2> /dev/null | awk -v n="$1" '$2 == n {print $1; exit}'; }

running() { [ "$(pidin -P "$1" 2>/dev/null | wc -l)" -gt 1 ]; }

loop_alive() {
    [ -f $DIR/run-$1.pid ] && kill -0 "$(cat $DIR/run-$1.pid)" 2>/dev/null
}

# The loop for one program: $1 is resmgr, capture, analyse or dashboard.
supervise() {
    what=$1
    case $what in
        resmgr) prog=gait-resmgr; args=$RESMGR_ARGS ;;
        capture) prog=gait-capture; args=$CAPTURE_ARGS ;;
        dashboard) prog=gait-dashboard; args=$DASHBOARD_ARGS ;;
        *) prog=gait-analyse; args=$ANALYSE_ARGS ;;
    esac
    echo $$ > $DIR/run-$what.pid
    pause=5
    while [ ! -f $STOP ]; do
        started=$(date +%s)
        log "starting $prog $args"
        # shellcheck disable=SC2086  (the options are meant to be split into words)
        $BIN/$prog $args >> $DIR/$what.log 2>&1
        rc=$?
        [ -f $STOP ] && break
        ran=$(( $(date +%s) - started ))
        log "$prog exited with status $rc after $ran s; starting it again in $pause s"
        sleep $pause
        if [ $ran -lt 60 ]; then
            pause=$((pause * 2)); [ $pause -gt 300 ] && pause=300
        else
            pause=5
        fi
    done
    log "loop for $prog ended"
    rm -f $DIR/run-$what.pid
}

slm_start() {
    rm -f $STOP
    log "start (slm)"
    slmctl "start gait-resmgr" "start gait-capture" "start gait-analyse" "start gait-dashboard" > /dev/null
    waited=0
    while [ $waited -lt 15 ] && [ ! -e /dev/gait/status ]; do sleep 1; waited=$((waited + 1)); done
    sleep 2
    do_status
}

slm_stop() {
    touch $STOP
    log "stop (slm)"
    for group in "gait-capture gait-analyse gait-dashboard" gait-resmgr; do
        for prog in $group; do slmctl "stop $prog" > /dev/null 2>&1; done
        waited=0
        while [ $waited -lt 35 ]; do
            left=0
            for prog in $group; do running $prog && left=1; done
            [ $left = 0 ] && break
            sleep 1; waited=$((waited + 1))
        done
        for prog in $group; do
            if running $prog; then echo "$prog did not stop within 35 s"; else echo "$prog stopped"; fi
        done
    done
}

do_start() {
    if slm_mode; then slm_start; return; fi
    mkdir -p $DIR && chmod 700 $DIR
    for what in $LOOPS; do
        if loop_alive $what; then echo "already running (loop for $what: pid $(cat $DIR/run-$what.pid)); use restart"; exit 1; fi
    done
    for prog in $PROGS; do
        if running $prog; then echo "$prog is running outside the loops; stop it first (slay $prog)"; exit 1; fi
    done
    rm -f $STOP
    log "start"
    for what in $LOOPS; do
        nohup /bin/sh "$0" supervise $what > /dev/null 2>&1 &
        # gait-analyse would wait for /dev/gait anyway; this only keeps the logs tidy
        if [ $what = resmgr ]; then
            waited=0
            while [ $waited -lt 10 ] && [ ! -e /dev/gait/status ]; do sleep 1; waited=$((waited + 1)); done
        fi
    done
    sleep 2
    do_status
}

do_stop() {
    if slm_mode; then slm_stop; return; fi
    touch $STOP
    log "stop"
    # gait-resmgr last: gait-analyse may be handing it a segment, the dashboard a command
    for group in "gait-capture gait-analyse gait-dashboard" gait-resmgr; do
        for prog in $group; do running $prog && slay -s TERM $prog > /dev/null 2>&1; done
        waited=0
        while [ $waited -lt 30 ]; do
            left=0
            for prog in $group; do running $prog && left=1; done
            [ $left = 0 ] && break
            sleep 1; waited=$((waited + 1))
        done
        for prog in $group; do
            if running $prog; then echo "$prog did not stop within 30 s"; else echo "$prog stopped"; fi
        done
    done
    waited=0
    while [ $waited -lt 10 ] && { loop_alive resmgr || loop_alive capture || loop_alive analyse || loop_alive dashboard; }; do sleep 1; waited=$((waited + 1)); done
}

do_status() {
    if slm_mode; then
        for prog in $PROGS; do
            what=${prog#gait-}
            if running $prog; then echo "loop for $what: running (slm, pid $(pid_of $prog))"; else echo "loop for $what: not running (slm)"; fi
        done
        dead=$(slmctl "dead" 2> /dev/null | awk '/^gait-/ {printf "%s ", $1}')
        [ -n "$dead" ] && echo "slm gave up on: $dead(gait-run.sh start brings them back)"
    fi
    slm_mode || for what in $LOOPS; do
        if loop_alive $what; then echo "loop for $what: running (pid $(cat $DIR/run-$what.pid))"; else echo "loop for $what: not running"; fi
    done
    for prog in $PROGS; do
        if running $prog; then echo "$prog: running"; else echo "$prog: not running"; fi
    done
    [ -f $STOP ] && echo "stopped by gait-run.sh stop (run.stop present)"
    [ -f $DIR/status ] && echo "capture: $(cat $DIR/status)"
    [ -f $DIR/analyse.status ] && echo "analyse: $(cat $DIR/analyse.status)"
    [ -e /dev/gait/status ] && echo "resmgr: $(cat /dev/gait/status)"
    return 0
}

case "${1:-}" in
    start) do_start ;;
    stop) do_stop ;;
    restart) do_stop; do_start ;;
    status) do_status ;;
    supervise) supervise "$2" ;;
    *) echo "usage: gait-run.sh start|stop|restart|status"; exit 2 ;;
esac
