#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the installed daemon (SPEC 11 and 12) on one output of this machine, with quiet tones and
# silence: settings, clients, binaural rendering and imported HRTFs, and that it plays again without
# anybody's help after a crash, a new start of its job as at a login, a start without the output, a
# killed broker and another router. Needs
# devctl, the staging directory and somebody logged in at the console. The user's settings and clock
# offsets are set aside and come back at the end. Prints one line per check, exits nonzero if one fails.
# Run by tests/daemon-live.sh.
#
#   daemon-checks.sh TOOLS [--rate HZ] [--other HZ] [--output UID] [--only NAME,...]
#
# --rate and --output are as for router-checks.sh. --other is another rate of the output to change to;
# without it that is left out. --only selects from: settings clients start setup buffer binaural crash login
# missing broker busy apps off. The speaker setup that macOS has for Virtual Speakers comes back at the end, too.
set -uo pipefail
usage() { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }
[ $# -ge 1 ] || usage
TOOLS=$1
shift
rate=48000 output= other= only=settings,clients,start,setup,buffer,binaural,crash,login,missing,broker,busy,apps,off
while [ $# -gt 1 ]; do
    case $1 in
    --rate) rate=$2 ;;
    --other) other=$2 ;;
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
HOLD=1.5

wrap_output() { run "$TONE" --device "$real" --wrap "$WRAPPED"; }
unwrap_output() { run "$TONE" --device "$WRAPPED" --unwrap 1; }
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

# Clients and signals that come in the first moments of the daemon (F-120, F-121).
check_start() {
    local round crashed=0 refused=0 slow=0 silent=0 before began connected watchers=()
    for round in {1..20}; do
        stop_daemon || fail "the job ends"
        rm -f "${USER_FILES:?}/settings.plist"
        start_daemon || fail "the job starts"
        # Every other time without waiting for the first answer.
        [ $((round % 2)) = 0 ] || eventually 5 daemon_answers || fail "the daemon answers"
        vspk set --device "$output" --mode always || refused=$((refused + 1))
        before=$(daemon_pid)
        eventually 5 status_is "daemon.state=\"running\"" "daemon.device=\"$output\"" ||
            silent=$((silent + 1))
        sleep 0.5
        [ -n "$before" ] && [ "$(daemon_pid)" = "$before" ] || crashed=$((crashed + 1))
    done
    echo "     $round starts: $crashed crashed, $refused refused, $silent without a router"
    check "an output is chosen right after the start: always accepted" [ $refused = 0 ]
    check "  the daemon goes on running" [ $crashed = 0 ]
    check "  and the router runs" [ $silent = 0 ]
    for round in {0..19}; do
        stop_daemon || fail "the job ends"
        start_daemon || fail "the job starts"
        sleep "$(bc <<< "scale=3; $round / 100")"
        began=$(date +%s)
        stop_daemon || fail "the job ends"
        [ $(($(date +%s) - began)) -le 3 ] || slow=$((slow + 1))
    done
    check "the job is unloaded right after its start: ends at once, 20 times" [ $slow = 0 ]
    # As at a logout with the app open.
    slow=0
    begin_sound 200
    for round in {1..5}; do start "watch$round" "$TOOLS/vspk-watch" 200 levels; watchers+=("$last"); done
    for round in {1..20}; do
        start_daemon || fail "the job starts"
        eventually 5 plays || fail "a sound"
        # The clients try again every 2 s.
        sleep "$(bc <<< "scale=3; 2.2 + $round / 50")"
        began=$(date +%s)
        stop_daemon || fail "the job ends"
        [ $(($(date +%s) - began)) -le 3 ] || slow=$((slow + 1))
    done
    connected=$(cat "$TEMP"/watch[1-5] | grep -c '^connection 0$')
    check "5 clients are connected at each of 20 starts" [ "$connected" -ge 100 ]
    check "  the job is unloaded while they get levels: ends at once" [ $slow = 0 ]
    for round in "${watchers[@]}"; do end "$round"; done
    end_sound
    start_daemon || fail "the job starts"
    vspk set --mode on-demand --hold $HOLD --margin 300 || fail "the settings of the other checks"
}
daemon_answers() { vspk status && ! grep -qx "daemon=null" "$TEMP/out"; }

