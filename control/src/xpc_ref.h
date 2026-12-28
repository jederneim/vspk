// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <dispatch/dispatch.h>
#include <xpc/xpc.h>

#include <utility>

namespace vspk {

// Owns a reference to an XPC object.
class XpcRef {
public:
    XpcRef() = default;
    // Takes over the reference that a function named create or copy returns.
    static XpcRef take(xpc_object_t object) { return XpcRef(object); }
    static XpcRef retain(xpc_object_t object) {
        return XpcRef(object ? xpc_retain(object) : nullptr);
    }
    XpcRef(const XpcRef &other) : object_(other.object_ ? xpc_retain(other.object_) : nullptr) {}
    XpcRef(XpcRef &&other) noexcept : object_(std::exchange(other.object_, nullptr)) {}
    XpcRef &operator=(XpcRef other) noexcept {
        std::swap(object_, other.object_);
        return *this;
    }
    ~XpcRef() {
        if (object_) xpc_release(object_);
    }
    explicit operator bool() const { return object_ != nullptr; }
    xpc_object_t get() const { return object_; }

private:
    explicit XpcRef(xpc_object_t object) : object_(object) {}
    xpc_object_t object_ = nullptr;
};

// Runs a function with an object that XPC has delivered on `queue`. It has come on a queue that ends there
// already; this way ThreadSanitizer knows it too.
template <typename Function>
void hand_over(dispatch_queue_t queue, xpc_object_t object, Function function) {
    const XpcRef held = XpcRef::retain(object);
    dispatch_async(queue, ^{
      function(held.get());
    });
}

}  // namespace vspk
