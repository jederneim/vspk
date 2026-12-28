#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Takes back what tools/devctl-setup.sh installed: uninstalls the driver, the broker, the app
# and the daemon's job, then removes the sudo rule, the wrapper and the staging directory. The daemon's
# settings stay. Run it in a terminal; sudo asks for the password.
set -euo pipefail
PATH=/usr/bin:/bin:/usr/sbin:/sbin

WRAPPER=/Library/PrivilegedHelperTools/io.github.jederneim.vspk.devctl
SUDOERS=/etc/sudoers.d/vspk-dev

[ "$(id -u)" != 0 ] || { echo "error: run this as the user who ran the setup" >&2; exit 1; }
sudo -v

# The rule goes in any case, and first: it is what gives root access.
sudo rm -f "$SUDOERS" "$SUDOERS.new"
echo "removed $SUDOERS"
if [ ! -x "$WRAPPER" ]; then
    echo "error: $WRAPPER is missing, so nothing was uninstalled; run the setup again first" >&2
    exit 1
fi
if ! sudo "$WRAPPER" uninstall; then
    echo "error: uninstall failed; kept $WRAPPER. Run this script again" >&2
    exit 1
fi
sudo rm -f "$WRAPPER"
echo "removed $WRAPPER"
# The second directory is where tools/deploy.sh push-setup puts this script.
rm -rf "$HOME/.vspk-staging" "$HOME/.vspk-setup"
echo "removed ~/.vspk-staging and ~/.vspk-setup"
