// SPDX-License-Identifier: BSL-1.0
//
// Prints what the daemon tells its clients, for daemon-checks.sh:
//   vspk-watch SECONDS [levels]
//     connection RESULT        0 = connected
//     state STATE DEVICE HOLD  "none" without a router or a device
//     setup NAME               with each state: the speaker setup, "none" if it is not known
//     outputs COUNT
//     levels IN*8 OUT*2        the highest of the whole time, at the end
//     count STATES LEVELS      at the end
//   vspk-watch --delete NAME   deletes an imported HRTF instead
//   vspk-watch --reset-setup   sets the speaker setup of Virtual Speakers instead, as the app's button does
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vspk/control.h"

static int states, levels_seen;
static float highest[10];

static void on_connection(void *context, vspk_result result) {
    (void)context;
    printf("connection %d\n", (int)result);
}
static void on_state(void *context, const vspk_control_state *s) {
    (void)context;
    states++;
    char state[16] = "none";
    if (s->status) snprintf(state, sizeof state, "%d", (int)s->status->state);
    printf("state %s %s %g\n", state, s->settings->output ? s->settings->output : "none",
           s->settings->hold_seconds);
    const char *const setup = vspk_speaker_setup_name(s->speaker_setup);
    printf("setup %s\n", setup ? setup : "none");
}
static void on_outputs(void *context, const vspk_output *outputs, size_t count) {
    (void)context;
    (void)outputs;
    printf("outputs %zu\n", count);
}
static void on_levels(void *context, const vspk_levels *l) {
    (void)context;
    levels_seen++;
    for (int i = 0; i < 8; i++) highest[i] = fmaxf(highest[i], l->input[i]);
    for (int i = 0; i < 2; i++) highest[8 + i] = fmaxf(highest[8 + i], l->output[i]);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    const vspk_control_callbacks callbacks = {.size = sizeof callbacks,
                                              .on_connection = on_connection,
                                              .on_state = on_state,
                                              .on_outputs = on_outputs,
                                              .on_levels = on_levels};
    vspk_control *control = NULL;
    if (argc == 3 && strcmp(argv[1], "--delete") == 0) {
        char why[200];
        if (vspk_control_open(NULL, &control) != VSPK_OK) return 1;
        const vspk_result result = vspk_control_delete_hrtf(control, argv[2], why, sizeof why);
        vspk_control_close(control);
        printf("delete %d %s\n", (int)result, why);
        return result == VSPK_OK ? 0 : 1;
    }
    if (argc == 2 && strcmp(argv[1], "--reset-setup") == 0) {
        char why[200];
        if (vspk_control_open(NULL, &control) != VSPK_OK) return 1;
        const vspk_result result = vspk_control_reset_speaker_setup(control, why, sizeof why);
        vspk_control_close(control);
        printf("reset-setup %d %s\n", (int)result, why);
        return result == VSPK_OK ? 0 : 1;
    }
    if (vspk_control_open(&callbacks, &control) != VSPK_OK) return 1;
    vspk_control_want_levels(control, argc > 2 && strcmp(argv[2], "levels") == 0);
    usleep((useconds_t)(atof(argv[1]) * 1e6));
    vspk_control_close(control);
    printf("levels");
    for (int i = 0; i < 10; i++) printf(" %.4f", (double)highest[i]);
    printf("\ncount %d %d\n", states, levels_seen);
    return 0;
}
