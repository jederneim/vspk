#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the installed daemon (SPEC 11 and 12) on one output of this machine, with quiet tones and
# silence: settings, clients, and that it plays again without anybody's help after a crash, a new start of
# its job as at a login, a start without the output, a killed broker and another router. Needs
# devctl, the staging directory and somebody logged in at the console. The user's settings and clock
# offsets are set aside and come back at the end. Prints one line per check, exits nonzero if one fails.
# Run by tests/daemon-live.sh.
#
#   daemon-checks.sh TOOLS [--rate HZ] [--output UID] [--only NAME,...]
#
# --rate and --output are as for router-checks.sh. --only selects from: settings clients crash login
# missing broker busy apps off.
set -uo pipefail
usage() { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
TOOLS=$1
shift
rate=48000 output= only=settings,clients,crash,login,missing,broker,busy,apps,off
while [ $# -gt 1 ]; do
    case $1 in
    --rate) rate=$2 ;;
    --output) output=$2 ;;
    --only) only=$2 ;;
    *) usage ;;
    esac
    shift 2
done
[ $# = 0 ] || usage
. "$TOOLS/checks-lib.sh"
. "$TOOLS/router-lib.sh"

WRAPPED=$BASE.test.wrapped
USER_FILES="${HOME:?}/Library/Application Support/$BASE"
HOLD=1.5

wrap_output() { run "$TONE" --device "$real" --wrap "$WRAPPED"; }
unwrap_output() { run "$TONE" --device "$WRAPPED" --unwrap 1; }
daemon_pid() { daemon_job | sed -n 's/^.*[^a-z]pid = \([0-9]*\)$/\1/p' | head -1; }
plays() { status_is "state=\"running\"" "io_running=true" "daemon.state=\"running\"" &&
    ! grep -qx "latency=null" "$TEMP/out"; }
idles() { status_is "state=\"idle\"" "daemon.state=\"idle\""; }
settings_are() {
    status_is "daemon.device=\"$output\"" "daemon.mode=\"on-demand\"" "daemon.hold=1.500" \
        "daemon.margin=300"
}
# A sound that goes on in the background, like that of an app. Sets $sound.
begin_sound() { start sound "$TONE" --seconds "$1" --gain 0; sound=$last; }
end_sound() { end "$sound"; }
# Of the router that runs.
clean_counters() { status_is "late=0" "lost=0"; }

# ---- Checks

check_settings() {
    local file=$USER_FILES/settings.plist kind
    check "without an output there is no router" status_is "daemon.device=null" "daemon.state=null" \
        "daemon.error=null" "router_pid=0" "configured=false"
    check "  and no settings file" [ ! -e "$file" ]
    check "an unknown output: exit 5" exits 5 vspk set --device "no such device"
    check "Virtual Speakers as the output: exit 5" exits 5 vspk set --device "$VIRTUAL"
    check "  nothing is saved" [ ! -e "$file" ]
    check "an output is chosen" exits 0 vspk set --device "$output" --hold $HOLD --margin 300
    check "  Virtual Speakers appears" tone --wait-present 5
    check "  the daemon has the settings" settings_are
    check "  the router is idle" eventually 5 idles
    check "  the settings are saved" run /usr/libexec/PlistBuddy -c "Print :OutputName" "$file"
    sed 's/^/     /' "$TEMP/out"
    check "  with the rate of the output" look "rate=$rate"
    : > "$TEMP/some.sofa"
    check "an import: not available yet" exits 1 vspk set --hrtf "$TEMP/some.sofa"
    check "a second router: exit 4" exits 4 vspk run --device "$output" --duration 1
    begin_sound 4
    check "a sound starts the output" eventually 5 plays
    finish "$sound"
    check "  and it stops after the hold time" eventually 6 idles
    tone --seconds 1.6 --gain 0 || fail "a sound"
    check "  no frame is late or lost" clean_counters
    begin_sound 12
    eventually 5 plays || fail "a sound"
    check "changes during a sound" \
        exits 0 vspk set --mode always --hold 5 --rendering downmix --room 0.2
    check "  the router has them" \
        status_is "mode=\"always\"" "daemon.rendering=\"downmix\"" "daemon.room=0.200"
    check "  no frame is late or lost" clean_counters
    check "another margin" exits 0 vspk set --margin 400
    check "  plays again" eventually 5 plays
    check "back again" \
        exits 0 vspk set --mode on-demand --hold $HOLD --margin 300 --rendering binaural
    check "  plays again" eventually 5 plays
    end_sound
    kind=$(lsappinfo info -only ApplicationType "pid=$(daemon_pid)" 2> /dev/null)
    echo "     kind of app: ${kind:-none}"
    check "the daemon has no icon in the Dock" [ "${kind/Foreground/}" = "$kind" ]
}

# What a client sees, with levels, and what it costs.
check_clients() {
    local before after
    start sound "$TONE" --seconds 30 --channels 8 --gain 0.02
    sound=$last
    eventually 5 plays || fail "a sound"
    before=$(cpu_time)
    sleep 5
    after=$(cpu_time)
    echo "     CPU time of the daemon while it plays: $(percent "$before" "$after" 5) %"
    before=$(cpu_time)
    run "$TOOLS/vspk-watch" 5 levels
    after=$(cpu_time)
    echo "     and with a client that shows levels: $(percent "$before" "$after" 5) %"
    grep -E '^(levels|count)' "$TEMP/out" | sed 's/^/     /'
    check "a client is connected and gets the state" shows "connection 0" "state 2 $output $HOLD"
    check "  once a second" awk '$1 == "count" { exit !($2 >= 4 && $2 <= 9) }' "$TEMP/out"
    check "  and levels 25 times a second" \
        awk '$1 == "count" { exit !($3 >= 90 && $3 <= 135) }' "$TEMP/out"
    check "  of all 8 channels and the output" awk '$1 == "levels" {
            for (i = 2; i <= 9; i++) if ($i < 0.0195 || $i > 0.0205) exit 1
            exit !($10 > 0 && $11 > 0 && NF == 11) }' "$TEMP/out"
    run "$TOOLS/vspk-watch" 2
    check "  no levels unless it asks for them" grep -qE '^count [0-9]+ 0$' "$TEMP/out"
    check "  no frame is late or lost" clean_counters
    end_sound
    start watch "$TOOLS/vspk-watch" 4
    sleep 1
    vspk set --hold 3
    sleep 0.5
    vspk set --hold $HOLD
    finish "$last"
    check "a client sees what another one changes" grep -qE "^state [0-9]+ .* 3$" "$TEMP/watch"
}
cpu_time() { ps -o time= -p "$(daemon_pid)" | awk -F: '{ print $(NF - 1) * 60 + $NF }'; }
percent() { bc <<< "scale=1; ($2 - $1) * 100 / $3"; }

