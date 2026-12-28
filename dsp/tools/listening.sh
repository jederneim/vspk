#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Makes the material for listening tests: 8-channel files in OUT/source, and spoken announcements in
# OUT/voice, with a voice of macOS (default: the Japanese one).
#
#   dsp/tools/listening.sh BUILD OUT
#
# Then render versions with `vspk render` and put them together with `vspk-listening join`.
set -euo pipefail

build=$1 out=$2 speaker=${VOICE:-Kyoko}
mkdir -p "$out/voice" "$out/source"
jobs=()
speak() { say -v "$speaker" -o "$out/voice/$1.wav" --data-format=LEF32@48000 "$2" & jobs+=($!); }
speak l "左、前"; speak c "正面"; speak r "右、前"
speak rs "右、横"; speak rrs "右、後ろ"; speak rls "左、後ろ"; speak ls "左、横"
speak film1 "雨が強くなってきた。静かに。誰か、後ろから来る。"
speak film2 "見て。上じゃない、周りを回っている。"
speak where "この声は、どこから聞こえますか"
speak a "エー"; speak b "ビー"; speak c_ "シー"; speak x "エックス"; speak end "終わりです"
for n in 1 2 3 4 5 6 7 8 9 10 11 12; do speak "n$n" "$n番"; done
for job in "${jobs[@]}"; do wait "$job"; done
"$build/dsp/vspk-listening" make "$out/voice" "$out/source"
channel=0
for name in l r c lfe ls rs rls rrs; do
    [ $name = lfe ] || "$build/dsp/vspk-listening" place $channel "$out/voice/where.wav" "$out/source/where-$name.wav"
    channel=$((channel + 1))
done
