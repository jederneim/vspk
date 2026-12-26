// SPDX-License-Identifier: BSL-1.0
#ifndef VSPK_TESTCLIENT_H
#define VSPK_TESTCLIENT_H

#include "vspk/client.h"

// Sends the broker everything it must refuse or ignore, and checks that it goes on as if nothing
// had happened. Prints one line per check. Returns the number of failures.
int vspk_abuse_broker(const char *service_name);

// Actions on the ring and the driver's fields (ring.c). They print what they find, and return
// whether it is as it should be.
void vspk_show_driver(const vspk_shared *s);
bool vspk_wait_start(const vspk_shared *s, uint64_t *last_start, double limit);
bool vspk_record(const vspk_shared *s, double seconds, const char *path);
bool vspk_drive_clock(vspk_shared *s, double ppm, double seconds);
void vspk_request_clock(vspk_shared *s, double rate, double ppm);
void vspk_write_garbage(const vspk_attachment *a, double seconds);

#endif
