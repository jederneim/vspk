// SPDX-License-Identifier: BSL-1.0
//
// The configuration kept across restarts: state.plist.

#ifndef VSPK_BROKER_STATE_H
#define VSPK_BROKER_STATE_H

#include <stdbool.h>

#include "vspk/protocol.h"

#define VSPK_STATE_FILE "state.plist"

// What of a configuration is kept, with its values checked: all but the latency, which only a
// running router knows. Returns false, leaving *out alone, if it is not usable.
bool vspk_state_from_config(const vspk_config *config, vspk_config *out);

// Replaces the file in `directory`, in one step. Returns false with errno set, and refuses a
// configuration that is not usable (EINVAL).
bool vspk_state_save(const char *directory, const vspk_config *config);

typedef enum {
    VSPK_STATE_LOADED = 0,
    VSPK_STATE_MISSING,
    VSPK_STATE_UNUSABLE  // unreadable, or its content is not a usable configuration
} vspk_state_result;

// Changes *out only if the result is VSPK_STATE_LOADED.
vspk_state_result vspk_state_load(const char *directory, vspk_config *out);

#endif
