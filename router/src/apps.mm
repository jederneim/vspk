// SPDX-License-Identifier: BSL-1.0
#include "apps.h"

#import <AppKit/AppKit.h>
#include <dispatch/dispatch.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <utility>

namespace {

NSString *const kKey = @"runningApplications";
int context_tag;

}  // namespace

// Observes NSWorkspace.runningApplications. Unlike the launch notifications this includes apps
// without a Dock icon (F-87).
@interface VspkRouterAppObserver : NSObject
- (instancetype)initWithHandler:(std::function<void(std::vector<std::string>)>)handler;
- (void)report;
- (void)end;
@end

@implementation VspkRouterAppObserver {
    std::mutex _lock;
    std::function<void(std::vector<std::string>)> _handler;
    std::atomic<std::uint64_t> _looks;
    std::uint64_t _reported;
}

- (instancetype)initWithHandler:(std::function<void(std::vector<std::string>)>)handler {
    if ((self = [super init])) _handler = std::move(handler);
    return self;
}

- (void)report {
    // Looks on two threads can overtake each other. One that began earlier brings nothing new.
    const std::uint64_t look = ++_looks;
    std::vector<std::string> running;
    @autoreleasepool {
        for (NSRunningApplication *app in NSWorkspace.sharedWorkspace.runningApplications)
            if (const char *const identifier = app.bundleIdentifier.UTF8String)
                running.emplace_back(identifier);
    }
    const std::lock_guard guard(_lock);
    if (look < _reported) return;
    _reported = look;
    if (_handler) _handler(std::move(running));
}

// Waits for a report that runs, and there will be no other.
- (void)end {
    const std::lock_guard guard(_lock);
    _handler = nullptr;
}

- (void)observeValueForKeyPath:(NSString *)path
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id> *)change
                       context:(void *)context {
    if (context == &context_tag) [self report];
    else [super observeValueForKeyPath:path ofObject:object change:change context:context];
}

@end

namespace vspk {
namespace {

class Workspace final : public AppSystem {
public:
    Workspace() : queue_(dispatch_queue_create("io.github.jederneim.vspk.apps", nullptr)) {}
    ~Workspace() override { watch(nullptr); }
    Workspace(const Workspace &) = delete;
    Workspace &operator=(const Workspace &) = delete;

    void watch(std::function<void(std::vector<std::string>)> changed) override {
        // Launch Services may take its time, so adding and removing happen on the queue.
        if (VspkRouterAppObserver *const old = std::exchange(observer_, nil)) {
            [old end];
            dispatch_async(queue_, ^{
              [NSWorkspace.sharedWorkspace removeObserver:old forKeyPath:kKey context:&context_tag];
              // The main thread may be calling it at this moment.
              dispatch_async(dispatch_get_main_queue(), ^{
                (void)old;
              });
            });
        }
        if (!changed) return;
        VspkRouterAppObserver *const observer =
            [[VspkRouterAppObserver alloc] initWithHandler:std::move(changed)];
        observer_ = observer;
        dispatch_async(queue_, ^{
          [NSWorkspace.sharedWorkspace addObserver:observer
                                        forKeyPath:kKey
                                           options:0
                                           context:&context_tag];
          [observer report];
        });
    }

private:
    const dispatch_queue_t queue_;
    VspkRouterAppObserver *observer_ = nil;
};

}  // namespace

std::unique_ptr<AppSystem> make_app_system() { return std::make_unique<Workspace>(); }

}  // namespace vspk
