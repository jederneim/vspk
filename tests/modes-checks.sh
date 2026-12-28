#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the operating modes of the installed router (SPEC 5.6) with silent sounds: when the output
# runs, how much of a sound's beginning is lost, mode changes at run time, apps with and without a
# Dock icon, and what happens to an idle output. Changes the output's rate and restores it, wraps the
# output in an aggregate device, kills the broker and restarts coreaudiod once. Needs devctl, the
# staging directory and somebody logged in at the console. Prints one line per check, exits nonzero
# if one fails. Run by tests/modes-live.sh. Sleep has a script of its own, sleep-live.sh.
#
#   modes-checks.sh TOOLS [--rate HZ] [--other HZ] [--starts N] [--wander FRAMES] [--output UID]
#                   [--only NAME,...] [--pauses SECONDS,...]
#
# --rate is the rate the output must have (default 48000), --other the one to change to (default
# 44100), --starts how many sounds start the output (default 10). --wander and --output are as for
# router-checks.sh. --only selects from: demand switch apps idle pauses. "pauses" is not run by
# default: it measures sounds that start the output after it has been off for --pauses seconds.
#
# These runs are too short to measure the output's rate, and until then the router smooths the time
# stamps over 1 s only. A 1 s mean is up to 3/4 of the wander off (F-73), once where the sound is
# placed and once where its latency is measured, so a start may be off by 3/2 of --wander here.
set -uo pipefail
usage() { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
TOOLS=$1
shift
rate=48000 other=44100 starts=10 wander=0 output= only=demand,switch,apps,idle pauses=2,30
while [ $# -gt 1 ]; do
    case $1 in
    --rate) rate=$2 ;;
    --other) other=$2 ;;
    --starts) starts=$2 ;;
    --wander) wander=$2 ;;
    --output) output=$2 ;;
    --only) only=$2 ;;
    --pauses) pauses=$2 ;;
    *) usage ;;
    esac
    shift 2
