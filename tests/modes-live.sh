#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks the operating modes on both machines: tests/live.sh modes, see there.
exec "$(dirname "$0")/live.sh" modes "$@"
