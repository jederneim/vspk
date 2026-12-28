#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks that the installed router follows its output's rate and recovers from every event in SPEC 8
# that a script can cause, with silent sounds. Changes the output's rate and restores it, wraps the
# output in an aggregate device that comes and goes, kills router, broker and coreaudiod, and makes
# coreaudiod pause. Needs devctl, the staging directory and somebody logged in at the console.
# Prints one line per check, exits nonzero if one fails. Run by tests/recovery-live.sh.
#
#   recovery-checks.sh TOOLS [--rate HZ] [--other HZ] [--rounds N] [--wander FRAMES]
#                   [--output UID] [--only NAME,...]
#
# --rate is the rate the output must have (default 48000), --other the one to change to (default
# 44100), --rounds how often there and back (default 5). --wander and --output are as for
# router-checks.sh. --only selects from: rates request removal audio pause router broker version.
#
# Sleep has a script of its own, sleep-live.sh. What only unit tests cover: an output that refuses a
# rate, and jumps in a client's sample time.
set -uo pipefail
usage() { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
TOOLS=$1
shift
rate=48000 other=44100 rounds=5 wander=0 output= only=rates,request,removal,audio,pause,router,broker,version
while [ $# -gt 1 ]; do
    case $1 in
    --rate) rate=$2 ;;
    --other) other=$2 ;;
    --rounds) rounds=$2 ;;
    --wander) wander=$2 ;;
    --output) output=$2 ;;
    --only) only=$2 ;;
    *) usage ;;
    esac
    shift 2
