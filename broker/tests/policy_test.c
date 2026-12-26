// SPDX-License-Identifier: BSL-1.0
//
// The attach policy against docs/SPEC.md 3.1: named rows of the table, then every combination of
// the facts against an expectation written from the specification.

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "check.h"
#include "policy.h"
#include "vspk/messages.h"
#include "vspk/protocol.h"

#define COUNT(array) (sizeof(array) / sizeof *(array))

enum { AUDIO_UID = 202, USER_UID = 501 };

static unsigned long cases;

static const char *access_name(vspk_access access) {
    switch (access) {
    case VSPK_ACCESS_NONE: return "none";
    case VSPK_ACCESS_READ_ONLY: return "read-only";
    case VSPK_ACCESS_READ_WRITE: return "read-write";
    }
    return "invalid";
}

static void expect(const char *name, const vspk_attach_facts *f, int32_t status,
                   vspk_access access) {
    const vspk_decision d = vspk_policy_decide(f);
    cases++;
    if (d.status == status && d.access == access) return;
    fprintf(stderr,
            "%s: version %u role %u euid %u audio uid %u (%s) code %d router %d:\n"
            "  got %s (0x%x), %s; expected %s (0x%x), %s\n",
            name, f->protocol_version, f->role, f->euid, f->audio_uid,
            f->audio_uid_known ? "known" : "unknown", (int)f->code, f->router_attached,
            vspk_status_string(d.status), (unsigned)d.status, access_name(d.access),
            vspk_status_string(status), (unsigned)status, access_name(access));
    exit(1);
}

// ------------------------------------------------------------------------------------------------
// Named rows

static vspk_attach_facts driver_facts(void) {
    return (vspk_attach_facts){.protocol_version = VSPK_PROTOCOL_VERSION,
                               .role = VSPK_ROLE_DRIVER,
                               .euid = AUDIO_UID,
                               .audio_uid_known = true,
                               .audio_uid = AUDIO_UID,
                               .code = VSPK_CODE_NOT_CHECKED,
                               .router_attached = false};
}

static vspk_attach_facts code_facts(uint32_t role) {
    return (vspk_attach_facts){.protocol_version = VSPK_PROTOCOL_VERSION,
                               .role = role,
                               .euid = USER_UID,
                               .audio_uid_known = true,
                               .audio_uid = AUDIO_UID,
                               .code = VSPK_CODE_ACCEPTED,
                               .router_attached = false};
}

static void test_driver(void) {
    vspk_attach_facts f = driver_facts();
    expect("coreaudiod", &f, 0, VSPK_ACCESS_READ_WRITE);
    f.router_attached = true;
    expect("coreaudiod while a router is attached", &f, 0, VSPK_ACCESS_READ_WRITE);
    f.code = VSPK_CODE_NO_REQUIREMENT;
    expect("without router.req the driver is still admitted", &f, 0, VSPK_ACCESS_READ_WRITE);
    f.code = VSPK_CODE_REJECTED;
    expect("the driver's code does not matter", &f, 0, VSPK_ACCESS_READ_WRITE);

    f = driver_facts();
    f.euid = USER_UID;
    expect("driver as a user", &f, VSPK_REFUSED_NOT_COREAUDIOD, VSPK_ACCESS_NONE);
    f.code = VSPK_CODE_ACCEPTED;
    expect("the router's code is no driver", &f, VSPK_REFUSED_NOT_COREAUDIOD, VSPK_ACCESS_NONE);
    f = driver_facts();
    f.euid = 0;
    expect("driver as root", &f, VSPK_REFUSED_NOT_COREAUDIOD, VSPK_ACCESS_NONE);

    f = driver_facts();
    f.audio_uid_known = false;
    expect("audio uid unknown", &f, VSPK_REFUSED_NOT_COREAUDIOD, VSPK_ACCESS_NONE);
    f.audio_uid = 0;
    f.euid = 0;
    expect("root equals the unset audio uid", &f, VSPK_REFUSED_NOT_COREAUDIOD, VSPK_ACCESS_NONE);
}

