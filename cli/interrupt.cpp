// SPDX-License-Identifier: BSL-1.0
#include "interrupt.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <signal.h>
#include <time.h>

#include <initializer_list>

namespace {

double uptime() { return static_cast<double>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)) * 1e-9; }

}  // namespace

Interrupt::Interrupt() {
    for (const int number : {SIGINT, SIGTERM}) {
        signal(number, SIG_IGN);
        // Lives as long as the process.
        const dispatch_source_t source = dispatch_source_create(
            DISPATCH_SOURCE_TYPE_SIGNAL, static_cast<uintptr_t>(number), 0,
            dispatch_get_main_queue());
        // Runs inside wait().
        dispatch_source_set_event_handler(source, ^{
          signalled_ = true;
          CFRunLoopStop(CFRunLoopGetMain());
        });
        dispatch_resume(source);
    }
}

bool Interrupt::wait(double seconds) {
    const double end = uptime() + seconds;
    while (!signalled_) {
        const double left = seconds < 0 ? 1e9 : end - uptime();
        if (left <= 0) break;
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, left, false);
    }
    return signalled_;
}
