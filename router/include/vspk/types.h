// SPDX-License-Identifier: BSL-1.0
//
// What the router library (vspk/router.h) and the client of the daemon (vspk/control.h) have in common.

#ifndef VSPK_TYPES_H
#define VSPK_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    VSPK_OK = 0,
    VSPK_ERROR_ARGUMENT,          // a null pointer, a wrong size or a value out of range
    VSPK_ERROR_STATE,             // not possible while the router runs
    VSPK_ERROR_UNSUPPORTED,       // not implemented
    VSPK_ERROR_DEVICE_NOT_FOUND,  // there is no such output now
    VSPK_ERROR_DEVICE_REFUSED,    // Virtual Speakers or an aggregate containing it, or an output
                                  // without a rate or whose latency does not fit the ring
    VSPK_ERROR_OUTPUT,            // the output cannot be opened or started
    VSPK_ERROR_NO_BROKER,         // the broker is not installed or does not answer
    VSPK_ERROR_REFUSED,           // the broker refuses this program
    VSPK_ERROR_BUSY,              // another router runs

    // Only from vspk/control.h
    VSPK_ERROR_NO_DAEMON,         // the daemon is not there or does not answer
    VSPK_ERROR_VERSION,           // the daemon speaks another version of the protocol
    VSPK_ERROR_SAVE               // the settings cannot be saved, so nothing was changed
} vspk_result;

// When the output runs (SPEC 5.6).
typedef enum {
    VSPK_MODE_ALWAYS = 0,     // while the router runs
    VSPK_MODE_ON_DEMAND = 1,  // while an app plays to Virtual Speakers, and for the hold time after it.
                              // The beginning of a sound that starts the output is cut off.
                              // The default.
    VSPK_MODE_APPS = 2        // as always while one of the listed apps runs, else as on demand
} vspk_mode;

// How the IO buffer of the output is chosen (SPEC 5.1). It counts twice in the latency.
typedef enum {
    VSPK_BUFFER_FRAMES = 0,       // a number of frames, the same at every rate
    // Steps of about the same time at every rate, 5, 10 and 20 ms; the number of frames follows the rate.
    VSPK_BUFFER_LOW_LATENCY = 1,  // may miss frames on a busy Mac
    VSPK_BUFFER_STANDARD = 2,     // the default of the daemon
    VSPK_BUFFER_STABLE = 3
} vspk_buffer;
#define VSPK_BUFFER_STEPS 3       // VSPK_BUFFER_LOW_LATENCY is the first

typedef struct {
    const char *uid;
    const char *name;
    uint32_t rate;            // nominal, Hz
    const uint32_t *rates;    // that the output offers
    size_t rate_count;
    bool has_input;           // starting it may ask for microphone access (SPEC 5.8)
} vspk_output;

typedef enum {
    VSPK_STATE_STOPPED = 0,   // the output is stopped
    VSPK_STATE_STARTING = 1,  // started, but it does not play yet or not any more
    VSPK_STATE_RUNNING = 2,
    VSPK_STATE_MISSING = 3,   // there is no such output; plays again when it returns
    VSPK_STATE_IDLE = 4,      // off, because the mode does not need it now
    VSPK_STATE_BUSY = 5       // another router has the place; goes on when it leaves. Only with
                              // vspk_router_config.wait
} vspk_state;

typedef enum {
    VSPK_OFFSET_NONE = 0,     // nothing known yet, taken as 0
    VSPK_OFFSET_SAVED = 1,    // from an earlier run
    VSPK_OFFSET_MEASURED = 2
} vspk_offset_source;

// Frames are at sample_rate. Counters only grow and begin at 0 with vspk_router_create.
typedef struct {
    size_t size;
    vspk_state state;
    vspk_mode mode;
    bool attached;                     // to the broker
    bool playing;                      // the virtual device runs IO, and the output plays it
    double seconds;                    // since vspk_router_start
    uint32_t sample_rate;              // Hz
    uint32_t buffer_frames;            // of the output's IO
    uint32_t target_latency_frames;    // from the virtual device's time to the output's
    uint32_t reported_latency_frames;  // the target and the latency of processor and output
    double latency_frames;             // mean over the last second; NaN if not measured
    double offset_ppm;                 // of the output's clock from its nominal rate
    double correction_ppm;             // added to it to pull the latency to the target
    vspk_offset_source offset_source;
    uint64_t callbacks;                // render callbacks
    uint64_t start_number;             // identifies the last sound, 0 before the first
    uint64_t placements;               // how often a sound was placed, again ones included
    int64_t spare_frames;              // at the start of the last sound; negative = came too late
    uint64_t late_frames;              // SPEC 3.5
    uint64_t lost_frames;
    uint64_t missed_frames;
    uint64_t skipped_frames;
    uint64_t clipped_samples;
    uint64_t output_restarts;          // how often the output was built anew, for any reason
    uint64_t recording_lost_frames;    // not handed to on_audio, because it was too slow
    int64_t least_ahead_frames;        // in the last sound: the fewest frames that were written
                                       // beyond those a callback needed; INT64_MAX = none read yet
    // The reported latency with each step of the buffer, with this output at sample_rate: what it is or would be.
    // From VSPK_BUFFER_LOW_LATENCY on; 0 = not known, as while the output is missing.
    uint32_t step_latency_frames[VSPK_BUFFER_STEPS];
} vspk_status;

// The highest absolute sample of each channel, 1 = full scale.
typedef struct {
    size_t size;
    float input[8];   // of the ring: L R C LFE Ls Rs Rls Rrs, before the volume; can exceed 1
    float output[2];  // as played, with volume
} vspk_levels;

#endif  // VSPK_TYPES_H
