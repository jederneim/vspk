// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "options.h"

// Ends the wait of a command on SIGINT and SIGTERM. One per process, used on the main thread.
class Interrupt {
public:
    Interrupt();
    // True if a signal has come, false after `seconds`; negative = no limit. Runs the main run loop
    // meanwhile, which the router needs for the mode apps.
    bool wait(double seconds);

private:
    bool signalled_ = false;
};

int run_router(const RunOptions &options);
int dump(double seconds, const std::string &path);
