#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the router and the CLI on both machines; see tests/live.sh for the options and
# tests/router-checks.sh for the arguments after --.
exec "$(dirname "$0")/live.sh" router "$@"
