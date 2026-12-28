#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Tests tools/devctl.in without root and without touching the system: its paths are moved below
# a temporary directory, and the commands that need root are replaced by functions.
#
#   devctl-test.sh SOURCE_DIR BUILD_DIR
set -uo pipefail

SOURCE=$1 BUILD=$2
BASE=io.github.jederneim.vspk
TEMP=$(mktemp -d) || exit 1
TEMP=$(cd "$TEMP" && pwd -P)
trap 'rm -rf "$TEMP"' EXIT
APP="Applications/Virtual Speakers.app"
SYSTEM=$TEMP/system STAGE=$TEMP/staging LOG=$TEMP/log
failed=0
fail() { echo "FAIL $*"; failed=1; }

cat > "$TEMP/stubs" << EOF
LOG='$LOG' FAKE='$TEMP'
EOF
cat >> "$TEMP/stubs" << 'EOF'
id() { echo 0; }
chown() { :; }
install() {  # without -o and -g
    local args=()
    while [ $# -gt 0 ]; do
        case $1 in -o | -g) shift 2 ;; *) args+=("$1"); shift ;; esac
    done
    command install "${args[@]}"
}
pgrep() { [ -e "$FAKE/audio-pid" ] && command cat "$FAKE/audio-pid"; }
kill() { echo "kill $*" >> "$LOG"; }
sw_vers() { if [ -e "$FAKE/macos12" ]; then echo 12.7; else echo 27.3; fi; }
sleep() { :; }
killall() { echo "killall $*" >> "$LOG"; [ ! -e "$FAKE/no-coreaudiod" ]; }
launchctl() {
    case $1 in
    print)
        case $2 in
        gui/4711) [ ! -e "$FAKE/no-session" ] ;;
        gui/4711/*.router) [ -e "$FAKE/agent-loaded" ] ;;
        system/*.broker) [ -e "$FAKE/loaded" ] ;;
        *) echo "print $2" >> "$LOG"; false ;;
        esac ;;
    bootstrap)
        if [[ $2 = gui/4711 && $3 = */LaunchAgents/*.router.plist ]]; then
            echo load-agent >> "$LOG"
            [ ! -e "$FAKE/agent-loaded" ] && touch "$FAKE/agent-loaded"
            return
        fi
        echo load >> "$LOG"
        [ ! -e "$FAKE/bootstrap-fails" ] && [ ! -e "$FAKE/loaded" ] && touch "$FAKE/loaded" ;;
    bootout)
        if [[ $2 = gui/4711/*.router ]]; then
            echo unload-agent >> "$LOG"
            command rm "$FAKE/agent-loaded"
            return
        fi
        echo unload >> "$LOG"; [ -e "$FAKE/bootout-fails" ] || command rm "$FAKE/loaded" ;;
    kill) echo "kill $2" >> "$LOG" ;;
    esac
}
pmset() {
    if [ "$*" = "-g custom" ]; then command cat "$FAKE/pmset"; return; fi
    echo "pmset $*" >> "$LOG"
    [ ! -e "$FAKE/pmset-fails" ]
}
EOF

mkdir -p "$SYSTEM/Library/PrivilegedHelperTools" "$SYSTEM/Library/LaunchDaemons" \
    "$SYSTEM/Library/Application Support" "$SYSTEM/tmp" "$SYSTEM/Applications"
sed -e "s|@STAGING@|$STAGE|" -e "s|@UID@|4711|" -e "s|/Applications/|$SYSTEM/Applications/|g" -e "s|/Library/|$SYSTEM/Library/|g" \
    -e "s|/private/var/tmp/|$SYSTEM/tmp/|" -e "s|^cd /\$|cd /; . '$TEMP/stubs'|" \
    "$SOURCE/tools/devctl.in" > "$TEMP/devctl"
chmod +x "$TEMP/devctl"
grep -q "stubs" "$TEMP/devctl" || { echo "FAIL cannot insert the stubs"; exit 1; }
if grep -nE '[^a-zA-Z0-9._-]/(Library|Applications)/' "$TEMP/devctl"; then echo "FAIL system path left"; exit 1; fi

# run EXPECTED_STATUS ARGUMENT...
run() {
    local want=$1 got
    shift
    : > "$LOG"
    "$TEMP/devctl" "$@" > "$TEMP/out" 2>&1
    got=$?
    [ $got = "$want" ] || { fail "devctl $*: exit $got instead of $want"; cat "$TEMP/out"; }
}
restage() {
    rm -rf "$STAGE"
    cp -R "$BUILD/stage" "$STAGE" || exit 1
    /usr/libexec/PlistBuddy -c \
        "Set :ProgramArguments:0 $SYSTEM/Library/PrivilegedHelperTools/$BASE.broker" \
        "$STAGE/$BASE.broker.plist" || exit 1
    /usr/libexec/PlistBuddy -c "Set :ProgramArguments:0 $SYSTEM/$APP/Contents/MacOS/vspk" \
        "$STAGE/$BASE.router.plist" || exit 1
}
installed_files() { (cd "$SYSTEM" && find . ! -type d | sort); }
empty_system() { [ -z "$(installed_files)" ] || fail "$1: files left: $(installed_files)"; }

# rejected DESCRIPTION MESSAGE: installing the current staging directory must change nothing
rejected() {
    local before=$failed
    failed=0
    run 1 install
    grep -q "$2" "$TEMP/out" || { fail "$1: wrong message"; cat "$TEMP/out"; }
    [ ! -s "$LOG" ] || fail "$1: services were touched"
    empty_system "$1"
    [ $failed = 1 ] || { echo "ok   rejects $1"; failed=$before; }
}
resign() { codesign --force --sign - --options runtime "$@" 2> /dev/null || fail "codesign"; }

# ---- Arguments and environment, on the unmodified wrapper

sed -e "s|@STAGING@|$STAGE|" -e "s|@UID@|4711|" "$SOURCE/tools/devctl.in" > "$TEMP/plain"
chmod +x "$TEMP/plain"
for arguments in "" "unknown" "install /tmp" "version x" "sleep-test" "sleep-test 1" \
    "sleep-test 0 60" "sleep-test 61 60" "sleep-test 1 59" "sleep-test 1 3601" \
    "sleep-test 01 60" "sleep-test 1 60 1" "sleep-test 1;id 60" "sleep-test -1 60" \
    "sleep-test 99999999999999999999 60" "pause-audio" "pause-audio 0" "pause-audio 61" \
    "pause-audio 1 1" "--help"; do
    # shellcheck disable=SC2086
    "$TEMP/plain" $arguments > /dev/null 2>&1
    [ $? = 2 ] || fail "arguments '$arguments' are accepted"
done
mkdir "$TEMP/evil"
printf '#!/bin/sh\necho evil\n' | tee "$TEMP/evil/id" > "$TEMP/evil/rc"
chmod +x "$TEMP/evil/id"
version=$(PATH="$TEMP/evil:$PATH" BASH_ENV="$TEMP/evil/rc" ENV="$TEMP/evil/rc" "$TEMP/plain" version)
[ "$version" = "$(sed -n 's/^VERSION=//p' "$SOURCE/tools/devctl.in")" ] || fail "version: $version"
for command in install uninstall restart-audio restart-broker reset-state restore-power \
    "sleep-test 5 120" "pause-audio 5"; do
    # shellcheck disable=SC2086
    out=$(PATH="$TEMP/evil:$PATH" "$TEMP/plain" $command 2>&1) && fail "$command works without root"
    [ "$out" = "devctl: error: must run as root" ] || fail "$command: $out"
done
echo "ok   arguments and environment"

# ---- What install refuses

rm -rf "$STAGE"
rejected "a missing staging directory" "cannot copy"
ln -s "$BUILD/stage" "$STAGE"
rejected "a symlink as staging directory" "is not a directory"
rm "$STAGE"
restage; ln -s /etc/hosts "$STAGE/VirtualSpeakers.driver/Contents/link"
rejected "a symlink inside" "neither file nor directory"
CLI="$STAGE/Virtual Speakers.app/Contents/MacOS/vspk"
restage; mv "$CLI" "$TEMP/vspk"; ln -s "$TEMP/vspk" "$CLI"
rejected "a symlink as executable" "neither file nor directory"
restage; mkfifo "$STAGE/pipe"
rejected "a named pipe" "neither file nor directory"
restage; touch "$STAGE/extra"
rejected "an unexpected file" "unexpected file"
restage; touch "$STAGE/.hidden"
rejected "a hidden file" "unexpected file"
restage; rm "$STAGE/vspk-testclient"
rejected "a missing test client" "vspk-testclient: bad signature"
restage; resign --identifier other "$STAGE/Virtual Speakers.app"
rejected "a wrong identifier" "identifier is not"
restage; codesign --remove-signature "$STAGE/$BASE.broker"
rejected "an unsigned broker" "bad signature"
restage; echo x >> "$STAGE/$BASE.broker"
rejected "a changed broker" "bad signature"
restage; echo x > "$STAGE/VirtualSpeakers.driver/Contents/extra"
rejected "an unsealed file in the driver" "bad signature"
restage; lipo "$STAGE/vspk-testclient" -thin arm64 -output "$TEMP/thin"; mv "$TEMP/thin" "$STAGE/vspk-testclient"
rejected "a binary with one architecture" "not a universal binary"
restage; lipo "$CLI" -thin arm64 -output "$TEMP/thin"; mv "$TEMP/thin" "$CLI"
resign --identifier "$BASE.app" "$STAGE/Virtual Speakers.app"
rejected "a vspk with one architecture" "vspk: not a universal binary"
restage; resign --identifier other "$CLI"
resign --identifier "$BASE.app" "$STAGE/Virtual Speakers.app"
rejected "a vspk with a wrong identifier" "vspk (arm64): identifier is not"
restage
cat > "$TEMP/entitlements" << 'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict><key>com.apple.security.get-task-allow</key><true/></dict></plist>
EOF
set --
for file in "Virtual Speakers.app" "$BASE.broker" VirtualSpeakers.driver; do
    restage
    codesign -d --verbose=1 "$STAGE/$file" 2> "$TEMP/info"
    # Without the force option codesign leaves the entitlements out of a plug-in.
    [ "$file" != VirtualSpeakers.driver ] || set -- --force-library-entitlements
    resign "$@" --identifier "$(sed -n 's/^Identifier=//p' "$TEMP/info")" \
        --entitlements "$TEMP/entitlements" "$STAGE/$file"
    rejected "get-task-allow in $file" "get-task-allow"
done
restage; rm "$STAGE/$BASE.broker"; cp -R "$STAGE/VirtualSpeakers.driver" "$STAGE/$BASE.broker"
rejected "a directory as broker" "not a file"
restage
mkdir "$STAGE/VirtualSpeakers.driver/Contents/Helpers"
cp "$STAGE/vspk-testclient" "$STAGE/VirtualSpeakers.driver/Contents/Helpers/"
resign --identifier "$BASE.driver" "$STAGE/VirtualSpeakers.driver"
rejected "more code in the driver" "unexpected code"
restage
/usr/libexec/PlistBuddy -c "Set :CFBundleIdentifier other" \
    "$STAGE/VirtualSpeakers.driver/Contents/Info.plist"
rejected "another bundle ID" "CFBundleIdentifier"
restage; /usr/libexec/PlistBuddy -c "Set :ProgramArguments:0 /bin/sh" "$STAGE/$BASE.broker.plist"
rejected "a job with another program" "ProgramArguments"
restage; /usr/libexec/PlistBuddy -c "Add :Program string /bin/sh" "$STAGE/$BASE.broker.plist"
rejected "a job with a Program key" "Program is not allowed"

restage; rm -r "$STAGE/Virtual Speakers.app"
rejected "a missing app" "CFBundleIdentifier"
restage; rm "$STAGE/$BASE.router.plist"
rejected "a missing job of the daemon" "router.plist: not a property list"
restage; echo x > "$STAGE/Virtual Speakers.app/Contents/extra"
rejected "an unsealed file in the app" "bad signature"
restage; cp "$CLI" "$STAGE/Virtual Speakers.app/Contents/MacOS/other"
resign --identifier other "$STAGE/Virtual Speakers.app/Contents/MacOS/other"
resign --identifier "$BASE.app" "$STAGE/Virtual Speakers.app"
rejected "more code in the app" "unexpected code"
restage; /usr/libexec/PlistBuddy -c "Set :CFBundleIdentifier other" \
    "$STAGE/Virtual Speakers.app/Contents/Info.plist"
rejected "an app with another bundle ID" "CFBundleIdentifier"
restage; /usr/libexec/PlistBuddy -c "Set :ProgramArguments:1 run" "$STAGE/$BASE.router.plist"
rejected "a job with another command" "ProgramArguments"
restage; /usr/libexec/PlistBuddy -c "Add :ProgramArguments: string more" "$STAGE/$BASE.router.plist"
rejected "a job with more arguments" "ProgramArguments"
restage
mkdir -p "$SYSTEM/$APP/Contents"
printf '%s' '<plist version="1.0"><dict><key>CFBundleIdentifier</key><string>x</string></dict></plist>' \
    > "$SYSTEM/$APP/Contents/Info.plist"
run 1 install
grep -q "is another app" "$TEMP/out" && [ ! -s "$LOG" ] || fail "replaces another app"
run 0 uninstall
[ "$(installed_files)" = "./$APP/Contents/Info.plist" ] || fail "uninstall removes another app"
rm -r "${SYSTEM:?}/$APP"

# ---- Install, services, uninstall

restage
chmod 777 "$CLI" "$STAGE/VirtualSpeakers.driver"
restarted="killall -9 AirPlayXPCHelper killall -9 coreaudiod "
run 0 install
[ "$(tr '\n' ' ' < "$LOG")" = "load ${restarted}load-agent " ] || fail "install: $(cat "$LOG")"
support="$SYSTEM/Library/Application Support/$BASE"
# What the app holds besides its code is the business of app/tests/check_bundle.sh.
want=$(cat << EOF
$(cd "$STAGE" && find "./Virtual Speakers.app" -type f | sed 's|^\./|./Applications/|' | sort)
./Library/Application Support/$BASE/router.req
./Library/Audio/Plug-Ins/HAL/VirtualSpeakers.driver/Contents/Info.plist
./Library/Audio/Plug-Ins/HAL/VirtualSpeakers.driver/Contents/MacOS/VirtualSpeakers
./Library/Audio/Plug-Ins/HAL/VirtualSpeakers.driver/Contents/Resources/VirtualSpeakers.icns
./Library/Audio/Plug-Ins/HAL/VirtualSpeakers.driver/Contents/_CodeSignature/CodeResources
./Library/LaunchAgents/$BASE.router.plist
./Library/LaunchDaemons/$BASE.broker.plist
./Library/PrivilegedHelperTools/$BASE.broker
EOF
)
[ "$(installed_files)" = "$want" ] || fail "installed files: $(installed_files)"
[ -z "$(ls -A "$SYSTEM/tmp")" ] || fail "temporary files left"
[ -z "$(find "$SYSTEM/$APP" "$SYSTEM/Library/Audio" "$support" "$SYSTEM/Library/PrivilegedHelperTools/$BASE.broker" \
    -perm +022)" ] || fail "writable by others"
[ "$(grep -o 'cdhash H"[0-9a-f]\{40\}"' "$support/router.req" | sort -u | wc -l)" -eq 4 ] ||
    fail "router.req: $(cat "$support/router.req")"
for file in "$SYSTEM/$APP/Contents/MacOS/vspk" "$STAGE/vspk-testclient"; do
    codesign --verify --all-architectures -R "$support/router.req" "$file" ||
        fail "$file does not satisfy router.req"
done
codesign --verify -R "$support/router.req" "$STAGE/$BASE.broker" 2> /dev/null &&
    fail "router.req accepts other code"

touch "$support/state.plist"
run 0 install
[ "$(tr '\n' ' ' < "$LOG")" = "unload-agent unload load load-agent " ] || fail "the same driver again: $(cat "$LOG")"
[ "$(installed_files)" = "$(printf '%s\n' "$want" "./Library/Application Support/$BASE/state.plist" |
    sort)" ] || fail "files after a second install: $(installed_files)"
echo x >> "$SYSTEM/Library/Audio/Plug-Ins/HAL/VirtualSpeakers.driver/Contents/Info.plist"
run 0 install
[ "$(tr '\n' ' ' < "$LOG")" = "unload-agent unload load ${restarted}load-agent " ] || fail "another driver: $(cat "$LOG")"
cmp -s "$STAGE/VirtualSpeakers.driver/Contents/Info.plist" \
    "$SYSTEM/Library/Audio/Plug-Ins/HAL/VirtualSpeakers.driver/Contents/Info.plist" ||
    fail "another driver was not replaced"
[ -e "$support/state.plist" ] || fail "a new install lost the state"
run 0 restart-broker
grep -q "kill SIGKILL" "$LOG" || fail "restart-broker"
run 0 reset-state
[ ! -e "$support/state.plist" ] || fail "reset-state kept the state"
[ "$(tr '\n' ' ' < "$LOG")" = "unload load " ] || fail "reset-state: $(cat "$LOG")"
touch "$TEMP/no-coreaudiod"
run 0 restart-audio
run 1 pause-audio 5
run 0 uninstall
rm "$TEMP/no-coreaudiod"
touch "$TEMP/macos12"
run 0 restart-audio
[ "$(cat "$LOG")" = "killall -9 coreaudiod" ] || fail "restart-audio on macOS 12: $(cat "$LOG")"
rm "$TEMP/macos12"
echo 4711 > "$TEMP/audio-pid"
run 0 pause-audio 5
[ "$(tr '\n' ' ' < "$LOG")" = "kill -STOP 4711 kill -CONT 4711 " ] || fail "pause: $(cat "$LOG")"
rm "$TEMP/audio-pid"
[ ! -e "$TEMP/loaded" ] && [ ! -e "$TEMP/agent-loaded" ] || fail "uninstall left a job loaded"
empty_system uninstall
run 0 uninstall
run 1 restart-broker
run 1 reset-state
touch "$TEMP/no-session"
run 0 install
! grep -q agent "$LOG" && grep -q "nobody is logged in" "$TEMP/out" || fail "without a session"
rm "$TEMP/no-session"
run 0 uninstall
empty_system "uninstall without a session"
echo "ok   install, services, uninstall"

# ---- Failures half way

touch "$TEMP/bootstrap-fails"
run 1 install
grep -q killall "$LOG" || fail "coreaudiod not restarted after a failed bootstrap"
rm "$TEMP/bootstrap-fails"
run 0 install
touch "$TEMP/bootout-fails"
run 1 uninstall
empty_system "uninstall with a job that does not unload"
rm "$TEMP/bootout-fails"
run 0 uninstall
run 0 install
# Output into a closed pipe
"$TEMP/devctl" uninstall 2>&1 | true
[ "${PIPESTATUS[0]}" = 0 ] || fail "uninstall with closed output: ${PIPESTATUS[0]}"
empty_system "uninstall with closed output"
mkdir -p "$SYSTEM/Library/Audio/Plug-Ins/HAL"
ln -s /nowhere "$SYSTEM/Library/Audio/Plug-Ins/HAL/VirtualSpeakers.driver"
run 0 uninstall
empty_system "uninstall with a dangling link"
echo "ok   failures half way"

# ---- Power settings

cat > "$TEMP/pmset" << 'EOF'
Battery Power:
 Sleep On Power Button 1
 powernap             0
 sleep                3
AC Power:
 Sleep On Power Button 1
 standby              1
 powernap             1
 displaysleep         10
 sleep                1
 tcpkeepalive         1
EOF
run 0 sleep-test 5 120
want='pmset relative wake 120
pmset -b powernap 0
pmset -b sleep 5
pmset -c powernap 0
pmset -c sleep 5
pmset -c tcpkeepalive 0'
[ "$(cat "$LOG")" = "$want" ] || fail "sleep-test: $(cat "$LOG")"
sed -i '' 's/sleep  .*/sleep 5/' "$TEMP/pmset"
run 0 sleep-test 7 60  # must keep the values saved first
run 0 restore-power
want='pmset -b powernap 0
pmset -b sleep 3
pmset -c powernap 1
pmset -c sleep 1
pmset -c tcpkeepalive 1'
[ "$(cat "$LOG")" = "$want" ] || fail "restore-power: $(cat "$LOG")"
empty_system restore-power
[ ! -e "$support" ] || fail "restore-power left its directory"
run 1 restore-power
run 0 sleep-test 5 120
run 0 uninstall
grep -q 'pmset -c tcpkeepalive 1' "$LOG" || fail "uninstall did not restore the power settings"
empty_system "uninstall after sleep-test"
run 0 install
run 0 sleep-test 5 120
touch "$TEMP/pmset-fails"
run 1 uninstall
[ "$(installed_files)" = "./Library/Application Support/$BASE/devctl-power.txt" ] ||
    fail "uninstall with failing pmset: $(installed_files)"
run 1 restore-power
rm "$TEMP/pmset-fails"
run 0 uninstall
empty_system "uninstall after a failed restore"
touch "$TEMP/pmset-fails"
run 1 sleep-test 5 120
[ "$(cat "$LOG")" = "pmset relative wake 120" ] || fail "settings changed without a wake"
rm "$TEMP/pmset-fails"
run 0 restore-power
: > "$TEMP/pmset"
run 1 sleep-test 5 120
[ ! -e "$support/devctl-power.txt" ] || fail "saved empty power settings"
echo "ok   power settings"

exit $failed
