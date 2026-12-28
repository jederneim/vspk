// SPDX-License-Identifier: BSL-1.0
#include "client.h"

#include <utility>

namespace vspk {
using namespace key;
namespace {

constexpr double kRetrySeconds = 2;
constexpr double kRetryCrashedSeconds = 0.3;  // launchd starts it again

XpcRef new_request(const char *name) {
    XpcRef request = XpcRef::take(xpc_dictionary_create(nullptr, nullptr, 0));
    xpc_dictionary_set_uint64(request.get(), kVersion, kControlVersion);
    xpc_dictionary_set_string(request.get(), kRequest, name);
    return request;
}

xpc_connection_t connection_of(const XpcRef &ref) {
    return static_cast<xpc_connection_t>(ref.get());
}

// What an answer says; anything that is not one means that the daemon has gone.
vspk_result result_of(xpc_object_t reply, std::string *why) {
    if (xpc_get_type(reply) != XPC_TYPE_DICTIONARY) return VSPK_ERROR_NO_DAEMON;
    if (xpc_dictionary_get_uint64(reply, kVersion) != kControlVersion) return VSPK_ERROR_VERSION;
    xpc_object_t const result = xpc_dictionary_get_value(reply, kResult);
    if (!result || xpc_get_type(result) != XPC_TYPE_INT64) return VSPK_ERROR_NO_DAEMON;
    const std::int64_t value = xpc_int64_get_value(result);
    if (value == VSPK_OK) return VSPK_OK;
    if (value < 0 || value > VSPK_ERROR_SAVE) return VSPK_ERROR_NO_DAEMON;
    if (why) *why = string_entry(reply, kMessage, kMaxText).value_or("");
    return static_cast<vspk_result>(value);
}

}  // namespace

Client::Client(Connect connect, const vspk_control_callbacks &callbacks, bool subscribe)
    : connect_(std::move(connect)),
      callbacks_(callbacks),
      subscribe_(subscribe),
      queue_(dispatch_queue_create("vspk.control", DISPATCH_QUEUE_SERIAL)) {}

Client::~Client() { dispatch_release(queue_); }

void Client::start() {
    if (!subscribe_) return;
    const auto self = shared_from_this();
    dispatch_async(queue_, ^{
      self->connect();
    });
}

void Client::close() {
    dispatch_sync(queue_, ^{
      closed_ = true;
      if (connection_) xpc_connection_cancel(connection_of(connection_));
      connection_ = {};
    });
}

void Client::want_levels(bool wanted) {
    const auto self = shared_from_this();
    dispatch_async(queue_, ^{
      if (self->levels_ == wanted) return;
      self->levels_ = wanted;
      if (self->connection_) self->subscribe();
    });
}

vspk_result Client::call(const char *request, const std::function<void(xpc_object_t)> &fill,
                         XpcRef *reply, std::string *why) {
    // A connection for each call, and not on queue_: a callback may call this.
    dispatch_queue_t const queue = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    const XpcRef connection = connect_(queue);
    if (!connection) return VSPK_ERROR_NO_DAEMON;
    xpc_connection_set_event_handler(connection_of(connection), ^(xpc_object_t){
    });
    xpc_connection_resume(connection_of(connection));
    const XpcRef message = new_request(request);
    if (fill) fill(message.get());

    struct Answer {
        dispatch_semaphore_t arrived = dispatch_semaphore_create(0);
        XpcRef reply;
        ~Answer() { dispatch_release(arrived); }
    };
    const auto answer = std::make_shared<Answer>();
    xpc_connection_send_message_with_reply(connection_of(connection), message.get(), queue,
                                           ^(xpc_object_t object) {
                                             answer->reply = XpcRef::retain(object);
                                             dispatch_semaphore_signal(answer->arrived);
                                           });
    const bool timely =
        dispatch_semaphore_wait(answer->arrived,
                                dispatch_time(DISPATCH_TIME_NOW,
                                              VSPK_CONTROL_TIMEOUT * std::int64_t{NSEC_PER_SEC})) == 0;
    xpc_connection_cancel(connection_of(connection));
    const vspk_result result =
        timely ? result_of(answer->reply.get(), why) : VSPK_ERROR_NO_DAEMON;
    if (why && why->empty() && result != VSPK_OK)
        *why = result == VSPK_ERROR_VERSION ? "the daemon has another version"
                                            : "no answer from the daemon";
    if (result == VSPK_OK && reply) *reply = answer->reply;
    return result;
}

// ---- The subscription. All of it runs on queue_.

void Client::connect() {
    if (closed_ || connection_) return;
    connection_ = connect_(queue_);
    if (!connection_) return lost(VSPK_ERROR_NO_DAEMON, kRetrySeconds);
    const auto self = shared_from_this();
    // Only compared, so that nothing late from an earlier connection counts.
    xpc_object_t const mine = connection_.get();
    const auto take = [self, mine](xpc_object_t event) {
        if (self->connection_.get() != mine) return;
        if (xpc_get_type(event) == XPC_TYPE_DICTIONARY) return self->received(event);
        self->lost(VSPK_ERROR_NO_DAEMON, event == XPC_ERROR_CONNECTION_INTERRUPTED
                                             ? kRetryCrashedSeconds
                                             : kRetrySeconds);
    };
    xpc_connection_set_event_handler(connection_of(connection_), ^(xpc_object_t event) {
      hand_over(self->queue_, event, take);
    });
    xpc_connection_resume(connection_of(connection_));
    subscribe();
}

void Client::subscribe() {
    const XpcRef message = new_request(kRequestSubscribe);
    xpc_dictionary_set_bool(message.get(), kLevels, levels_);
    const auto self = shared_from_this();
    xpc_object_t const mine = connection_.get();
    const auto take = [self, mine](xpc_object_t reply) {
        if (self->connection_.get() == mine) self->subscribed(reply);
    };
    xpc_connection_send_message_with_reply(connection_of(connection_), message.get(), queue_,
                                           ^(xpc_object_t reply) {
                                             hand_over(self->queue_, reply, take);
                                           });
}

void Client::subscribed(xpc_object_t reply) {
    const vspk_result result = result_of(reply, nullptr);
    if (result == VSPK_OK) return report(VSPK_OK);
    // An error object comes to the event handler too, which knows better how long to wait; but not
    // necessarily after this.
    lost(result, reply == XPC_ERROR_CONNECTION_INTERRUPTED ? kRetryCrashedSeconds : kRetrySeconds);
}

void Client::received(xpc_object_t message) {
    report(VSPK_OK);  // may overtake the answer to the subscription
    if (xpc_object_t const from = xpc_dictionary_get_value(message, kState)) {
        State state;
        if (callbacks_.on_state && decode(from, &state))
            with_c_state(state, [this](const vspk_control_state *s) {
                callbacks_.on_state(callbacks_.context, s);
            });
    }
    if (xpc_object_t const from = xpc_dictionary_get_value(message, kOutputs)) {
        std::vector<OutputInfo> outputs;
        if (callbacks_.on_outputs && decode(from, &outputs))
            with_c_outputs(outputs, [this](const vspk_output *o, std::size_t count) {
                callbacks_.on_outputs(callbacks_.context, o, count);
            });
    }
    if (xpc_object_t const from = xpc_dictionary_get_value(message, kLevels)) {
        vspk_levels levels;
        if (callbacks_.on_levels && levels_ && decode(from, &levels))
            callbacks_.on_levels(callbacks_.context, &levels);
    }
    // Asks for the next one.
    const XpcRef reply = XpcRef::take(xpc_dictionary_create_reply(message));
    if (reply && connection_)
        xpc_connection_send_message(connection_of(connection_), reply.get());
}

void Client::lost(vspk_result why, double retry_after) {
    if (closed_) return;
    if (connection_) xpc_connection_cancel(connection_of(connection_));
    connection_ = {};
    const auto self = shared_from_this();
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,
                                 static_cast<std::int64_t>(retry_after * NSEC_PER_SEC)),
                   queue_, ^{
                     self->connect();
                   });
    report(why);
}

void Client::report(vspk_result result) {
    if (reported_ == result) return;
    reported_ = result;
    if (callbacks_.on_connection) callbacks_.on_connection(callbacks_.context, result);
}

}  // namespace vspk
