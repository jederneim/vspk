#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the installed router and CLI on one output of this machine, with quiet tones and silence.
# Needs devctl and the staging directory, and somebody logged in at the console; restarts
# the broker, not coreaudiod. Prints one line per check, exits nonzero if one fails. Run by
# tests/router-live.sh.
#
#   router-checks.sh TOOLS [--long SECONDS] [--rate HZ] [--starts N] [--wander FRAMES]
#                   [--output UID]
#
# TOOLS holds vspk-tone, the Python scripts and checks-lib.sh; the statistics are left in
# TOOLS/results. --long is the length of the sound for the latency (default 30), --rate the rate the
# output must have (default 48000), --starts how many sounds are started (default 20). --wander is for
# outputs whose time stamps wander, see router_stats.py. --output is the output to use instead of the
# default one.
#
# The router runs as a LaunchAgent: from a terminal, an output that also has an input would ask for
# the microphone (F-40, F-41).
set -uo pipefail
usage() { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
TOOLS=$1
shift
long=30 rate=48000 starts=20 wander=0 output=
while [ $# -gt 1 ]; do
    case $1 in
    --long) long=$2 ;;
    --rate) rate=$2 ;;
    --starts) starts=$2 ;;
    --wander) wander=$2 ;;
    --output) output=$2 ;;
    *) usage ;;
    esac
    shift 2
