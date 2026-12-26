#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Installs the build on this machine and, if VSPK_REMOTE=user@host is set, on the test Mac.
# Needs the one-time setup (tools/devctl-setup.sh) on each machine, and no password after it.
#
#   tools/deploy.sh [--local | --remote] [--no-build] [install | uninstall | stage]
#   tools/deploy.sh push-setup         copy the setup scripts to ~/.vspk-setup on the test Mac
#
# BUILD_DIR selects the build directory (default: build). --no-build installs what was staged
# last, so that two deployments can run at the same time. stage copies the files to the staging
# directory but installs nothing and restarts nothing.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR=${BUILD_DIR:-$ROOT/build}
DEVCTL=/Library/PrivilegedHelperTools/io.github.jederneim.vspk.devctl
WANTED=$(sed -n 's/^VERSION=//p' "$ROOT/tools/devctl.in")
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=10)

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
    install | uninstall | stage | push-setup) action=$argument ;;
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
    if [ "$action" != uninstall ]; then
        check=installed
        # rsync would empty the target of a link.
        on "$target" '[ ! -L ~/.vspk-staging ]' || die "$target: ~/.vspk-staging is a symlink"
        if [ "$target" = local ]; then
            rsync -a --delete "$BUILD_DIR/stage/" "$HOME/.vspk-staging/"
        else
            rsync -a --delete -e "${SSH[*]}" "$BUILD_DIR/stage/" "$VSPK_REMOTE:.vspk-staging/"
        fi
    fi
    [ "$action" != stage ] || return 0
    on "$target" "sudo -n $DEVCTL $action"
    on "$target" "bash -s $check" < "$ROOT/tools/check-target.sh"
}

if [ "$action" != uninstall ] && [ -n "$build" ]; then
    cmake --build "$BUILD_DIR" --target stage > /dev/null
fi
[ -z "$local_too" ] || deploy local
[ -z "$remote_too" ] || deploy remote
