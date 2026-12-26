#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the installed driver on this machine, with the test client as the router. Needs devctl and
# the staging directory; interrupts audio, and restarts coreaudiod once. Prints one line per check,
# exits nonzero if one fails. Run by tests/driver-live.sh.
#
#   driver-checks.sh TOOLS     TOOLS holds vspk-tone and analyze_wav.py
set -uo pipefail
PATH=/usr/bin:/bin:/usr/sbin:/sbin

BASE=io.github.jederneim.vspk
DEVCTL=/Library/PrivilegedHelperTools/$BASE.devctl
CLIENT=$HOME/.vspk-staging/vspk-testclient
[ $# = 1 ] || { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }
TONE=$1/vspk-tone
ANALYZE=$1/analyze_wav.py
TEMP=$(mktemp -d) || exit 1
failed=0
jobs=()

ok() { echo "ok   $1"; }
fail() { echo "FAIL $1"; failed=1; [ ! -s "$TEMP/out" ] || sed 's/^/     | /' "$TEMP/out"; }
check() {  # check DESCRIPTION COMMAND...
    local what=$1
    shift
    if "$@"; then ok "$what"; else fail "$what"; fi
}
run() { "$@" < /dev/null > "$TEMP/out" 2>&1; }
client() { run "$CLIENT" "$@"; }
tone() { run "$TONE" "$@"; }
devctl() { run sudo -n "$DEVCTL" "$@"; }
shows() {  # shows LINE...: all of these are in the last output
    local line
    for line in "$@"; do
        grep -qxF -- "$line" "$TEMP/out" || { echo "     missing: $line"; return 1; }
    done
}
look() { tone --show && shows "$@"; }
published() { client monitor driver && shows "$@"; }
detail() { sed -n "s/^$1/$1/p" "$TEMP/out" | tail -1; }

# In the background, with the output in $TEMP/NAME. Sets $last.
start() {
    local name=$1
    shift
    "$@" < /dev/null > "$TEMP/$name" 2>&1 &
    last=$!
    jobs+=("$last")
}
finish() { wait "$1" 2> /dev/null; }
end() { kill "$1" 2> /dev/null; finish "$1"; }
says() {  # says NAME PATTERN [COUNT]: waits up to 10 s
    local i
    for i in {1..200}; do
        [ "$(grep -Ec -- "$2" "$TEMP/$1")" -lt "${3:-1}" ] || return 0
        sleep 0.05
    done
    cp "$TEMP/$1" "$TEMP/out"
    return 1
}

driver_pid() {
    ps -axo pid=,user=,command= |
        awk '$2 == "_coreaudiod" && /[(]VirtualSpeakers\.driver/ { print $1 }'
}
audio_pids() { pgrep -x -u _coreaudiod coreaudiod; driver_pid; }
default_output() { "$TONE" --default | sed 's/^default=//'; }

cleanup() {
    local job now
    for job in ${jobs[@]+"${jobs[@]}"}; do kill "$job" 2> /dev/null; done
    now=$(default_output)
    if [ "$now" != "$default" ]; then
        echo "     the default output became $now; restoring it"
        "$TONE" --device "$default" --set-default
    fi
    rm -rf "$TEMP"
}

# ---- Checks

check_identity() {
    # The state may be from an earlier run. This also restarts the broker.
    devctl reset-state || { fail "reset-state"; exit 1; }
    check "the driver attaches to a new broker" client monitor wait-driver 10
    detail "driver attached"
    check "not configured: hidden" tone --wait-absent 2
    start router "$CLIENT" router config 48000,44100 notify follow 600
    router=$last
    check "configured: appears" tone --wait-present 5
    detail after
    sleep 0.3
    check "name, UIDs, one output stream, no input" look "name=Virtual Speakers" \
        "uid=$BASE.driver.speakers" "model_uid=$BASE.driver.model.speakers" "streams=1 out, 0 in"
    check "8 channels, L R C LFE Ls Rs Rls Rrs" look "format=8 ch, 32 bit float interleaved, 48000 Hz" \
        "layout=1,2,3,4,5,6,33,34"
    # The HAL sorts the device's rates.
    check "rates and latency as published" look "rates=44100,48000" "format_rates=48000,44100" \
        "rate=48000" "latency=100"
}

# play_and_record EXPECTED TONE_ARGUMENT...
play_and_record() {
    local expected=$1 result=0
    shift
    start sound "$TONE" --seconds 2 "$@"
    client monitor wait-start 5 hold 0.4 record 0.6 "$TEMP/ring.wav" driver || result=1
    finish "$last" || result=1
    [ $result = 0 ] || { cat "$TEMP/sound" >> "$TEMP/out"; return 1; }
    run /usr/bin/python3 "$ANALYZE" "$TEMP/ring.wav" --expect "$expected"
}
check_channels() {
    local n expected
    # The output unit plays one channel on both stereo channels.
    check "1 channel without a layout: L and R" play_and_record "1,1,-,-,-,-,-,-" --channels 1
    for n in 2 3 4 5 6 7 8; do
        expected=$(for i in 1 2 3 4 5 6 7 8; do [ $i -le $n ] && echo $i || echo -; done | paste -sd , -)
        check "$n channels without a layout: $expected" play_and_record "$expected" --channels $n
    done
    check "stereo" play_and_record "1,2,-,-,-,-,-,-" --layout stereo
    check "5.1, L R C LFE Ls Rs" play_and_record "1,2,3,4,5,6,-,-" --layout mpeg51a
    check "5.1, C L R Ls Rs LFE" play_and_record "2,3,1,6,4,5,-,-" --layout mpeg51d
    check "7.1, L R C LFE Ls Rs Rls Rrs" play_and_record "1,2,3,4,5,6,7,8" --layout mpeg71c
    check "7.1, L R C LFE Rls Rrs Ls Rs" play_and_record "1,2,3,4,7,8,5,6" --layout wave71
}

check_rates() {
    check "a client's rate goes through the router" tone --set-rate 44100
    detail rate=
    check "  the router was asked" says router "^asked for 44100 Hz"
    check "  the device has it" look "rate=44100" "format=8 ch, 32 bit float interleaved, 44100 Hz"
    check "  sound at 44.1 kHz" play_and_record "1,2,3,4,5,6,7,8" --channels 8
    start sound "$TONE" --seconds 5 --channels 8
    local sound=$last
    start watch "$CLIENT" monitor wait-start 5 wait-start 8 hold 0.5 record 0.6 "$TEMP/ring.wav"
    says watch "^started: 44100" || fail "sound starts"
    sleep 1
    tone --set-rate 48000
    check "a rate change during a sound: starts anew" says watch "^started: 48000"
    detail rate=
    check "  and goes on" finish "$last"
    check "  as the driver is told: 48 kHz" look "rate=48000"
    end "$sound"
    end "$router"

    client monitor hold 0.2
    tone --set-rate 44100
    check "without a router the device changes by itself" look "rate=44100"
    detail rate=
    sleep 1
    check "  and stays" look "rate=44100"
    check "a router that attaches decides again" \
        client router config 48000,44100 notify hold 1
    check "  48 kHz" look "rate=48000"
}

check_presence() {
    # The HAL now sets the rate it remembers, 48 kHz. That is no wish of a client.
    client router unconfigure notify
    sleep 0.5
    start router "$CLIENT" router config 44100,48000 notify follow 1.5
    router=$last
    sleep 1
    check "the rate that the HAL restores does not change the output" look "rate=44100"
    finish "$router"
    check "  the router was not asked" [ "$(grep -c asked "$TEMP/router")" = 0 ]
    check "unconfigured" client router unconfigure notify
    check "  disappears" tone --wait-absent 5
    detail after
    check "configured with other rates" client router config 96000,88200,48000 notify hold 0.5
    check "  appears" tone --wait-present 5
    sleep 0.5
    check "  with the new rates" look "rate=96000" "rates=48000,88200,96000" \
        "format_rates=96000,88200,48000" "format=8 ch, 32 bit float interleaved, 96000 Hz"
    check "  sound at 96 kHz" play_and_record "1,2,3,4,5,6,7,8" --channels 8
    start sound "$TONE" --seconds 4 --channels 2
    client monitor wait-start 5 || fail "sound starts"
    client router unconfigure notify
    check "unconfigured during a sound: disappears" tone --wait-absent 5
    client router config 48000,44100 notify hold 1
    check "configured again: appears" tone --wait-present 5
    finish "$last"
    check "  sound" play_and_record "1,2,-,-,-,-,-,-" --channels 2
    check "back to 48 kHz" look "rate=48000" "rates=44100,48000"
}

check_clock() {
    start sound "$TONE" --seconds 14 --channels 2 --gain 0
    local sound=$last
    client monitor wait-start 5
    check "the clock follows a request step by step" client router clock 10 4
    detail clock:
    sleep 5
    client monitor driver
    check "  without a router it returns to nominal" grep -Eq "[+-]0\.00 ppm" "$TEMP/out"
    end "$sound"
    # A request that is there before IO starts is taken at once.
    client router request 30 48000
    start sound "$TONE" --seconds 1 --channels 2 --gain 0
    client monitor wait-start 5 driver
    check "a sound starts with the requested clock" grep -Fq "+30.00 ppm" "$TEMP/out"
    finish "$last"
}

check_volume() {
    local before
    tone --set-volume 0.5
    tone --set-mute 1
    check "volume and mute are published" published "gain=0.125000" "muted=1"
    sleep 1.5
    before=$(audio_pids)
    devctl restart-audio || fail "restart-audio"
    check "coreaudiod restarts, the driver attaches again" client monitor wait-driver 20 hold 0.5
    detail "driver attached"
    check "  the device returns without a router" tone --wait-present 10
    detail after
    sleep 1
    [ "$before" != "$(audio_pids)" ] || fail "coreaudiod was not restarted"
    check "  volume and mute are kept" look "volume=0.5000" "volume_db=-18.06" "muted=1"
    check "  and published" published "gain=0.125000" "muted=1"
    tone --set-volume 1
    tone --set-mute 0
    check "full volume" published "gain=1.000000" "muted=0"
    tone --set-volume 0
    check "volume 0 is silence" published "gain=0.000000"
    tone --set-volume 1
}

check_broker_death() {
    local before sound i
    before=$(audio_pids)
    start sound "$TONE" --seconds 20 --channels 8
    sound=$last
    client monitor wait-start 5 || fail "sound starts"
    for i in 1 2 3; do
        start watch "$CLIENT" monitor reattach 5 wait-driver 5 wait-start 5 hold 0.2 \
            record 0.6 "$TEMP/ring.wav"
        says watch "^waiting" || fail "the monitor attaches"
        devctl restart-broker || fail "restart-broker"
        finish "$last"
        cp "$TEMP/watch" "$TEMP/out"
        check "broker killed during a sound ($i): the driver attaches again" \
            shows "started: 48000 Hz"
        detail "attached again"
        detail "driver attached"
        check "  and the sound goes on" run /usr/bin/python3 "$ANALYZE" "$TEMP/ring.wav" \
            --expect 1,2,3,4,5,6,7,8
    done
    end "$sound"
    check "  coreaudiod and the driver process are the same" [ "$before" = "$(audio_pids)" ]
}

check_garbage() {
    local before garbage i
    before=$(audio_pids)
    # While sounds start, run and stop.
    start garbage "$CLIENT" router garbage 8
    garbage=$last
    for i in 1 2 3; do tone --seconds 2 --channels 8; done
    finish "$garbage"
    cp "$TEMP/garbage" "$TEMP/out"
    check "8 s of garbage in the memory during sounds" grep "rounds of garbage" "$TEMP/garbage"
    check "  coreaudiod and the driver process survive" [ "$before" = "$(audio_pids)" ]
    devctl reset-state || fail "reset-state"
    client monitor wait-driver 10
    check "  a new broker and a configuration" client router config 48000,44100 notify hold 1
    check "  the device is right again" look "rate=48000" "rates=44100,48000"
    check "  and has sound" play_and_record "1,2,3,4,5,6,7,8" --channels 8
    check "  still the same processes" [ "$before" = "$(audio_pids)" ]
}

main() {
    # A Mac that is only reached over ssh would fall asleep.
    caffeinate -u -t 2
    caffeinate -i -w $$ < /dev/null > /dev/null 2>&1 &
    default=$(default_output)
    trap cleanup EXIT
    check_identity
    check_channels
    check_rates
    check_presence
    check_clock
    check_volume
    check_broker_death
    check_garbage
    client router unconfigure notify
    check "unconfigured at the end: hidden" tone --wait-absent 5
    exit $failed
}
main "$@"
