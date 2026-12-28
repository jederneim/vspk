#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the installed daemon on both machines; see tests/live.sh for the options and
# tests/daemon-checks.sh for the arguments after --.
exec "$(dirname "$0")/live.sh" daemon "$@"
