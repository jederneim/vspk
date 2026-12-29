// SPDX-License-Identifier: BSL-1.0
#include "server.h"

#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <optional>
#include <utility>

namespace vspk {
using namespace key;
namespace {

constexpr std::uint64_t kLevelsNanoseconds = 40 * NSEC_PER_MSEC;

xpc_connection_t connection_of(const XpcRef &ref) {
    return static_cast<xpc_connection_t>(ref.get());
}

bool silent(const vspk_levels &levels) {
    return std::all_of(std::begin(levels.input), std::end(levels.input),
                       [](float v) { return v == 0; }) &&
           std::all_of(std::begin(levels.output), std::end(levels.output),
                       [](float v) { return v == 0; });
}

}  // namespace

Server::Server(DaemonSystem system)
    : queue_(dispatch_queue_create("vspk.server", DISPATCH_QUEUE_SERIAL)),
      self_(std::make_shared<Server *>(this)),
      working_(dispatch_group_create()),
      daemon_(std::make_unique<Daemon>(
          std::move(system), [queue = queue_, self = self_](unsigned parts) {
              dispatch_async(queue, ^{
                if (*self) (*self)->changed(parts);
              });
          })) {}

Server::~Server() {
    dispatch_sync(queue_, ^{
      // From here on nothing of a client gets to the daemon, also not what waits on this queue already.
      *self_ = nullptr;
      if (listener_) xpc_connection_cancel(connection_of(listener_));
      listener_ = {};
      for (const PeerRef &peer : std::exchange(peers_, {}))
          xpc_connection_cancel(connection_of(peer->connection));
      if (levels_timer_) {
          dispatch_source_cancel(levels_timer_);
          dispatch_release(levels_timer_);
          levels_timer_ = nullptr;
      }
    });
    dispatch_group_wait(working_, DISPATCH_TIME_FOREVER);
    daemon_.reset();
    // The answers above may not have returned yet.
    dispatch_sync(queue_, ^{
    });
    dispatch_release(working_);
    dispatch_release(queue_);
}

void Server::listen(const char *service) {
    accept_from(XpcRef::take(xpc_connection_create_mach_service(
        service, queue_, XPC_CONNECTION_MACH_SERVICE_LISTENER)));
}

XpcRef Server::listen_anonymously() {
    const XpcRef listener = XpcRef::take(xpc_connection_create(nullptr, queue_));
    accept_from(listener);
    return XpcRef::take(xpc_endpoint_create(connection_of(listener)));
}

void Server::accept_from(const XpcRef &listener) {
    listener_ = listener;
    const std::shared_ptr<Server *> self = self_;
    dispatch_queue_t const queue = queue_;
    xpc_connection_set_event_handler(connection_of(listener), ^(xpc_object_t event) {
      // It must be set up before this returns. Errors only say that the process is about to end.
      if (xpc_get_type(event) == XPC_TYPE_CONNECTION)
          add(self, queue, static_cast<xpc_connection_t>(event));
    });
    xpc_connection_resume(connection_of(listener));
}

void Server::add(std::shared_ptr<Server *> self, dispatch_queue_t queue,
                 xpc_connection_t connection) {
    const auto peer = std::make_shared<Peer>();
    peer->connection = XpcRef::retain(connection);
    xpc_connection_set_target_queue(connection, queue);
    const std::weak_ptr<Peer> weak = peer;
    const auto take = [self, weak](xpc_object_t event) {
        const PeerRef from = weak.lock();
        if (!*self || !from) return;
        if (xpc_get_type(event) == XPC_TYPE_DICTIONARY) (*self)->handle(from, event);
        else if (event != XPC_ERROR_TERMINATION_IMMINENT) (*self)->remove(from);
    };
    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {
      hand_over(queue, event, take);
    });
    // The mach service is only reachable in this user's session, but root is there too.
    const bool same_user = xpc_connection_get_euid(connection) == geteuid();
    dispatch_async(queue, ^{
      if (*self && same_user && (*self)->peers_.size() < kMaxClients) (*self)->peers_.push_back(peer);
      else xpc_connection_cancel(connection_of(peer->connection));
    });
    // What it sends comes to the queue after the block above.
    xpc_connection_resume(connection);
}

