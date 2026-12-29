#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the installed router over a long time, under CPU load, with other IO buffer sizes and with
# many sounds that have to start the output. Plays silence, and in the part "load" a tone at about -52
# dBFS; with the daemon always tones at -80 dBFS on all 8 channels, since it does not compute silent ones. Changes nothing on the machine that lasts. Needs devctl, the staging directory and somebody
# logged in at the console. Prints one line per check, exits nonzero if one fails. Run by
# tests/endurance-live.sh.
#
#   endurance-checks.sh TOOLS [--rate HZ] [--wander FRAMES] [--output UID] [--only NAME,...]
#                   [--minutes M] [--load THREADS,...] [--load-seconds S] [--buffers FRAMES,...]
#                   [--starts N] [--display-output UID] [--with run|daemon]
#                   [--router-buffer FRAMES]
#
# --rate, --wander and --output are as for router-checks.sh. --only selects from:
#   long     one sound of --minutes (default 30) in the mode "always"
#   load     sounds of --load-seconds (default 120) while so many threads of --load (default 2,4)
#            compute; what comes out is recorded and searched for breaks
#   buffers  the router's IO buffer, and then the app's, has each of the sizes in --buffers (default
#            64,128,256,1024,2048), without load and with the first of --load
#   starts   --starts sounds (default 20) that start the output in the mode "on-demand", without load
#            and with the last of --load
#   rates    sounds at every rate the output offers up to 192 kHz, without load and with the first of
#            --load; the output gets its rate back
#   steps    not run by default, and only with --with daemon: every step of the buffer at every rate the output offers
#            up to 192 kHz, chosen during a sound, with short sounds, one of 8 s, and another with the first of --load;
#            takes about 30 s for each
#   channels not run by default, and only with --with daemon: at the output's highest rate up to 192 kHz a sound on one
#            channel, while others come and go on all 8, without load and with the first of --load. Compares the
#            processor time with one channel and with 8
#   display  not run by default: the display goes to sleep and wakes up while --display-output runs,
#            which should be the display's own
#
# --router-buffer is the IO buffer of the router in all parts but "buffers" and "steps"; by default it is as it is,
# and with the daemon the step "standard".
#
# --with daemon (default run) uses the installed daemon with binaural rendering instead of `vspk run`, which
# plays the downmix. The daemon cannot record what it plays, so the search for breaks is left out. The
# user's settings and clock offsets are set aside and come back at the end.
#
# If the whole machine pauses, as virtual machines do (F-86), frames are missed that no router could
# play. vspk-witness looks for such pauses meanwhile. A check that fails for that reason alone begins with PAUSED, and
# does not count as failed. At the end of a part the script shows who skipped IO cycles when.
set -uo pipefail
usage() { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
TOOLS=$1
shift
rate=48000 wander=0 output= only=long,load,buffers,starts minutes=30 load=2,4 load_seconds=120
buffers=64,128,256,1024,2048 starts=20 display_output= with=run router_buffer=
while [ $# -gt 1 ]; do
    case $1 in
    --rate) rate=$2 ;;
    --wander) wander=$2 ;;
    --output) output=$2 ;;
    --only) only=$2 ;;
    --minutes) minutes=$2 ;;
    --load) load=$2 ;;
    --load-seconds) load_seconds=$2 ;;
    --buffers) buffers=$2 ;;
    --starts) starts=$2 ;;
    --display-output) display_output=$2 ;;
    --with) with=$2 ;;
    --router-buffer) router_buffer=$2 ;;
    *) usage ;;
    esac
    shift 2