static void test_router(void) {
    vspk_attach_facts f = code_facts(VSPK_ROLE_ROUTER);
    expect("router", &f, 0, VSPK_ACCESS_READ_WRITE);
    f.audio_uid_known = false;
    expect("router, audio uid unknown", &f, 0, VSPK_ACCESS_READ_WRITE);
    f = code_facts(VSPK_ROLE_ROUTER);
    f.router_attached = true;
    expect("second router", &f, VSPK_REFUSED_BUSY, VSPK_ACCESS_NONE);
    f = code_facts(VSPK_ROLE_ROUTER);
    f.code = VSPK_CODE_REJECTED;
    expect("router with other code", &f, VSPK_REFUSED_CODE, VSPK_ACCESS_NONE);
    f.euid = 0;
    expect("root needs the code too", &f, VSPK_REFUSED_CODE, VSPK_ACCESS_NONE);
    f.euid = AUDIO_UID;
    expect("coreaudiod is no router", &f, VSPK_REFUSED_CODE, VSPK_ACCESS_NONE);
    f = code_facts(VSPK_ROLE_ROUTER);
    f.code = VSPK_CODE_NOT_CHECKED;
    expect("unchecked router", &f, VSPK_REFUSED_CODE, VSPK_ACCESS_NONE);
    f.code = VSPK_CODE_NO_REQUIREMENT;
    expect("router without router.req", &f, VSPK_REFUSED_NO_REQUIREMENT, VSPK_ACCESS_NONE);
}

static void test_monitor(void) {
    vspk_attach_facts f = code_facts(VSPK_ROLE_MONITOR);
    expect("monitor", &f, 0, VSPK_ACCESS_READ_ONLY);
    f.router_attached = true;
    expect("monitor while a router is attached", &f, 0, VSPK_ACCESS_READ_ONLY);
    f.code = VSPK_CODE_REJECTED;
    expect("monitor with other code", &f, VSPK_REFUSED_CODE, VSPK_ACCESS_NONE);
    f.code = VSPK_CODE_NOT_CHECKED;
    expect("unchecked monitor", &f, VSPK_REFUSED_CODE, VSPK_ACCESS_NONE);
    f.code = VSPK_CODE_NO_REQUIREMENT;
    expect("monitor without router.req", &f, VSPK_REFUSED_NO_REQUIREMENT, VSPK_ACCESS_NONE);
}

static void test_precedence(void) {
    vspk_attach_facts f = code_facts(99);
    f.protocol_version = VSPK_PROTOCOL_VERSION + 1;
    expect("version before role", &f, VSPK_REFUSED_VERSION, VSPK_ACCESS_NONE);
    f = driver_facts();
    f.protocol_version = VSPK_PROTOCOL_VERSION + 1;
    f.euid = USER_UID;
    expect("version before coreaudiod", &f, VSPK_REFUSED_VERSION, VSPK_ACCESS_NONE);
    f = code_facts(VSPK_ROLE_ROUTER);
    f.protocol_version = 0;
    f.code = VSPK_CODE_NO_REQUIREMENT;
    f.router_attached = true;
    expect("version before the requirement", &f, VSPK_REFUSED_VERSION, VSPK_ACCESS_NONE);
    f = code_facts(0);
    f.code = VSPK_CODE_NO_REQUIREMENT;
    f.router_attached = true;
    expect("role before the requirement", &f, VSPK_REFUSED_ROLE, VSPK_ACCESS_NONE);
    f = code_facts(VSPK_ROLE_ROUTER);
    f.router_attached = true;
    f.code = VSPK_CODE_NO_REQUIREMENT;
    expect("requirement before busy", &f, VSPK_REFUSED_NO_REQUIREMENT, VSPK_ACCESS_NONE);
    f.code = VSPK_CODE_REJECTED;
    expect("code before busy", &f, VSPK_REFUSED_CODE, VSPK_ACCESS_NONE);
    f.code = VSPK_CODE_NOT_CHECKED;
    expect("unchecked code before busy", &f, VSPK_REFUSED_CODE, VSPK_ACCESS_NONE);
}

// ------------------------------------------------------------------------------------------------
// All combinations

static const uint32_t versions[] = {VSPK_PROTOCOL_VERSION, 0, VSPK_PROTOCOL_VERSION + 1,
                                    VSPK_PROTOCOL_VERSION | 0x10000u, 0x80000000u, UINT32_MAX};
