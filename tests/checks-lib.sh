# SPDX-License-Identifier: BSL-1.0
#
# What driver-checks.sh and router-checks.sh share. Sourced, with TOOLS set to the directory that
# holds the tools.

PATH=/usr/bin:/bin:/usr/sbin:/sbin

BASE=io.github.jederneim.vspk
DEVCTL=/Library/PrivilegedHelperTools/$BASE.devctl
CLIENT=$HOME/.vspk-staging/vspk-testclient
TONE=$TOOLS/vspk-tone
ANALYZE=$TOOLS/analyze_wav.py
TEMP=$(mktemp -d) || exit 1
failed=0
jobs=()

ok() { echo "ok   $1"; }
fail() { echo "FAIL $1"; failed=1; [ ! -s "$TEMP/out" ] || sed 's/^/     | /' "$TEMP/out"; }
check() {  # check DESCRIPTION COMMAND...
    local what=$1
    shift
    if "$@"; then ok "$what"; else fail "$what"; fi
}
run() { "$@" < /dev/null > "$TEMP/out" 2>&1; }
client() { run "$CLIENT" "$@"; }
tone() { run "$TONE" "$@"; }
devctl() { run sudo -n "$DEVCTL" "$@"; }
shows() {  # shows LINE...: all of these are in the last output
    local line
    for line in "$@"; do
        grep -qxF -- "$line" "$TEMP/out" || { echo "     missing: $line"; return 1; }
    done
}
look() { tone --show && shows "$@"; }
detail() { sed -n "s/^$1/$1/p" "$TEMP/out" | tail -1; }

# In the background, with the output in $TEMP/NAME. Sets $last.
start() {
    local name=$1
    shift
    "$@" < /dev/null > "$TEMP/$name" 2>&1 &
    last=$!
    jobs+=("$last")
}
finish() { wait "$1" 2> /dev/null; }
end() { kill "$1" 2> /dev/null; finish "$1"; }

default_output() { "$TONE" --default | sed 's/^default=//'; }

# A Mac that is only reached over ssh would fall asleep, or not play at all. Sets $awake, the process
# that prevents it.
audio_available() {  # not in a dark wake (F-30)
    local capabilities
    capabilities=$(ioreg -n IOPMrootDomain -r -d 1 -w 0 | sed -n 's/.*"System Capabilities" = //p')
    [ -z "$capabilities" ] || [ $((capabilities & 4)) != 0 ]
}
stay_awake() {
    # More than once: a Mac that is just falling asleep ignores the first.
    local i
    for i in {1..10}; do
        caffeinate -u -t 2
        ! audio_available || break
    done
    # The display too: an HDMI output does not start without it (F-89).
    caffeinate -d -i -w $$ < /dev/null > /dev/null 2>&1 &
    awake=$!
}

# Sets $default, which clean_up_checks restores.
remember_default_output() { default=$(default_output); }
clean_up_checks() {
    local job now
    for job in ${jobs[@]+"${jobs[@]}"}; do kill "$job" 2> /dev/null; done
    now=$(default_output)
    if [ "$now" != "$default" ]; then
        echo "     the default output became $now; restoring it"
        "$TONE" --device "$default" --set-default
    fi
    rm -rf "$TEMP"
}
