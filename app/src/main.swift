// SPDX-License-Identifier: BSL-1.0
import AppKit

let delegate = AppDelegate(control: DaemonControl())
NSApplication.shared.delegate = delegate
NSApplication.shared.setActivationPolicy(.regular)
NSApplication.shared.run()
