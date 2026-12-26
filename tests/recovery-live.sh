#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks rate following and recovery on both machines; see tests/live.sh for the options and
# tests/recovery-checks.sh for the arguments after --.
exec "$(dirname "$0")/live.sh" recovery "$@"
