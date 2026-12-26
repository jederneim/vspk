// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <dispatch/dispatch.h>

#include <functional>
#include <memory>
#include <string>

#include "vspk/client.h"
#include "vspk/router.h"

namespace vspk {

// Attaches in a role. Tries again a few times after failures that pass (docs/SPEC.md 6). Returns
// what vspk_client_attach does.
std::int32_t attach_to_broker(const std::string &service, std::uint32_t role,
                              vspk_attachment *out);

// What the result of attach_to_broker means for a user of the library.
vspk_result attach_result(std::int32_t status);

// Shared memory that stays mapped as long as somebody holds it.
class SharedMemory {
public:
    // Takes over the mapping, but not the ports.
    explicit SharedMemory(vspk_attachment *attachment);
    ~SharedMemory();
    SharedMemory(const SharedMemory &) = delete;
    SharedMemory &operator=(const SharedMemory &) = delete;
    vspk_shared *get() const { return shared_; }

private:
    vspk_shared *shared_;
    std::uint64_t size_;
};

// The router's attachment. Used on one serial queue, on which it also reports events.
class BrokerLink {
public:
    // on_event(true): the broker has gone; call detach(). Else: look at the memory.
    BrokerLink(std::string service, dispatch_queue_t queue, std::function<void(bool)> on_event);
    ~BrokerLink();
    BrokerLink(const BrokerLink &) = delete;
    BrokerLink &operator=(const BrokerLink &) = delete;

    std::int32_t attach();
    // Leaves the broker, which then admits another router. The memory goes with its last holder. No
    // event comes after this.
    void detach();
    // Null while not attached.
    vspk_shared *shared() const { return memory_ ? memory_->get() : nullptr; }
    const std::shared_ptr<SharedMemory> &memory() const { return memory_; }
    // False if the broker's queue is full. Try again later.
    bool notify();

private:
    std::string service_;
    dispatch_queue_t queue_;
    std::function<void(bool)> on_event_;
    dispatch_queue_t port_queue_;  // reads the port, so that detach() can wait for it
    dispatch_source_t source_ = nullptr;
    dispatch_semaphore_t cancelled_;  // signalled when the source's handler will not run again
    // Blocks on their way to queue_ hold it weakly: they do nothing after a detach().
    std::shared_ptr<vspk_attachment> attachment_;  // the ports
    std::shared_ptr<SharedMemory> memory_;
};

}  // namespace vspk
