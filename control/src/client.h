// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <dispatch/dispatch.h>

#include <functional>
#include <memory>
#include <string>

#include "messages.h"
#include "vspk/control.h"
#include "xpc_ref.h"

namespace vspk {

// The connection to a daemon. Always held by a shared pointer: what XPC still delivers holds it too.
class Client : public std::enable_shared_from_this<Client> {
public:
    // Makes a connection that is not active yet. The tests connect to a daemon in the same process.
    using Connect = std::function<XpcRef(dispatch_queue_t)>;

    Client(Connect connect, const vspk_control_callbacks &callbacks, bool subscribe);
    ~Client();
    void start();
    void close();
    void want_levels(bool wanted);

    // Sends a request, to which the function adds what belongs to it, and waits for the answer. *reply is
    // the whole answer if the result is VSPK_OK. *why is what the daemon says about a failure.
    vspk_result call(const char *request, const std::function<void(xpc_object_t)> &fill,
                     XpcRef *reply, std::string *why);

private:
    void connect();
    void subscribe();
    void subscribed(xpc_object_t reply);
    void received(xpc_object_t message);
    void lost(vspk_result why, double retry_after);
    void report(vspk_result result);

    const Connect connect_;
    const vspk_control_callbacks callbacks_;
    const bool subscribe_;
    const dispatch_queue_t queue_;  // for all below, and the callbacks

    XpcRef connection_;
    bool closed_ = false;
    bool levels_ = false;
    vspk_result reported_ = VSPK_ERROR_STATE;  // to on_connection; this = nothing yet
};

}  // namespace vspk