# The speaker setup that macOS keeps for Virtual Speakers (SPEC 11), changed by another process as in Audio MIDI Setup.
NONE=4294967295
REAR_7_1=1,2,3,4,5,6,33,34
STEREO=1,2,$NONE,$NONE,$NONE,$NONE,$NONE,$NONE
OCTAGONAL=1,2,3,9,5,6,35,36
setup_is() { status_is "daemon.speaker_setup=$1"; }
labels_are() { tone --show && [ "$(detail layout=)" = "layout=$1" ]; }
check_setup() {
    local pid
    tone --show || fail "read the setup"
    first_layout=$(detail layout= | sed 's/^layout=//')
    echo "     the labels at first: $first_layout"
    start watch "$TOOLS/vspk-watch" 12
    eventually 5 grep -q "^setup" "$TEMP/watch" || fail "a client is connected"
    tone --set-layout "$STEREO" || fail "set the setup"
    check "another process sets \"Stereo\": the daemon has it within 2 s" eventually 2 setup_is '"Stereo"'
    tone --set-layout "1,2,3,4,5,6,$NONE,$NONE" || fail "set the setup"
    check "  and \"5.1 Surround\"" eventually 2 setup_is '"5.1 Surround"'
    tone --set-layout "$OCTAGONAL" || fail "set the setup"
    check "  and \"Octagonal\"" eventually 2 setup_is '"Octagonal"'
    check "a client asks for 7.1 Rear Surround" exits 0 run "$TOOLS/vspk-watch" --reset-setup
    check "  the daemon has it" eventually 2 setup_is '"7.1 Rear Surround"'
    check "  and macOS" labels_are "$REAR_7_1"
    finish "$last"
    check "  a client was told each time" [ "$(grep '^setup' "$TEMP/watch" | uniq | tail -4 | tr '\n' ' ')" = \
        "setup Stereo setup 5.1 Surround setup Octagonal setup 7.1 Rear Surround " ]
    begin_sound 60
    eventually 5 plays || fail "a sound"
    tone --set-layout "2,1,3,4,5,6,33,34" || fail "set the setup"
    check "a change during a sound, by hand" eventually 2 setup_is '"other"'
    check "  no frame is late or lost" clean_counters
    end_sound
    tone --set-layout "$STEREO" || fail "set the setup"
    eventually 2 setup_is '"Stereo"' || fail "the setup"
    pid=$(daemon_pid)
    devctl restart-audio || fail "restart-audio"
    check "coreaudiod restarts: the daemon has the setup again within 10 s" eventually 10 setup_is '"Stereo"'
    sleep 3
    check "  and sets nothing by itself" labels_are "$STEREO"
    check "  it is the same process" [ "$(daemon_pid)" = "$pid" ]
    tone --set-layout "$OCTAGONAL" || fail "set the setup"
    check "  a change after that is noticed" eventually 2 setup_is '"Octagonal"'
    vspk set --device none || fail "no output"
    check "Virtual Speakers is hidden: no setup" eventually 5 setup_is null
    check "  and none can be set" exits 1 run "$TOOLS/vspk-watch" --reset-setup
    vspk set --device "$output" || fail "the output"
    check "  it returns: the setup is there" eventually 5 setup_is '"Octagonal"'
    stop_daemon && start_daemon || fail "restart the job"
    check "a new start of the job: the same" eventually 5 setup_is '"Octagonal"'
    tone --set-layout "$first_layout" || fail "restore the setup"
    check "the setup from before is restored" labels_are "$first_layout"
    first_layout=
}
first_layout=

