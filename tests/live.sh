#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Installs the build, runs tests/NAME-checks.sh and uninstalls again, on this machine and, if
# VSPK_REMOTE=user@host is set, on the test Mac, both at the same time. Interrupts audio. Keeps the
# output, and the files the checks leave in their directory results, in logs/. driver-live.sh and
# router-live.sh call this.
#
#   tests/live.sh NAME [--local | --remote] [--keep] [--no-install] [-- ARGUMENT...]
#
# --keep leaves everything installed. --no-install checks what an earlier run with --keep has left,
# the CLI too, because the broker admits only the one it was installed with. It spares restarts of
# coreaudiod (F-74) and implies --keep. The arguments go to the checks.
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR=${BUILD_DIR:-$ROOT/build}
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=10)
targets=(--local)
[ -z "${VSPK_REMOTE:-}" ] || targets+=(--remote)
keep=
install=1
name=${1:-}
[ -f "$ROOT/tests/$name-checks.sh" ] || { sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2; }
shift
while [ $# -gt 0 ]; do
    argument=$1
    shift
    case $argument in
    --) break ;;
    --local) targets=(--local) ;;
    --remote) : "${VSPK_REMOTE:?set VSPK_REMOTE=user@host}"; targets=(--remote) ;;
    --keep) keep=1 ;;
    --no-install) keep=1 install= ;;
    *) sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2 ;;
    esac
done

cmake --build "$BUILD_DIR" --target stage vspk-tone vspk-testapp vspk-broker-next > /dev/null || exit 1
tools=$(mktemp -d) || exit 1
trap 'rm -rf "$tools"' EXIT
cp "$BUILD_DIR"/tests/{vspk-tone,vspk-testapp,vspk-broker-next} \
    "$ROOT"/tests/{analyze_wav.py,router_stats.py,checks-lib.sh,router-lib.sh} \
    "$ROOT/tests/$name-checks.sh" "$tools"
arguments=$([ $# = 0 ] || printf ' %q' "$@")

run_on() {
    local target=$1 result=0
    shift
    [ -z "$install" ] || "$ROOT/tools/deploy.sh" "$target" --no-build install || result=1
    if [ $result = 0 ]; then
        echo "== ${target#--}: $name checks"
        if [ "$target" = --local ]; then
            bash "$tools/$name-checks.sh" "$tools" "$@" || result=1
            [ ! -d "$tools/results" ] || cp -R "$tools/results" "$log$target"
        else
            rsync -a --delete -e "${SSH[*]}" "$tools/" "$VSPK_REMOTE:.vspk-tests/" &&
                "${SSH[@]}" "$VSPK_REMOTE" "bash .vspk-tests/$name-checks.sh .vspk-tests$arguments" ||
                result=1
            rsync -a -e "${SSH[*]}" "$VSPK_REMOTE:.vspk-tests/results/" "$log$target/" 2> /dev/null
            "${SSH[@]}" "$VSPK_REMOTE" "rm -rf .vspk-tests"
        fi
    fi
    [ -n "$keep" ] || "$ROOT/tools/deploy.sh" "$target" uninstall || result=1
    return $result
}

mkdir -p "$ROOT/logs"
log=$ROOT/logs/$name-live-$(date +%Y%m%d-%H%M%S)
jobs=()
for target in "${targets[@]}"; do
    run_on "$target" "$@" > "$log$target.txt" 2>&1 < /dev/null &
    jobs+=($!)
done
failed=0
for i in "${!targets[@]}"; do
    wait "${jobs[$i]}" || failed=1
    cat "$log${targets[$i]}.txt"
done
if [ $failed = 0 ]; then echo "all checks passed"; else echo "SOME CHECKS FAILED"; fi
echo "output: $log--*.txt"
exit $failed
