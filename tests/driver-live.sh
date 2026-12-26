#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Installs the build, checks the driver and uninstalls again, on this machine and, if
# VSPK_REMOTE=user@host is set, on the test Mac, both at the same time. Interrupts audio. Keeps the
# output in logs/.
#
#   tests/driver-live.sh [--local | --remote] [--keep]
#
# --keep leaves everything installed.
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR=${BUILD_DIR:-$ROOT/build}
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=10)
targets=(--local)
[ -z "${VSPK_REMOTE:-}" ] || targets+=(--remote)
keep=
for argument in "$@"; do
    case $argument in
    --local) targets=(--local) ;;
    --remote) : "${VSPK_REMOTE:?set VSPK_REMOTE=user@host}"; targets=(--remote) ;;
    --keep) keep=1 ;;
    *) sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2 ;;
    esac
done

cmake --build "$BUILD_DIR" --target stage vspk-tone > /dev/null || exit 1
tools=$(mktemp -d) || exit 1
trap 'rm -rf "$tools"' EXIT
cp "$BUILD_DIR/tests/vspk-tone" "$ROOT/tests/analyze_wav.py" "$ROOT/tests/driver-checks.sh" "$tools"

run_on() {
    local target=$1 result=0
    "$ROOT/tools/deploy.sh" "$target" --no-build install || result=1
    if [ $result = 0 ]; then
        echo "== ${target#--}: driver checks"
        if [ "$target" = --local ]; then
            bash "$tools/driver-checks.sh" "$tools" || result=1
        else
            rsync -a --delete -e "${SSH[*]}" "$tools/" "$VSPK_REMOTE:.vspk-tests/" &&
                "${SSH[@]}" "$VSPK_REMOTE" "bash .vspk-tests/driver-checks.sh .vspk-tests" ||
                result=1
            "${SSH[@]}" "$VSPK_REMOTE" "rm -rf .vspk-tests"
        fi
    fi
    [ -n "$keep" ] || "$ROOT/tools/deploy.sh" "$target" uninstall || result=1
    return $result
}

mkdir -p "$ROOT/logs"
log=$ROOT/logs/driver-live-$(date +%Y%m%d-%H%M%S)
jobs=()
for target in "${targets[@]}"; do
    run_on "$target" > "$log$target.txt" 2>&1 < /dev/null &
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
