// SPDX-License-Identifier: BSL-1.0
//
// The module VspkControl from Swift, without a daemon.
import Darwin
import VspkControl

func check(_ condition: Bool, line: Int = #line) {
    if !condition {
        print("line \(line)")
        exit(1)
    }
}

var callbacks = vspk_control_callbacks()
callbacks.size = MemoryLayout<vspk_control_callbacks>.size
callbacks.on_state = { _, state in
    let settings = state!.pointee.settings.pointee
    _ = settings.output.map { String(cString: $0) }
}
callbacks.on_levels = { _, levels in _ = levels!.pointee.input.0 }
var control: OpaquePointer?
check(vspk_control_open(&callbacks, &control) == VSPK_OK)
vspk_control_want_levels(control, true)

var settings = vspk_settings()
settings.size = MemoryLayout<vspk_settings>.size
settings.room = 2
var why = [CChar](repeating: 0, count: 200)
let result = vspk_control_set(control, &settings, VSPK_SETTING_ROOM.rawValue, &why, why.count)
check(result == VSPK_ERROR_ARGUMENT)
check(why[0] != 0)
settings.rear_angle = VSPK_REAR_ANGLE_MAX + 1
check(vspk_control_set(control, &settings, VSPK_SETTING_REAR_ANGLE.rawValue, &why, why.count)
    == VSPK_ERROR_ARGUMENT)
vspk_control_close(control)
print("ok")
