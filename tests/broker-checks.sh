#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks a running broker from the outside, on this machine. Prints one line per check, exits
# nonzero if one fails.
#
#   broker-checks.sh live
#       the installed broker; needs devctl and the staging directory (tests/broker-live.sh)
#   broker-checks.sh local TEST_BROKER TESTCLIENT
#       the same server under another name, as this user (CTest)
set -uo pipefail
PATH=/usr/bin:/bin:/usr/sbin:/sbin

BASE=io.github.jederneim.vspk
DEVCTL=/Library/PrivilegedHelperTools/$BASE.devctl
DAEMON=gui/$(id -u)/$BASE.router
daemon_stopped=
failed=0
background=

ok() { echo "ok   $1"; }
fail() { echo "FAIL $1"; failed=1; [ ! -s "$TEMP/out" ] || sed 's/^/     | /' "$TEMP/out"; }
check() {  # check DESCRIPTION COMMAND...
    local what=$1
    shift
    if "$@"; then ok "$what"; else fail "$what"; fi
}

client() { "$CLIENT" --service "$SERVICE" "$@" < /dev/null; }
# gives STATUS PATTERN ARGUMENT...: runs the client; checks its exit code and output
gives() {
    local want=$1 pattern=$2 got
    shift 2
    client "$@" > "$TEMP/out" 2>&1
    got=$?
    [ $got = "$want" ] && grep -Eq -- "$pattern" "$TEMP/out" && return 0
    echo "     $* : exit $got, expected $want and /$pattern/"
    return 1
}
# A client in the background, with its output in $TEMP/bg
start() {
    : > "$TEMP/bg"
    # Not through client(), so that $! is the client itself.
    "$CLIENT" --service "$SERVICE" "$@" < /dev/null > "$TEMP/bg" 2>&1 &
    background=$!
}
finish() { wait "$background" 2> /dev/null; }
# says PATTERN: waits up to 10 s for a line from the background client
says() {
    local i
    for i in {1..200}; do
        if grep -Eq -- "$1" "$TEMP/bg"; then return 0; fi
        sleep 0.05
    done
    cp "$TEMP/bg" "$TEMP/out"
    return 1
}
# As says, for the second line that matches
says_twice() {
    local i
    for i in {1..200}; do
        [ "$(grep -Ec -- "$1" "$TEMP/bg")" -lt 2 ] || return 0
        sleep 0.05
    done
    return 1
}

# ---- What differs between the two modes

start_test_broker() {
    mkfifo "$TEMP/in" 2> /dev/null
    "$TEST_BROKER" "$SERVICE" "$SUPPORT" "$(id -un)" < "$TEMP/in" > "$TEMP/broker" 2>&1 &
    broker=$!
    exec 9> "$TEMP/in"  # the broker runs until this is closed
    local i
    for i in {1..100}; do
        if gives 3 "unknown role" raw 99 1 > /dev/null; then return 0; fi
        sleep 0.05
    done
    echo "FAIL the test broker does not start"
    exit 1
}
restart_broker() {
    if [ $MODE = live ]; then
        sudo -n "$DEVCTL" restart-broker < /dev/null > "$TEMP/out" 2>&1
    else
        kill -9 "$broker"
        wait "$broker" 2> /dev/null
        exec 9>&-
        start_test_broker
    fi
}
rights() {
    local count
    count=$(wc -l < "$TEMP/broker")
    echo >&9
    local i
    for i in {1..50}; do
        if [ "$(wc -l < "$TEMP/broker")" -gt "$count" ]; then break; fi
        sleep 0.02
    done
    tail -1 "$TEMP/broker"
}
cleanup() {
    [ -z "$background" ] || kill "$background" 2> /dev/null
    if [ $MODE = local ]; then
        kill -9 "$broker" 2> /dev/null
        wait "$broker" 2> /dev/null
    fi
    [ -z "$daemon_stopped" ] ||
        launchctl bootstrap "gui/$(id -u)" "/Library/LaunchAgents/$BASE.router.plist"
    rm -rf "$TEMP"
}

# ---- Checks

