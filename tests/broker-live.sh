#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Installs the build, checks the broker and uninstalls again, on this machine and, if
# VSPK_REMOTE=user@host is set, on the test Mac, both at the same time. Interrupts audio. Keeps the
# output in logs/.
#
#   tests/broker-live.sh [--local | --remote] [--no-install]
#
# --no-install checks what is installed and leaves it there.
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tests/live-lib.sh"
install=1
targets=(--local)
[ -z "${VSPK_REMOTE:-}" ] || targets+=(--remote)
for argument in "$@"; do
    case $argument in
    --local) targets=(--local) ;;
    --remote) : "${VSPK_REMOTE:?set VSPK_REMOTE=user@host}"; targets=(--remote) ;;
    --no-install) install= ;;
    *) sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2 ;;
    esac
done
copy=$(mktemp -d) || exit 1
trap 'rm -rf "$copy"' EXIT
take_build "$copy" || exit 1

run_on() {
    local target=$1 result=0
    [ -z "$install" ] || "$ROOT/tools/deploy.sh" "$target" --no-build install || result=1
    if [ $result = 0 ]; then
        echo "== ${target#--}: broker checks"
        if [ "$target" = --local ]; then
            bash "$copy/tools/broker-checks.sh" live || result=1
        else
            "${SSH[@]}" "$VSPK_REMOTE" "bash -s live" < "$copy/tools/broker-checks.sh" || result=1
        fi
    fi
    [ -z "$install" ] || "$ROOT/tools/deploy.sh" "$target" uninstall || result=1
    return $result
}

mkdir -p "$ROOT/logs"
log=$ROOT/logs/broker-live-$(date +%Y%m%d-%H%M%S)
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