done
[ $# = 0 ] && [[ $with = run || $with = daemon ]] || usage
. "$TOOLS/checks-lib.sh"
. "$TOOLS/router-lib.sh"

loads=(${load//,/ })
# Silent channels take no time to render (SPEC 5.9), so with silence nothing would be tested.
if [ $with = daemon ]; then quiet=(--channels 8 --gain 0.0001); else quiet=(--gain 0); fi
busy=

begin_load() {  # begin_load THREADS SECONDS
    start load "$TOOLS/vspk-load" "$1" "$2"
    busy=$last
    sleep 1
}
end_load() { [ -z "$busy" ] || end "$busy"; busy=; }
load_average() { sysctl -n vm.loadavg | awk '{ print $2 }'; }

mark() { marked=$(wc -l < "$TEMP/$name.jsonl" | tr -d ' '); }
# judge WHAT...: router_stats.py on the statistics since the mark
judge() {
    tail -n +$((marked + 1)) "$TEMP/$name.jsonl" > "$TEMP/part.stats"
    stats_say "$TEMP/part.stats" "$@"
}
# steady DESCRIPTION SECONDS: judges the last sound. If frames went wrong only while something that has nothing
# to do with the router was stopped too, a virtual machine had paused, which no router can help (F-127). On a real
# one the router itself may have held up the witness, by computing too long (F-128).
steady() {
    local status=0
    judge endurance "$2" --witness "$TEMP/witness" --live "$TEMP/$name.jsonl" || status=$?
    case $status in
    0) ok "$1" ;;
    3) if [ "$(sysctl -n kern.hv_vmm_present 2> /dev/null)" = 1 ]; then
           echo "PAUSED $1"
           paused=1
       else
           fail "$1"
       fi ;;
    *) fail "$1" ;;
    esac
}
state_is() { status_is "state=\"$1\""; }
begin() {  # begin NAME ARGUMENT...
    name=$1
    shift
    marked=0 paused=
    [ -z "$router_buffer" ] || [[ " $* " == *" --buffer "* ]] || set -- "$@" --buffer "$router_buffer"
    if [ $with = daemon ]; then daemon_router "$name" "$@"; else start_router "$name" "$@"; fi ||
        { fail "the router runs"; return 1; }
}
end_router() { if [ $with = daemon ]; then end_daemon_router; else stop_router; fi; }
# ends_well [NAME]: --check at its end, or for the daemon that it had no error and never fell back to the downmix.
ends_well() {
    if [ $with = run ] && [ -n "$paused" ]; then
        # --check knows no pauses. Everything it looks at has been judged above, but it must not end in another way.
        check "  SIGTERM ends the router; --check fails because of the pause" router_exits 6 "$1"
        return
    fi
    if [ $with = run ]; then
        check "  SIGTERM ends the router, --check passes" router_exits 0 "$1"
        return
    fi
    end_router
    grep -vE '"rendering":"binaural","error":null}$' "$TEMP/$1.jsonl" | head -5 > "$TEMP/out"
    check "  the daemon had no error, and rendered binaurally all the time" [ ! -s "$TEMP/out" ]
}
begin_cpu() { [ $with = run ] || cpu_before=$(cpu_time) cpu_since=$SECONDS; }
end_cpu() {
    [ $with = run ] ||
        echo "     the daemon took $(percent "$cpu_before" "$(cpu_time)" $((SECONDS - cpu_since))) % of a processor"
}
measured() { grep -q '"offset_source":"measured"' "$TEMP/$name.jsonl"; }
# The first router lets the output's rate be measured, and saves it for the others.
measure_rate() {
    [ $with = run ] || check "the daemon gets sound on all 8 channels" all_sound
    eventually 60 measured || { fail "the output's clock has been measured"; return 1; }
    sleep 12  # the smoothing of its time stamps
    mark
}

all_sound() {
    start sound "$TONE" --seconds 5 "${quiet[@]}"
    sleep 2
    run "$TOOLS/vspk-watch" 1.5 levels
    finish "$last"
    awk '$1 == "levels" { for (i = 2; i <= 9; i++) if ($i <= 0) exit 1; found = 1 } END { exit !found }' "$TEMP/out"
}

# ---- Checks

check_long() {
    local seconds=$((minutes * 60))
    begin long --mode always --check || return
    measure_rate || return
    begin_cpu
    tone --seconds "$seconds" --channels 8 "${quiet[@]}" || fail "a sound"
    end_cpu
    sleep 1.5
    steady "$minutes min: no frame late, lost, missed or skipped, no restart, latency within 1 ms" \
        $((seconds - 5))
    ends_well long
}

