// SPDX-License-Identifier: BSL-1.0
//
// The library from Swift, through its module map.
import VspkRouter

func check(_ condition: Bool, _ what: String, line: Int = #line) {
    if !condition { fatalError("line \(line): \(what)") }
}

var config = vspk_router_config()
vspk_router_config_init(&config)
check(config.size == MemoryLayout<vspk_router_config>.size, "size")
check(config.mode == VSPK_MODE_ON_DEMAND && config.margin_frames == 256, "defaults")
config.on_event = { _, event in print(String(cString: event!.pointee.message)) }

var router: OpaquePointer?
"no such output".withCString { uid in
    config.output_uid = uid
    check(vspk_router_create(&config, &router) == VSPK_OK, "create")
}
check(router != nil, "a router")
let result = vspk_router_start(router)
check(result == VSPK_ERROR_DEVICE_NOT_FOUND, String(cString: vspk_result_string(result)))

var status = vspk_status()
status.size = MemoryLayout<vspk_status>.size
check(vspk_router_get_status(router, &status) == VSPK_OK, "status")
check(status.state == VSPK_STATE_STOPPED && !status.attached, "stopped")
vspk_router_destroy(router)
print("ok")
