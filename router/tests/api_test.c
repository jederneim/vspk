// SPDX-License-Identifier: BSL-1.0
//
// The C API from C, as far as it needs neither a broker nor audio: arguments, sizes, defaults.
#include "vspk/router.h"

#include <math.h>
#include <string.h>
#include <unistd.h>

#include "check.h"

#define VIRTUAL_SPEAKERS "io.github.jederneim.vspk.driver.speakers"

static void test_strings(void) {
    for (int a = VSPK_OK; a <= VSPK_ERROR_BUSY; a++) {
        const char *text = vspk_result_string((vspk_result)a);
        CHECK(text && *text);
        for (int b = VSPK_OK; b < a; b++)
            CHECK(strcmp(text, vspk_result_string((vspk_result)b)) != 0);
    }
    CHECK(vspk_result_string((vspk_result)1000));
}

static int listed;
static void check_output(void *context, const vspk_output *output) {
    bool has_rate = false;
    CHECK(context == &listed);
    listed++;
    CHECK(output && output->uid && *output->uid && output->name);
    CHECK(strcmp(output->uid, VIRTUAL_SPEAKERS) != 0);
    CHECK(output->rates && output->rate_count >= 1 && output->rate_count <= VSPK_API_MAX_RATES);
    for (size_t i = 0; i < output->rate_count; i++) {
        CHECK(i == 0 || output->rates[i - 1] < output->rates[i]);
        has_rate = has_rate || output->rates[i] == output->rate;
    }
    CHECK(has_rate);
}

static void no_event(void *context, const vspk_event *event) {
    (void)context, (void)event;
    CHECK(false);
}

static vspk_result create(const vspk_router_config *config) {
    vspk_router *router = NULL;
    const vspk_result result = vspk_router_create(config, &router);
    CHECK((result == VSPK_OK) == (router != NULL));
    vspk_router_destroy(router);
    return result;
}

static void test_config(void) {
    vspk_router_config config;
    memset(&config, 0xAA, sizeof config);
    vspk_router_config_init(&config);
    CHECK(config.size == sizeof config && config.mode == VSPK_MODE_ON_DEMAND);
    CHECK(config.margin_frames == 256 && config.gain == 0.5f);
    CHECK(config.buffer == VSPK_BUFFER_FRAMES && config.buffer_frames == 0);
    CHECK(!config.output_uid && !config.offsets_path && !config.on_event && !config.on_audio);
    CHECK(!config.context && config.hold_seconds == 10);
    CHECK(!config.bundle_ids && config.bundle_id_count == 0);
    CHECK(create(&config) == VSPK_ERROR_ARGUMENT);  // no output

    const vspk_router_config defaults = config;
    config.output_uid = "nothing";
    CHECK(create(&config) == VSPK_OK);
    CHECK(vspk_router_create(&config, NULL) == VSPK_ERROR_ARGUMENT);
    CHECK(create(NULL) == VSPK_ERROR_ARGUMENT);

    const float bad_gains[] = {-0.001f, 16.001f, NAN, INFINITY, -INFINITY};
    for (size_t i = 0; i < sizeof bad_gains / sizeof *bad_gains; i++) {
        config.gain = bad_gains[i];
        CHECK(create(&config) == VSPK_ERROR_ARGUMENT);
    }
    config.gain = 0;
    CHECK(create(&config) == VSPK_OK);
    config.gain = 16;
    CHECK(create(&config) == VSPK_OK);
    config.gain = 0.5f;

    const double bad_holds[] = {-0.001, VSPK_MAX_HOLD_SECONDS + 1, NAN, INFINITY, -INFINITY};
    for (size_t i = 0; i < sizeof bad_holds / sizeof *bad_holds; i++) {
        config.hold_seconds = bad_holds[i];
        CHECK(create(&config) == VSPK_ERROR_ARGUMENT);
    }
    config.hold_seconds = 0;
    CHECK(create(&config) == VSPK_OK);
    config.hold_seconds = VSPK_MAX_HOLD_SECONDS;
    CHECK(create(&config) == VSPK_OK);

    config.buffer = VSPK_BUFFER_STABLE;
    CHECK(create(&config) == VSPK_OK);
    config.buffer = (vspk_buffer)(VSPK_BUFFER_STABLE + 1);
    CHECK(create(&config) == VSPK_ERROR_ARGUMENT);
    config.buffer = VSPK_BUFFER_FRAMES;

    const char *const apps[] = {"com.example.one", "com.example.two"};
    const char *const no_apps[] = {"com.example.one", NULL};
    const char *const empty_app[] = {"com.example.one", ""};
    config.mode = VSPK_MODE_ON_DEMAND;
    CHECK(create(&config) == VSPK_OK);
    config.bundle_id_count = 2;  // ignored
    CHECK(create(&config) == VSPK_OK);
    config.mode = VSPK_MODE_APPS;
    CHECK(create(&config) == VSPK_ERROR_ARGUMENT);  // no list
    config.bundle_ids = no_apps;
    CHECK(create(&config) == VSPK_ERROR_ARGUMENT);
    config.bundle_ids = empty_app;
    CHECK(create(&config) == VSPK_ERROR_ARGUMENT);
    config.bundle_ids = apps;
    CHECK(create(&config) == VSPK_OK);
    config.bundle_ids = NULL;
    config.bundle_id_count = 0;
    CHECK(create(&config) == VSPK_OK);
    config.mode = (vspk_mode)77;
    CHECK(create(&config) == VSPK_ERROR_ARGUMENT);
    config.mode = VSPK_MODE_ALWAYS;

    // Newer than the library, without a size, or without room for the output.
    config.size = sizeof config + 8;
    CHECK(create(&config) == VSPK_ERROR_ARGUMENT);
    config.size = 0;
    CHECK(create(&config) == VSPK_ERROR_ARGUMENT);
    config.size = sizeof config.size;
    CHECK(create(&config) == VSPK_ERROR_ARGUMENT);

    // An older one: what lies behind its end is not read.
    memset(&config, 0xAA, sizeof config);
    config.size = offsetof(vspk_router_config, mode);
    config.output_uid = "nothing";
    CHECK(create(&config) == VSPK_OK);
    config.mode = defaults.mode;
    config.margin_frames = defaults.margin_frames;
    config.gain = defaults.gain;
    config.size = offsetof(vspk_router_config, offsets_path);
    CHECK(create(&config) == VSPK_OK);
    config.offsets_path = NULL;
    config.on_event = NULL;
    config.on_audio = NULL;
    config.size = offsetof(vspk_router_config, hold_seconds);
    CHECK(create(&config) == VSPK_OK);
}

