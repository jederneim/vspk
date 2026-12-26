// SPDX-License-Identifier: BSL-1.0
//
// Mach messages between the broker and its clients (docs/SPEC.md 3.1-3.3). For C17 and C++20.

#ifndef VSPK_MESSAGES_H
#define VSPK_MESSAGES_H

#include <assert.h>
#include <mach/mach.h>
#include <stddef.h>
#include <stdint.h>

// Receive buffers need room for a trailer (mach_msg_max_trailer_t) after the message. A client
// must check that the memory it was given is at least sizeof(vspk_shared) before using it.

#define VSPK_BROKER_SERVICE "io.github.jederneim.vspk.broker"

// msgh_id values
#define VSPK_MSG_ATTACH       0x56530001
#define VSPK_MSG_ATTACH_REPLY 0x56530002
#define VSPK_MSG_NOTIFY       0x56530003

typedef enum {
    VSPK_ROLE_DRIVER = 1,
    VSPK_ROLE_ROUTER = 2,
    VSPK_ROLE_MONITOR = 3
} vspk_role;

// Status of an attach reply: 0, one of these refusals, or a kern_return_t.
typedef enum {
    VSPK_REFUSED_ROLE = 0x56530101,            // unknown role
    VSPK_REFUSED_VERSION = 0x56530102,         // another protocol version
    VSPK_REFUSED_NOT_COREAUDIOD = 0x56530103,  // driver role, but not _coreaudiod
    VSPK_REFUSED_CODE = 0x56530104,            // code does not satisfy the router requirement
    VSPK_REFUSED_BUSY = 0x56530105,            // another router is attached
    VSPK_REFUSED_NO_REQUIREMENT = 0x56530106   // no usable router requirement installed
} vspk_refusal;

// Client to service port, with a send-once right as the reply port. The client keeps the receive
// right of `client_port` for as long as it is attached: the broker learns of its death from it and
// sends notifications to it. Every attach needs a port of its own; one that is attached already is
// refused with KERN_INVALID_RIGHT. A malformed request gets no reply: the send-once right is
// destroyed, which the client sees as MACH_NOTIFY_SEND_ONCE on its reply port. The same happens
// if the broker dies before it answers.
typedef struct {
    mach_msg_header_t header;
    mach_msg_body_t body;
    mach_msg_port_descriptor_t client_port;  // send right
    uint32_t role;                           // vspk_role
    uint32_t protocol_version;
} vspk_attach_request;

// Always has both descriptors; the ports are null in a refusal. protocol_version is the
// broker's, so that a client can explain a mismatch.
typedef struct {
    mach_msg_header_t header;
    mach_msg_body_t body;
    mach_msg_port_descriptor_t memory;    // memory entry, read-only for monitors
    mach_msg_port_descriptor_t liveness;  // dies with the broker; one per attach
    int32_t status;
    uint32_t protocol_version;
    uint32_t size_low;  // size of the memory in bytes; split because messages are 4-aligned
    uint32_t size_high;
} vspk_attach_reply;

// Client to service port, and forwarded to the other client's port. No data: receivers compare
// the shared memory with what they last saw. The broker knows the sender by its audit token.
typedef struct {
    mach_msg_header_t header;
} vspk_notify;

static_assert(sizeof(vspk_attach_request) == 48, "no padding");
static_assert(sizeof(vspk_attach_reply) == 68, "no padding");
static_assert(sizeof(vspk_notify) == 24, "no padding");
static_assert(offsetof(vspk_attach_request, role) == 40, "layout");
static_assert(offsetof(vspk_attach_reply, liveness) == 40, "layout");
static_assert(offsetof(vspk_attach_reply, status) == 52, "layout");
static_assert(offsetof(vspk_attach_reply, size_low) == 60, "layout");

static inline const char *vspk_status_string(int32_t status) {
    switch (status) {
    case 0: return "ok";
    case VSPK_REFUSED_ROLE: return "unknown role";
    case VSPK_REFUSED_VERSION: return "protocol version mismatch";
    case VSPK_REFUSED_NOT_COREAUDIOD: return "driver role, but not _coreaudiod";
    case VSPK_REFUSED_CODE: return "code does not satisfy the router requirement";
    case VSPK_REFUSED_BUSY: return "another router is attached";
    case VSPK_REFUSED_NO_REQUIREMENT: return "no usable router requirement installed";
    default: return "error";
    }
}

#endif  // VSPK_MESSAGES_H
