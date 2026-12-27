#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Installs the build on the test Mac (VSPK_REMOTE=user@host), puts the Mac into a dark wake and into
# real sleep with the router running, and uninstalls again. Takes about four minutes, or 13 with
# "-- --only idle", which lets it fall asleep by itself in each mode. The Mac wakes up by itself. File
# Sharing must be off there (docs/TESTING.md 4). Output in logs/.
#
#   tests/sleep-live.sh [--keep] [--no-install] [-- ARGUMENT...]
#
# --keep and --no-install are as for tests/live.sh; the arguments go to tests/sleep-checks.sh.
set -uo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR=${BUILD_DIR:-$ROOT/build}
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=10)
LABEL=io.github.jederneim.vspk.test.sleep
: "${VSPK_REMOTE:?set VSPK_REMOTE=user@host}"
keep= install=1
while [ $# -gt 0 ]; do
    argument=$1
    shift
    case $argument in
    --) break ;;
    --keep) keep=1 ;;
    --no-install) keep=1 install= ;;
    *) sed -n '3,/^set/s/^# \{0,1\}//p' "$0" >&2; exit 2 ;;
    esac
done
remote() { "${SSH[@]}" "$VSPK_REMOTE" "$@"; }

cmake --build "$BUILD_DIR" --target stage vspk-tone vspk-testapp > /dev/null || exit 1
mkdir -p "$ROOT/logs"
log=$ROOT/logs/sleep-live-$(date +%Y%m%d-%H%M%S)
failed=0
[ -z "$install" ] || "$ROOT/tools/deploy.sh" --remote --no-build install || exit 1

rsync -a --delete -e "${SSH[*]}" "$BUILD_DIR"/tests/{vspk-tone,vspk-testapp} \
    "$ROOT"/tests/{router_stats.py,checks-lib.sh,router-lib.sh,sleep-checks.sh} \
    "$VSPK_REMOTE:.vspk-tests/" || exit 1
# As a job of its own: the connection may not survive the sleep.
arguments=$([ $# = 0 ] || printf ' %q' "$@")
remote "cat > .vspk-tests/run.sh; launchctl submit -l $LABEL -- /bin/bash \$HOME/.vspk-tests/run.sh" << EOF
cd \$HOME
bash .vspk-tests/sleep-checks.sh .vspk-tests$arguments > .vspk-tests/output 2>&1
echo \$? > .vspk-tests/status
launchctl remove $LABEL
EOF
# No connection meanwhile: it would keep the Mac from sleeping, or wake it.
pause=200
[[ " $* " != *" idle "* ]] || pause=780
echo "started on the test Mac; looking again in $pause s"
sleep $pause
for _ in {1..30}; do
    status=$(remote cat .vspk-tests/status 2> /dev/null) && break
    sleep 10
done
rsync -a -e "${SSH[*]}" "$VSPK_REMOTE:.vspk-tests/results/" "$log/" 2> /dev/null
remote "cat .vspk-tests/output; launchctl remove $LABEL 2> /dev/null; rm -rf .vspk-tests" |
    tee "$log.txt"
[ "${status:-1}" = 0 ] || failed=1
[ -n "$keep" ] || "$ROOT/tools/deploy.sh" --remote uninstall || failed=1
if [ $failed = 0 ]; then echo "all checks passed"; else echo "SOME CHECKS FAILED"; fi
echo "output: $log.txt"
exit $failed