# The steps of the buffer. tests/endurance-checks.sh plays with each of them at every rate.
latency_of() {  # latency_of 1|2|3: what the step gives, as the daemon says
    vspk status
    sed -n 's/^daemon.step_latency=\[\(.*\)\]$/\1/p' "$TEMP/out" | cut -d, -f"$1"
}
plays_with() {  # plays_with BUFFER REPORTED_LATENCY
    plays && shows "daemon.buffer=$1" "reported_latency=$2"
}
check_buffer() {
    local low standard stable frames
    check "the buffer's default is the step standard" status_is 'daemon.buffer="standard"'
    begin_sound 90
    eventually 5 plays || fail "a sound"
    low=$(latency_of 1) standard=$(latency_of 2) stable=$(latency_of 3)
    echo "     the steps give $low, $standard and $stable frames of latency at $rate Hz"
    check "  it gives the latency that the state names" plays_with '"standard"' "$standard"
    check "  and each step gives more than the one before" [ "$low" -lt "$standard" -a "$standard" -lt "$stable" ]
    check "the step stable during a sound" exits 0 vspk set --buffer stable
    check "  plays within 5 s, with the latency that was foretold" eventually 5 plays_with '"stable"' "$stable"
    check "the step low-latency during a sound" exits 0 vspk set --buffer low-latency
    check "  plays within 5 s, with the latency that was foretold" eventually 5 plays_with '"low-latency"' "$low"
    if [ -n "$other" ]; then
        run "$TONE" --device "$output" --set-rate "$other" || fail "set the rate"
        check "the output changes to $other Hz: plays within 8 s" eventually 8 plays_at "$other"
        check "  with the same step at that rate" plays_with '"low-latency"' "$(latency_of 1)"
        run "$TONE" --device "$output" --set-rate "$rate" || fail "set the rate back"
        check "  and back" eventually 8 plays_at "$rate"
        check "  with the latency from before" eventually 5 plays_with '"low-latency"' "$low"
    fi
    stop_daemon && start_daemon || fail "restart the job"
    check "a new start of the job: plays with the same step" eventually 5 plays_with '"low-latency"' "$low"
    # The latency holds the buffer twice, so a number of frames can be told from it.
    frames=$((standard - (stable - standard) + 2 * 700))
    check "a number of frames" exits 0 vspk set --buffer 700
    check "  plays within 5 s, with the latency of that" eventually 5 plays_with 700 "$frames"
    stop_daemon && start_daemon || fail "restart the job"
    check "  also after a new start of the job" eventually 5 plays_with 700 "$frames"
    check "what is no step: exit 2" exits 2 vspk set --buffer middle
    check "  changes nothing" plays_with 700 "$frames"
    check "0 is the default" exits 0 vspk set --buffer 0
    check "  plays within 5 s" eventually 5 plays_with '"standard"' "$standard"
    sleep 3
    check "  no frame is late or lost" clean_counters
    end_sound
}

# What the rendering in use makes of a tone on L alone: the downmix leaves the right ear silent.
output_levels() {
    run "$TOOLS/vspk-watch" 1.5 levels
    awk '$1 == "levels" { print $10, $11 }' "$TEMP/out"
}
both_ears() { output_levels | awk '{ exit !(NF == 2 && $1 > 0 && $2 > 0) }'; }
left_ear() { output_levels | awk '{ exit !(NF == 2 && $1 > 0 && $2 == 0) }'; }
renders() {  # renders RENDERING HRTF
    status_is "daemon.rendering_used=\"$1\"" "daemon.hrtf=\"$2\"" "daemon.error=null"
}

angles_are() {  # angles_are FRONT,SIDE,REAR
    renders_binaural && shows "daemon.angles=[$(sed 's/,/.000,/g; s/$/.000/' <<< "$1")]"
}

belongs_to() {  # belongs_to HRTF FRONT,SIDE,REAR ROOM
    renders binaural "$1" && angles_are "$2" && shows "daemon.room=$3"
}

