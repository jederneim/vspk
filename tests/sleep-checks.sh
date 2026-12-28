#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the installed router through a dark wake and through real sleep, on a machine that can do
# both, with silent sounds. Needs devctl, the staging directory and somebody logged in at the
# console; restores the power settings. Run by tests/sleep-live.sh as a job of its own.
#
#   sleep-checks.sh TOOLS [--output UID] [--asleep SECONDS] [--wander FRAMES]
#                   [--only dark|deep|idle] [--modes MODE,...] [--with run|daemon]
#
# --asleep is the time until the scheduled wake (default 70, at least 60). Without --only it does
# dark and deep. "idle" waits until the Mac falls asleep by itself, once in each mode with the router
# running, which takes about three minutes per mode; --modes selects from always, on-demand and apps.
# --wander is as for router-checks.sh.
#
# --with daemon (default run) uses the installed daemon with binaural rendering instead of `vspk run`, with the
# app and its level meters open. The user's settings and clock offsets are set aside and come back at the end.
set -uo pipefail
usage() { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
TOOLS=$1
shift
output= asleep=70 only= wander=0 modes=always,on-demand,apps with=run
while [ $# -gt 1 ]; do
    case $1 in
    --output) output=$2 ;;
    --asleep) asleep=$2 ;;
    --only) only=$2 ;;
    --wander) wander=$2 ;;
    --modes) modes=$2 ;;
    --with) with=$2 ;;
    *) usage ;;
    esac
    shift 2
done
reason="woken up"
[ $with = run ] || reason=  # the daemon does not tell it
[ $# = 0 ] && [[ $with = run || $with = daemon ]] || usage
. "$TOOLS/checks-lib.sh"
. "$TOOLS/router-lib.sh"

run_router() { if [ $with = daemon ]; then daemon_router "$@"; else start_router "$@"; fi; }
end_router() { if [ $with = daemon ]; then end_daemon_router; else stop_router; fi; }
APP_PATH="/Applications/Virtual Speakers.app"
app_runs() { pgrep -x -f "$APP_PATH/Contents/MacOS/Virtual Speakers" > /dev/null; }

lines() { wc -l < "$TEMP/sleep.jsonl" | tr -d ' '; }
now() { /usr/bin/python3 -c 'import time; print(time.time())'; }
wake_time() { sysctl -n kern.waketime | sed 's/^{ sec = \([0-9]*\), usec = \([0-9]*\).*/\1 \2/' |
    awk '{ printf "%d.%06d\n", $1, $2 }'; }
capabilities() { ioreg -r -d 1 -c IOPMrootDomain | sed -n 's/.*"System Capabilities" = //p'; }
audio_available() { [ $(($(capabilities) & 4)) != 0 ]; }
no_audio() { ! audio_available; }
since_mark() { tail -n +$((marked + 1)) "$TEMP/sleep.jsonl"; }
no_restarts() { since_mark > "$TEMP/out"; ! grep -q '"event":"restart"' "$TEMP/out"; }
stopped() { since_mark | grep '"event":"state"' | tail -1 | grep -q '"state":"stopped"'; }
# The system's own account of how long its wakes took, in seconds.
wake_durations() { pmset -g log | sed -n 's/.*WakeTime: \([0-9.]*\) sec.*/\1/p'; }
wake_logged() { [ "$(wake_durations | wc -l)" -gt "$wakes" ]; }
awake_again() { [ "$(wake_time)" != "$woken" ]; }
sleep_log() {
    pmset -g log | awk -v from="$1" '$1 " " $2 >= from' |
        grep -E 'Entering (Sleep|DarkWake) state|Wake from|DarkWake to' | cut -c 1-150 |
        sed 's/^/     /'
}
sound_after() {
    local from
    stats "$TEMP/sleep.jsonl" steady 10
    from=$(lines)
    tone --seconds 1.6 --gain 0 || fail "a sound"
    sleep 1.1
    tail -n +$((from + 1)) "$TEMP/sleep.jsonl" > "$TEMP/part.stats"
    check "  the next sound is on target" stats_say "$TEMP/part.stats" latency 0
}

# With TCP keepalive on, as usual, the Mac only goes as far as a dark wake at first.
check_dark() {
    local begun
    begun=$(date '+%Y-%m-%d %H:%M:%S')
    # In case it falls asleep nevertheless: a scheduled wake outlives the settings.
    devctl sleep-test 60 180 && devctl restore-power || fail "schedule a wake"
    marked=$(lines)
    pmset sleepnow > /dev/null
    check "going to a dark wake: the router stops its output" eventually 15 stopped
    check "  system audio is unavailable" eventually 15 no_audio
    sleep 8
    check "  no restarts meanwhile" no_restarts
    if audio_available; then fail "it was still a dark wake"; fi
    since=$(now)
    caffeinate -u -t 2 &
    check "  awake again: it plays" stats_say "$TEMP/sleep.jsonl" recovered "$marked" \
        --since "$since" --reason "$reason"
    sleep_log "$begun"
    sound_after
}

check_deep() {
    local begun sound wakes took
    begun=$(date '+%Y-%m-%d %H:%M:%S')
    start sound "$TONE" --seconds 60 --gain 0
    sound=$last
    sleep 2
    woken=$(wake_time)
    wakes=$(wake_durations | wc -l)
    devctl sleep-test 60 "$asleep" || { fail "sleep-test"; return; }
    marked=$(lines)
    pmset sleepnow > /dev/null
    # This wait stands still while the Mac sleeps.
    check "real sleep during a sound: the Mac wakes up again" eventually 60 awake_again
    # kern.waketime is the beginning. Until the system has woken its drivers nothing can play.
    eventually 15 wake_logged || fail "the power log has the wake"
    took=$(wake_durations | tail -1)
    echo "     the system took $took s to wake up"
    since=$(echo "$(wake_time) + ${took:-0}" | bc)
    check "  it plays with the sound" stats_say "$TEMP/sleep.jsonl" recovered "$marked" \
        --since "$since" --reason "$reason" --playing
    check "  the output was stopped before" run grep -m 1 '"state":"stopped"' <(since_mark)
    check "  and built once" [ "$(since_mark | grep -c '"event":"restart"')" = 1 ]
    caffeinate -u -t 2
    end "$sound"
    sleep_log "$begun"
    check "  it really was asleep" run grep "Entering Sleep state" <(sleep_log "$begun")
    sound_after
    devctl restore-power || fail "restore-power"
}

# The app for the mode "apps": one without a Dock icon.
APP=$BASE.test.background
start_app() {
    local contents=$TEMP/background.app/Contents
    mkdir -p "$contents/MacOS"
    cp "$TOOLS/vspk-testapp" "$contents/MacOS/$APP"
    cat > "$contents/Info.plist" << EOF
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>$APP</string>
<key>CFBundleExecutable</key><string>$APP</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSBackgroundOnly</key><true/>
</dict></plist>
EOF
    codesign --force --sign - "$TEMP/background.app" 2> /dev/null
    run open -g "$TEMP/background.app"
}
state_is() { status_is "state=\"$1\""; }

# In "always", and in "apps" with a listed app, the output runs all the time.
check_idle() {
    local mode=$1 begun state=running options=()
    case $mode in
    on-demand) state=idle ;;
    apps) options=(--app "$APP"); start_app || fail "start an app" ;;
    esac
    run_router sleep --mode "$mode" --hold 2 ${options[@]+"${options[@]}"} || {
        fail "the router runs"
        return
    }
    check "$mode: the router is $state" eventually 5 state_is "$state"
    begun=$(date '+%Y-%m-%d %H:%M:%S')
    woken=$(wake_time)
    devctl sleep-test 1 "$asleep" || { fail "sleep-test"; return; }
    marked=$(lines)
    kill "$awake"
    wait "$awake" 2> /dev/null
    # The Mac stays awake while its display is on. An unlocked one leaves it on for as long as the settings say.
    pmset displaysleepnow > /dev/null
    # This wait stands still while the Mac sleeps.
    check "  the Mac falls asleep by itself, and wakes up" eventually 400 awake_again
    caffeinate -u -t 2
    stay_awake
    sleep 3
    sleep_log "$begun"
    check "  it was idle sleep" run grep -m 1 "Entering Sleep state due to 'Idle Sleep'" \
        <(sleep_log "$begun")
    check "  the output was stopped before" run grep -m 1 '"state":"stopped"' <(since_mark)
    check "  the router is $state again" eventually 5 state_is "$state"
    marked=$(lines)
    tone --seconds 1.6 --gain 0 || fail "a sound"
    sleep 1.1
    since_mark > "$TEMP/part.stats"
    options=()
    [ $state = idle ] || options=(--complete)
    check "  the next sound has the right latency" stats_say "$TEMP/part.stats" cut-off 1 \
        --wander "$wander" ${options[@]+"${options[@]}"}
    [ $with = run ] || check "  the app is still open" app_runs
    end_router
    cp "$TEMP/sleep.jsonl" "$TEMP/idle-$mode.jsonl"
}

