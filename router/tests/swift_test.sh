#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Compiles swift_test.swift against the library for this machine's architecture and runs it. The
# module map names everything there is to link.
#
#   swift_test.sh INCLUDE_DIR ARCHIVE_DIR WORK_DIR MACOS_VERSION
set -euo pipefail

include=$1 archive=$2 work=$3 macos=$4
source=$(cd "$(dirname "$0")" && pwd)/swift_test.swift
mkdir -p "$work"
xcrun --sdk macosx swiftc -warnings-as-errors -target "$(uname -m)-apple-macosx$macos" \
    -module-cache-path "$work/modules" -I "$include" -L "$archive" \
    -o "$work/swift_test" "$source"
output=$("$work/swift_test")
echo "$output"
[[ $output == *ok ]]