check_load() {
    local threads i=0 sound=(--gain 0.005)
    [ $with = run ] || sound=("${quiet[@]}")
    for threads in "${loads[@]}"; do
        i=$((i + 1))
        begin "load$threads" --mode always --record "$TEMP/load.wav" --check || return
        measure_rate || return
        begin_load "$threads" $((load_seconds + 30))
        begin_cpu
        tone --seconds "$load_seconds" "${sound[@]}" || fail "a sound"
        end_cpu
        echo "     load average $(load_average)"
        end_load
        sleep 1.5
        steady "$threads busy threads, $load_seconds s: no frame late, lost, missed or skipped" \
            $((load_seconds - 5))
        ends_well "load$threads"
        [ $with = run ] || continue
        check "  the tone comes out without a break" run_say /usr/bin/python3 \
            "$TOOLS/check_tone.py" "$TEMP/load.wav" --seconds $((load_seconds - 1))
        rm -f "$TEMP/load.wav"
    done
}
run_say() { run "$@"; local status=$?; sed 's/^/     /' "$TEMP/out"; return $status; }

# sounds_with ARGUMENT...: some short sounds, one of 12 s, and another of 12 s under load
sounds_with() {
    local i
    mark
    for i in 1 2 3 4 5 6; do
        tone --seconds 1.6 "${quiet[@]}" "$@" || fail "a sound"
        sleep 0.6
    done
    sleep 1
    check "  6 starts" judge starts 6 --wander "$wander"
    mark
    tone --seconds 12 "${quiet[@]}" "$@" || fail "a sound"
    sleep 1.5
    steady "  12 s" 8
    mark
    begin_load "${loads[0]}" 30
    tone --seconds 12 "${quiet[@]}" "$@" || fail "a sound"
    end_load
    sleep 1.5
    steady "  12 s with ${loads[0]} busy threads" 8
}
check_buffers() {
    local size
    begin measure --mode always || return
    measure_rate || return
    end_router
    for size in ${buffers//,/ }; do
        begin "buffer$size" --mode always --buffer "$size" --check || return
        sleep 12
        check "the output's IO buffer has $size frames" \
            run grep -m 1 "\"buffer\":$size," "$TEMP/$name.jsonl"
        sounds_with
        ends_well "buffer$size"
    done
    begin apps --mode always --check || return
    sleep 12
    for size in ${buffers//,/ }; do
        ok "the app's IO buffer has $size frames"
        sounds_with --buffer "$size"
    done
    ends_well apps
}

offered_rates() {
    "$VSPK" devices --json | /usr/bin/python3 -c 'import json, sys
print(*[int(r) for d in json.load(sys.stdin) if d["uid"] == sys.argv[1] for r in d["rates"] if r <= 192000])' \
        "$output"
}
at_rate() { status_is "state=\"running\"" "rate=$1"; }
check_rates() {
    local hz
    local wander=$wander at_first=$wander
    # The wander is a time, so in frames it grows with the rate. At a new rate the output's clock is not yet
    # measured, which allows half as much again (SPEC 9).
    begin rates --mode always || return
    measure_rate || return
    for hz in $(offered_rates); do
        run "$TONE" --device "$output" --set-rate "$hz" || fail "set the rate"
        check "the output runs at $hz Hz: ready within 8 s" eventually 8 at_rate "$hz"
        [ $with = run ] || check "  with binaural rendering" eventually 5 renders_binaural
        sleep 12
        wander=$((at_first * 3 * hz / rate / 2))
        begin_cpu
        sounds_with --channels 8
        end_cpu
    done
    run "$TONE" --device "$output" --set-rate "$rate" || fail "set the rate back"
    eventually 8 at_rate "$rate" || fail "the output is back at $rate Hz"
    end_router
}

uses() {  # uses RATE FRAMES: the router that runs now
    tail -1 "$TEMP/$name.jsonl" > "$TEMP/out"
    grep -q "\"state\":\"running\".*\"playing\":true.*\"rate\":$1,\"buffer\":$2," "$TEMP/out"
}
reported() { sed 's/.*"reported":\([0-9]*\).*/\1/' "$TEMP/out"; }
check_steps() {
    local hz step i standard frames foretold
    local wander=$wander at_first=$wander steps=(low-latency standard stable)
    [ $with = daemon ] || { fail "the part steps needs --with daemon"; return; }
    begin steps --mode always || return
    measure_rate || return
    for hz in $(offered_rates); do
        # SPEC 5.1
        if [ "$hz" -le 8000 ]; then standard=64
        elif [ "$hz" -le 16000 ]; then standard=128
        elif [ "$hz" -le 32000 ]; then standard=256
        elif [ "$hz" -le 48000 ]; then standard=512
        elif [ "$hz" -le 96000 ]; then standard=1024
        else standard=2048; fi
        vspk set --buffer standard || fail "the step standard"
        start sound "$TONE" --seconds 60 "${quiet[@]}"
        eventually 5 state_is running || fail "a sound"
        run "$TONE" --device "$output" --set-rate "$hz" || fail "set the rate"
        check "the output changes to $hz Hz during a sound: plays within 8 s with $standard frames" \
            eventually 8 uses "$hz" "$standard"
        end "$last"
        wander=$((at_first * 3 * hz / rate / 2))
        for i in 0 1 2; do
            step=${steps[$i]} frames=$((standard * (1 << i) / 2))
            vspk status
            foretold=$(sed -n 's/^daemon.step_latency=\[\(.*\)\]$/\1/p' "$TEMP/out" | cut -d, -f$((i + 1)))
            start sound "$TONE" --seconds 60 "${quiet[@]}"
            sleep 1
            check "  $step during a sound" exits 0 vspk set --buffer "$step"
            check "    plays within 5 s with $frames frames" eventually 5 uses "$hz" "$frames"
            echo "     reported: $(reported) frames, $(echo "scale=1; $(reported) * 1000 / $hz" | bc) ms"
            check "    with the latency that was foretold" [ "$(reported)" = "$foretold" ]
            sleep 2
            end "$last"
            sleep 1
            mark
            for _ in 1 2 3; do tone --seconds 1.6 "${quiet[@]}" || fail "a sound"; sleep 0.6; done
            sleep 1
            check "    3 starts" judge starts 3 --wander "$wander"
            mark
            tone --seconds 8 "${quiet[@]}" || fail "a sound"
            sleep 1.5
            steady "    8 s" 5
            mark
            begin_load "${loads[0]}" 30
            tone --seconds 8 "${quiet[@]}" || fail "a sound"
            end_load
            sleep 1.5
            steady "    8 s with ${loads[0]} busy threads" 5
        done
    done
    vspk set --buffer standard || fail "the step standard"
    run "$TONE" --device "$output" --set-rate "$rate" || fail "set the rate back"
    eventually 8 at_rate "$rate" || fail "the output is back at $rate Hz"
    ends_well steps
}

# cpu_of SECONDS: what the daemon takes meanwhile, in percent of a processor
cpu_of() {
    local before
    before=$(cpu_time)
    sleep "$1"
    percent "$before" "$(cpu_time)" "$1"
}
come_and_go() {
    local i
    for i in 1 2 3 4 5 6 7 8; do tone --seconds 0.7 "${quiet[@]}" || fail "a sound"; sleep 0.6; done
}
check_channels() {
    local hz one all sound
    [ $with = daemon ] || { fail "the part channels needs --with daemon"; return; }
    begin channels --mode always || return
    measure_rate || return
    hz=$(offered_rates | tr ' ' '\n' | sort -n | tail -1)
    run "$TONE" --device "$output" --set-rate "$hz" || fail "set the rate"
    check "the output runs at $hz Hz: ready within 8 s" eventually 8 at_rate "$hz"
    sleep 12
    mark
    start one "$TONE" --seconds 120 --channels 2 --only 1 --gain 0.0001
    sound=$last
    sleep 4  # the sounds before have died away
    one=$(cpu_of 12)
    start all "$TONE" --seconds 14 "${quiet[@]}"
    sleep 1
    all=$(cpu_of 12)
    finish "$last"
    echo "     the daemon took $one % of a processor with sound on one channel, $all % on 8"
    check "one channel takes less than 0.8 of the time of 8" [ "$(bc <<< "$one < 0.8 * $all")" = 1 ]
    come_and_go
    begin_load "${loads[0]}" 40
    come_and_go
    end_load
    end "$sound"
    sleep 1.5
    steady "  the others came and went during a sound on one channel, also with ${loads[0]} busy threads" 40
    run "$TONE" --device "$output" --set-rate "$rate" || fail "set the rate back"
    eventually 8 at_rate "$rate" || fail "the output is back at $rate Hz"
    ends_well channels
}

start_often() {  # start_often DESCRIPTION
    local i
    mark
    for ((i = 0; i < starts; i++)); do
        eventually 8 state_is idle || fail "idle again"
        sleep 1.5  # an output that has only just stopped starts faster (F-88)
        tone --seconds 1.6 "${quiet[@]}" || fail "sound $i"
    done
    sleep 1.5
    # Right after its start the output's time stamps cannot be smoothed, so the wander counts for the
    # placement, too (F-88).
    check "$1" judge cut-off "$starts" --wander "$(echo "$wander * 1.5" | bc)"
}
check_starts() {
    local threads=${loads[${#loads[@]} - 1]}
    # Without a sound: the first long sound on an output that was never measured drifts by about 1 ms
    # before its rate is known (F-93). That is a limit of its own, not one of starts.
    begin measure --mode always || return
    measure_rate || return
    end_router
    begin starts --hold 1 --check || return
    start_often "on-demand: $starts sounds that start the output have the right latency"
    begin_load "$threads" $((starts * 12))
    start_often "  and $starts with $threads busy threads"
    echo "     load average $(load_average)"
    end_load
    ends_well starts
}

display_off() { [ "$(display_state)" -lt 4 ]; }
display_on() { [ "$(display_state)" -ge 4 ]; }
display_state() {
    ioreg -n IODisplayWrangler -r -d 1 | sed -n 's/.*"DevicePowerState"=\([0-9]*\).*/\1/p' | head -1
}
check_display() {
    local real=$output mode
    [ -n "$display_output" ] || { fail "--display-output is missing"; return; }
    [ -n "$(display_state)" ] || { fail "the display's power state cannot be read"; return; }
    output=$display_output
    for mode in always on-demand; do
        begin "display-$mode" --mode "$mode" --hold 5 || break
        start sound "$TONE" --seconds 60 --gain 0
        sleep 5
        mark
        # The assertion for the display must go; the one against sleep stays.
        end "$awake"
        caffeinate -i -w $$ < /dev/null > /dev/null 2>&1 &
        awake=$!
        pmset displaysleepnow
        check "$mode: the display sleeps during a sound" eventually 10 display_off
        sleep 25
        display_off || fail "it still sleeps"
        echo "     while it slept:"
        judge summary
        mark
        end "$awake"
        stay_awake
        check "  the display is on again" eventually 10 display_on
        sleep 8
        echo "     after that:"
        judge summary
        check "  the router plays" state_is running
        finish "$last"
        sleep 2
        mark
        tone --seconds 3 --gain 0 || fail "a sound"
        sleep 1.5
        check "  the next sound has the right latency" judge cut-off 1
        end_router
    done
    output=$real
}

clean_up() {
    end_load
    end_router
    stop_witness
    [ $with = run ] || { stop_daemon; bring_back; }
    run "$TONE" --device "$output" --set-rate "$rate"
    "$VSPK" unconfigure 2> /dev/null
    mkdir -p "$TOOLS/results"
    cp "$TEMP"/*.jsonl "$TEMP"/*.err "$TEMP/witness" "$TOOLS/results" 2> /dev/null
    clean_up_checks
}

main() {
    local part now begun
    stay_awake
    remember_default_output
    output=${output:-$default}
    [ -n "$output" ] && [ "$output" != "$VIRTUAL" ] || { fail "no output to test with"; exit 1; }
    now=$(output_rate "$output")
    [ "$now" = "$rate" ] || { fail "the output runs at $now Hz, not $rate"; exit 1; }
    stop_daemon || exit 1
    [ $with = run ] || set_aside || { fail "set the user's settings aside"; exit 1; }
    trap clean_up EXIT
    devctl reset-state || { fail "reset-state"; exit 1; }
    client monitor wait-driver 10
    if [ $with = daemon ]; then
        start_daemon && eventually 5 status_is "daemon.device=null" || { fail "the daemon answers"; exit 1; }
    fi
    start_witness || fail "the witness runs"
    for part in ${only//,/ }; do
        begun=$(date '+%Y-%m-%d %H:%M:%S')
        "check_$part"
        end_load
        end_router
        show_skips "$begun"
    done
    if [ $with = run ]; then check "unconfigure" exits 0 vspk unconfigure; else no_new_crash; fi
    check "the output still runs at $rate Hz" [ "$(output_rate "$output")" = "$rate" ]
    exit $failed
}
main
