// SPDX-License-Identifier: BSL-1.0
//
// The broker without its fixed surroundings, so that the tests can run it as a normal user.

#ifndef VSPK_BROKER_SERVER_H
#define VSPK_BROKER_SERVER_H

#include <mach/mach.h>
#include <sys/types.h>

// More monitors than this are refused with KERN_RESOURCE_SHORTAGE.
#define VSPK_MAX_MONITORS 64
// Replaced drivers that still run. While there are this many, a new driver is refused likewise.
#define VSPK_MAX_REPLACED 16

typedef struct {
    mach_port_t service;     // receive right of the service port
    const char *directory;   // holds router.req and state.plist
    uid_t owner;             // who must own router.req
    const char *audio_user;  // the only user that may attach as the driver
} vspk_server_options;

// Serves requests. Returns only if that is not possible, with an exit code (sysexits.h).
int vspk_server_run(const vspk_server_options *options);

#endif