static const uint32_t roles[] = {VSPK_ROLE_DRIVER, VSPK_ROLE_ROUTER, VSPK_ROLE_MONITOR, 0, 4, 5,
                                 0x101, 0x10001, 0x80000001u, INT32_MAX, UINT32_MAX};

// The table of SPEC 3.1: who fails which check, in the order of the list below the table.
static vspk_decision specified(const vspk_attach_facts *f) {
    const bool is_driver = f->role == VSPK_ROLE_DRIVER;
    const bool is_router = f->role == VSPK_ROLE_ROUTER;
    const bool is_monitor = f->role == VSPK_ROLE_MONITOR;
    const bool by_code = is_router || is_monitor;
    const struct {
        bool fails;
        int32_t status;
    } checks[] = {
        {f->protocol_version != VSPK_PROTOCOL_VERSION, VSPK_REFUSED_VERSION},
        {!is_driver && !by_code, VSPK_REFUSED_ROLE},
        {is_driver && !(f->audio_uid_known && f->euid == f->audio_uid),
         VSPK_REFUSED_NOT_COREAUDIOD},
        {by_code && f->code == VSPK_CODE_NO_REQUIREMENT, VSPK_REFUSED_NO_REQUIREMENT},
        {by_code && f->code == VSPK_CODE_UNFINISHED, KERN_OPERATION_TIMED_OUT},
        {by_code && f->code != VSPK_CODE_ACCEPTED, VSPK_REFUSED_CODE},
        {is_router && f->router_attached, VSPK_REFUSED_BUSY},
    };
    for (size_t i = 0; i < COUNT(checks); i++)
        if (checks[i].fails) return (vspk_decision){checks[i].status, VSPK_ACCESS_NONE};
    return (vspk_decision){0, is_monitor ? VSPK_ACCESS_READ_ONLY : VSPK_ACCESS_READ_WRITE};
}

static void test_all(void) {
    static const uid_t euids[] = {AUDIO_UID, 0, USER_UID, AUDIO_UID + 1, (uid_t)-2, (uid_t)-1};
    static const uid_t audio_uids[] = {AUDIO_UID, 0, (uid_t)-1};
    static const vspk_code_check codes[] = {VSPK_CODE_NOT_CHECKED, VSPK_CODE_NO_REQUIREMENT,
                                            VSPK_CODE_REJECTED, VSPK_CODE_ACCEPTED,
                                            VSPK_CODE_UNFINISHED};
    for (size_t v = 0; v < COUNT(versions); v++)
    for (size_t r = 0; r < COUNT(roles); r++)
    for (size_t e = 0; e < COUNT(euids); e++)
    for (size_t a = 0; a < COUNT(audio_uids); a++)
    for (int known = 0; known < 2; known++)
    for (size_t c = 0; c < COUNT(codes); c++)
    for (int attached = 0; attached < 2; attached++) {
        const vspk_attach_facts f = {.protocol_version = versions[v],
                                     .role = roles[r],
                                     .euid = euids[e],
                                     .audio_uid_known = known != 0,
                                     .audio_uid = audio_uids[a],
                                     .code = codes[c],
                                     .router_attached = attached != 0};
        const vspk_decision d = specified(&f);
        expect("combination", &f, d.status, d.access);
    }
}

static void test_needs_code(void) {
    for (size_t v = 0; v < COUNT(versions); v++) {
        for (size_t r = 0; r < COUNT(roles); r++) {
            const bool by_code = roles[r] == VSPK_ROLE_ROUTER || roles[r] == VSPK_ROLE_MONITOR;
            const bool expected = versions[v] == VSPK_PROTOCOL_VERSION && by_code;
            CHECK(vspk_policy_needs_code(versions[v], roles[r]) == expected);
            cases++;
        }
    }
}

int main(void) {
    test_driver();
    test_router();
    test_monitor();
    test_precedence();
    const unsigned long named = cases;
    test_all();
    const unsigned long combinations = cases - named;
    test_needs_code();
    printf("policy_test: %lu named rows, %lu combinations, %lu needs_code\n", named, combinations,
           cases - named - combinations);
    return 0;
}