done
[ $# = 0 ] || usage
wander=$(echo "$wander * 1.5" | bc)
. "$TOOLS/checks-lib.sh"
. "$TOOLS/router-lib.sh"

WRAPPED=$BASE.test.wrapped
HOLD=1.5

now() { /usr/bin/python3 -c 'import time; print(time.time())'; }
mark() { marked=$(wc -l < "$TEMP/$name.jsonl" | tr -d ' '); }
since_mark() { tail -n +$((marked + 1)) "$TEMP/$name.jsonl"; }
# judge WHAT...: router_stats.py on the statistics since the mark
judge() { since_mark > "$TEMP/part.stats"; stats_say "$TEMP/part.stats" "$@"; }
state_is() { status_is "state=\"$1\""; }
idles() { eventually 6 state_is idle; }
runs() { eventually 5 state_is running; }
callbacks() { tail -1 "$TEMP/$name.jsonl" | sed 's/.*"callbacks":\([0-9]*\).*/\1/'; }
# The output does not play: no callback comes between two records.
output_is_off() {
    local before
    before=$(callbacks)
    sleep 1.3
    [ "$(callbacks)" = "$before" ]
}
reported() { vspk status; sed -n 's/^reported_latency=//p' "$TEMP/out"; }
sound() { tone --seconds "${1:-1.6}" --gain 0 || fail "a sound"; }
# begin NAME ARGUMENT...: a router that takes commands
begin() {
    name=$1
    shift
    rm -f "$TEMP/control"
    mkfifo "$TEMP/control"
    start_router "$name" --control "$TEMP/control" --hold "$HOLD" "$@" || {
        fail "the router runs"
        return 1
    }
    marked=0
}
order() {  # order COMMAND...: and wait until it has been carried out
    local count
    count=$(grep -c "^$*: ok" "$TEMP/$name.err")
    echo "$*" > "$TEMP/control"
    eventually 3 more_answers "$count" "$*" || fail "command: $*"
}
more_answers() { [ "$(grep -c "^$2: ok" "$TEMP/$name.err")" -gt "$1" ]; }

# ---- Checks

check_demand() {
    local i ended took latency
    begin demand --check || return  # on-demand is the default
    check "on-demand: starts idle" state_is idle
    check "  Virtual Speakers appears" tone --wait-present 5
    check "  the output is off" output_is_off
    latency=$(reported)
    check "  with the output's rate and a latency, $latency frames" \
        status_is "configured=true" "rate=$rate" "mode=\"on-demand\"" "reported_latency=$latency"
    sleep 1
    mark
    sound
    ended=$(now)
    check "  a sound starts it, and it stops again" idles
    took=$(echo "$(now) - $ended" | bc)
    printf '     %.1f s after the sound\n' "$took"
    check "  after the hold time" [ "$(echo "$took >= $HOLD - 0.3 && $took <= $HOLD + 1.5" | bc)" = 1 ]
    check "  the output is off" output_is_off
    check "  the published latency is still $latency frames" [ "$(reported)" = "$latency" ]
    for ((i = 1; i < starts; i++)); do
        # An output that has only just stopped starts faster (F-88).
        sleep 1.5
        sound
        idles || fail "idle again"
    done
    sleep 1
    check "$starts sounds that start the output have the right latency" \
        judge cut-off "$starts" --wander "$wander"
    sound 1
    mark
    for i in 1 2 3; do sound 1.1; done
    sleep 1
    check "sounds within the hold time are complete" judge cut-off 3 --complete --wander "$wander"
    check "SIGTERM ends the router, --check passes" router_exits 0 demand
}

check_switch() {
    local latency
    begin switch --mode always --check || return
    latency=$(reported)
    mark
    sound
    sleep 1
    check "always: a sound is complete" judge cut-off 1 --complete --wander "$wander"
    order mode on-demand
    check "to on-demand while nothing plays: runs on at first" state_is running
    check "  and stops after the hold time" idles
    check "  the output is off" output_is_off
    check "  the latency is the same in both, $latency frames" [ "$(reported)" = "$latency" ]
    order mode always
    check "to always: runs without a sound" runs
    order hold 600
    order mode on-demand
    sleep 3
    check "a long hold time: it goes on" state_is running
    order hold 1
    check "  shortened while it runs: it stops" idles

    order mode always
    runs
    mark
    start sound "$TONE" --seconds 13 --gain 0
    sleep 1.5
    for command in "mode on-demand" "hold 0" "mode apps com.example.none" "mode always" \
        "mode on-demand" "hold $HOLD"; do
        order "$command"
        sleep 1.4
    done
    check "six changes during a sound" state_is running
    finish "$last"
    check "  and it stops after the last one" idles
    check "  do not interrupt it" judge cut-off 1 --complete --wander "$wander"
    check "SIGTERM ends the router, --check passes" router_exits 0 switch
}

# make_app KIND [KEY]: a bundle with the identifier $BASE.test.KIND
make_app() {
    local contents=$TEMP/$1.app/Contents
    mkdir -p "$contents/MacOS"
    cp "$TOOLS/vspk-testapp" "$contents/MacOS/$BASE.test.$1"
    cat > "$contents/Info.plist" << EOF
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>$BASE.test.$1</string>
<key>CFBundleExecutable</key><string>$BASE.test.$1</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleName</key><string>vspk test $1</string>
${2:+<key>$2</key><true/>}
</dict></plist>
EOF
    codesign --force --sign - "$TEMP/$1.app" 2> /dev/null
}
open_app() { run open -g "$TEMP/$1.app"; }
quit_app() { pkill -x -f ".*/MacOS/$BASE.test.$1"; }
check_apps() {
    local kind
    make_app dock
    make_app menu LSUIElement
    make_app background LSBackgroundOnly
    make_app other
    begin apps --mode apps --app "$BASE.test.dock" --app "$BASE.test.menu" \
        --app "$BASE.test.background" --check || return
    check "apps: idle while none of them runs" idles
    open_app other || fail "open an app"
    sleep 2
    check "  also while another app runs" state_is idle
    mark
    sound
    idles
    sleep 1
    check "  which plays as on demand" judge cut-off 1 --wander "$wander"
    quit_app other
    for kind in dock menu background; do
        open_app $kind || fail "open an app"
        check "an app of the kind \"$kind\" starts: the output runs" runs
        sleep 1
        mark
        sound
        sleep 1
        check "  a sound is complete" judge cut-off 1 --complete --wander "$wander"
        sleep "$HOLD"
        check "  the output runs on" state_is running
        quit_app $kind
        check "  the app ends: the output stops" idles
    done
    open_app menu
    runs
    order mode apps "$BASE.test.other"
    check "the app is taken off the list: the output stops" idles
    order mode apps "$BASE.test.menu"
    check "  and is put on it again: the output runs" runs
    check "SIGTERM ends the router, --check passes" router_exits 0 apps
    begin apps2 --mode apps --app "$BASE.test.menu" || return
    check "a router started while the app runs: the output runs" runs
    quit_app menu
    stop_router
}

output_has() { [ "$(output_rate "$real")" = "$1" ]; }
set_output_rate() { run "$TONE" --device "$real" --set-rate "$1"; }
wrap_output() { run "$TONE" --device "$real" --wrap "$WRAPPED"; }
unwrap_output() { run "$TONE" --device "$WRAPPED" --unwrap 1; }
still_right() {
    check "  the output is off" output_is_off
    sleep 1
    mark
    sound
    idles
    sleep 1
    check "  the next sound is on target" judge cut-off 1 --wander "$wander"
}
check_idle() {
    begin idle --mode on-demand || return
    sound
    idles
    set_output_rate "$other" || fail "set the output to $other Hz"
    check "idle, the output changes to $other Hz: Virtual Speakers follows" \
        eventually 5 look "rate=$other"
    still_right
    tone --set-rate "$rate" || fail "a client sets $rate Hz"
    check "idle, a client sets $rate Hz: the output has it" eventually 5 output_has "$rate"
    check "  Virtual Speakers too" eventually 5 look "rate=$rate"
    still_right
    devctl restart-broker || fail "restart-broker"
    check "idle, the broker is killed: attached again" eventually 5 status_is "state=\"idle\"" \
        "configured=true" "rate=$rate"
    client monitor wait-driver 10
    still_right
    devctl restart-audio || fail "restart-audio"
    check "idle, coreaudiod restarts: the driver attaches again" client monitor wait-driver 20
    eventually 10 look "rate=$rate" || fail "Virtual Speakers is back"
    check "  idle" idles
    still_right
    stop_router

    wrap_output || { fail "wrap the output"; return; }
    output=$WRAPPED
    if begin removal --mode on-demand; then
        unwrap_output || fail "remove the output"
        check "idle, the output is removed" eventually 5 state_is missing
        check "  Virtual Speakers stays" tone --wait-present 0
        set_output_rate "$other" || fail "set the output to $other Hz"
        wrap_output || fail "return the output"
        check "  it returns at $other Hz: idle" idles
        check "  Virtual Speakers follows" eventually 5 look "rate=$other"
        still_right
        stop_router
    fi
    unwrap_output
    output=$real
    set_output_rate "$rate"
}

check_pauses() {
    local pause
    begin pauses --mode on-demand || return
    sleep 2
    for pause in ${pauses//,/ }; do
        mark
        sleep "$pause"
        sound
        idles
        sleep 1
        check "after $pause s" judge cut-off 1 --wander "$wander"
    done
    stop_router
}

clean_up() {
    local kind
    stop_router
    for kind in dock menu background other; do quit_app $kind; done
    unwrap_output
    [ "$(output_rate "$real")" = "$rate" ] || set_output_rate "$rate"
    "$VSPK" unconfigure 2> /dev/null
    mkdir -p "$TOOLS/results"
    cp "$TEMP"/*.jsonl "$TEMP"/*.err "$TOOLS/results"
    clean_up_checks
}

main() {
    local part
    stay_awake
    remember_default_output
    real=${output:-$default}
    output=$real
    [ -n "$real" ] && [ "$real" != "$VIRTUAL" ] || { fail "no output to test with"; exit 1; }
    [ "$(output_rate "$real")" = "$rate" ] || {
        fail "the output runs at $(output_rate "$real") Hz, not $rate"
        exit 1
    }
    trap clean_up EXIT
    stop_daemon || exit 1
    devctl reset-state || { fail "reset-state"; exit 1; }
    client monitor wait-driver 10
    for part in ${only//,/ }; do
        "check_$part"
    done
    check "unconfigure" exits 0 vspk unconfigure
    check "the output still runs at $rate Hz" output_has "$rate"
    exit $failed
}
main
