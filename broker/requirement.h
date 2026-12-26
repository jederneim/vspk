// SPDX-License-Identifier: BSL-1.0
//
// The code requirement for routers and monitors, and the check of a client against it.

#ifndef VSPK_BROKER_REQUIREMENT_H
#define VSPK_BROKER_REQUIREMENT_H

#include <Security/Security.h>
#include <mach/message.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "policy.h"

#define VSPK_REQUIREMENT_FILE "router.req"

// Reads router.req in `directory`. Both must belong to `owner` and be writable by nobody else,
// neither through the mode nor through an access control list. Returns NULL, with the reason in
// `why`, if there is no usable requirement. The caller releases the result.
SecRequirementRef vspk_requirement_copy(const char *directory, uid_t owner, char *why, size_t size);

// Checks the running code that `token` identifies. The token names one execution of one process,
// so neither a reused process ID nor an exec after the request can pass for it.
vspk_code_check vspk_requirement_check(const char *directory, uid_t owner,
                                       const audit_token_t *token, char *why, size_t size);

#endif