static void test_status_size(vspk_router *router) {
    struct {
        vspk_status status;
        unsigned char behind[64];
    } s;
    memset(&s, 0xAA, sizeof s);
    s.status.size = sizeof s.status;
    CHECK(vspk_router_get_status(router, &s.status) == VSPK_OK);
    CHECK(s.status.state == VSPK_STATE_STOPPED && s.status.mode == VSPK_MODE_ON_DEMAND);
    CHECK(!s.status.attached && !s.status.playing && s.status.callbacks == 0);
    CHECK(s.status.start_number == 0 && s.status.output_restarts == 0);
    CHECK(s.status.recording_lost_frames == 0 && isnan(s.status.latency_frames));

    // An older program's struct ends earlier.
    unsigned char *const bytes = (unsigned char *)&s;
    const size_t sizes[] = {offsetof(vspk_status, late_frames), offsetof(vspk_status, seconds),
                            offsetof(vspk_status, recording_lost_frames)};
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        memset(&s, 0xAA, sizeof s);
        s.status.size = sizes[i];
        CHECK(vspk_router_get_status(router, &s.status) == VSPK_OK);
        CHECK(s.status.state == VSPK_STATE_STOPPED);
        for (size_t k = sizes[i]; k < sizeof s; k++) CHECK(bytes[k] == 0xAA);
    }
    // A newer one's is larger.
    memset(&s, 0xAA, sizeof s);
    s.status.size = sizeof s;
    CHECK(vspk_router_get_status(router, &s.status) == VSPK_OK);
    CHECK(s.status.state == VSPK_STATE_STOPPED && s.status.recording_lost_frames == 0);

    s.status.size = 0;
    CHECK(vspk_router_get_status(router, &s.status) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_get_status(router, NULL) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_get_status(NULL, &s.status) == VSPK_ERROR_ARGUMENT);
}

static void changed(void *context) { (void)context; }
static void process(void *context, const float *in, float *out, uint32_t frames) {
    (void)context, (void)in;
    memset(out, 0, frames * 2 * sizeof *out);
}

