// SPDX-License-Identifier: BSL-1.0
#include "interrupt.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <initializer_list>

namespace {

double uptime() { return static_cast<double>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)) * 1e-9; }

int ends[2] = {-1, -1};  // of a pipe from the signal handler to wait()

// If the pipe is full, there is enough in it.
void on_signal(int) {
    const int saved = errno;
    (void)!write(ends[1], "", 1);
    errno = saved;
}

}  // namespace

Interrupt::Interrupt() {
    // Without the pipe the signals keep their default effect, and none is lost either.
    if (pipe(ends) != 0) return;
    for (const int end : ends) {
        fcntl(end, F_SETFD, FD_CLOEXEC);
        fcntl(end, F_SETFL, O_NONBLOCK);
    }
    // A signal source of dispatch would only see what comes after its registration, some time after this
    // returns. What is in the pipe stays there until somebody reads it. Lives as long as the process.
    const dispatch_source_t source =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, static_cast<uintptr_t>(ends[0]), 0,
                               dispatch_get_main_queue());
    // Runs inside wait().
    dispatch_source_set_event_handler(source, ^{
      char ignored[16];
      while (read(ends[0], ignored, sizeof ignored) > 0) continue;
      signalled_ = true;
      CFRunLoopStop(CFRunLoopGetMain());
    });
    dispatch_resume(source);
    struct sigaction action {};
    action.sa_handler = on_signal;
    action.sa_flags = SA_RESTART;
    sigemptyset(&action.sa_mask);
    for (const int number : {SIGINT, SIGTERM}) sigaction(number, &action, nullptr);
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
