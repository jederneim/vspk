// SPDX-License-Identifier: BSL-1.0
//
// An app that does nothing for ten minutes, for modes-checks.sh, which makes bundles of it with and
// without a Dock icon.

#import <AppKit/AppKit.h>

int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSTimer scheduledTimerWithTimeInterval:600
                                        repeats:NO
                                          block:^(NSTimer *timer) {
                                            (void)timer;
                                            exit(0);
                                          }];
        [NSApp run];
    }
    return 0;
}