done
[ $# = 0 ] || usage
. "$TOOLS/checks-lib.sh"

VSPK=$HOME/.vspk-staging/vspk
VIRTUAL=$BASE.driver.speakers
LABEL=$BASE.test.router
DOMAIN=gui/$(id -u)

vspk() { run "$VSPK" "$@"; }
exits() {  # exits CODE COMMAND...
    local wanted=$1 status=0
    shift
    "$@" || status=$?
    [ $status = "$wanted" ] || { echo "exit $status, not $wanted" >> "$TEMP/out"; return 1; }
}
stats() { run /usr/bin/python3 "$TOOLS/router_stats.py" "$@"; }
stats_say() { stats "$@"; local status=$?; sed 's/^/     /' "$TEMP/out"; return $status; }
status_is() {  # status_is LINE...
    vspk status && shows "$@"
}
eventually() {  # eventually SECONDS COMMAND...
    local tries=$(($1 * 5)) i
    shift
    for ((i = 0; i < tries; i++)); do
        if "$@" > /dev/null; then return 0; fi
        sleep 0.2
    done
    "$@"
}
output_rate() {
    "$VSPK" devices --json | /usr/bin/python3 -c \
        'import json, sys; print([d["rate"] for d in json.load(sys.stdin) if d["uid"] == sys.argv[1]][0])' \
        "$1"
}

# ---- The router as a LaunchAgent. Its files are $TEMP/NAME.{jsonl,wav,err}.

start_router() {  # start_router NAME ARGUMENT...
    local name=$1 plist=$TEMP/$LABEL.plist argument
    shift
    stop_router
    {
        printf '<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict>\n'
        printf '<key>Label</key><string>%s</string>\n<key>RunAtLoad</key><true/>\n' "$LABEL"
        printf '<key>ProcessType</key><string>Interactive</string>\n'
        printf '<key>StandardErrorPath</key><string>%s</string>\n' "$TEMP/$name.err"
        # The clock offsets go to the test's directory instead of the user's.
        printf '<key>EnvironmentVariables</key><dict><key>HOME</key><string>%s</string></dict>\n' \
            "$TEMP/home"
        printf '<key>ProgramArguments</key><array>\n'
        for argument in "$VSPK" run --device "$output" --stats "$TEMP/$name.jsonl" "$@"; do
            printf '<string>%s</string>\n' \
                "$(printf %s "$argument" | sed 's/&/\&amp;/g; s/</\&lt;/g')"
        done
        printf '</array></dict></plist>\n'
    } > "$plist"
    run launchctl bootstrap "$DOMAIN" "$plist" || return 1
    eventually 10 running_once "$name" || {
        cat "$TEMP/$name.err" >> "$TEMP/out"
        return 1
    }
}
running_once() { [ -f "$TEMP/$1.jsonl" ] && grep -q '"state":"running"' "$TEMP/$1.jsonl"; }
job() { launchctl print "$DOMAIN/$LABEL" 2> /dev/null; }
router_ended() { ! job | grep -q 'pid = '; }
# Ends it with SIGTERM if it still runs. Sets $exit_code.
stop_router() {
    exit_code=none
    job > /dev/null || return 0
    router_ended || launchctl kill TERM "$DOMAIN/$LABEL"
    eventually 10 router_ended
    exit_code=$(job | sed -n 's/^.*last exit code = \([0-9]*\).*$/\1/p')
    launchctl bootout "$DOMAIN/$LABEL" 2> /dev/null
    eventually 10 job_gone
}
job_gone() { ! job > /dev/null; }
router_exits() {  # router_exits CODE NAME
    stop_router
    cp "$TEMP/$2.err" "$TEMP/out"
    [ "$exit_code" = "$1" ] || { echo "exit $exit_code, not $1" >> "$TEMP/out"; return 1; }
}

# ---- Checks

check_commands() {
    local device
    check "not configured, no router" status_is "configured=false" "router_pid=0"
    check "devices lists the output" run grep -qF "\"uid\":\"$output\"" <("$VSPK" devices --json)
    check "an unknown output: exit 5" exits 5 vspk run --device "no such device"
    check "Virtual Speakers as the output: exit 1" exits 1 vspk run --device "$VIRTUAL"
    check "another mode: exit 2" exits 2 vspk run --device "$output" --mode apps
    check "nothing to record: exit 1" exits 1 vspk dump --seconds 0.1 "$TEMP/nothing.wav"
}

check_start() {
    check "the router runs" start_router main --check || exit 1
    routed_since=$(date +%s)
    check "Virtual Speakers appears" tone --wait-present 5
    sleep 0.5
    "$VSPK" devices --json > "$TEMP/devices"
    check "  but not among the outputs" exits 1 run grep -F "$VIRTUAL" "$TEMP/devices"
    vspk status
    reported=$(sed -n 's/^reported_latency=//p' "$TEMP/out")
    check "  with the output's rate and the reported latency, $reported frames" \
        look "rate=$rate" "latency=$reported"
    check "status: configured, running, $rate Hz" \
        status_is "configured=true" "state=\"running\"" "rate=$rate" "mode=\"always\""
    check "a second router: exit 4" exits 4 vspk run --device "$output"
    check "unconfigure while it runs: exit 4" exits 4 vspk unconfigure
    # Only an app that plays keeps the Mac awake (F-27, F-28).
    router_pid=$(vspk status; sed -n 's/^router_pid=//p' "$TEMP/out")
    pmset -g assertions > "$TEMP/assertions"
    check "the running output does not keep the Mac awake" \
        exits 1 run grep -E "Created for PID: $router_pid\b" "$TEMP/assertions"
}

# Once, on macOS 27.3, the control loop stood still for the first 30 s (F-79). If it happens again,
# the sample shows what it waits for.
check_loop() {
    if eventually 3 grep -q '"event":"status"' "$TEMP/main.jsonl"; then
        ok "the control loop runs"
        return
    fi
    run sample "$router_pid" 1 -file "$TEMP/sample.err"
    fail "the control loop runs; see sample.err"
}

check_starts() {
    local i left
    # Until the output's clock has been measured (F-70) and its time stamps are smoothed with it.
    left=$((routed_since + 45 - $(date +%s)))
    [ $left -le 0 ] || sleep $left
    check "the output's clock has been measured" \
        run grep -m 1 '"offset_source":"measured"' "$TEMP/main.jsonl"
    for ((i = 0; i < starts; i++)); do
        tone --seconds 1.6 --gain 0 || fail "sound $i"
        sleep 0.7
    done
    sleep 1
    check "$starts sounds start on target, no frame late, lost or skipped" \
        stats_say "$TEMP/main.jsonl" starts "$starts" --wander "$wander"
}

check_latency() {
    tone --seconds "$long" --gain 0
    sleep 1.5
    check "the latency stays within 1 ms for $long s" \
        stats_say "$TEMP/main.jsonl" latency $((long - 5))
    check "SIGTERM ends the router, --check passes" router_exits 0 main
    sed -n '$s/^/     /p' "$TEMP/main.err"
    check "  the device stays" status_is "configured=true" "router_pid=0"
    check "  the clock offset is saved" \
        grep -q "<real>" "$TEMP/home/Library/Application Support/$BASE/rate-offsets.plist"
}

# hear NAME EXPECTED: what comes out while 8 tones play. The router joins the running sound.
hear() {
    local result=0
    start sound "$TONE" --seconds 7 --channels 8 --gain 0.02
    sleep 0.5
    start_router "$1" --record "$TEMP/$1.wav" --duration 4 || result=1
    if [ "$1" = levels ]; then
        vspk dump --seconds 1 "$TEMP/ring.wav" || result=1
        cp "$TEMP/out" "$TEMP/dump"
    fi
    [ $result = 0 ] && eventually 10 router_ended > /dev/null
    stop_router
    end "$last"
    [ $result = 0 ] && run /usr/bin/python3 "$ANALYZE" "$TEMP/$1.wav" --from 2.5 --gain 0.02 \
        --expect="$2"
}
mix() {  # mix FACTOR: the downmix with a gain of 0.5
    /usr/bin/python3 -c 'import sys
a = 0.5 * float(sys.argv[1]); b = a * 0.5 ** 0.5
print(",".join("%d*%.6f+3*%.6f+%d*%.6f+%d*%.6f" % (c, a, b, 5 + d, b, 7 + d, b)
               for c, d in ((1, 0), (2, 1))))' "$1"
}
check_levels() {
    check "levels of the downmix" hear levels "$(mix 1)"
    check "  dump of the ring at the same time" run /usr/bin/python3 "$ANALYZE" \
        "$TEMP/ring.wav" --gain 0.02 --expect 1,2,3,4,5,6,7,8 --from 0.3
    tone --set-volume 0.5
    check "volume at half: -18.06 dB" hear half "$(mix 0.125)"
    tone --set-volume 1
    tone --set-mute 1
    check "mute" hear muted "-,-"
    tone --set-mute 0
}

check_broker_death() {
    local sound
    check "the router runs again, with the saved offset" start_router broker || return
    check "  from the start" run grep -m 1 '"offset_source":"saved"' "$TEMP/broker.jsonl"
    start sound "$TONE" --seconds 12 --gain 0
    sound=$last
    eventually 5 status_is "io_running=true"
    sleep 1.5
    devctl restart-broker || fail "restart-broker"
    check "the broker is killed during a sound: attached again" \
        eventually 5 grep -q "attached to the broker again" "$TEMP/broker.err"
    check "  and it plays within 5 s" eventually 5 playing_again
    end "$sound"
    sleep 1
    tone --seconds 2.5 --gain 0
    sleep 1
    check "  the next sound is on target" stats_say "$TEMP/broker.jsonl" latency 0
    router_exits 0 broker || fail "SIGTERM ends the router"
}
# After the last restart there is a status that shows it playing.
playing_again() {
    awk '/"event":"restart"/ { seen = 1 } seen && /"event":"status".*"playing":true/ { good = 1 }
         END { exit !good }' "$TEMP/broker.jsonl"
}

clean_up() {
    stop_router
    if [ -n "$volume" ]; then
        tone --set-volume "$volume"
        tone --set-mute "$muted"
    fi
    "$VSPK" unconfigure 2> /dev/null
    mkdir -p "$TOOLS/results"
    cp "$TEMP"/*.jsonl "$TEMP"/*.err "$TOOLS/results"
    clean_up_checks
}

main() {
    local now
    volume= muted=
    stay_awake
    remember_default_output
    output=${output:-$default}
    [ -n "$output" ] && [ "$output" != "$VIRTUAL" ] || { fail "no output to test with"; exit 1; }
    now=$(output_rate "$output")
    [ "$now" = "$rate" ] || { fail "the output runs at $now Hz, not $rate"; exit 1; }
    trap clean_up EXIT
    devctl reset-state || { fail "reset-state"; exit 1; }
    client monitor wait-driver 10
    check_commands
    check_start
    check_loop
    look
    volume=$(sed -n 's/^volume=//p' "$TEMP/out")
    muted=$(sed -n 's/^muted=//p' "$TEMP/out")
    tone --set-volume 1
    tone --set-mute 0
    check_starts
    check_latency
    check_levels
    check_broker_death
    check "unconfigure" exits 0 vspk unconfigure
    check "  hides the device" tone --wait-absent 5
    check "the output still runs at $rate Hz" [ "$(output_rate "$output")" = "$rate" ]
    exit $failed
}
main
