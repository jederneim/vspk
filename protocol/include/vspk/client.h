// SPDX-License-Identifier: BSL-1.0
//
// The client's side of attaching to the broker (docs/SPEC.md 3.1-3.3), for the driver, the router
// and the tests. Header-only, for C17 and C++20. Nothing here may run on a realtime thread.

#ifndef VSPK_CLIENT_H
#define VSPK_CLIENT_H

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <servers/bootstrap.h>
#include <string.h>

#include "vspk/messages.h"
#include "vspk/protocol.h"

typedef struct {
    mach_port_t port;         // receive right; vspk_client_wait reads it
    mach_port_t liveness;     // send right to a port that dies with the broker
    mach_port_t service;      // send right
    vspk_shared *shared;      // read-only for monitors
    mach_vm_size_t size;
    uint32_t broker_version;  // protocol version of the broker, 0 if it did not answer
} vspk_attachment;

// Sends one attach request and waits for the answer. The result says whether there was one: the
// broker's decision is reply->status. A reply with status 0 carries two send rights that the
// caller must release.
static inline kern_return_t vspk_client_request(mach_port_t service, uint32_t role,
                                                uint32_t protocol_version, mach_port_t client_port,
                                                uint32_t timeout_ms, vspk_attach_reply *reply) {
    union {
        mach_msg_header_t header;
        vspk_attach_request request;
        struct {
            vspk_attach_reply reply;
            mach_msg_max_trailer_t trailer;
        } received;
    } m;
    mach_port_t reply_port = MACH_PORT_NULL;
    kern_return_t kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &reply_port);
    if (kr != KERN_SUCCESS) return kr;

    memset(&m, 0, sizeof m);
    m.request.header.msgh_bits = MACH_MSGH_BITS_SET(
        MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE, 0, MACH_MSGH_BITS_COMPLEX);
    m.request.header.msgh_size = sizeof m.request;
    m.request.header.msgh_remote_port = service;
    m.request.header.msgh_local_port = reply_port;
    m.request.header.msgh_id = VSPK_MSG_ATTACH;
    m.request.body.msgh_descriptor_count = 1;
    m.request.client_port.name = client_port;
    m.request.client_port.disposition = MACH_MSG_TYPE_MAKE_SEND;
    m.request.client_port.type = MACH_MSG_PORT_DESCRIPTOR;
    m.request.role = role;
    m.request.protocol_version = protocol_version;
    kr = mach_msg(&m.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m.request, 0,
                  MACH_PORT_NULL, timeout_ms, MACH_PORT_NULL);
    if (kr != KERN_SUCCESS) {
        mach_msg_destroy(&m.header);  // if it timed out, its rights came back
    } else {
        kr = mach_msg(&m.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof m.received, reply_port,
                      timeout_ms, MACH_PORT_NULL);
        if (kr == KERN_SUCCESS) {
            // Only the broker or the kernel can have sent it, so this is not about hostile
            // content but about a request that was ignored or a broker that died.
            if (m.header.msgh_id == VSPK_MSG_ATTACH_REPLY &&
                m.header.msgh_size == sizeof m.received.reply) {
                *reply = m.received.reply;
            } else {
                mach_msg_destroy(&m.header);
                kr = MIG_SERVER_DIED;
            }
        }
    }
    // Also destroys a reply that comes too late, and with it the attachment.
    mach_port_mod_refs(mach_task_self(), reply_port, MACH_PORT_RIGHT_RECEIVE, -1);
    return kr;
}

// Gives up the memory and the ports. The broker sees the client go.
static inline void vspk_client_detach(vspk_attachment *a) {
    const mach_port_t self = mach_task_self();
    if (a->shared) mach_vm_deallocate(self, (mach_vm_address_t)a->shared, a->size);
    if (a->port) mach_port_mod_refs(self, a->port, MACH_PORT_RIGHT_RECEIVE, -1);
    if (a->liveness) mach_port_deallocate(self, a->liveness);
    if (a->service) mach_port_deallocate(self, a->service);
    memset(a, 0, sizeof *a);
}

