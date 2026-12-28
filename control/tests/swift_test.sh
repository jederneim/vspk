#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Compiles swift_test.swift against the library for this machine's architecture and runs it. The
# module maps name everything there is to link.
#
#   swift_test.sh INCLUDE_DIR TYPES_INCLUDE_DIR ARCHIVE_DIR WORK_DIR MACOS_VERSION
set -euo pipefail

include=$1 types=$2 archive=$3 work=$4 macos=$5
source=$(cd "$(dirname "$0")" && pwd)/swift_test.swift
mkdir -p "$work"
xcrun --sdk macosx swiftc -warnings-as-errors -target "$(uname -m)-apple-macosx$macos" \
    -module-cache-path "$work/modules" -I "$include" -I "$types" -L "$archive" \
    -o "$work/swift_test" "$source"
output=$("$work/swift_test")
echo "$output"
[[ $output == *ok ]]