static void test_router(void) {
    char uid[] = "no such output";
    vspk_router *router = NULL;
    vspk_router_config config;
    vspk_router_config_init(&config);
    config.output_uid = uid;
    config.on_event = no_event;
    CHECK(vspk_router_create(&config, &router) == VSPK_OK && router);
    memset(uid, 'x', sizeof uid - 1);  // it has a copy
    memset(&config, 0xAA, sizeof config);

    CHECK(vspk_router_start(NULL) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_start(router) == VSPK_ERROR_DEVICE_NOT_FOUND);
    test_status_size(router);
    vspk_router_stop(router);

    CHECK(vspk_router_set_output(NULL, "a") == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_set_output(router, NULL) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_set_output(router, VIRTUAL_SPEAKERS) != VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_start(router) == VSPK_ERROR_DEVICE_REFUSED);

    CHECK(vspk_router_set_mode(router, VSPK_MODE_ALWAYS, NULL, 0) == VSPK_OK);
    const char *const apps[] = {"com.example.app", NULL};
    CHECK(vspk_router_set_mode(router, VSPK_MODE_APPS, apps, 2) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_set_mode(router, VSPK_MODE_APPS, NULL, 1) == VSPK_ERROR_ARGUMENT);
    vspk_status status = {.size = sizeof status};
    CHECK(vspk_router_get_status(router, &status) == VSPK_OK && status.mode == VSPK_MODE_ALWAYS);
    CHECK(vspk_router_set_mode(router, VSPK_MODE_APPS, NULL, 0) == VSPK_OK);
    CHECK(vspk_router_set_mode(router, VSPK_MODE_APPS, apps, 1) == VSPK_OK);
    CHECK(vspk_router_get_status(router, &status) == VSPK_OK && status.mode == VSPK_MODE_APPS);
    CHECK(vspk_router_set_mode(router, VSPK_MODE_ON_DEMAND, NULL, 0) == VSPK_OK);
    CHECK(vspk_router_start(router) == VSPK_ERROR_DEVICE_REFUSED);
    CHECK(vspk_router_set_hold(router, 0) == VSPK_OK && vspk_router_set_hold(router, 3) == VSPK_OK);
    CHECK(vspk_router_set_hold(router, -1) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_set_hold(router, NAN) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_set_hold(NULL, 1) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_set_mode(router, (vspk_mode)77, NULL, 0) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_set_mode(NULL, VSPK_MODE_ALWAYS, NULL, 0) == VSPK_ERROR_ARGUMENT);

    vspk_processor processor;
    memset(&processor, 0, sizeof processor);
    processor.size = sizeof processor;
    CHECK(vspk_router_set_processor(router, &processor) == VSPK_ERROR_ARGUMENT);  // no process
    processor.process = process;
    CHECK(vspk_router_set_processor(router, &processor) == VSPK_OK);
    CHECK(vspk_router_set_processor(NULL, &processor) == VSPK_ERROR_ARGUMENT);
    processor.size = 0;
    CHECK(vspk_router_set_processor(router, &processor) == VSPK_ERROR_ARGUMENT);
    processor.size = offsetof(vspk_processor, process);
    CHECK(vspk_router_set_processor(router, &processor) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_set_processor(router, NULL) == VSPK_OK);

    vspk_levels levels = {.size = sizeof levels, .input = {1}, .output = {1, 1}};
    CHECK(vspk_router_get_levels(router, &levels) == VSPK_OK && levels.size == sizeof levels);
    CHECK(levels.input[0] == 0 && levels.output[1] == 0);
    CHECK(vspk_router_get_levels(NULL, &levels) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_router_get_levels(router, NULL) == VSPK_ERROR_ARGUMENT);
    levels.size = 0;
    CHECK(vspk_router_get_levels(router, &levels) == VSPK_ERROR_ARGUMENT);
    vspk_router_destroy(router);

    vspk_outputs_watch *watch = NULL;
    CHECK(vspk_outputs_watch_begin(NULL, NULL, &watch) == VSPK_ERROR_ARGUMENT && !watch);
    CHECK(vspk_outputs_watch_begin(changed, NULL, NULL) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_outputs_watch_begin(changed, NULL, &watch) == VSPK_OK && watch);
    vspk_outputs_watch_end(watch);
    vspk_outputs_watch_end(NULL);

    // The virtual device cannot play itself, whether it exists or not.
    vspk_router_config_init(&config);
    config.output_uid = VIRTUAL_SPEAKERS;
    CHECK(vspk_router_create(&config, &router) == VSPK_OK);
    CHECK(vspk_router_start(router) == VSPK_ERROR_DEVICE_REFUSED);
    vspk_router_destroy(router);

    // Not UTF-8: no device can have it.
    config.output_uid = "\xff\xfe";
    if (vspk_router_create(&config, &router) == VSPK_OK) {
        CHECK(vspk_router_start(router) == VSPK_ERROR_DEVICE_NOT_FOUND);
        vspk_router_destroy(router);
    }
    vspk_router_destroy(NULL);
}

static void test_monitor(void) {
    vspk_system_status status;
    float audio[VSPK_CHANNELS];
    size_t frames = 0;
    uint32_t rate = 0;
    memset(&status, 0, sizeof status);
    status.size = sizeof status;
    CHECK(vspk_monitor_open(NULL) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_monitor_get_status(NULL, &status) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_monitor_read(NULL, audio, 1, &frames, &rate, NULL) == VSPK_ERROR_ARGUMENT);
    vspk_monitor_close(NULL);

    // Only where no broker is installed: this must not touch a real one.
    if (access("/Library/LaunchDaemons/io.github.jederneim.vspk.broker.plist", F_OK) == 0) {
        puts("     (a broker is installed: not tested without one)");
        return;
    }
    vspk_monitor *monitor = NULL;
    CHECK(vspk_monitor_open(&monitor) == VSPK_ERROR_NO_BROKER && !monitor);
    CHECK(vspk_unconfigure() == VSPK_ERROR_NO_BROKER);
}

int main(void) {
    test_strings();
    CHECK(vspk_list_outputs(NULL, NULL) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_list_outputs(check_output, &listed) == VSPK_OK);
    printf("%d outputs\n", listed);
    test_config();
    test_router();
    test_monitor();
    return 0;
}
