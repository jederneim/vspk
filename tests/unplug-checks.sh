#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks that the installed router waits for an output that is really unplugged, during a silent
# sound, and plays again when it returns. Somebody must unplug the output once the script says so,
# and plug it in again after about 10 s. Needs devctl and the staging directory.
#
#   tests/live.sh unplug --remote -- [--output UID] [--wait SECONDS]
#
# --wait is how long to wait for either (default 900).
set -uo pipefail
usage() { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
TOOLS=$1
shift
output= wait=900
while [ $# -gt 1 ]; do
    case $1 in
    --output) output=$2 ;;
    --wait) wait=$2 ;;
    *) usage ;;
    esac
    shift 2
done
[ $# = 0 ] || usage
. "$TOOLS/checks-lib.sh"
. "$TOOLS/router-lib.sh"

now() { /usr/bin/python3 -c 'import time; print(time.time())'; }
lines() { wc -l < "$TEMP/unplug.jsonl" | tr -d ' '; }
present() { "$TONE" --device "$output" --wait-present 0 > /dev/null; }
absent() { ! present; }

clean_up() {
    stop_router
    [ "$(output_rate "$output" 2> /dev/null)" = "$rate" ] ||
        run "$TONE" --device "$output" --set-rate "$rate"
    "$VSPK" unconfigure 2> /dev/null
    mkdir -p "$TOOLS/results"
    cp "$TEMP"/*.jsonl "$TEMP"/*.err "$TOOLS/results"
    clean_up_checks
}

main() {
    local marked since again
    stay_awake
    remember_default_output
    output=${output:-$default}
    rate=$(output_rate "$output")
    trap clean_up EXIT
    stop_daemon || exit 1
    devctl reset-state || { fail "reset-state"; exit 1; }
    client monitor wait-driver 10
    start_router unplug --mode always || { fail "the router runs"; exit 1; }
    start sound "$TONE" --seconds 3000 --gain 0
    sleep 3
    echo "ready: unplug the output now"
    eventually "$wait" absent || { fail "nobody unplugged the output"; exit 1; }
    check "the output is unplugged: the router waits" eventually 5 status_is "state=\"missing\""
    marked=$(lines)
    check "  Virtual Speakers stays" tone --wait-present 0
    echo "plug it in again after about 10 s"
    run "$TONE" --device "$output" --wait-present 60 || eventually "$wait" present ||
        { fail "the output did not return"; exit 1; }
    since=$(now)
    check "  it is there again: the router plays" stats_say "$TEMP/unplug.jsonl" recovered \
        "$marked" --since "$since" --reason "come back" --playing
    again=$(output_rate "$output")
    echo "     it was at $rate Hz and returned at $again Hz"
    check "  Virtual Speakers follows" eventually 5 look "rate=$again"
    end "$last"
    sleep 12
    marked=$(lines)
    tone --seconds 2.5 --gain 0
    sleep 1.1
    tail -n +$((marked + 1)) "$TEMP/unplug.jsonl" > "$TEMP/part.stats"
    check "  the next sound is on target" stats_say "$TEMP/part.stats" latency 0
    exit $failed
}
main
