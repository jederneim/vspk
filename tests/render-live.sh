#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Measures the time of the convolver's render callbacks (vspk-convolver-bench) on this machine or the test Mac
# (VSPK_REMOTE=user@host): with 512 frames at every rate, and with those of the step "standard" (SPEC 5.1) where they are
# more. On the test Mac it compares the means with SPEC 9: at most a quarter of the buffer's duration up to 96 kHz, and half
# above. The target is for that machine only. Needs no installation and plays nothing. Takes about 75 s.
#
#   tests/render-live.sh --local | --remote
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tests/live-lib.sh"
copy=$(mktemp -d) || exit 1
trap 'rm -rf "$copy"' EXIT
case ${1:-} in
--local | --remote) ;;
*) sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2 ;;
esac
take_build "$copy" || exit 1
# Run with the program as $bench.
measure='"$bench" --seconds 9 && for setup in 88200:1024 96000:1024 176400:2048 192000:2048; do
    "$bench" --seconds 5 --rate ${setup%:*} --buffer ${setup#*:} || exit; done'
if [ "$1" = --local ]; then
    bench=$copy/tools/vspk-convolver-bench bash -c "$measure"
else
    : "${VSPK_REMOTE:?set VSPK_REMOTE=user@host}"
    # ssh sends the program as standard input, so nothing is left there.
    "${SSH[@]}" "$VSPK_REMOTE" "bench=\$(mktemp) && cat > \"\$bench\" && chmod +x \"\$bench\" && ( $measure )
        result=\$?; rm -f \"\$bench\"; exit \$result" < "$copy/tools/vspk-convolver-bench"
fi > "$copy/table" || { echo "FAIL the benchmark"; cat "$copy/table"; exit 1; }
cat "$copy/table"
[ "$1" = --remote ] || exit 0
# The mean in percent of the buffer is the first number after the second bar.
awk -F'|' '$1 !~ /rate/ {
        split($1, setup, " "); split($3, percent, " ")
        limit = setup[1] > 96000 ? 50 : 25
        good = percent[1] + 0 > 0 && percent[1] <= limit
        printf "%s %d Hz, %d frames: %.1f %% of the buffer in the mean, at most %d\n", good ? "ok  " : "FAIL", setup[1], setup[4], percent[1], limit
        count++
        if (!good) failed = 1
    }
    END { exit failed || count != 10 }' "$copy/table"