done
[ $# = 0 ] || usage
. "$TOOLS/checks-lib.sh"
. "$TOOLS/router-lib.sh"

WRAPPED=$BASE.test.wrapped
STAGED_BROKER=$HOME/.vspk-staging/$BASE.broker

now() { /usr/bin/python3 -c 'import time; print(time.time())'; }
lines() { wc -l < "$TEMP/$1.jsonl" | tr -d ' '; }
# Remembers where the statistics of NAME are; the cause ends now.
mark() { name=$1 marked=$(lines "$1") since=$(now); }
recovered() {  # recovered DESCRIPTION REASON [--playing]
    check "$1" stats_say "$TEMP/$name.jsonl" recovered "$marked" --since "$since" --reason "$2" \
        ${3:+"$3"}
}
set_output_rate() { run "$TONE" --device "$real" --set-rate "$1"; }
follows() { eventually 5 look "rate=$1"; }
steady() { stats "$TEMP/$name.jsonl" steady 20 || fail "the output calls back steadily"; }
# A sound of its own that starts on target.
sounds_right() {
    local from
    steady
    from=$(lines "$name")
    tone --seconds 1.6 --gain 0 || fail "a sound"
    sleep 1.1
    tail -n +$((from + 1)) "$TEMP/$name.jsonl" > "$TEMP/part.stats"
    check "  $1" stats_say "$TEMP/part.stats" latency 0
}
background_sound() {
    start sound "$TONE" --seconds "$1" --gain 0
    sound=$last
    eventually 5 status_is "io_running=true"
    sleep 1.5
}

# ---- Checks

check_rates() {
    local i to from
    start_router rates --mode always || { fail "the router runs"; return; }
    from=$(lines rates)
    for ((i = 0; i < 2 * rounds; i++)); do
        to=$other
        [ $((i % 2)) = 0 ] || to=$rate
        mark rates
        set_output_rate "$to" || fail "set the output to $to Hz"
        recovered "idle, the output changes to $to Hz" "rate has changed"
        check "  Virtual Speakers follows" follows "$to"
        steady
        tone --seconds 1.2 --gain 0 || fail "a sound"
        sleep 0.4
    done
    sleep 1
    check "starts after a change have frames to spare" \
        stats_say "$TEMP/rates.jsonl" spare "$from"
    for to in $other $rate; do
        background_sound 9
        mark rates
        set_output_rate "$to" || fail "set the output to $to Hz"
        recovered "during a sound, the output changes to $to Hz" "rate has changed" --playing
        end "$sound"
        sounds_right "the next sound is on target"
    done
    check "SIGTERM ends the router" router_exits 0 rates
}

check_request() {
    start_router request --mode always || { fail "the router runs"; return; }
    local to
    for to in $other $rate; do
        mark request
        tone --set-rate "$to" || fail "a client sets $to Hz"
        recovered "a client sets $to Hz: the output changes" "rate has changed"
        check "  the output has it" [ "$(output_rate "$real")" = "$to" ]
        check "  Virtual Speakers too" follows "$to"
    done
    sounds_right "the next sound is on target"
    stop_router
}

# An aggregate around the output is a device of its own to everybody, so that it can go and return
# without anybody's hands.
wrap_output() { run "$TONE" --device "$real" --wrap "$WRAPPED"; }
unwrap_output() { run "$TONE" --device "$WRAPPED" --unwrap 1; }
state_is() { status_is "state=\"$1\""; }
check_removal() {
    local to
    wrap_output || { fail "wrap the output"; return; }
    output=$WRAPPED
    start_router removal --mode always || {
        fail "the router runs on the wrapped output"
        output=$real
        return
    }
    for to in $rate $other; do
        background_sound 12
        unwrap_output || fail "remove the output"
        check "the output is removed during a sound: the router waits" eventually 5 state_is missing
        check "  Virtual Speakers stays" tone --wait-present 0
        set_output_rate "$to" || fail "set the output to $to Hz"
        sleep 2
        wrap_output || fail "return the output"
        mark removal
        recovered "  it returns at $to Hz" "come back" --playing
        check "  Virtual Speakers follows" follows "$to"
        end "$sound"
        sounds_right "the next sound is on target"
    done
    # The broker's death while there is no output.
    unwrap_output
    eventually 5 state_is missing
    devctl restart-broker || fail "restart-broker"
    sleep 1.5
    set_output_rate "$rate"
    wrap_output || fail "return the output"
    mark removal
    recovered "the broker died meanwhile, the output returns" "come back"
    check "  Virtual Speakers follows" follows "$rate"
    stop_router
    unwrap_output
    output=$real
}

check_audio() {
    start_router audio --mode always || { fail "the router runs"; return; }
    background_sound 3
    mark audio
    devctl restart-audio || fail "restart-audio"
    recovered "coreaudiod restarts" ""
    check "  the driver attaches again" client monitor wait-driver 20
    eventually 10 look "rate=$rate"
    end "$sound"
    sounds_right "the next sound is on target"
    stop_router
}

check_pause() {
    start_router pause --mode always || { fail "the router runs"; return; }
    mark pause
    devctl pause-audio 9 || fail "pause-audio"
    since=$(now)
    check "coreaudiod does not answer for 9 s: the router's loop goes on" \
        stats_say "$TEMP/pause.jsonl" quiet "$marked" 9
    check "  it says so" run grep -m 1 "does not answer" "$TEMP/pause.jsonl"
    recovered "  it plays again" ""
    sounds_right "the next sound is on target"
    stop_router
}

nominal_clock() { vspk status && awk -F= '/^clock_ppm/ { exit !($2 < 1 && $2 > -1) }' "$TEMP/out"; }
check_router() {
    local pid
    start_router killed --mode always || { fail "the router runs"; return; }
    background_sound 25
    vspk status
    pid=$(sed -n 's/^router_pid=//p' "$TEMP/out")
    kill -9 "$pid"
    check "the router is killed during a sound: the device stays" tone --wait-present 0
    check "  the broker is free for another" eventually 2 status_is "router_pid=0"
    sleep 4
    check "  the clock returns to nominal" eventually 12 nominal_clock
    since=$(now)
    check "  a new router is admitted" start_router again --mode always
    check "  and joins the running sound" eventually 5 status_is "state=\"running\"" "io_running=true"
    check "  at once" eventually 3 run grep -m 1 '"playing":true' "$TEMP/again.jsonl"
    printf '     after %.1f s, including the start of its job\n' \
        "$(echo "$(now) - $since" | bc)"
    end "$sound"
    name=again
    sounds_right "the next sound is on target"
    stop_router
}

check_broker() {
    start_router broker --mode always || { fail "the router runs"; return; }
    background_sound 7
    mark broker
    devctl restart-broker || fail "restart-broker"
    recovered "the broker is killed during a sound" "attached to the broker again" --playing
    check "  the driver has attached again, too" client monitor wait-driver 5
    end "$sound"
    sounds_right "the next sound is on target"
    stop_router
}

refused_version() { exits 3 vspk status; }
check_version() {
    start_router version --mode always || { fail "the router runs"; return; }
    cp "$STAGED_BROKER" "$TEMP/broker" || return
    cp "$TOOLS/vspk-broker-next" "$STAGED_BROKER"
    devctl install || fail "install a broker of another version"
    stop_daemon  # installed again
    check "a broker of another version refuses" eventually 5 refused_version
    sleep 4
    check "  a new router fails" exits 3 vspk run --device "$real" --duration 1
    check "  the running one says so" run grep -m 1 "cannot attach again: the broker refuses" \
        "$TEMP/version.jsonl"
    check "  Virtual Speakers stays" tone --wait-present 0
    cp "$TEMP/broker" "$STAGED_BROKER"
    devctl install || fail "install the right broker"
    stop_daemon
    mark version
    recovered "the right broker is back: the router plays again" "attached to the broker again"
    check "  the driver has attached again, too" client monitor wait-driver 5
    sounds_right "the next sound is on target"
    stop_router
}

clean_up() {
    stop_router
    if [ -f "$TEMP/broker" ] && ! cmp -s "$TEMP/broker" "$STAGED_BROKER"; then
        cp "$TEMP/broker" "$STAGED_BROKER"
        devctl install || echo "     the right broker could not be installed"
    fi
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
    check "the output still runs at $rate Hz" [ "$(output_rate "$real")" = "$rate" ]
    exit $failed
}
main
