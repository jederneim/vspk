// SPDX-License-Identifier: BSL-1.0
#ifndef VSPK_TESTCLIENT_H
#define VSPK_TESTCLIENT_H

// Sends the broker everything it must refuse or ignore, and checks that it goes on as if nothing
// had happened. Prints one line per check. Returns the number of failures.
int vspk_abuse_broker(const char *service_name);

#endif
