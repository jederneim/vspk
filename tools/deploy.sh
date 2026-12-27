#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Installs the build on this machine and, if VSPK_REMOTE=user@host is set, on the test Mac.
# Needs the one-time setup (tools/devctl-setup.sh) on each machine, and no password after it.
#
#   tools/deploy.sh [--local | --remote] [--no-build] [install | uninstall]
#   tools/deploy.sh push-setup         copy the setup scripts to ~/.vspk-setup on the test Mac
#
# BUILD_DIR selects the build directory (default: build), STAGE_DIR what is installed (default: stage
# in the build directory). --no-build installs what is there, so that two deployments can run at the
# same time.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR=${BUILD_DIR:-$ROOT/build}
STAGE_DIR=${STAGE_DIR:-$BUILD_DIR/stage}
DEVCTL=/Library/PrivilegedHelperTools/io.github.jederneim.vspk.devctl
WANTED=$(sed -n 's/^VERSION=//p' "$ROOT/tools/devctl.in")
# Gives up after a minute if the other side has fallen asleep.
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=10 -o ServerAliveInterval=15 -o ServerAliveCountMax=4)

die() { echo "error: $*" >&2; exit 1; }
usage() { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }

local_too=1
remote_too=${VSPK_REMOTE:+1}
action=install
build=1
for argument in "$@"; do
    case $argument in
    --local) remote_too= ;;
    --remote) local_too= ; remote_too=1 ;;
    --no-build) build= ;;
    install | uninstall | push-setup) action=$argument ;;
    *) usage ;;
    esac
done
[ -z "$remote_too" ] || : "${VSPK_REMOTE:?set VSPK_REMOTE=user@host}"

if [ "$action" = push-setup ]; then
    : "${VSPK_REMOTE:?set VSPK_REMOTE=user@host}"
    rsync -a --delete -e "${SSH[*]}" "$ROOT"/tools/devctl{.in,-setup.sh,-remove.sh} \
        "$VSPK_REMOTE:.vspk-setup/"
    echo "copied to ~/.vspk-setup on the test Mac"
    exit 0
fi

# on TARGET COMMAND: runs a shell command here or on the test Mac
on() {
    if [ "$1" = local ]; then bash -c "$2"; else "${SSH[@]}" "$VSPK_REMOTE" "$2"; fi
}

deploy() {
    local target=$1 version check
    echo "== $target: $action"
    on "$target" true || die "$target: cannot connect"
    version=$(on "$target" "$DEVCTL version" 2>/dev/null) ||
        die "$target: no devctl; run tools/devctl-setup.sh there once"
    [ "$version" = "$WANTED" ] ||
        die "$target: devctl has version $version, not $WANTED; run tools/devctl-setup.sh again"
    check=clean
    if [ "$action" = install ]; then
        check=installed
        # rsync would empty the target of a link.
        on "$target" '[ ! -L ~/.vspk-staging ]' || die "$target: ~/.vspk-staging is a symlink"
        if [ "$target" = local ]; then
            rsync -a --delete "$STAGE_DIR/" "$HOME/.vspk-staging/"
        else
            rsync -a --delete -e "${SSH[*]}" "$STAGE_DIR/" "$VSPK_REMOTE:.vspk-staging/"
        fi
    fi
    on "$target" "sudo -n $DEVCTL $action"
    on "$target" "bash -s $check" < "$ROOT/tools/check-target.sh"
}

if [ "$action" = install ] && [ -n "$build" ]; then
    cmake --build "$BUILD_DIR" --target stage > /dev/null
fi
[ -z "$local_too" ] || deploy local
[ -z "$remote_too" ] || deploy remote
