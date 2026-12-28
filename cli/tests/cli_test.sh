#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Exit codes and messages of the built program, as far as they need neither a broker nor audio.
# Never starts an output: the only device it names does not exist.
#
#   cli_test.sh VSPK development|release
set -uo pipefail

vspk=$1 variant=$2
base=io.github.jederneim.vspk
work=$(mktemp -d "${TMPDIR:-/tmp}/vspk-cli-test.XXXXXX")
trap 'rm -rf "$work"' EXIT
failed=0

fail() {
    echo "FAIL $*"
    sed 's/^/     /' "$work/out" "$work/err"
    failed=1
}
# expect CODE ARGUMENT...: an error also needs a message on standard error, and only there.
expect() {
    local wanted=$1 code
    shift
    "$vspk" "$@" >"$work/out" 2>"$work/err"
    code=$?
    if [[ $code != "$wanted" ]]; then
        fail "vspk $*: exit code $code instead of $wanted"
    elif [[ $wanted != 0 && ! -s $work/err ]]; then
        fail "vspk $*: no message"
    elif [[ $wanted != 0 && -s $work/out ]]; then
        fail "vspk $*: writes to standard output"
    else
        echo "ok   vspk $*: $code"
    fi
}

expect 0 --help
grep -q unconfigure "$work/out" || fail "--help prints no usage"

expect 2 nonsense
expect 2 devices more
expect 1 daemon
grep -q launchd "$work/err" || fail "daemon does not say who starts it"
expect 2 set
expect 2 set --hold
expect 2 set --rendering stereo
if [[ $variant = development ]]; then
    expect 2 run
    expect 2 run --device
    expect 2 run --device x --mode sometimes
    expect 2 run --device x --mode apps
    expect 2 run --device x --mode on-demand --app com.example.app
    expect 2 run --device x --mode on-demand --hold -1
    expect 2 run --device x --margin -5
    expect 2 run --device x --gain 17
    expect 2 run --device x --unknown
    expect 2 dump "$work/ring.wav"
    expect 2 dump --seconds 0 "$work/ring.wav"
    [[ ! -e $work/ring.wav ]] || fail "a usage error leaves a file"
else
    # SPEC 7.1: their code is not there at all.
    expect 2 run
    grep -q "unknown command: run" "$work/err" || fail "run is known"
    expect 2 run --device x --record "$work/out.wav" --duration 1
    expect 2 dump --seconds 1 "$work/ring.wav"
    [[ ! -e $work/ring.wav && ! -e $work/out.wav ]] || fail "a file was written"
    "$vspk" --help > "$work/out"
    grep -qE '\b(run|dump)\b|--record' "$work/out" && fail "the usage names development commands"
    nm -a "$vspk" > "$work/out" 2> "$work/err" || fail "nm"
    grep -q vspk_monitor_open "$work/out" || fail "nm shows no functions, so it proves nothing"
    grep -E 'vspk_monitor_read|WavWriter|run_router|ControlReader' "$work/out" &&
        fail "code of the development commands"
    strings -a "$vspk" > "$work/out"
    grep -qE -- '--record|--control|OUT\.wav' "$work/out" && fail "texts of the development commands"
fi

expect 0 devices
grep -q "$base" "$work/out" && fail "lists Virtual Speakers"
expect 0 devices --json
/usr/bin/python3 - "$work/out" <<'PYTHON' || fail "devices --json is no JSON"
import json, sys
text = open(sys.argv[1]).read()
try:
    json.loads(text)
except ValueError:
    [json.loads(line) for line in text.splitlines()]
PYTHON

if [[ $variant = development ]]; then
    expect 5 run --device "no such output" --duration 1
    expect 5 run --device "no such output" --mode on-demand --duration 1
fi

if [[ -e /Library/LaunchDaemons/$base.broker.plist ]]; then
    echo "skip without a broker: Virtual Speakers is installed"
else
    expect 1 status
    expect 1 status --json
    expect 1 set --hold 5
    grep -q daemon "$work/err" || fail "set does not say what is missing"
    expect 1 set --hrtf "$work/missing.sofa"
    expect 1 unconfigure
    [[ $variant = release ]] || expect 1 dump --seconds 1 "$work/ring.wav"
fi
exit $failed
