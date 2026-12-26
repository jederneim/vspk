// SPDX-License-Identifier: BSL-1.0
#ifndef VSPK_TEST_CHECK_H
#define VSPK_TEST_CHECK_H

#include <stdio.h>
#include <stdlib.h>

#include "vspk/protocol.h"

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);     \
            exit(1);                                                            \
        }                                                                       \
    } while (0)

static inline vspk_shared *new_shared(void) {
    void *memory = NULL;
    CHECK(posix_memalign(&memory, VSPK_CACHE_LINE, sizeof(vspk_shared)) == 0);
    memset(memory, 0, sizeof(vspk_shared));
    vspk_shared *s = (vspk_shared *)memory;
    vspk_shared_init(s);
    return s;
}

#endif
