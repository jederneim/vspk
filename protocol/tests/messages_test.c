// SPDX-License-Identifier: BSL-1.0
#include "vspk/messages.h"

#include "check.h"

int main(void) {
    CHECK(strcmp(vspk_status_string(0), "ok") == 0);
    const int32_t refusals[] = {VSPK_REFUSED_ROLE, VSPK_REFUSED_VERSION,
                                VSPK_REFUSED_NOT_COREAUDIOD, VSPK_REFUSED_CODE,
                                VSPK_REFUSED_BUSY, VSPK_REFUSED_NO_REQUIREMENT};
    const size_t count = sizeof refusals / sizeof *refusals;
    for (size_t i = 0; i < count; i++) {
        CHECK(strcmp(vspk_status_string(refusals[i]), "error") != 0);
        for (size_t k = 0; k < i; k++)
            CHECK(strcmp(vspk_status_string(refusals[i]), vspk_status_string(refusals[k])) != 0);
    }
    CHECK(strcmp(vspk_status_string(KERN_FAILURE), "error") == 0);
    puts("ok");
    return 0;
}
