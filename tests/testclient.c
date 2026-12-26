// SPDX-License-Identifier: BSL-1.0
//
// Test client for the broker: sends one attach request and prints the answer.
//
//   vspk-testclient driver|router|monitor
//
// Exit code: 0 granted, 1 no answer, 2 usage, 3 refused. Milestone M1 extends it.

#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <stdio.h>
#include <string.h>

#include "vspk/messages.h"
#include "vspk/protocol.h"

enum { TIMEOUT_MS = 5000 };

int main(int argc, char **argv) {
    uint32_t role = 0;
    if (argc == 2) {
        if (!strcmp(argv[1], "driver")) role = VSPK_ROLE_DRIVER;
        if (!strcmp(argv[1], "router")) role = VSPK_ROLE_ROUTER;
        if (!strcmp(argv[1], "monitor")) role = VSPK_ROLE_MONITOR;
    }
    if (!role) {
        fprintf(stderr, "usage: %s driver|router|monitor\n", argv[0]);
        return 2;
    }

    mach_port_t service = MACH_PORT_NULL, client = MACH_PORT_NULL, reply_port = MACH_PORT_NULL;
    kern_return_t kr = bootstrap_look_up(bootstrap_port, VSPK_BROKER_SERVICE, &service);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "lookup: %s\n", bootstrap_strerror(kr));
        return 1;
    }
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &client) != KERN_SUCCESS ||
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &reply_port) !=
            KERN_SUCCESS) {
        fputs("cannot allocate ports\n", stderr);
        return 1;
    }

    union {
        vspk_attach_request request;
        struct {
            vspk_attach_reply reply;
            mach_msg_trailer_t trailer;
        } received;
    } message;
    memset(&message, 0, sizeof message);
    vspk_attach_request *request = &message.request;
    request->header.msgh_bits = MACH_MSGH_BITS_SET(
        MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE, 0, MACH_MSGH_BITS_COMPLEX);
    request->header.msgh_size = sizeof *request;
    request->header.msgh_remote_port = service;
    request->header.msgh_local_port = reply_port;
    request->header.msgh_id = VSPK_MSG_ATTACH;
    request->body.msgh_descriptor_count = 1;
    request->client_port.name = client;
    request->client_port.disposition = MACH_MSG_TYPE_MAKE_SEND;
    request->client_port.type = MACH_MSG_PORT_DESCRIPTOR;
    request->role = role;
    request->protocol_version = VSPK_PROTOCOL_VERSION;

    kr = mach_msg(&message.request.header,
                  MACH_SEND_MSG | MACH_RCV_MSG | MACH_SEND_TIMEOUT | MACH_RCV_TIMEOUT,
                  sizeof *request, sizeof message.received, reply_port, TIMEOUT_MS,
                  MACH_PORT_NULL);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "mach_msg: %s\n", mach_error_string(kr));
        return 1;
    }
    const vspk_attach_reply *reply = &message.received.reply;
    if (reply->header.msgh_id != VSPK_MSG_ATTACH_REPLY ||
        reply->header.msgh_size != sizeof *reply) {
        fprintf(stderr, "unexpected reply 0x%x\n", (unsigned)reply->header.msgh_id);
        return 1;
    }
    printf("status 0x%x (%s), broker protocol %u\n", (unsigned)reply->status,
           vspk_status_string(reply->status), reply->protocol_version);
    return reply->status == 0 ? 0 : 3;
}
