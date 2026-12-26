// SPDX-License-Identifier: BSL-1.0
//
// Who may attach to the shared memory (docs/SPEC.md 3.1). A pure function: the server gathers the
// facts, this decides.

#ifndef VSPK_BROKER_POLICY_H
#define VSPK_BROKER_POLICY_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

typedef enum {
    VSPK_CODE_NOT_CHECKED = 0,  // counts as rejected
    VSPK_CODE_NO_REQUIREMENT,   // router.req is missing, unsafe or not a requirement
    VSPK_CODE_REJECTED,
    VSPK_CODE_UNFINISHED,       // the check took too long or could not run
    VSPK_CODE_ACCEPTED
} vspk_code_check;

typedef struct {
    uint32_t protocol_version;  // as claimed by the client
    uint32_t role;              // as claimed by the client
    uid_t euid;                 // from the audit token
    bool audio_uid_known;
    uid_t audio_uid;            // _coreaudiod
    vspk_code_check code;       // needed only if vspk_policy_needs_code(role)
    bool router_attached;
} vspk_attach_facts;

typedef enum { VSPK_ACCESS_NONE = 0, VSPK_ACCESS_READ_ONLY, VSPK_ACCESS_READ_WRITE } vspk_access;

typedef struct {
    int32_t status;      // 0, a vspk_refusal or KERN_OPERATION_TIMED_OUT
    vspk_access access;  // VSPK_ACCESS_NONE in a refusal
} vspk_decision;

// Whether the decision depends on the client's code. Checking it is slow, so the server skips it
// otherwise.
bool vspk_policy_needs_code(uint32_t protocol_version, uint32_t role);

vspk_decision vspk_policy_decide(const vspk_attach_facts *facts);

#endif
