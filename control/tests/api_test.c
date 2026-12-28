// SPDX-License-Identifier: BSL-1.0
//
// The arguments of the C API of the client.
#include "vspk/control.h"

#include <string.h>

#include "check.h"

static void on_state(void *context, const vspk_control_state *state) {
    (void)context;
    (void)state;
}

int main(void) {
    vspk_control *control = NULL;
    CHECK(vspk_control_open(NULL, NULL) == VSPK_ERROR_ARGUMENT);
    vspk_control_callbacks callbacks = {.size = sizeof callbacks + 1};
    CHECK(vspk_control_open(&callbacks, &control) == VSPK_ERROR_ARGUMENT && !control);
    vspk_control_close(NULL);
    vspk_control_want_levels(NULL, true);

    CHECK(vspk_control_open(NULL, &control) == VSPK_OK && control);
    CHECK(vspk_control_get_state(NULL, on_state, NULL) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_control_get_state(control, NULL, NULL) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_control_get_outputs(control, NULL, NULL) == VSPK_ERROR_ARGUMENT);

    // What is wrong is found without a daemon, and explained.
    char why[64] = "x";
    vspk_settings settings = {.size = sizeof settings, .hold_seconds = -1, .output = "\xFF"};
    CHECK(vspk_control_set(control, NULL, 0, why, sizeof why) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_control_set(control, &settings, VSPK_SETTING_HOLD, why, sizeof why) ==
          VSPK_ERROR_ARGUMENT);
    CHECK(strstr(why, "hold"));
    CHECK(vspk_control_set(control, &settings, VSPK_SETTING_OUTPUT, why, 5) ==
          VSPK_ERROR_ARGUMENT);
    CHECK(strlen(why) == 4);
    CHECK(vspk_control_set(control, &settings, 1u << 20, NULL, 0) == VSPK_ERROR_ARGUMENT);
    settings.app_count = 1;
    CHECK(vspk_control_set(control, &settings, VSPK_SETTING_APPS, why, sizeof why) ==
          VSPK_ERROR_ARGUMENT);
    CHECK(vspk_control_import_hrtf(control, "a", -1, why, sizeof why) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_control_import_hrtf(control, "a/b", 0, why, sizeof why) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_control_delete_hrtf(control, "", why, sizeof why) == VSPK_ERROR_ARGUMENT);
    vspk_control_close(control);
    return 0;
}