// Attaches to the broker: looks it up, sends a request, maps the memory and watches for the
// broker's death. Returns 0, a vspk_refusal, or the error that prevented an answer; *out holds
// nothing then except broker_version. timeout_ms applies to sending and to receiving.
static inline int32_t vspk_client_attach(const char *service_name, uint32_t role,
                                         uint32_t timeout_ms, vspk_attachment *out) {
    const mach_port_t self = mach_task_self();
    vspk_attach_reply reply;
    memset(&reply, 0, sizeof reply);
    memset(out, 0, sizeof *out);

    kern_return_t kr = bootstrap_look_up(bootstrap_port, service_name, &out->service);
    if (kr == KERN_SUCCESS)
        kr = mach_port_allocate(self, MACH_PORT_RIGHT_RECEIVE, &out->port);
    if (kr == KERN_SUCCESS)
        kr = vspk_client_request(out->service, role, VSPK_PROTOCOL_VERSION, out->port, timeout_ms,
                                 &reply);
    if (kr == KERN_SUCCESS) kr = reply.status;
    const uint32_t broker_version = reply.protocol_version;
    if (kr == KERN_SUCCESS) {
        const vm_prot_t access =
            role == VSPK_ROLE_MONITOR ? VM_PROT_READ : VM_PROT_READ | VM_PROT_WRITE;
        const mach_vm_size_t size = (mach_vm_size_t)reply.size_high << 32 | reply.size_low;
        mach_vm_address_t address = 0;
        out->liveness = reply.liveness.name;
        kr = size < sizeof(vspk_shared) ? KERN_INVALID_ARGUMENT
                                        : mach_vm_map(self, &address, size, 0, VM_FLAGS_ANYWHERE,
                                                      reply.memory.name, 0, 0, access, access,
                                                      VM_INHERIT_NONE);
        // The mapping stays without the entry.
        if (MACH_PORT_VALID(reply.memory.name)) mach_port_deallocate(self, reply.memory.name);
        if (kr == KERN_SUCCESS) {
            out->shared = (vspk_shared *)address;
            out->size = size;
            if (!vspk_shared_valid(out->shared)) kr = KERN_INVALID_ARGUMENT;
        }
        if (kr == KERN_SUCCESS) {
            // Also reports a broker that is dead already.
            mach_port_t previous = MACH_PORT_NULL;
            kr = mach_port_request_notification(self, out->liveness, MACH_NOTIFY_DEAD_NAME, 1,
                                                out->port, MACH_MSG_TYPE_MAKE_SEND_ONCE,
                                                &previous);
            if (MACH_PORT_VALID(previous)) mach_port_deallocate(self, previous);
        }
    }
    if (kr != KERN_SUCCESS) vspk_client_detach(out);
    out->broker_version = broker_version;
    return kr;
}

// Tells the other side, through the broker, to look at the memory. Does not wait for space in the
// broker's queue: the result is MACH_SEND_TIMED_OUT if there is none, and the caller must try
// again later.
static inline kern_return_t vspk_client_notify(const vspk_attachment *a) {
    vspk_notify m;
    memset(&m, 0, sizeof m);
    m.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
    m.header.msgh_size = sizeof m;
    m.header.msgh_remote_port = a->service;
    m.header.msgh_id = VSPK_MSG_NOTIFY;
    const kern_return_t kr = mach_msg(&m.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0,
                                      MACH_PORT_NULL, 0, MACH_PORT_NULL);
    if (kr != KERN_SUCCESS) mach_msg_destroy(&m.header);
    return kr;
}

typedef enum {
    VSPK_EVENT_NONE = 0,     // nothing within the time
    VSPK_EVENT_NOTIFY,       // compare the memory with what was last seen
    VSPK_EVENT_BROKER_GONE,  // detach, then attach again
    VSPK_EVENT_ERROR
} vspk_client_event;

// Waits for the next event.
static inline vspk_client_event vspk_client_wait(const vspk_attachment *a, uint32_t timeout_ms) {
    union {
        mach_msg_header_t header;
        mach_dead_name_notification_t dead_name;
        struct {
            vspk_notify notify;
            mach_msg_max_trailer_t trailer;
        } received;
        char bytes[256];
    } m;
    const kern_return_t kr = mach_msg(&m.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof m,
                                      a->port, timeout_ms, MACH_PORT_NULL);
    if (kr == MACH_RCV_TIMED_OUT || kr == MACH_RCV_INTERRUPTED) return VSPK_EVENT_NONE;
    if (kr != KERN_SUCCESS) return VSPK_EVENT_ERROR;
    if (m.header.msgh_id == MACH_NOTIFY_DEAD_NAME) {
        mach_port_deallocate(mach_task_self(), m.dead_name.not_port);
        return VSPK_EVENT_BROKER_GONE;
    }
    const bool notified = m.header.msgh_id == VSPK_MSG_NOTIFY;
    mach_msg_destroy(&m.header);
    return notified ? VSPK_EVENT_NOTIFY : VSPK_EVENT_NONE;
}

#endif  // VSPK_CLIENT_H