void Server::remove(const PeerRef &peer) {
    peers_.remove(peer);
    xpc_connection_cancel(connection_of(peer->connection));
    run_levels();
}

void Server::answer(const PeerRef &peer, const XpcRef &reply, vspk_result result,
                    const std::string &why) {
    xpc_dictionary_set_uint64(reply.get(), kVersion, kControlVersion);
    xpc_dictionary_set_int64(reply.get(), kResult, result);
    if (result != VSPK_OK) xpc_dictionary_set_string(reply.get(), kMessage, why.c_str());
    xpc_connection_send_message(connection_of(peer->connection), reply.get());
}

void Server::handle(const PeerRef &peer, xpc_object_t message) {
    const XpcRef reply = XpcRef::take(xpc_dictionary_create_reply(message));
    if (!reply) return;  // it does not want to know
    xpc_object_t const version = xpc_dictionary_get_value(message, kVersion);
    if (!version || xpc_get_type(version) != XPC_TYPE_UINT64 ||
        xpc_uint64_get_value(version) != kControlVersion)
        return answer(peer, reply, VSPK_ERROR_VERSION, "the daemon speaks another version");
    const std::optional<std::string> request = string_entry(message, kRequest, 64);
    const auto invalid = [&](const std::string &why) {
        answer(peer, reply, VSPK_ERROR_ARGUMENT, why);
    };
    if (!request) return invalid("not a request");

    if (*request == kRequestState) {
        xpc_dictionary_set_value(reply.get(), kState, encode(daemon_->state()).get());
        return answer(peer, reply, VSPK_OK, "");
    }
    if (*request == kRequestSubscribe) {
        xpc_object_t const levels = xpc_dictionary_get_value(message, kLevels);
        if (!levels || xpc_get_type(levels) != XPC_TYPE_BOOL) return invalid("not a subscription");
        answer(peer, reply, VSPK_OK, "");
        const bool wants = xpc_bool_get_value(levels);
        if (wants && !peer->wants_levels) peer->new_levels = true;  // the first even if silent
        peer->wants_levels = wants;
        if (!peer->subscribed) peer->news = Daemon::kStatePart | Daemon::kOutputsPart;
        peer->subscribed = true;
        run_levels();
        return update(peer);
    }

    // The others wait for something, and so on another queue.
    if (peer->pending >= kMaxPending)
        return answer(peer, reply, VSPK_ERROR_BUSY, "too many requests at once");
    const auto begin = [&] {
        peer->pending++;
        dispatch_group_enter(working_);
    };
    // By value: a block would capture a reference as such.
    const auto finish = [this, peer, reply](vspk_result result, std::string why) {
        dispatch_async(queue_, ^{
          peer->pending--;
          answer(peer, reply, result, why);
          dispatch_group_leave(working_);
        });
    };
    if (*request == kRequestOutputs) {
        begin();
        daemon_->list_outputs([finish, reply](vspk_result result, std::vector<OutputInfo> outputs) {
            if (result == VSPK_OK)
                xpc_dictionary_set_value(reply.get(), kOutputs, encode(outputs).get());
            finish(result, vspk_result_string(result));
        });
    } else if (*request == kRequestSet) {
        Changes changes;
        std::string why;
        if (!decode(xpc_dictionary_get_value(message, kChanges), &changes, &why))
            return invalid(why);
        begin();
        daemon_->set(std::move(changes), finish);
    } else if (*request == kRequestResetSetup) {
        begin();
        daemon_->reset_setup(finish);
    } else if (*request == kRequestImport || *request == kRequestDelete) {
        const std::optional<std::string> name = string_entry(message, kName, kMaxHrtfName);
        if (!name || name->empty() || !valid_hrtf(*name)) return invalid("not a valid name");
        if (*request == kRequestDelete) {
            begin();
            return daemon_->delete_hrtf(*name, finish);
        }
        const int file = xpc_dictionary_dup_fd(message, kFile);
        if (file < 0) return invalid("no file");
        begin();
        daemon_->import_hrtf(*name, file, finish);
    } else {
        invalid("there is no such request");
    }
}

