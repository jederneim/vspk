// SPDX-License-Identifier: BSL-1.0
#include "power.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <dispatch/dispatch.h>

#include <cstdint>
#include <optional>
#include <utility>

#include "cf.h"

namespace vspk {
namespace {

class IoKitPower final : public PowerSystem {
public:
    IoKitPower() : queue_(dispatch_queue_create("io.github.jederneim.vspk.power", nullptr)) {}
    ~IoKitPower() override {
        watch(nullptr, nullptr);
        dispatch_release(queue_);
    }
    IoKitPower(const IoKitPower &) = delete;
    IoKitPower &operator=(const IoKitPower &) = delete;

    void watch(std::function<void(long)> on_sleep, std::function<void()> on_wake) override {
        const auto handlers = std::make_pair(std::move(on_sleep), std::move(on_wake));
        // The callback runs on this queue, too: none is left when this returns.
        dispatch_sync(queue_, ^{
          on_sleep_ = handlers.first;
          on_wake_ = handlers.second;
          if (on_sleep_ && !connection_) open();
          if (!on_sleep_ && connection_) close();
        });
    }

    void allow_sleep(long token) override {
        dispatch_async(queue_, ^{
          if (connection_ && waiting_ == token) allow(token);
        });
    }

    bool audio_available() override {
        const io_service_t root =
            IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching("IOPMrootDomain"));
        if (!root) return true;
        const CfRef<CFTypeRef> value(IORegistryEntryCreateCFProperty(
            root, CFSTR("System Capabilities"), kCFAllocatorDefault, 0));
        IOObjectRelease(root);
        std::int32_t capabilities = 0;
        if (!value || CFGetTypeID(value.get()) != CFNumberGetTypeID() ||
            !CFNumberGetValue(static_cast<CFNumberRef>(value.get()), kCFNumberSInt32Type,
                              &capabilities))
            return true;
        constexpr std::int32_t kAudioCapability = 0x04;  // kIOPMSystemCapabilityAudio, not in the SDK
        return (capabilities & kAudioCapability) != 0;
    }

private:
    void open() {
        connection_ = IORegisterForSystemPower(this, &port_, &IoKitPower::callback, &notifier_);
        if (connection_) IONotificationPortSetDispatchQueue(port_, queue_);
    }
    void allow(long token) {
        IOAllowPowerChange(connection_, token);
        waiting_.reset();
    }
    void close() {
        // Nobody will answer this any more.
        if (waiting_) allow(*waiting_);
        IODeregisterForSystemPower(&notifier_);
        IOServiceClose(connection_);
        IONotificationPortDestroy(port_);
        connection_ = IO_OBJECT_NULL;
    }

    static void callback(void *context, io_service_t, natural_t type, void *argument) {
        auto *const self = static_cast<IoKitPower *>(context);
        const long token = reinterpret_cast<long>(argument);
        switch (type) {
        case kIOMessageCanSystemSleep: IOAllowPowerChange(self->connection_, token); break;
        case kIOMessageSystemWillSleep:
            self->waiting_ = token;
            if (self->on_sleep_) self->on_sleep_(token);
            else self->allow(token);
            break;
        case kIOMessageSystemHasPoweredOn:
            if (self->on_wake_) self->on_wake_();
            break;
        default: break;
        }
    }

    // Everything below belongs to the queue.
    const dispatch_queue_t queue_;
    std::function<void(long)> on_sleep_;
    std::function<void()> on_wake_;
    io_connect_t connection_ = IO_OBJECT_NULL;
    IONotificationPortRef port_ = nullptr;
    io_object_t notifier_ = IO_OBJECT_NULL;
    std::optional<long> waiting_;  // the token the system waits for
};

}  // namespace

std::unique_ptr<PowerSystem> make_power_system() { return std::make_unique<IoKitPower>(); }

}  // namespace vspk
