#!/bin/bash
# capture_watch.sh PID CAPDIR [MAX] : watches a game run that writes RELIFT_VK_CAPTURE pictures into CAPDIR and kills
# PID (the run's own process, nothing else) when the capture numbered MAX or later exists, when no capture has
# appeared FIRST seconds (default 300) after start, or when the newest capture has not changed for FREEZE seconds
# (default 60). Prints why it stopped. A hung run then ends instead of holding the GPU unnoticed.
# ALIVE=<path>: a file written under path in the last check counts as progress too, so a run writing a frame trace
# (RELIFT_NVN_TRACE, which presents nothing for minutes while it reads back every draw's targets) is not taken for a
# frozen one. STEP sets the seconds between checks (default 10).
PID=$1; CAPDIR=$2; MAX=${3:-}
STEP=${STEP:-10}
waited=0; last=""; same=0
mark=$(mktemp "${TMPDIR:-/tmp}/capture_watch.XXXXXX")
trap 'rm -f "$mark"' EXIT
# progress under ALIVE since the mark was last touched
alive() {
    [ -n "${ALIVE:-}" ] && [ -e "$ALIVE" ] && [ -n "$(find "$ALIVE" -newer "$mark" -print -quit 2>/dev/null)" ]
}
while kill -0 "$PID" 2>/dev/null; do
    sleep "$STEP"
    busy=0
    alive && busy=1
    touch "$mark"
    f=$(ls "$CAPDIR" 2>/dev/null | tail -1)
    if [ -z "$f" ]; then
        [ $busy = 1 ] && continue
        waited=$((waited + STEP))
        [ $waited -ge "${FIRST:-300}" ] && { echo "no capture after $waited s"; break; }
        continue
    fi
    n=$((10#$(echo "$f" | cut -d- -f2)))
    [ -n "$MAX" ] && [ $n -ge "$MAX" ] && { echo "max at $f"; break; }
    h=$(md5sum < "$CAPDIR/$f")
    if [ "$h" = "$last" ] && [ $busy = 0 ]; then same=$((same + STEP)); else same=0; last=$h; fi
    [ $same -ge "${FREEZE:-60}" ] && { echo "frozen at $f"; break; }
done
kill -KILL "$PID" 2>/dev/null