// ---- Updates

void Server::changed(unsigned parts) {
    for (const PeerRef &peer : peers_) {
        if (!peer->subscribed) continue;
        peer->news |= parts;
        update(peer);
    }
}

// Sends what is new, unless the last update has not been taken yet. Then this is called again when it is.
void Server::update(const PeerRef &peer) {
    if (!peer->subscribed || peer->sending || (peer->news == 0 && !peer->new_levels)) return;
    const XpcRef message = XpcRef::take(xpc_dictionary_create(nullptr, nullptr, 0));
    xpc_dictionary_set_uint64(message.get(), kVersion, kControlVersion);
    if (peer->news & Daemon::kStatePart)
        xpc_dictionary_set_value(message.get(), kState, encode(daemon_->state()).get());
    if (peer->news & Daemon::kOutputsPart)
        xpc_dictionary_set_value(message.get(), kOutputs, encode(daemon_->outputs()).get());
    if (peer->new_levels)
        xpc_dictionary_set_value(message.get(), kLevels, encode(peer->levels).get());
    peer->news = 0;
    peer->levels = {};
    peer->new_levels = false;
    peer->sending = true;
    const auto taken = [self = self_, peer](xpc_object_t reply) {
        peer->sending = false;
        // An error comes to the connection's handler too.
        if (*self && xpc_get_type(reply) == XPC_TYPE_DICTIONARY) (*self)->update(peer);
    };
    dispatch_queue_t const queue = queue_;
    xpc_connection_send_message_with_reply(connection_of(peer->connection), message.get(), queue,
                                           ^(xpc_object_t reply) {
                                             hand_over(queue, reply, taken);
                                           });
}

// The levels are read only while somebody wants them.
void Server::run_levels() {
    const bool wanted = std::any_of(peers_.begin(), peers_.end(), [](const PeerRef &peer) {
        return peer->subscribed && peer->wants_levels;
    });
    if (wanted == (levels_timer_ != nullptr)) return;
    if (!wanted) {
        dispatch_source_cancel(levels_timer_);
        dispatch_release(levels_timer_);
        levels_timer_ = nullptr;
        return;
    }
    vspk_levels old;
    (void)daemon_->levels(&old);  // those since the last time somebody wanted them
    levels_timer_ = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, queue_);
    dispatch_source_set_timer(levels_timer_, dispatch_time(DISPATCH_TIME_NOW, 0),
                              kLevelsNanoseconds, kLevelsNanoseconds / 10);
    const std::shared_ptr<Server *> self = self_;
    dispatch_source_set_event_handler(levels_timer_, ^{
      if (*self && (*self)->levels_timer_) (*self)->read_levels();
    });
    dispatch_resume(levels_timer_);
}

void Server::read_levels() {
    vspk_levels now;
    (void)daemon_->levels(&now);  // all 0 without a router
    const bool quiet = silent(now);
    const bool ends = quiet && !quiet_;
    quiet_ = quiet;
    for (const PeerRef &peer : peers_) {
        if (!peer->subscribed || !peer->wants_levels) continue;
        // Silence is only worth telling once.
        if (!quiet || ends) peer->new_levels = true;
        for (std::size_t i = 0; i < std::size(now.input); i++)
            peer->levels.input[i] = std::max(peer->levels.input[i], now.input[i]);
        for (std::size_t i = 0; i < std::size(now.output); i++)
            peer->levels.output[i] = std::max(peer->levels.output[i], now.output[i]);
        update(peer);
    }
}

}  // namespace vspk
