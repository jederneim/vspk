#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# One-time setup of a test machine: lets the current user run the devctl wrapper as root without
# a password. THIS IS EQUIVALENT TO ROOT ACCESS for that user (docs/TESTING.md 1); use it on
# disposable test machines only. Undo with tools/devctl-remove.sh.
#
#   tools/devctl-setup.sh [--also-remove NAME]...
#
# Run it in a terminal; sudo asks for the password. It also offers to remove what the prototype
# of this project left on the machine, and the directories NAME in the home directory.
set -euo pipefail
PATH=/usr/bin:/bin:/usr/sbin:/sbin

HERE=$(cd "$(dirname "$0")" && pwd)
WRAPPER_DIR=/Library/PrivilegedHelperTools
WRAPPER=$WRAPPER_DIR/io.github.jederneim.vspk.devctl
SUDOERS=/etc/sudoers.d/vspk-dev
STAGING=$HOME/.vspk-staging

die() { echo "error: $*" >&2; exit 1; }
confirm() {
    local answer
    read -r -p "$1 [y/N] " answer
    [ "$answer" = y ] || [ "$answer" = Y ]
}

EXTRA=()
while [ $# -gt 0 ]; do
    [ "$1" = --also-remove ] && [ $# -ge 2 ] || die "usage: $0 [--also-remove NAME]..."
    # A plain name: no path, no hidden file.
    [[ $2 =~ ^[A-Za-z0-9_][A-Za-z0-9._-]*$ ]] || die "not a plain directory name: $2"
    case $2 in
    Applications | Desktop | Documents | Downloads | Library | Movies | Music | Pictures | Public)
        die "not removing ~/$2" ;;
    esac
    EXTRA+=("$HOME/$2")
    shift 2
done

[ -t 0 ] || die "run this in a terminal"
[ "$(id -u)" != 0 ] || die "run this as the user who will deploy, not as root"
USER_NAME=$(id -un)
[[ $USER_NAME =~ ^[A-Za-z_][A-Za-z0-9_.-]*$ ]] || die "unsupported user name: $USER_NAME"
USER_ID=$(id -u)
[[ $STAGING =~ ^/[A-Za-z0-9/._-]+$ ]] || die "unsupported characters in $STAGING"

cat << EOF
This allows $USER_NAME to run, as root and without a password:
  $WRAPPER
It installs what is in $STAGING as root. That is
equivalent to root access: use it only on a disposable test machine.
EOF
confirm "Continue?" || exit 1

TEMP=$(mktemp -d)
trap 'rm -rf "$TEMP"' EXIT
sed -e "s|@STAGING@|$STAGING|" -e "s|@UID@|$USER_ID|" "$HERE/devctl.in" > "$TEMP/devctl"
bash -n "$TEMP/devctl"
printf '%s ALL=(root) NOPASSWD: %s\n' "$USER_NAME" "$WRAPPER" > "$TEMP/sudoers"

# ---- Wrapper. Its directory must not be writable by anyone else.

[ -e "$WRAPPER_DIR" ] || sudo install -d -o root -g wheel -m 755 "$WRAPPER_DIR"
for dir in /Library "$WRAPPER_DIR"; do
    [ ! -L "$dir" ] && [ "$(stat -f %u "$dir")" = 0 ] &&
        [ $((0$(stat -f %Lp "$dir") & 022)) = 0 ] || die "$dir is not safe: $(ls -ld "$dir")"
done
sudo install -o root -g wheel -m 755 "$TEMP/devctl" "$WRAPPER"
echo "installed $WRAPPER (version $("$WRAPPER" version))"

# ---- sudo rule. sudo ignores names with a dot, so the new file has no effect until it has been
# checked and renamed.

[ -d /etc/sudoers.d ] || sudo install -d -o root -g wheel -m 755 /etc/sudoers.d
sudo install -o root -g wheel -m 440 "$TEMP/sudoers" "$SUDOERS.new"
if ! sudo visudo -cf "$SUDOERS.new"; then
    sudo rm -f "$SUDOERS.new"
    die "visudo rejects the rule; nothing was changed in the sudo configuration"
fi
sudo mv -f "$SUDOERS.new" "$SUDOERS"
echo "installed $SUDOERS"

# ---- Leftovers of the prototype

OLD_JOBS="com.example.vspk.helperd com.example.vspk.defaultprobe com.example.vspk.broker"
FOUND=()
for path in /Library/Audio/Plug-Ins/HAL/VSpk.driver \
    /Library/LaunchDaemons/com.example.vspk.{helperd,defaultprobe,broker}.plist \
    "/Library/Application Support/VSpk" \
    /Library/Logs/vspk-* /Library/Logs/com.example.vspk.*; do
    [ ! -e "$path" ] || FOUND+=("$path")
done
for path in ${EXTRA[@]+"${EXTRA[@]}"}; do
    if [ -d "$path" ] && [ ! -L "$path" ]; then FOUND+=("$path"); fi
done
LOADED=()
for job in $OLD_JOBS; do
    ! launchctl print "system/$job" > /dev/null 2>&1 || LOADED+=("$job")
done

if [ ${#FOUND[@]} -gt 0 ] || [ ${#LOADED[@]} -gt 0 ]; then
    echo
    echo "Left over from the prototype:"
    for job in ${LOADED[@]+"${LOADED[@]}"}; do echo "  job $job"; done
    for path in ${FOUND[@]+"${FOUND[@]}"}; do echo "  $path"; done
    if confirm "Stop these jobs, delete these files for good, and restart coreaudiod?"; then
        for job in ${LOADED[@]+"${LOADED[@]}"}; do
            sudo launchctl bootout "system/$job" || true
            for _ in {1..50}; do
                launchctl print "system/$job" > /dev/null 2>&1 || continue 2
                sleep 0.2
            done
            die "$job is still loaded; run this script again"
        done
        for path in ${FOUND[@]+"${FOUND[@]}"}; do
            sudo rm -rf "$path"
            echo "removed $path"
        done
        sudo killall -9 coreaudiod || true
    else
        echo "kept"
    fi
fi

# ---- The rule must work without the password just typed.

echo
sudo -k
sudo -n "$WRAPPER" version > /dev/null || die "sudo still asks for a password"
echo "Setup complete: devctl works without a password."