check_binaural() {
    local name="$BASE test" before after round kept=1
    local file=$USER_FILES/hrtf/$name.vhrtf
    [ ! -e "$file" ] || rm "$file"  # of a test that was killed
    : > "$TEMP/empty.sofa"
    cp "$TOOLS/example.sofa" "$TEMP/$name.sofa"
    vspk set --rendering binaural --hrtf default || fail "binaural rendering"
    start sound "$TONE" --seconds 90 --channels 2 --only 1 --gain 0.02
    sound=$last
    check "a sound on L alone, binaural" eventually 5 plays
    check "  with the shipped HRTF" renders binaural default
    check "  is in both ears" both_ears
    before=$(cpu_time)
    sleep 5
    after=$(cpu_time)
    echo "     CPU time of the daemon: $(percent "$before" "$after" 5) %"
    check "the downmix during the sound" exits 0 vspk set --rendering downmix
    check "  is in use" eventually 5 renders downmix default
    sleep 0.3
    check "  and only on the left" left_ear
    before=$(cpu_time)
    sleep 5
    after=$(cpu_time)
    echo "     CPU time of the daemon: $(percent "$before" "$after" 5) %"
    check "binaural again" exits 0 vspk set --rendering binaural
    check "  is in use" eventually 5 renders binaural default
    check "  in both ears" both_ears
    check "another amount of the room" exits 0 vspk set --room 0
    check "other angles of the speakers" exits 0 vspk set --angles 22,100,150
    check "  are in use" eventually 5 angles_are 22,100,150
    check "  in both ears" both_ears
    check "one angle out of range: exit 2" exits 2 vspk set --angles 40,90,176
    check "  none is changed" angles_are 22,100,150
    check "the angles of the narrowest and widest speakers" exits 0 vspk set --angles 5,60,175
    check "  are in use" eventually 5 angles_are 5,60,175
    check "an empty SOFA file: refused" exits 1 vspk set --hrtf "$TEMP/empty.sofa"
    sed 's/^/     /' "$TEMP/out"
    check "  the shipped HRTF stays" renders binaural default
    check "a SOFA file is imported and chosen" exits 0 vspk set --hrtf "$TEMP/$name.sofa"
    check "  it is in use" eventually 5 renders binaural "$name"
    check "  in both ears" both_ears
    check "  with the default angles and room, not with those of the shipped one" \
        belongs_to "$name" 30,100,145 0.500
    check "angles and room for it" exits 0 vspk set --angles 40,110,170 --room 1
    check "the shipped HRTF again" exits 0 vspk set --hrtf default
    check "  brings back its own" eventually 5 belongs_to default 5,60,175 0.000
    check "  in both ears" both_ears
    for round in {1..5}; do
        vspk set --hrtf "$name" && eventually 5 belongs_to "$name" 40,110,170 1.000 || kept=0
        sleep 0.5
        vspk set --hrtf default && eventually 5 belongs_to default 5,60,175 0.000 || kept=0
        sleep 0.5
    done
    check "to and fro $round times, each time with its own" [ $kept = 1 ]
    check "an HRTF together with new angles" exits 0 vspk set --hrtf "$name" --angles 35,105,165
    check "  they are for that one, and its room stays" eventually 5 belongs_to "$name" 35,105,165 1.000
    check "  in both ears" both_ears
    check "none of this loses a frame" clean_counters
    end_sound
    stop_daemon || fail "the job ends"
    echo damaged > "$file"
    begin_sound 15
    start_daemon || fail "the job starts"
    check "the file is damaged at a start: plays within 5 s" eventually 5 plays
    check "  with the shipped HRTF" status_is "daemon.rendering_used=\"binaural\""
    check "  and says so" grep -q "^daemon.error=.*the HRTF $name cannot be used" "$TEMP/out"
    check "  the setting and its angles stay" \
        shows "daemon.hrtf=\"$name\"" "daemon.angles=[35.000,105.000,165.000]" "daemon.room=1.000"
    end_sound
    vspk set --hrtf default || fail "choose the shipped HRTF"
    check "the damaged one cannot be chosen" exits 1 vspk set --hrtf "$name"
    check "the angles and the room are as before the new start" belongs_to default 5,60,175 0.000
    vspk set --angles default --room 0.25 || fail "reset the angles"
    check "  and after a reset the defaults" angles_are 30,100,145
    check "  which changes nothing else" status_is "daemon.room=0.250"
    vspk set --room 0.5 || fail "the room of the other checks"
    check "it is imported again" exits 0 vspk set --hrtf "$TEMP/$name.sofa"
    check "  and in use, with its angles and room from before" \
        eventually 5 belongs_to "$name" 35,105,165 1.000
    check "deleted while it is chosen" exits 0 run "$TOOLS/vspk-watch" --delete "$name"
    check "  the shipped HRTF is in use" eventually 5 renders binaural default
    check "  the file is gone" [ ! -e "$file" ]
    check "imported once more after that: the defaults" exits 0 vspk set --hrtf "$TEMP/$name.sofa"
    check "  are in use" eventually 5 belongs_to "$name" 30,100,145 0.500
    run "$TOOLS/vspk-watch" --delete "$name" || fail "delete the HRTF"
    eventually 5 renders binaural default || fail "the shipped HRTF"
    check "the shipped one cannot be deleted" exits 1 run "$TOOLS/vspk-watch" --delete KU100
    if [ -n "$other" ]; then
        begin_sound 25
        eventually 5 plays || fail "a sound"
        run "$TONE" --device "$output" --set-rate "$other" || fail "set the rate"
        check "the output changes to $other Hz during a sound: plays within 8 s" \
            eventually 8 plays_at "$other"
        check "  binaural" renders binaural default
        run "$TONE" --device "$output" --set-rate "$rate" || fail "set the rate back"
        check "  and back" eventually 8 plays_at "$rate"
        check "  binaural" renders binaural default
        end_sound
    fi
}
plays_at() { plays && shows "rate=$1"; }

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

clean_up() {
    stop_router
    [ -z "$first_layout" ] || tone --set-layout "$first_layout"
    pkill -x -f ".*/MacOS/$BASE.test.daemon"
    stop_daemon
    unwrap_output
    [ -z "$other" ] || run "$TONE" --device "$real" --set-rate "$rate"
    rm -f "$USER_FILES/hrtf/$BASE test.vhrtf"
    rmdir "$USER_FILES/hrtf" 2> /dev/null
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
    no_new_crash
    exit $failed
}
main
