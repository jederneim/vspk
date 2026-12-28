// SPDX-License-Identifier: BSL-1.0
#include "daemon_command.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "daemon.h"
#include "exit_code.h"
#include "interrupt.h"
#include "server.h"

int run_daemon() {
    // Only launchd can give a process the mach service.
    const char *const job = std::getenv("XPC_SERVICE_NAME");
    if (!job || std::strcmp(job, vspk::kDaemonService) != 0) {
        std::fputs("vspk: the daemon is started by launchd, not by hand\n", stderr);
        return kExitError;
    }
    Interrupt interrupt;
    vspk::DaemonSystem system = vspk::real_daemon_system();
    system.version = VSPK_VERSION;
    vspk::Server server(std::move(system));
    server.listen(vspk::kDaemonService);
    server.start();
    // The main run loop, for the running apps (SPEC 5.6).
    (void)interrupt.wait(-1);
    return kExitOk;
}