clean_up() {
    end_router
    if [ $with = daemon ]; then
        pkill -x -f "$APP_PATH/Contents/MacOS/Virtual Speakers"
        stop_daemon
        bring_back
    fi
    pkill -x -f ".*/MacOS/$APP"
    [ ! -e "/Library/Application Support/$BASE/devctl-power.txt" ] || devctl restore-power
    "$VSPK" unconfigure 2> /dev/null
    mkdir -p "$TOOLS/results"
    cp "$TEMP"/*.jsonl "$TEMP"/*.err "$TOOLS/results" 2> /dev/null
    clean_up_checks
}

main() {
    stay_awake
    remember_default_output
    output=${output:-$default}
    stop_daemon || exit 1
    [ $with = run ] || set_aside || { fail "set the user's settings aside"; exit 1; }
    trap clean_up EXIT
    devctl reset-state || { fail "reset-state"; exit 1; }
    client monitor wait-driver 10
    if [ $with = daemon ]; then
        start_daemon && eventually 5 status_is "daemon.device=null" || { fail "the daemon answers"; exit 1; }
        run open "$APP_PATH" && eventually 10 app_runs || fail "open the app"
    fi
    if pgrep -x smbd > /dev/null; then fail "File Sharing is on; it can prevent sleep"; exit 1; fi
    if [ "$only" = idle ]; then
        for mode in ${modes//,/ }; do check_idle "$mode"; done
        [ $with = run ] || no_new_crash
        devctl restore-power || fail "restore-power"
        exit $failed
    fi
    run_router sleep --mode always || { fail "the router runs"; exit 1; }
    sleep 3
    [ "$only" = deep ] || check_dark
    [ "$only" = dark ] || check_deep
    [ $with = run ] || no_new_crash
    exit $failed
}
main
