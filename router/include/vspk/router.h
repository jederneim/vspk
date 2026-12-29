// SPDX-License-Identifier: BSL-1.0
//
// C API of the router library (docs/SPEC.md 5): plays what apps send to Virtual Speakers on a
// physical output. Usable from C, C++ and, through the module VspkRouter, Swift.
//
// - Any thread may call any function, one at a time per handle for start, stop and destroy. Calls
//   may block for some seconds while the audio system or the broker answers.
// - In VSPK_MODE_APPS the program must run its main run loop: without it the library does not learn
//   that an app has started or ended.
// - Callbacks come on a queue of the library's own, one after the other, unless it says otherwise.
//   They may call every function of the router but vspk_router_destroy.
// - Structs that may grow begin with their size. Set it, or use the _init function.
// - The library tells the audio system to deliver its notifications on a thread of its own instead
//   of the main run loop (kAudioHardwarePropertyRunLoop), and that sleep is allowed while audio
//   runs. Both hold for the whole process.

#ifndef VSPK_ROUTER_H
#define VSPK_ROUTER_H

#include "vspk/types.h"

#ifdef __cplusplus
extern "C" {
#endif

const char *vspk_result_string(vspk_result result);

// ---- Outputs

// The output and what it points to are only valid during the call, which comes on the caller's
// thread.
typedef void (*vspk_output_callback)(void *context, const vspk_output *output);

// Lists the outputs that a router can use.
vspk_result vspk_list_outputs(vspk_output_callback callback, void *context);

typedef struct vspk_outputs_watch vspk_outputs_watch;

// From now on `changed` is called when a device may have come or gone, one call at a time, on a queue of
// the library's own. It must not call vspk_outputs_watch_end.
vspk_result vspk_outputs_watch_begin(void (*changed)(void *context), void *context,
                                     vspk_outputs_watch **out);
// When this returns there will be no more calls. Null is allowed.
void vspk_outputs_watch_end(vspk_outputs_watch *watch);

// ---- Router

typedef struct vspk_router vspk_router;

typedef enum {
    VSPK_ROUTER_EVENT_STATUS = 0,        // once a second while the router runs
    VSPK_ROUTER_EVENT_STATE = 1,         // state or attached has changed
    VSPK_ROUTER_EVENT_SOUND_STARTED = 2, // noticed up to a second later
    VSPK_ROUTER_EVENT_SOUND_REPLACED = 3, // the running sound had to be placed again
    VSPK_ROUTER_EVENT_RESTARTED = 4,     // the output was built anew; the message says why
    VSPK_ROUTER_EVENT_ERROR = 5
} vspk_event_type;

typedef struct {
    vspk_event_type type;
    const char *message;        // in English, for logs; never null
    const vspk_status *status;  // at that moment
} vspk_event;

typedef void (*vspk_event_callback)(void *context, const vspk_event *event);

// The final two channels, interleaved, as played: with volume, also while nothing sounds.
typedef void (*vspk_audio_callback)(void *context, const float *stereo, size_t frames,
                                    uint32_t sample_rate);

typedef struct {
    size_t size;
    const char *output_uid;
    vspk_mode mode;
    uint32_t margin_frames;      // part of the latency (SPEC 5.2)
    float gain;                  // of the built-in downmix, 0 to 16
    const char *offsets_path;    // file for the clock offsets; null = the default (SPEC 2.1)
    vspk_event_callback on_event;  // may be null
    vspk_audio_callback on_audio;  // may be null
    void *context;               // for both callbacks
    double hold_seconds;         // the output goes on for so long after the last sound; 0 to
                                 // VSPK_MAX_HOLD_SECONDS, default 10. Never less than a sound needs
                                 // to end. Not used in VSPK_MODE_ALWAYS.
    const char *const *bundle_ids;  // for VSPK_MODE_APPS, else ignored
    size_t bundle_id_count;
    uint32_t buffer_frames;      // of the output's IO in this process, as far as the output allows it;
                                 // part of the latency twice. 0, the default, leaves it as it is.
    bool wait;                   // vspk_router_start succeeds while the output does not exist
                                 // (VSPK_STATE_MISSING) and while another router is attached
                                 // (VSPK_STATE_BUSY), and the router goes on when that ends
    vspk_buffer buffer;          // a step, instead of buffer_frames; VSPK_BUFFER_FRAMES, the default, for that
} vspk_router_config;

#define VSPK_MAX_HOLD_SECONDS 86400

// Sets the size and the defaults. The output's UID remains to be set.
void vspk_router_config_init(vspk_router_config *config);

// Copies the configuration.
vspk_result vspk_router_create(const vspk_router_config *config, vspk_router **out);

// Attaches to the broker, starts the output, if the mode needs it now, and makes Virtual Speakers
// appear with the output's rates. If this fails the router is stopped. After that it goes on by
// itself, whatever happens to the broker or to the output.
vspk_result vspk_router_start(vspk_router *router);

// Virtual Speakers stays configured and drops its audio. When this returns, everything played has
// been handed to on_audio, except in a call from a callback.
void vspk_router_stop(vspk_router *router);

// Stops. When this returns there will be no more callbacks. Not for use in a callback. Null is
// allowed.
void vspk_router_destroy(vspk_router *router);

// Takes effect at once; a running sound is interrupted. If it fails the router plays on the old one,
// or tries to.
vspk_result vspk_router_set_output(vspk_router *router, const char *output_uid);

// At any time. Does not interrupt a running sound: an output that is no longer needed goes on for the
// hold time. The bundle identifiers, such as "com.apple.Music", are copied and replace the earlier
// ones; they are ignored in the other modes. An empty list is allowed.
vspk_result vspk_router_set_mode(vspk_router *router, vspk_mode mode,
                                 const char *const *bundle_ids, size_t bundle_id_count);

// At any time, also for a hold time that is running.
vspk_result vspk_router_set_hold(vspk_router *router, double seconds);

// Renders the 8 channels of the ring (L R C LFE Ls Rs Rls Rrs) to 2. Copied; the context must
// remain until the router is destroyed or vspk_router_set_processor has replaced it.
typedef struct {
    size_t size;
    void *context;
    // prepare and latency_frames come on a queue of their own and must not call the router's
    // functions.
    // prepare: before the first process(), and again before an output or a rate is used after another. Never
    // while process() runs. May take long: until it returns the output plays silence. Forgets earlier
    // input. May be null.
    void (*prepare)(void *context, double sample_rate, uint32_t max_frames);
    // How many frames the output lags behind the input; constant after prepare. Null = 0.
    uint32_t (*latency_frames)(void *context);
    // On the realtime thread: must not lock, allocate, or call the system, Objective-C or Swift.
    // in: frames x 8, out: frames x 2, interleaved. The input can hold any value, also NaN.
    void (*process)(void *context, const float *in, float *out, uint32_t frames);
} vspk_processor;

// At any time. Null = the built-in downmix. A running sound fades over within 20 ms, in which both
// processors run; if the latency differs, the output is built anew instead, which interrupts the sound.
// Waits until the new one is in use or will be with the next output. When this returns, nothing uses
// the old one any more.
vspk_result vspk_router_set_processor(vspk_router *router, const vspk_processor *processor);

// The levels since the last call, 0 while nothing is played. Never waits. levels->size must be set. One
// thread at a time.
vspk_result vspk_router_get_levels(vspk_router *router, vspk_levels *levels);

// status->size must be set.
vspk_result vspk_router_get_status(vspk_router *router, vspk_status *status);

// Hides Virtual Speakers until a router configures it again. VSPK_ERROR_BUSY while one runs.
vspk_result vspk_unconfigure(void);

// ---- Monitor: looks at the shared memory without changing anything, also while a router runs.
// One thread at a time.

typedef struct vspk_monitor vspk_monitor;

#define VSPK_API_MAX_RATES 16

typedef struct {
    size_t size;
    bool configured;                     // whether Virtual Speakers exists
    uint32_t rates[VSPK_API_MAX_RATES];  // that it offers
    uint32_t rate_count;
    uint32_t sample_rate;                // of the configured output
    uint32_t reported_latency_frames;
    uint32_t protocol_version;
    int32_t driver_pid;                  // 0 = not attached
    int32_t router_pid;
    uint32_t monitors;

    // Of the driver; 0 without one.
    bool io_running;
    float volume_gain;                   // linear
    bool muted;
    double virtual_rate;                 // nominal rate of the last sound
    double clock_ppm;                    // offset of the virtual device's clock from it

    // Of the router; 0 without one. The lost frames include the missed ones.
    vspk_mode mode;
    vspk_state state;
    uint32_t target_latency_frames;
    float latency_frames;
    uint64_t late_frames;
    uint64_t lost_frames;
    uint64_t skipped_frames;
    uint64_t clipped_samples;
    uint64_t output_restarts;
} vspk_system_status;

vspk_result vspk_monitor_open(vspk_monitor **out);
void vspk_monitor_close(vspk_monitor *monitor);  // null is allowed

// status->size must be set. VSPK_ERROR_NO_BROKER if the broker has gone; open a new monitor then.
vspk_result vspk_monitor_get_status(vspk_monitor *monitor, vspk_system_status *status);

// Copies the frames that apps have played since the last call, or since the monitor was opened, as
// far as the ring still holds them (0.17 to 0.68 s and more). Does not wait: *frames is 0 if there
// are none. 8 interleaved channels each. All frames of a call have the same rate. *lost_frames
// counts frames that came too late to be read; may be null.
vspk_result vspk_monitor_read(vspk_monitor *monitor, float *audio, size_t max_frames,
                              size_t *frames, uint32_t *sample_rate, uint64_t *lost_frames);

#ifdef __cplusplus
}
#endif

#endif  // VSPK_ROUTER_H
