// SPDX-License-Identifier: BSL-1.0
//
// Placeholder for the broker (milestone M1 replaces it). It exists to exercise installation,
// start on demand and removal: it refuses every attach and keeps running, as the broker will.

#include <mach/mach.h>
#include <os/log.h>
#include <servers/bootstrap.h>
#include <string.h>
#include <sysexits.h>

#include "vspk/messages.h"
#include "vspk/protocol.h"

static void refuse(mach_port_t reply_port, mach_msg_type_name_t disposition) {
    vspk_attach_reply reply;
    memset(&reply, 0, sizeof reply);
    reply.header.msgh_bits = MACH_MSGH_BITS_SET(disposition, 0, 0, MACH_MSGH_BITS_COMPLEX);
    reply.header.msgh_size = sizeof reply;
    reply.header.msgh_remote_port = reply_port;
    reply.header.msgh_id = VSPK_MSG_ATTACH_REPLY;
    reply.body.msgh_descriptor_count = 2;
    reply.memory.type = MACH_MSG_PORT_DESCRIPTOR;
    reply.memory.disposition = MACH_MSG_TYPE_COPY_SEND;
    reply.liveness = reply.memory;
    reply.status = KERN_NOT_SUPPORTED;
    reply.protocol_version = VSPK_PROTOCOL_VERSION;
    // Never wait for a client. If the message was not sent, its rights are still ours.
    if (mach_msg(&reply.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof reply, 0,
                 MACH_PORT_NULL, 0, MACH_PORT_NULL) != KERN_SUCCESS)
        mach_msg_destroy(&reply.header);
}

int main(void) {
    os_log_t log = os_log_create("io.github.jederneim.vspk", "broker");
    mach_port_t service = MACH_PORT_NULL;
    kern_return_t kr = bootstrap_check_in(bootstrap_port, VSPK_BROKER_SERVICE, &service);
    if (kr != KERN_SUCCESS) {
        os_log_error(log, "bootstrap_check_in: %d", kr);
        return EX_UNAVAILABLE;
    }
    os_log(log, "placeholder started");

    for (;;) {
        union {
            mach_msg_header_t header;
            vspk_attach_request attach;
            char bytes[1024];
        } message;
        kr = mach_msg(&message.header, MACH_RCV_MSG, 0, sizeof message, service,
                      MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
        if (kr == MACH_RCV_TOO_LARGE) continue;  // the kernel has destroyed it
        if (kr != KERN_SUCCESS) {
            os_log_error(log, "mach_msg: 0x%x", kr);
            return EX_OSERR;
        }
        if (message.header.msgh_id == VSPK_MSG_ATTACH && message.header.msgh_remote_port) {
            refuse(message.header.msgh_remote_port,
                   MACH_MSGH_BITS_REMOTE(message.header.msgh_bits));
            // The reply consumed the right; keep mach_msg_destroy from releasing it again.
            message.header.msgh_remote_port = MACH_PORT_NULL;
        }
        mach_msg_destroy(&message.header);
    }
}
