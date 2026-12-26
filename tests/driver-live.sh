#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the driver on both machines; see tests/live.sh for the options.
exec "$(dirname "$0")/live.sh" driver "$@"
