# SPDX-License-Identifier: BSL-1.0
#
# What the scripts that run the router share. Sourced after checks-lib.sh, with $output set before
# start_router is called.

VSPK="/Applications/Virtual Speakers.app/Contents/MacOS/vspk"
VIRTUAL=$BASE.driver.speakers
LABEL=$BASE.test.router
DOMAIN=gui/$(id -u)

vspk() { run "$VSPK" "$@"; }
exits() {  # exits CODE COMMAND...
    local wanted=$1 status=0
    shift
    "$@" || status=$?
    [ $status = "$wanted" ] || { echo "exit $status, not $wanted" >> "$TEMP/out"; return 1; }
}
stats() { run /usr/bin/python3 "$TOOLS/router_stats.py" "$@"; }
stats_say() { stats "$@"; local status=$?; sed 's/^/     /' "$TEMP/out"; return $status; }
status_is() {  # status_is LINE...
    vspk status && shows "$@"
}
eventually() {  # eventually SECONDS COMMAND...
    local tries=$(($1 * 5)) i
    shift
    for ((i = 0; i < tries; i++)); do
        if "$@" > /dev/null; then return 0; fi
        sleep 0.2
    done
    "$@"
}
output_rate() {
    "$VSPK" devices --json | /usr/bin/python3 -c \
        'import json, sys; print([d["rate"] for d in json.load(sys.stdin) if d["uid"] == sys.argv[1]][0])' \
        "$1"
}

# ---- The router as a LaunchAgent. Its files are $TEMP/NAME.{jsonl,wav,err}.

start_router() {  # start_router NAME ARGUMENT...
    local name=$1 plist=$TEMP/$LABEL.plist argument
    shift
    stop_router
    {
        printf '<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict>\n'
        printf '<key>Label</key><string>%s</string>\n<key>RunAtLoad</key><true/>\n' "$LABEL"
        printf '<key>ProcessType</key><string>Interactive</string>\n'
        printf '<key>StandardErrorPath</key><string>%s</string>\n' "$TEMP/$name.err"
        # The clock offsets go to the test's directory instead of the user's.
        printf '<key>EnvironmentVariables</key><dict><key>HOME</key><string>%s</string></dict>\n' \
            "$TEMP/home"
        printf '<key>ProgramArguments</key><array>\n'
        for argument in "$VSPK" run --device "$output" --stats "$TEMP/$name.jsonl" "$@"; do
            printf '<string>%s</string>\n' \
                "$(printf %s "$argument" | sed 's/&/\&amp;/g; s/</\&lt;/g')"
        done
        printf '</array></dict></plist>\n'
    } > "$plist"
    run launchctl bootstrap "$DOMAIN" "$plist" || return 1
    eventually 10 running_once "$name" || {
        cat "$TEMP/$name.err" >> "$TEMP/out"
        return 1
    }
}
running_once() { [ -f "$TEMP/$1.jsonl" ] && grep -qE '"state":"(running|idle)"' "$TEMP/$1.jsonl"; }
job() { launchctl print "$DOMAIN/$LABEL" 2> /dev/null; }
router_ended() { ! job | grep -q 'pid = '; }
# Ends it with SIGTERM if it still runs. Sets $exit_code.
stop_router() {
    exit_code=none
    job > /dev/null || return 0
    router_ended || launchctl kill TERM "$DOMAIN/$LABEL"
    eventually 10 router_ended
    exit_code=$(job | sed -n 's/^.*last exit code = \([0-9]*\).*$/\1/p')
    launchctl bootout "$DOMAIN/$LABEL" 2> /dev/null
    eventually 10 job_gone
}
job_gone() { ! job > /dev/null; }
router_exits() {  # router_exits CODE NAME
    stop_router
    cp "$TEMP/$2.err" "$TEMP/out"
    [ "$exit_code" = "$1" ] || { echo "exit $exit_code, not $1" >> "$TEMP/out"; return 1; }
}
# playing_again NAME: after its last restart there is a status that shows it playing.
playing_again() {
    awk '/"event":"restart"/ { seen = 1; good = 0 }
         seen && /"event":"status".*"playing":true/ { good = 1 }
         END { exit !good }' "$TEMP/$1.jsonl"
}
# show_skips TIME: the IO cycles that processes have skipped since then, by the system log. Several
# processes in the same millisecond mean that the machine had paused (F-86, F-98).
show_skips() {
    /usr/bin/log show --start "$1" --style compact --info \
        --predicate 'process != "log" && eventMessage CONTAINS "due to overload"' 2> /dev/null |
        awk '/due to overload/ {
                sub(/\[.*/, "", $4)
                if ($2 == at) { line = line " " $4 } else { if (line) print line; line = $2 " " $4 }
                at = $2
            }
            END { if (line) print line }' | head -40 | sed 's/^/     skipped an IO cycle: /'
}