check_crash() {
    local before after
    begin_sound 20
    eventually 5 plays || fail "a sound"
    before=$(daemon_pid)
    start watch "$TOOLS/vspk-watch" 6
    sleep 1
    kill -9 "$before"
    # Until then the shared memory may still show the old router.
    eventually 5 another_daemon "$before" || fail "launchd starts it again"
    check "the daemon crashes during a sound: plays again within 5 s" eventually 5 plays
    check "  with the same settings" settings_are
    finish "$last"
    check "  its clients are connected again" [ "$(grep -c '^connection 0$' "$TEMP/watch")" = 2 ]
    end_sound
}
another_daemon() {
    local pid
    pid=$(daemon_pid)
    [ -n "$pid" ] && [ "$pid" != "$1" ]
}

# launchd loads the job as at a login. A real login is left to people (docs/TESTING.md).
check_login() {
    local before
    begin_sound 25
    eventually 5 plays || fail "a sound"
    before=$(date +%s)
    stop_daemon || fail "the job ends"
    check "the job is unloaded, as at a logout" [ $(($(date +%s) - before)) -lt 5 ]
    check "  Virtual Speakers stays" status_is "configured=true" "router_pid=0" "daemon=null"
    check "  set says that there is no daemon" exits 1 vspk set --hold 9
    start_daemon || fail "the job starts"
    check "the job is loaded, as at a login: plays within 5 s" eventually 5 plays
    check "  with the same settings" settings_are
    sleep 3
    check "  no frame is late or lost" clean_counters
    end_sound
}

check_missing() {
    wrap_output || { fail "wrap the output"; return; }
    vspk set --device "$WRAPPED" || fail "choose the wrapped output"
    stop_daemon || fail "the job ends"
    unwrap_output || fail "remove the output"
    begin_sound 40
    start_daemon || fail "the job starts"
    check "the output is missing at the start: the daemon waits" \
        eventually 5 status_is "daemon.state=\"missing\"" "daemon.device=\"$WRAPPED\""
    sleep 3
    check "  and goes on waiting" status_is "daemon.state=\"missing\""
    wrap_output || fail "return the output"
    check "  it appears: plays within 5 s" eventually 5 plays
    unwrap_output || fail "remove the output"
    check "it is removed: the daemon waits" eventually 5 status_is "daemon.state=\"missing\""
    check "another output is chosen meanwhile" exits 0 vspk set --device "$output"
    check "  plays within 5 s" eventually 5 plays
    end_sound
}

