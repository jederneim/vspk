#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Installs the build, checks the broker and uninstalls again, on this machine and, if
# VSPK_REMOTE=user@host is set, on the test Mac, both at the same time. Interrupts audio. Keeps the
# output in logs/.
#
#   tests/broker-live.sh [--local | --remote]
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=10)
targets=(--local)
[ -z "${VSPK_REMOTE:-}" ] || targets+=(--remote)
case ${1:-} in
"") ;;
--local) targets=(--local) ;;
--remote) : "${VSPK_REMOTE:?set VSPK_REMOTE=user@host}"; targets=(--remote) ;;
*) sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2 ;;
esac

run_on() {
    local target=$1 result=0
    "$ROOT/tools/deploy.sh" "$target" --no-build install || result=1
    if [ $result = 0 ]; then
        echo "== ${target#--}: broker checks"
        if [ "$target" = --local ]; then
            bash "$ROOT/tests/broker-checks.sh" live || result=1
        else
            "${SSH[@]}" "$VSPK_REMOTE" "bash -s live" < "$ROOT/tests/broker-checks.sh" || result=1
        fi
    fi
    "$ROOT/tools/deploy.sh" "$target" uninstall || result=1
    return $result
}

cmake --build "${BUILD_DIR:-$ROOT/build}" --target stage > /dev/null || exit 1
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
