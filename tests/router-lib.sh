# SPDX-License-Identifier: BSL-1.0
#
# What the scripts that run the router share. Sourced after checks-lib.sh, with $output set before
# start_router is called.

VSPK=$HOME/.vspk-staging/vspk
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
# show_pauses TIME: whether the machine has stood still since then, or a process has skipped an IO cycle
# (F-86). Needs $TEMP/pauses, the output of pause_watch.py.
show_pauses() {
    awk -v from="$1" '$1 " " $2 >= from' "$TEMP/pauses" | head -20 |
        sed 's/^/     the whole machine: /'
    /usr/bin/log show --start "$1" --style compact --info \
        --predicate 'process != "log" && eventMessage CONTAINS "due to overload"' 2> /dev/null |
        grep "due to overload" | cut -c 1-170 | head -20 | sed 's/^/     system log: /'
}