check_roles() {
    local role
    if [ $MODE = live ]; then
        check "driver role: refused, not coreaudiod" gives 3 "0x56530103" driver
    fi
    for role in 0 4 4294967295; do
        check "role $role: refused, unknown" gives 3 "0x56530101" raw $role 1
    done
    for role in 1 2 3 4; do
        check "role $role with version 0: refused, version" gives 3 "0x56530102" raw $role 0
        check "role $role with version 2: refused, version" gives 3 "0x56530102" raw $role 2
    done

    # Without the hardened runtime, so that the code hash differs. The identifier says nothing
    # to a requirement that pins hashes.
    local identifier=$BASE.testclient
    [ $MODE = live ] || identifier=other
    cp "$CLIENT" "$TEMP/other"
    codesign --force --sign - --identifier "$identifier" "$TEMP/other" 2> /dev/null ||
        fail "codesign"
    local allowed=$CLIENT
    CLIENT=$TEMP/other
    check "router role, other code: refused" gives 3 "0x56530104" router
    check "monitor role, other code: refused" gives 3 "0x56530104" monitor
    if [ $MODE = live ]; then
        check "driver role, other code: refused, not coreaudiod" gives 3 "0x56530103" driver
    fi
    CLIENT=$allowed
    if arch -x86_64 /usr/bin/true 2> /dev/null && [ "$(uname -m)" = arm64 ]; then
        check "the other architecture's code: granted" \
            arch -x86_64 "$CLIENT" --service "$SERVICE" monitor
    fi
}

check_router() {
    start router hold 60
    says "status 0x0" && ok "router: granted" || fail "router: granted"
    check "a second router: refused, busy" gives 3 "0x56530105" router
    check "a monitor beside a router: granted, sees its pid" \
        gives 0 "^router=$background " monitor show
    kill -TERM "$background"
    finish
    check "a router after one that was terminated: granted" gives 0 "status 0x0" router
    local i
    for i in {1..20}; do
        gives 0 "status 0x0" router || break
    done
    check "20 routers in a row: granted" [ "$i" = 20 ]
    client router crash > "$TEMP/bg" 2>&1
    check "a router crashes" says "crashing"
    check "a router after a crash: granted" gives 0 "status 0x0" router
    check "nobody is listed any more" gives 0 "^router=0 " monitor show
}

check_memory() {
    check "a write through a monitor's mapping faults" gives 0 "^write: signal 10" monitor write
    check "a monitor gets no writable view" gives 0 "^read-only" monitor write
    check "a router can write" gives 0 "^write: succeeded" router write
}

saved_is() { gives 0 "^saved=$1\$" monitor show; }
file_rates() { plutil -extract Rates json -o - "$SUPPORT/state.plist" 2> /dev/null; }

check_state() {
    check "at first, no configuration" saved_is unconfigured
    check "router publishes and notifies" \
        gives 0 "^saved=48000,44100@48000" router config 48000,44100 notify hold 0.5 show
    check "it is in the file" [ "$(file_rates)" = "[48000,44100]" ]
    check "the file belongs to the broker's user alone" \
        [ "$(stat -f '%u %Lp' "$SUPPORT/state.plist")" = "$OWNER 644" ]
    check "an unusable configuration" gives 0 "" router bad-config notify hold 0.5
    check "does not replace the saved one" saved_is 48000,44100@48000
    restart_broker
    check "the configuration survives a broker restart" saved_is 48000,44100@48000
    local i
    for i in {1..10}; do
        gives 0 "" router config $((44100 + i)) notify || break
        saved_is "$((44100 + i))@$((44100 + i))" || break
    done
    check "10 routers that publish and exit at once: all saved" [ "$i" = 10 ]
    client router config 96000 crash > "$TEMP/bg" 2>&1
    check "a router that crashes before it notifies: saved" saved_is 96000@96000
    check "a router unconfigures" gives 0 "" router unconfigure notify
    # Also makes sure that the broker has read that before it is killed.
    check "that is saved" saved_is unconfigured
    restart_broker
    check "that survives a broker restart too" saved_is unconfigured
}

check_restart() {
    local role i
    client router config 48000 notify > /dev/null
    for role in router monitor router router; do
        start $role reattach 5 show
        says "^waiting" || fail "$role attaches"
        restart_broker
        if says "^attached again" && says "^saved="; then
            ok "killed broker: $role $(grep '^attached again' "$TEMP/bg")"
        else
            cp "$TEMP/bg" "$TEMP/out"
            fail "killed broker: $role attaches again within 5 s"
        fi
        check "  with the saved configuration" grep -qx "saved=48000@48000" "$TEMP/bg"
        finish
    done
    # Two kills in a row: the second hits a broker that has only just started, which is when
    # launchd delays the next start.
    start router reattach 5 reattach 5
    says "^waiting" || fail "router attaches"
    restart_broker
    says "^attached again.*" && says_twice "^waiting" || fail "killed broker: attached again"
    restart_broker
    finish
    check "killed twice in a row: $(tail -1 "$TEMP/bg")" \
        [ "$(grep -c '^attached again' "$TEMP/bg")" = 2 ]
    cp "$TEMP/bg" "$TEMP/out"
}