check_broker() {
    begin_sound 25
    eventually 5 plays || fail "a sound"
    devctl restart-broker || fail "restart-broker"
    sleep 1
    check "the broker is killed during a sound: plays again within 5 s" eventually 5 plays
    vspk status
    check "  the daemon says what happened" grep -q "^daemon.error=.*broker" "$TEMP/out"
    stop_daemon || fail "the job ends"
    devctl restart-broker || fail "restart-broker"
    start_daemon || fail "the job starts"
    check "it is killed before the daemon starts: plays within 5 s" eventually 5 plays
    check "  with the same settings" settings_are
    end_sound
}

check_busy() {
    stop_daemon || fail "the job ends"
    start_router other --mode always || { fail "another router runs"; return; }
    begin_sound 30
    start_daemon || fail "the job starts"
    check "another router has the place: the daemon waits" \
        eventually 5 status_is "daemon.state=\"busy\""
    sleep 4
    check "  and goes on waiting" status_is "daemon.state=\"busy\"" "state=\"running\""
    stop_router
    check "  it ends: the daemon plays within 5 s" eventually 5 plays
    end_sound
}

# The mode that needs the main run loop, and Launch Services from inside a bundle.
check_apps() {
    local contents=$TEMP/test.app/Contents
    mkdir -p "$contents/MacOS"
    cp "$TOOLS/vspk-testapp" "$contents/MacOS/$BASE.test.daemon"
    cat > "$contents/Info.plist" << END
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>$BASE.test.daemon</string>
<key>CFBundleExecutable</key><string>$BASE.test.daemon</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSUIElement</key><true/>
</dict></plist>
END
    codesign --force --sign - "$TEMP/test.app" 2> /dev/null
    eventually 6 idles || fail "idle"
    vspk set --mode apps --app "$BASE.test.daemon" || fail "set the app"
    sleep 1
    check "apps: idle while the app does not run" idles
    run open -g "$TEMP/test.app" || fail "open the app"
    check "  the app starts: the output runs" eventually 5 status_is "state=\"running\""
    pkill -x -f ".*/MacOS/$BASE.test.daemon"
    check "  the app ends: the output stops" eventually 6 idles
    vspk set --mode on-demand --app none || fail "back to on-demand"
}

check_off() {
    check "no output any more" exits 0 vspk set --device none
    check "  hides the device" tone --wait-absent 5
    check "  there is no router" status_is "router_pid=0" "daemon.state=null" "daemon.device=null" \
        "daemon.error=null"
    stop_daemon && start_daemon || fail "restart the job"
    eventually 5 status_is "daemon.device=null" || fail "the daemon answers"
    check "  also after a new start" \
        status_is "router_pid=0" "configured=false" "daemon.hold=1.500"
}

# ---- The user's own files

NAMES="settings.plist rate-offsets.plist"
set_aside() {
    local name
    mkdir "$TEMP/user" || return
    for name in $NAMES; do
        [ ! -e "$USER_FILES/$name" ] || cp -p "$USER_FILES/$name" "$TEMP/user/" || return
    done
    rm -f "${USER_FILES:?}/settings.plist"
}
bring_back() {
    local name
    for name in $NAMES; do
        if [ -e "$TEMP/user/$name" ]; then
            cp -p "$TEMP/user/$name" "$USER_FILES/"
        else
            rm -f "${USER_FILES:?}/${name:?}"
        fi
    done
    rmdir "$USER_FILES" 2> /dev/null
}

clean_up() {
    stop_router
    pkill -x -f ".*/MacOS/$BASE.test.daemon"
    stop_daemon
    unwrap_output
    "$VSPK" unconfigure 2> /dev/null
    bring_back
    mkdir -p "$TOOLS/results"
    cp "$TEMP"/*.err "$TEMP/watch" "$TOOLS/results" 2> /dev/null
    clean_up_checks
}

main() {
    local part now
    stay_awake
    remember_default_output
    real=${output:-$default}
    output=$real
    [ -n "$real" ] && [ "$real" != "$VIRTUAL" ] || { fail "no output to test with"; exit 1; }
    now=$(output_rate "$real")
    [ "$now" = "$rate" ] || { fail "the output runs at $now Hz, not $rate"; exit 1; }
    daemon_loaded || { fail "the daemon's job is not loaded"; exit 1; }
    stop_daemon || exit 1
    set_aside || { fail "set the user's settings aside"; exit 1; }
    trap clean_up EXIT
    devctl reset-state || { fail "reset-state"; exit 1; }
    client monitor wait-driver 10
    start_daemon || exit 1
    eventually 5 status_is "daemon.device=null" || { fail "the daemon answers"; exit 1; }
    if [[ ,$only, != *,settings,* ]]; then
        vspk set --device "$output" --hold $HOLD --margin 300
        tone --wait-present 5 || { fail "Virtual Speakers appears"; exit 1; }
    fi
    for part in ${only//,/ }; do
        "check_$part"
    done
    exit $failed
}
main
