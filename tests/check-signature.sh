#!/bin/sh
# SPDX-License-Identifier: BSL-1.0
# Checks a built binary: architectures, deployment target, signature.
#   check-signature.sh BINARY IDENTIFIER MINOS ARCH...
set -eu
binary=$1 identifier=$2 minos=$3
shift 3
fail() { echo "FAIL $1" >&2; exit 1; }

codesign --verify --strict --all-architectures "$binary" || fail "signature"
for arch in "$@"; do
    info=$(codesign -dvv --arch "$arch" "$binary" 2>&1) || fail "$arch missing"
    echo "$info" | grep -qx "Identifier=$identifier" || fail "$arch identifier"
    echo "$info" | grep -q 'flags=.*(adhoc,runtime)' || fail "$arch is not hardened"
    codesign -d --arch "$arch" --entitlements - --xml "$binary" 2>/dev/null |
        grep -q get-task-allow && fail "$arch has get-task-allow"
    vtool -arch "$arch" -show-build "$binary" | grep -q "minos $minos\$" || fail "$arch minos"
done
echo "ok $binary: $*"