# ---- The installed daemon with settings of the test. The user's settings and clock offsets are set aside.

USER_FILES="${HOME:?}/Library/Application Support/$BASE"
USER_FILE_NAMES="settings.plist rate-offsets.plist"
set_aside() {
    local name
    mkdir "$TEMP/user" || return
    for name in $USER_FILE_NAMES; do
        [ ! -e "$USER_FILES/$name" ] || cp -p "$USER_FILES/$name" "$TEMP/user/" || return
    done
    rm -f "${USER_FILES:?}/settings.plist"
    crash_reports > "$TEMP/reports"
}
bring_back() {
    local name
    [ -d "$TEMP/user" ] || return
    for name in $USER_FILE_NAMES; do
        if [ -e "$TEMP/user/$name" ]; then
            cp -p "$TEMP/user/$name" "$USER_FILES/"
        else
            rm -f "${USER_FILES:?}/${name:?}"
        fi
    done
    rmdir "$USER_FILES" 2> /dev/null
}
# A crash at the end of the process shows nowhere else.
crash_reports() { find "$HOME/Library/Logs/DiagnosticReports" -name 'vspk-*' 2> /dev/null | sort; }
no_new_crash() {
    sleep 10
    crash_reports | diff "$TEMP/reports" - > "$TEMP/out"
    check "there is no new crash report of vspk" [ ! -s "$TEMP/out" ]
}

# daemon_router NAME ARGUMENT...: start_router for the daemon, with binaural rendering. It takes the arguments of
# `vspk run` that are settings, and leaves out --check and --record. The statistics are in $TEMP/NAME.jsonl.
watcher=
daemon_router() {
    local name=$1 mode=on-demand hold=10 buffer=standard apps=()
    shift
    while [ $# -gt 0 ]; do
        case $1 in
        --check) shift; continue ;;
        --mode) mode=$2 ;;
        --hold) hold=$2 ;;
        --buffer) buffer=$2 ;;
        --app) apps+=(--app "$2") ;;
        esac
        shift 2
    done
    end_daemon_router
    vspk set --device "$output" --mode "$mode" --hold "$hold" --buffer "$buffer" --margin 256 \
        --rendering binaural --hrtf default --room 0.5 --angles default ${apps[@]+"${apps[@]}"} ||
        return 1
    tone --wait-present 5 || return 1
    start "$name.watcher" "$TOOLS/vspk-daemon-stats" "$TEMP/$name.jsonl"
    watcher=$last
    eventually 10 running_once "$name" && eventually 10 renders_binaural
}
renders_binaural() { status_is "daemon.rendering_used=\"binaural\"" "daemon.error=null"; }
# The next one is another router, whose counters begin at 0.
end_daemon_router() {
    [ -n "$watcher" ] || return 0
    end "$watcher"
    watcher=
    vspk set --device none
}
daemon_pid() { daemon_job | sed -n 's/^.*[^a-z]pid = \([0-9]*\)$/\1/p' | head -1; }
cpu_time() { ps -o time= -p "$(daemon_pid)" | awk -F: '{ print $(NF - 1) * 60 + $NF }'; }
percent() { bc <<< "scale=1; ($2 - $1) * 100 / $3"; }

# ---- A job that watches the machine beside the router (tests/witness.c). Its lines are in $TEMP/witness.
WITNESS=$BASE.test.witness
start_witness() {
    local plist=$TEMP/$WITNESS.plist argument
    {
        printf '<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict>\n'
        printf '<key>Label</key><string>%s</string>\n<key>RunAtLoad</key><true/>\n' "$WITNESS"
        printf '<key>ProcessType</key><string>Interactive</string>\n'
        printf '<key>StandardOutPath</key><string>%s</string>\n' "$TEMP/witness"
        printf '<key>StandardErrorPath</key><string>%s</string>\n' "$TEMP/witness.err"
        printf '<key>ProgramArguments</key><array>\n'
        for argument in "$(cd "$TOOLS" && pwd)/vspk-witness" 20000 "$output" 64; do
            printf '<string>%s</string>\n' "$argument"
        done
        printf '</array></dict></plist>\n'
    } > "$plist"
    launchctl bootout "$DOMAIN/$WITNESS" 2> /dev/null
    launchctl bootstrap "$DOMAIN" "$plist"
}
stop_witness() { launchctl bootout "$DOMAIN/$WITNESS" 2> /dev/null; }
