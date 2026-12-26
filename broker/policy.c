// SPDX-License-Identifier: BSL-1.0
#include "policy.h"

#include "vspk/messages.h"
#include "vspk/protocol.h"

bool vspk_policy_needs_code(uint32_t protocol_version, uint32_t role) {
    return protocol_version == VSPK_PROTOCOL_VERSION &&
           (role == VSPK_ROLE_ROUTER || role == VSPK_ROLE_MONITOR);
}

static vspk_decision refuse(int32_t reason) {
    return (vspk_decision){.status = reason, .access = VSPK_ACCESS_NONE};
}

vspk_decision vspk_policy_decide(const vspk_attach_facts *facts) {
    // First, because another version may number the roles differently.
    if (facts->protocol_version != VSPK_PROTOCOL_VERSION) return refuse(VSPK_REFUSED_VERSION);

    switch (facts->role) {
    case VSPK_ROLE_DRIVER:
        if (!facts->audio_uid_known || facts->euid != facts->audio_uid)
            return refuse(VSPK_REFUSED_NOT_COREAUDIOD);
        return (vspk_decision){.status = 0, .access = VSPK_ACCESS_READ_WRITE};

    case VSPK_ROLE_ROUTER:
    case VSPK_ROLE_MONITOR:
        if (facts->code == VSPK_CODE_NO_REQUIREMENT) return refuse(VSPK_REFUSED_NO_REQUIREMENT);
        // Says nothing about the code; the client may try again.
        if (facts->code == VSPK_CODE_UNFINISHED) return refuse(KERN_OPERATION_TIMED_OUT);
        if (facts->code != VSPK_CODE_ACCEPTED) return refuse(VSPK_REFUSED_CODE);
        if (facts->role == VSPK_ROLE_MONITOR)
            return (vspk_decision){.status = 0, .access = VSPK_ACCESS_READ_ONLY};
        // Last, so that only admitted code learns whether a router runs.
        if (facts->router_attached) return refuse(VSPK_REFUSED_BUSY);
        return (vspk_decision){.status = 0, .access = VSPK_ACCESS_READ_WRITE};

    default:
        return refuse(VSPK_REFUSED_ROLE);
    }
}
