// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <dispatch/dispatch.h>

#include "options.h"

// Ends the wait of a command on SIGINT and SIGTERM.
class Interrupt {
public:
    Interrupt();
    // True if a signal has come, false after `seconds`; negative = no limit.
    bool wait(double seconds);

private:
    dispatch_semaphore_t signalled_;
};

int run_router(const RunOptions &options);
int dump(double seconds, const std::string &path);
