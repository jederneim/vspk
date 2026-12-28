#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Runs a test for CTest and, if it fails or CTest ends it, leaves what it printed in a file: CTest itself keeps
# only the output of its last run.
#
#   keep_output.sh DIRECTORY COMMAND ARGUMENT...
set -u
[ $# -ge 2 ] || exit 2
directory=$1
shift
mkdir -p "$directory" || exit 2
file=$directory/$(basename "$1")-$(date +%Y%m%d-%H%M%S)-$$.txt
"$@" > "$file" 2>&1
status=$?
cat "$file"
if [ $status = 0 ]; then
    rm -f "$file"
else
    { echo "exit $status"; uptime; } >> "$file"
    echo "kept in $file"
fi
exit $status
