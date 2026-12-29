// SPDX-License-Identifier: BSL-1.0
//
// The arguments of the C API of the client.
#include "vspk/control.h"

#include <stddef.h>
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
    settings.buffer = (vspk_buffer)(VSPK_BUFFER_STABLE + 1);
    CHECK(vspk_control_set(control, &settings, VSPK_SETTING_BUFFER, why, sizeof why) == VSPK_ERROR_ARGUMENT);
    settings.buffer = VSPK_BUFFER_FRAMES;
    settings.buffer_frames = 13;
    CHECK(vspk_control_set(control, &settings, VSPK_SETTING_BUFFER, why, sizeof why) == VSPK_ERROR_ARGUMENT);
    settings.front_angle = VSPK_FRONT_ANGLE_DEFAULT;
    settings.side_angle = VSPK_SIDE_ANGLE_MAX + 1;
    CHECK(vspk_control_set(control, &settings, VSPK_SETTING_FRONT_ANGLE | VSPK_SETTING_SIDE_ANGLE, why,
                           sizeof why) == VSPK_ERROR_ARGUMENT);
    CHECK(strstr(why, "side-angle"));
    settings.hrtf = "Mine";
    CHECK(vspk_control_set(control, &settings, VSPK_SETTING_HRTF | VSPK_SETTING_OF_HRTF, why, sizeof why) ==
          VSPK_ERROR_ARGUMENT);
    settings.hrtf = "a/b";
    CHECK(vspk_control_set(control, &settings, VSPK_SETTING_FRONT_ANGLE | VSPK_SETTING_OF_HRTF, why,
                           sizeof why) == VSPK_ERROR_ARGUMENT);
    CHECK(strstr(why, "of-hrtf"));
    // From before there were angles
    settings.size = offsetof(vspk_settings, front_angle);
    CHECK(vspk_control_set(control, &settings, VSPK_SETTING_FRONT_ANGLE, why, sizeof why) ==
          VSPK_ERROR_ARGUMENT);
    settings.size = sizeof settings;
    settings.app_count = 1;
    CHECK(vspk_control_set(control, &settings, VSPK_SETTING_APPS, why, sizeof why) ==
          VSPK_ERROR_ARGUMENT);
    CHECK(vspk_control_import_hrtf(control, "a", -1, why, sizeof why) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_control_import_hrtf(control, "a/b", 0, why, sizeof why) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_control_delete_hrtf(control, "", why, sizeof why) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_control_reset_speaker_setup(NULL, why, sizeof why) == VSPK_ERROR_ARGUMENT && why[0]);
    CHECK(!vspk_speaker_setup_name(VSPK_SPEAKERS_UNKNOWN));
    for (int i = VSPK_SPEAKERS_7_1_REAR; i <= VSPK_SPEAKERS_OTHER; i++)
        CHECK(vspk_speaker_setup_name((vspk_speaker_setup)i));
    vspk_control_close(control);
    return 0;
}
