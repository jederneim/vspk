#!/bin/bash
# SPDX-License-Identifier: BSL-1.0
#
# Checks what is in the app's bundle: every license, the shipped HRTF, the icon, vspk, and no code that nobody expects.
#
#   check_bundle.sh BUNDLE SOURCE_DIR
set -uo pipefail

bundle=$1 source=$2
failed=0
check() {  # check DESCRIPTION COMMAND...
    local what=$1
    shift
    if "$@"; then echo "ok   $what"; else echo "FAIL $what"; failed=1; fi
}
value() { /usr/libexec/PlistBuddy -c "Print :$1" "$bundle/Contents/Info.plist" 2> /dev/null; }
value_is() { [ "$(value "$1")" = "$2" ]; }
missing() { ! value "$1" > /dev/null; }
code_is() {
    [ "$(cd "$bundle" && find . -type f -print0 | xargs -0 file | sed -n 's/: *Mach-O universal.*//p' | sort)" = "$1" ]
}
# The library with the router and what belongs to it must not be linked. Its C functions would show.
no_router() { ! nm "$bundle/Contents/MacOS/Virtual Speakers" 2> /dev/null | grep -q '_vspk_\(router\|client\|list\)_'; }
only_system_libraries() {
    ! otool -L "$bundle/Contents/MacOS/Virtual Speakers" | grep '^	' | grep -vE '^	/(usr/lib|System/Library)/'
}
icon_of() { xcrun assetutil --info "$bundle/Contents/Resources/Assets.car" | grep '"Name" : "VirtualSpeakers"' > /dev/null; }

[ -f "$bundle/Contents/MacOS/Virtual Speakers" ] || { echo "FAIL no app: $bundle"; exit 1; }
resources=$bundle/Contents/Resources
check "the project's license" cmp "$source/LICENSE" "$resources/LICENSE"
check "all other licenses, and no more" diff -r "$source/LICENSES" "$resources/LICENSES"
check "the shipped HRTF" cmp "$source/dsp/data/KU100.vhrtf" "$resources/hrtf/KU100.vhrtf"
check "name" value_is CFBundleName "Virtual Speakers"
check "identifier" value_is CFBundleIdentifier io.github.jederneim.vspk.app
check "no microphone text" missing NSMicrophoneUsageDescription
check "icon for older systems" cmp "$source/design/icons/VirtualSpeakers.icns" "$resources/$(value CFBundleIconFile).icns"
check "icon for macOS 26 and later" icon_of
check "code" code_is "./Contents/MacOS/Virtual Speakers
./Contents/MacOS/vspk"
check "no router library in the app" no_router
check "only libraries of the system" only_system_libraries
exit $failed
