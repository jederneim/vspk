#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Exit codes and messages of the built program, as far as they need neither a broker nor audio.
# Never starts an output: the only device it names does not exist.
#
#   cli_test.sh VSPK development|release DIRECTORY_OF_THE_HRTFS
set -uo pipefail

vspk=$1 variant=$2 data=$3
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
    expect 2 render --downmix "$0" "$work/out.wav"
    grep -q "unknown command: render" "$work/err" || fail "render is known"
    [[ ! -e $work/ring.wav && ! -e $work/out.wav ]] || fail "a file was written"
    "$vspk" --help > "$work/out"
    grep -qE '\b(run|dump|render)\b|--record' "$work/out" && fail "the usage names development commands"
    nm -a "$vspk" > "$work/out" 2> "$work/err" || fail "nm"
    grep -q vspk_monitor_open "$work/out" || fail "nm shows no functions, so it proves nothing"
    grep -E 'vspk_monitor_read|WavWriter|run_router|ControlReader|WavReader|read_wav|__Z6render' "$work/out" &&
        fail "code of the development commands"
    strings -a "$vspk" > "$work/out"
    grep -qE -- '--record|--control|OUT\.wav' "$work/out" && fail "texts of the development commands"
fi

expect 2 import-hrtf file.sofa
expect 1 import-hrtf </dev/null
expect 1 import-hrtf <"$0"

if [[ $variant = development ]]; then
/usr/bin/python3 - "$work" <<'PYTHON' || fail "cannot write the WAV files"
import struct, sys, wave
# Clicks on L, at frame 0, and on LFE.
for name, channels, rate in (("in", 8, 44100), ("fast", 8, 192000), ("nine", 9, 48000), ("slow", 8, 4000)):
    with wave.open(f"{sys.argv[1]}/{name}.wav", "wb") as f:
        f.setnchannels(channels)
        f.setsampwidth(2)
        f.setframerate(rate)
        first = [16384] + [0] * (channels - 1)
        second = [0, 0, 0, 16384] + [0] * (channels - 4)
        f.writeframes(b"".join(struct.pack(f"<{channels}h", *x)
                               for x in [first] + [[0] * channels] * 499 + [second] + [[0] * channels] * 99))
PYTHON
in=$work/in.wav out=$work/out.wav head=$data/KU100.vhrtf
expect 2 render
expect 2 render --hrtf "$head" "$in"
expect 2 render "$in" "$out"
expect 2 render --hrtf "$head" --set gain "$in" "$out"
expect 2 render --hrtf "$head" --set gain=x "$in" "$out"
expect 2 render --hrtf "$head" --set gain=99 "$in" "$out"
expect 2 render --hrtf "$head" --set nothing=1 "$in" "$out"
expect 2 render --hrtf "$head" --unknown "$in" "$out"
expect 1 render --hrtf "$work/missing" "$in" "$out"
expect 1 render --hrtf "$in" "$in" "$out"
expect 1 render --hrtf "$head" "$work/missing" "$out"
expect 1 render --hrtf "$head" "$work/nine.wav" "$out"
expect 1 render --hrtf "$head" "$work/slow.wav" "$out"
expect 1 render --hrtf "$head" --room "$head" "$in" "$out"
[[ ! -e $out ]] || fail "a failed render leaves a file"
expect 0 render --hrtf "$head" --room none "$in" "$work/none.wav"
expect 0 render --hrtf "$head" "$in" "$work/synthetic.wav"
expect 0 render --hrtf "$head" --room "$data/KU100-room.vhrtf" "$work/fast.wav" "$work/measured.wav"
expect 0 render --downmix "$in" "$work/downmix.wav"
/usr/bin/python3 - "$work" <<'PYTHON' || fail "render writes something wrong"
import array, struct, sys
def read(name):
    b = open(f"{sys.argv[1]}/{name}.wav", "rb").read()
    channels, rate = struct.unpack("<HI", b[22:28])
    a = array.array("f", b[b.index(b"data") + 8:])
    assert channels == 2 and len(a) % 2 == 0
    return rate, a[0::2], a[1::2]
def energy(x): return sum(v * v for v in x)
def start(x): return next(i for i, v in enumerate(x) if abs(v) > 0.5 * max(map(abs, x)))
for name, rate in (("none", 44100), ("synthetic", 44100), ("measured", 192000)):
    r, left, right = read(name)
    assert r == rate, (name, r)
    left, right = left[:500], right[:500]
    assert energy(left) > 2 * energy(right) > 0, name
    # As late as the downmix, 0.5 ms, and the way around the head to the front speaker.
    assert -1 <= start(left) - rate * 0.0005 <= rate * 0.0002, (name, start(left))
assert energy(read("synthetic")[2]) > energy(read("none")[2])  # the far ear hears more
assert len(read("synthetic")[1]) > 0.2 * 44100
rate, left, right = read("downmix")
assert start(left) == 22 and left[22] > 0 and not any(right[:500]), start(left)
PYTHON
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
