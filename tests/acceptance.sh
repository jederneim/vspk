#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# The acceptance run: builds, runs the unit tests, installs the build on this machine and on the test
# Mac, runs every live test that needs nobody there, uninstalls and prints a summary. The two machines
# work side by side. A part that fails does not stop the others. Takes about 125 minutes, or about 80
# with --quick, which leaves out the 30 min sound and idle sleep. Interrupts audio on both machines.
#
#   tests/acceptance.sh [--quick] [--local | --remote] [--only PART,...] [--no-unit]
#
# Parts: broker driver router recovery modes daemon starts load buffers render daemon-starts daemon-load
# daemon-buffers rates steps channels long, and on the test Mac sleep daemon-sleep idle. The routers of the first ones are those of
# `vspk run` and play the downmix. Those of the parts daemon..., rates, steps, channels, long and idle are the installed daemon's, with
# binaural rendering. The part render measures the time of the render callbacks.
#
# The result "paused" means that frames were missed only while the whole machine had stopped, as virtual machines do
# (docs/FINDINGS.md F-127). It is not a failure, but such a part shows less than one that passed.
#
# The settings come from the environment or, for those that are not set there, from the file
# tests/acceptance.conf, which git ignores: lines NAME=VALUE without quotes.
#
#   VSPK_REMOTE                           user@host of the test Mac; without it only this machine
#   VSPK_LOCAL_OUTPUT, VSPK_REMOTE_OUTPUT the output's UID, default: the default output
#   VSPK_..._RATE, VSPK_..._OTHER         its rate and another one it offers, default 48000 and 44100
#   VSPK_..._WANDER                       for USB outputs, see tests/router_stats.py; default 0
#   VSPK_..._LOAD                         numbers of busy threads for the load tests, default 2,4
#   VSPK_..._BUFFERS                      IO buffer sizes for the buffer tests, default 64,256,2048, and
#                                         also 128 and 1024 with the downmix
#
# Exit code: 0 everything passed, 1 something failed, 2 usage. Output in logs/acceptance-*/.
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
usage() { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }
quick= only= unit=1 machines="local remote"
while [ $# -gt 0 ]; do
    case $1 in
    --quick) quick=1 ;;
    --local | --remote) machines=${1#--} ;;
    --only) [ $# -gt 1 ] || usage; only=$2; shift ;;
    --no-unit) unit= ;;
    *) usage ;;
    esac
    shift
