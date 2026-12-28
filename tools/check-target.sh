#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the state of this machine after devctl install or uninstall. Needs no root; the deploy
# script also runs it over ssh. Prints one line per check, exits nonzero if one fails.
#
#   check-target.sh installed|clean
set -uo pipefail
PATH=/usr/bin:/bin:/usr/sbin:/sbin

BASE=io.github.jederneim.vspk
FILES=(/Library/Audio/Plug-Ins/HAL/VirtualSpeakers.driver
    "/Library/PrivilegedHelperTools/$BASE.broker"
    "/Library/LaunchDaemons/$BASE.broker.plist"
    "/Library/Application Support/$BASE"
    "/Applications/Virtual Speakers.app"
    "/Library/LaunchAgents/$BASE.router.plist")
VSPK="/Applications/Virtual Speakers.app/Contents/MacOS/vspk"
failed=0

check() {  # check DESCRIPTION COMMAND...
    local what=$1
    shift
    if "$@"; then echo "ok   $what"; else echo "FAIL $what"; failed=1; fi
}
# Tries for up to 10 s.
eventually() {
    local i
    for i in {1..50}; do
        if "$@"; then return 0; fi
        sleep 0.2
    done
    return 1
}
absent() { ! "$@"; }
present() { [ -e "$1" ] || [ -L "$1" ]; }

audio_pid() { pgrep -x -u _coreaudiod coreaudiod; }
audio_runs() { audio_pid > /dev/null; }
# ps, not pgrep: only ps may read the arguments of other users' processes.
driver_pid() {
    ps -axo pid=,user=,command= |
        awk '$2 == "_coreaudiod" && /[(]VirtualSpeakers\.driver/ { print $1; found = 1 }
             END { exit !found }'
}
driver_process() { driver_pid > /dev/null; }
# launchd restarts a crashed coreaudiod after up to 10 s, so watch for longer than that.
stable() {  # stable COMMAND: prints the same for 12 s
    local before i
    before=$("$1") || return 1
    for i in {1..24}; do
        sleep 0.5
        [ "$("$1")" = "$before" ] || return 1
    done
}
audio_and_driver_pids() { audio_pid && driver_pid; }
# Any answer will do, also a refusal (3): it shows that the installed broker runs.
broker_answers() {
    local status=0
    "$HOME/.vspk-staging/vspk-testclient" monitor > /dev/null || status=$?
    [ $status = 0 ] || [ $status = 3 ]
}
# The driver's process is the one the broker lists as attached: it has granted the driver's role.
driver_attached() {
    local listed
    listed=$("$HOME/.vspk-staging/vspk-testclient" monitor show | sed -n 's/^driver=\([0-9]*\) .*/\1/p')
    [ -n "$listed" ] && [ "$listed" != 0 ] && [ "$listed" = "$(driver_pid)" ]
}
broker_process() { ps -axo command= | grep "^/Library/PrivilegedHelperTools/$BASE\.broker" > /dev/null; }
broker_job() { launchctl print "system/$BASE.broker" > /dev/null 2>&1; }
session() { launchctl print "gui/$(id -u)" > /dev/null 2>&1; }
daemon_job() { launchctl print "gui/$(id -u)/$BASE.router" > /dev/null 2>&1; }
daemon_process() { ps -axo command= | grep -F "$VSPK daemon" | grep -vF grep > /dev/null; }
daemon_answers() { "$VSPK" status --json 2> /dev/null | grep -q '"daemon":{'; }
owned_by_root() { [ -e "$1" ] && [ "$(stat -f %Su:%Sg "$1")" = root:wheel ]; }

case ${1:-} in
installed)
    for file in "${FILES[@]}"; do check "$file" owned_by_root "$file"; done
    check "router.req" owned_by_root "/Library/Application Support/$BASE/router.req"
    check "broker job is loaded" broker_job
    check "broker answers" broker_answers
    check "coreaudiod runs" eventually audio_runs
    check "driver process exists" eventually driver_process
    check "broker has granted the driver's attach" eventually driver_attached
    if session; then
        check "daemon's job is loaded" daemon_job
        check "daemon answers" eventually daemon_answers
    else
        echo "skip the daemon: nobody is logged in"
    fi
    check "coreaudiod and the driver process stay up" stable audio_and_driver_pids
    ;;
clean)
    for file in "${FILES[@]}"; do check "no $file" absent present "$file"; done
    check "no job of the daemon" absent daemon_job
    check "no daemon process" eventually absent daemon_process
    check "no broker job" absent broker_job
    check "no broker process" eventually absent broker_process
    check "coreaudiod runs" eventually audio_runs
    check "no driver process" eventually absent driver_process
    check "coreaudiod stays up" stable audio_pid
    ;;
*)
    echo "usage: $0 installed|clean" >&2
    exit 2
    ;;
esac
exit $failed
