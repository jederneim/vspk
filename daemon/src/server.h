// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <dispatch/dispatch.h>
#include <xpc/xpc.h>

#include <functional>
#include <list>
#include <memory>
#include <string>

#include "daemon.h"
#include "messages.h"
#include "xpc_ref.h"

namespace vspk {

// Answers the clients of the daemon (docs/SPEC.md 12).
class Server {
public:
    static constexpr std::size_t kMaxClients = 64;
    static constexpr int kMaxPending = 8;  // requests of a client

    // Owns the daemon, whose changes it sends to the subscribers. The daemon starts here, before anybody
    // can connect.
    explicit Server(DaemonSystem system);
    // Waits for requests that are being worked on.
    ~Server();

    // Listens on a mach service that launchd has given this process. What clients have sent to it before
    // is kept by launchd and answered now.
    void listen(const char *service);
    // Listens on an endpoint of its own: for tests.
    XpcRef listen_anonymously();

private:
    struct Peer {
        XpcRef connection;
        int pending = 0;       // requests without an answer yet
        bool subscribed = false;
        bool wants_levels = false;
        bool sending = false;  // an update that it has not taken yet
        unsigned news = 0;     // parts that it does not have yet
        vspk_levels levels{};  // the highest that it does not have yet
        bool new_levels = false;
    };
    using PeerRef = std::shared_ptr<Peer>;

    void accept_from(const XpcRef &listener);
    static void add(std::shared_ptr<Server *> self, dispatch_queue_t queue,
                    xpc_connection_t connection);
    void remove(const PeerRef &peer);
    void handle(const PeerRef &peer, xpc_object_t message);
    void answer(const PeerRef &peer, const XpcRef &reply, vspk_result result, const std::string &why);
    void changed(unsigned parts);
    void update(const PeerRef &peer);
    void run_levels();
    void read_levels();

    const dispatch_queue_t queue_;  // for everything
    const std::shared_ptr<Server *> self_;  // to null when the end begins; on queue_
    XpcRef listener_;
    std::list<PeerRef> peers_;
    dispatch_source_t levels_timer_ = nullptr;
    bool quiet_ = true;               // the last levels
    const dispatch_group_t working_;  // requests at the daemon
    std::unique_ptr<Daemon> daemon_;
};

}  // namespace vspk