done
for part in ${only//,/ }; do
    [[ " broker driver router recovery modes daemon starts load buffers render daemon-starts daemon-load \
daemon-buffers rates steps channels long sleep daemon-sleep idle " == *" $part "* ]] || usage
done
if [ -f "$ROOT/tests/acceptance.conf" ]; then
    while IFS='=' read -r name value; do
        [[ $name =~ ^VSPK_[A-Z_]+$ ]] || continue
        [ -n "${!name+x}" ] || export "$name=$value"
    done < "$ROOT/tests/acceptance.conf"
fi
if [ -z "${VSPK_REMOTE:-}" ]; then
    [ "$machines" != remote ] || { echo "set VSPK_REMOTE=user@host" >&2; exit 2; }
    machines=local
fi
. "$ROOT/tests/live-lib.sh"

log=$ROOT/logs/acceptance-$(date +%Y%m%d-%H%M%S)
mkdir -p "$log"
copy=$(mktemp -d) || exit 1
workers=() keeper=
finish() {
    trap - EXIT INT TERM
    local worker
    # Each of them uninstalls.
    for worker in ${workers[@]+"${workers[@]}"}; do kill -TERM "$worker" 2> /dev/null; done
    wait
    rm -rf "$copy"
}
trap finish EXIT
trap 'exit 1' INT TERM

selected() { [ -z "$only" ] || [[ ,$only, == *,$1,* ]]; }

# run MACHINE PART COMMAND...: one line in MACHINE.results
run() {
    local machine=$1 part=$2 began=$SECONDS result=pass file=$log/$1-$2.txt
    shift 2
    # In the background, so that a signal is not held up until it ends.
    "$@" > "$file" 2>&1 < /dev/null &
    child=$!
    wait $child || result=FAIL
    [ $result = FAIL ] || ! grep -q '^PAUSED' "$file" || result=paused
    printf '%s %s %s %d\n' "$machine" "$part" $result $((SECONDS - began)) >> "$log/$machine.results"
    printf '%s  %-6s  %-14s  %s\n' "$(date +%H:%M)" "$machine" "$part" $result
    [ $result != FAIL ]
}

# stop_tree PID: ends the scripts below a process; each cleans up after itself
stop_tree() {
    local below
    for below in $(pgrep -P "$1"); do stop_tree "$below"; done
    ps -o command= -p "$1" | grep -q 'bash .*[.]sh' && kill -TERM "$1" 2> /dev/null
}
# The interrupted checks must not go on while this machine is uninstalled.
stop_checks() {
    if [ "$1" = local ]; then
        stop_tree "$child"
    else
        "${SSH[@]}" "$VSPK_REMOTE" "pkill -TERM -f 'bash [.]vspk-tests/'"
    fi
    wait "$child"
}

# Between the tests nothing else keeps the test Mac from falling asleep. Ends with the connection.
keep_awake() {
    [ "$1" = remote ] && [ -z "$keeper" ] || return 0
    mkfifo "$log/keep" && exec 9<> "$log/keep" && rm "$log/keep" || return
    "${SSH[@]}" "$VSPK_REMOTE" "caffeinate -u -t 2; caffeinate -d -i cat" <&9 > /dev/null 2>&1 &
    keeper=$!
    sleep 3
}
let_sleep() { [ -z "$keeper" ] || kill "$keeper" 2> /dev/null; keeper=; }

run_machine() {
    local machine=$1 upper output rate other wander load part
    upper=$(echo "$machine" | tr a-z A-Z)
    setting() { local name=VSPK_${upper}_$1; echo "${!name:-$2}"; }
    output=$(setting OUTPUT "") rate=$(setting RATE 48000) other=$(setting OTHER 44100)
    wander=$(setting WANDER 0) load=$(setting LOAD 2,4)
    local buffers=$(setting BUFFERS "")
    local common=(--rate "$rate" --wander "$wander") live=(--"$machine" --no-install)
    [ -z "$output" ] || common+=(--output "$output")
    local sleeping=(--wander "$wander")
    [ -z "$output" ] || sleeping+=(--output "$output")

    clean() {
        trap - EXIT TERM
        [ -z "${interrupted:-}" ] || stop_checks "$machine"
        keep_awake "$machine"
        run "$machine" uninstall "$ROOT/tools/deploy.sh" --"$machine" uninstall
        let_sleep
    }
    trap clean EXIT
    trap 'interrupted=1; exit 1' TERM

    install() { "$ROOT/tools/deploy.sh" --"$machine" --no-build install; }
    keep_awake "$machine"
    run "$machine" install install || return
    # Installed again after a failure, in case it has left something wrong. The same driver again
    # restarts nothing.
    part() {
        local name=$1
        shift
        selected "$name" || return 0
        run "$machine" "$name" "$@" || install > "$log/$machine-$name-reinstall.txt" 2>&1
    }
    endurance() { "$ROOT/tests/endurance-live.sh" "${live[@]}" -- "${common[@]}" --load "$load" "$@"; }
    binaural() { endurance --with daemon "$@"; }

    part broker "$ROOT/tests/broker-live.sh" "${live[@]}"
    part driver "$ROOT/tests/driver-live.sh" "${live[@]}"
    part router "$ROOT/tests/router-live.sh" "${live[@]}" -- "${common[@]}"
    part recovery "$ROOT/tests/recovery-live.sh" "${live[@]}" -- "${common[@]}" --other "$other"
    part modes "$ROOT/tests/modes-live.sh" "${live[@]}" -- "${common[@]}" --other "$other"
    local daemon=(--rate "$rate" --other "$other")
    [ -z "$output" ] || daemon+=(--output "$output")
    part daemon "$ROOT/tests/daemon-live.sh" "${live[@]}" -- "${daemon[@]}"
    part starts endurance --only starts
    part load endurance --only load --load-seconds 60
    part buffers endurance --only buffers --buffers "${buffers:-64,128,256,1024,2048}"
    part render "$ROOT/tests/render-live.sh" --"$machine"
    part daemon-starts binaural --only starts
    part daemon-load binaural --only load
    part daemon-buffers binaural --only buffers --buffers "${buffers:-64,256,2048}"
    part rates binaural --only rates
    part steps binaural --only steps
    part channels binaural --only channels
    [ -n "$quick" ] || part long binaural --only long
    if [ "$machine" = remote ]; then
        let_sleep
        part sleep "$ROOT/tests/sleep-live.sh" --no-install -- "${sleeping[@]}"
        part daemon-sleep "$ROOT/tests/sleep-live.sh" --no-install -- --with daemon "${sleeping[@]}"
        [ -n "$quick" ] || part idle "$ROOT/tests/sleep-live.sh" --no-install -- --with daemon --only idle \
            "${sleeping[@]}"
    fi
}

summary() {
    local machine part result seconds
    echo
    printf '%-8s %-14s %-6s %s\n' machine part result minutes
    cat "$log"/*.results | while read -r machine part result seconds; do
        printf '%-8s %-14s %-6s %5.1f\n' "$machine" "$part" "$result" "$(bc <<< "scale=1; $seconds / 60")"
        [ "$result" = pass ] ||
            grep -hE '^(FAIL|PAUSED|error:)|\*\*\*Failed|skipped an IO cycle' \
                "$log/$machine-$part.txt" | head -12 | cut -c 1-200 | sed 's/^/             /'
    done
}

# Read as a whole before it runs, so that this file can be edited meanwhile.
main() {
    echo "output: $log"
    if [ -n "$unit" ]; then
        ctest=$(sed -n 's/^CMAKE_CTEST_COMMAND:INTERNAL=//p' "$BUILD_DIR/CMakeCache.txt")
        build_and_test() { cmake --build "$BUILD_DIR" -j 4 && "$ctest" --test-dir "$BUILD_DIR" -j3 --output-on-failure; }
        run build unit build_and_test
    fi
    if take_build "$copy" > "$log/copy.txt" 2>&1; then
        export VSPK_SNAPSHOT=$copy
        for machine in $machines; do
            ( run_machine "$machine" ) &  # bash 3.2 runs its EXIT trap only in a subshell of its own
            workers+=($!)
        done
        wait
        workers=()
    else
        echo "build copy FAIL 0" >> "$log/build.results"
    fi
    summary | tee "$log/summary.txt"
    if grep -q " FAIL " "$log"/*.results ||
        [ "$(cat "$log"/*.results | grep -c " uninstall pass ")" != "$(wc -w <<< "$machines" | tr -d ' ')" ]
    then
        echo "SOMETHING FAILED"
        exit 1
    fi
    if grep -q " paused " "$log"/*.results; then
        echo "everything passed, but a machine had paused"
    else
        echo "everything passed"
    fi
    exit 0
}
main
