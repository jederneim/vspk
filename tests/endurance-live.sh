#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the router for a long time, under load and with other IO buffer sizes, on both machines; see
# tests/live.sh for the options and tests/endurance-checks.sh for the arguments after --.
exec "$(dirname "$0")/live.sh" endurance "$@"
