// SPDX-License-Identifier: BSL-1.0
//
// The shared memory broker (docs/SPEC.md 6): a LaunchDaemon that launchd starts on demand.

#include <os/log.h>
#include <servers/bootstrap.h>
#include <sysexits.h>

#include "checker.h"
#include "server.h"
#include "vspk/messages.h"

int main(int argc, char **argv) {
    vspk_checker_main(argc, argv);
    mach_port_t service = MACH_PORT_NULL;
    const kern_return_t kr = bootstrap_check_in(bootstrap_port, VSPK_BROKER_SERVICE, &service);
    if (kr != KERN_SUCCESS) {
        os_log_error(os_log_create("io.github.jederneim.vspk", "broker"),
                     "bootstrap_check_in: %d", kr);
        return EX_UNAVAILABLE;
    }
    const vspk_server_options options = {
        .service = service,
        .directory = "/Library/Application Support/io.github.jederneim.vspk",
        .owner = 0,
        .audio_user = "_coreaudiod",
    };
    return vspk_server_run(&options);
}