# A client whose files make the code check hang must not hold up anybody else.
check_trap() {
    local app=$TEMP/Trap.app pids=() i before after
    mkdir -p "$app/Contents/MacOS"
    cat > "$app/Contents/Info.plist" << EOF
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict><key>CFBundleExecutable</key><string>trap</string>
<key>CFBundleIdentifier</key><string>trap</string></dict></plist>
EOF
    cp "$CLIENT" "$app/Contents/MacOS/trap"
    codesign --force --sign - "$app" 2> /dev/null || fail "codesign"
    for i in 1 2 3; do
        cp -R "$app" "$TEMP/Trap$i.app"
        "$TEMP/Trap$i.app/Contents/MacOS/trap" --service "$SERVICE" trap \
            "$TEMP/Trap$i.app/Contents/MacOS/trap" < /dev/null > "$TEMP/trap$i" 2>&1 &
        pids+=($!)
    done
    sleep 0.3
    check "3 clients that make their code check hang: it hangs" [ ! -s "$TEMP/trap1" ]
    before=$(perl -MTime::HiRes=time -e 'print int(time * 1000)')
    check "  others are served meanwhile" gives 0 "status 0x0" router
    after=$(perl -MTime::HiRes=time -e 'print int(time * 1000)')
    check "  within half a second ($((after - before)) ms)" [ $((after - before)) -lt 500 ]
    wait "${pids[@]}"
    cp "$TEMP/trap1" "$TEMP/out"
    check "  they are refused" \
        [ "$(cat "$TEMP"/trap[123] | grep -c "status 0x31 ")" = 3 ]
}

check_abuse() {
    local before after line
    if [ $MODE = local ]; then
        client abuse > /dev/null 2>&1  # the first one loads what the system frameworks need
        sleep 0.5
        before=$(rights)
    fi
    client abuse > "$TEMP/abuse" 2>&1
    local status=$?
    while IFS= read -r line; do echo "$line"; done < "$TEMP/abuse"
    check "hostile messages change nothing" [ $status = 0 ]
    if [ $MODE = local ]; then
        sleep 0.5
        after=$(rights)
        check "no port rights leak ($before, then $after)" [ "$before" = "$after" ]
    fi
}

# The broker logs every decision with pid, uid and path.
logged() {
    log show --last 1m --style compact \
        --predicate "subsystem == \"$BASE\" && category == \"broker\"" > "$TEMP/log" 2> /dev/null
    grep -Eq "$1" "$TEMP/log"
}
eventually_logged() {
    local i
    for i in {1..5}; do
        if logged "$1"; then return 0; fi
        sleep 1
    done
    return 1
}
check_log() {
    start driver
    finish
    check "a refusal is in the log" eventually_logged \
        "refused: driver, pid $background, uid $(id -u), .*vspk-testclient"
    start monitor
    finish
    check "a grant is in the log" eventually_logged \
        "granted: monitor, pid $background, uid $(id -u), .*vspk-testclient"
}

main() {
    MODE=${1:-}
    broker=
    TEMP=$(mktemp -d) || exit 1
    case $MODE in
    live)
        SERVICE=$BASE.broker CLIENT=$HOME/.vspk-staging/vspk-testclient OWNER=0
        SUPPORT="/Library/Application Support/$BASE"
        trap cleanup EXIT
        # The daemon may have the router's place.
        if launchctl bootout "$DAEMON" 2> /dev/null; then daemon_stopped=1; fi
        # A Mac that is only reached over ssh would fall asleep.
        caffeinate -u -t 2
        caffeinate -i -w $$ < /dev/null > /dev/null 2>&1 &
        sudo -n "$DEVCTL" reset-state < /dev/null > "$TEMP/out" 2>&1 || { fail "reset-state"; exit 1; }
        ;;
    local)
        [ $# = 3 ] || exit 2
        TEST_BROKER=$2 CLIENT=$3 OWNER=$(id -u)
        SERVICE=vspk.test.$$ SUPPORT=$TEMP/support
        trap cleanup EXIT
        mkdir -m 755 "$SUPPORT"
        echo "identifier \"$BASE.testclient\"" > "$SUPPORT/router.req"
        chmod 644 "$SUPPORT/router.req"
        start_test_broker
        ;;
    *)
        echo "usage: $0 live | local TEST_BROKER TESTCLIENT" >&2
        exit 2
        ;;
    esac
    check_state
    check_roles
    check_router
    check_memory
    check_restart
    check_trap
    check_abuse
    [ $MODE = local ] || check_log
    exit $failed
}
# The whole script is read before anything runs, because it may come from standard input.
main "$@"
