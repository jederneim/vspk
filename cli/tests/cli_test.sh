#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Exit codes and messages of the built program, as far as they need neither a broker nor audio.
# Never starts an output: the only device it names does not exist.
#
#   cli_test.sh VSPK
set -uo pipefail

vspk=$1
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

expect 2 import-hrtf file.sofa
expect 1 import-hrtf </dev/null
expect 1 import-hrtf <"$0"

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

expect 5 run --device "no such output" --duration 1
expect 5 run --device "no such output" --mode on-demand --duration 1

if [[ -e /Library/LaunchDaemons/$base.broker.plist ]]; then
    echo "skip without a broker: Virtual Speakers is installed"
else
    expect 1 status
    expect 1 status --json
    expect 1 unconfigure
    expect 1 dump --seconds 1 "$work/ring.wav"
fi
exit $failed
