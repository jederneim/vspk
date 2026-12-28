// SPDX-License-Identifier: BSL-1.0
//
// What the virtual device looks like, and the decisions about it (docs/SPEC.md 4). Pure functions
// without locks: driver.c calls them with the state lock held.

#ifndef VSPK_DRIVER_DEVICE_H
#define VSPK_DRIVER_DEVICE_H

#include <CoreFoundation/CoreFoundation.h>
#include <stdbool.h>
#include <stdint.h>

#include "vspk/protocol.h"

#define VSPK_VOLUME_MIN_DB (-96.0f)
#define VSPK_VOLUME_MAX_DB 0.0f

typedef struct {
    bool present;  // in the plug-in's device list
    uint32_t rate;
    uint32_t rates[VSPK_MAX_RATES];
    uint32_t rate_count;
    uint32_t latency_frames;
    bool running;
    bool stream_active;
    float volume;  // position of the volume control, 0 to 1
    bool muted;
    CFURLRef icon;  // null: none. Stays valid; copies of the struct do not retain it
} vspk_device;

// Hidden, 48 kHz, full volume.
void vspk_device_init(vspk_device *d);
bool vspk_device_offers(const vspk_device *d, double rate);

// ---- Volume
//
// The control's position p stands for 60 log10(p) dB, that is, a gain of p^3: half way is -18 dB.
// Positions below -96 dB count as -96 dB, and there the gain is 0.

float vspk_volume_to_db(float volume);
float vspk_volume_from_db(float db);
float vspk_volume_to_gain(float volume);

// ---- Following the configuration

typedef struct {
    bool known;          // whether there has been a configuration yet
    vspk_config seen;    // the last one in the shared memory
    vspk_config wanted;  // what the device should be like
} vspk_follow;

typedef struct {
    const vspk_config *config;  // null if there is no usable one now
    bool saved;                 // it is the broker's saved one, which has no latency
    bool router;                // a router is attached
} vspk_follow_input;

// Looks at the shared memory again. While a router is attached the configuration decides. Without
// one it decides only when it changes, so that a rate a client has set stays.
void vspk_follow_update(vspk_follow *f, const vspk_follow_input *input);

typedef enum {
    VSPK_RATE_NOTHING,       // there is no router and the device has the rate already
    VSPK_RATE_ASK_ROUTER,    // pass the request on, also for the current rate: it may be changing
    VSPK_RATE_CHANGE_DEVICE, // nobody else decides: f->wanted has changed
    VSPK_RATE_REFUSE         // the configuration no longer has it
} vspk_rate_action;

// A client has set a rate that the device offers.
vspk_rate_action vspk_follow_client_rate(vspk_follow *f, const vspk_device *d, uint32_t rate,
                                         bool router);

// Whether a device that is present has to change. The HAL must allow it first, since it affects IO.
bool vspk_device_differs(const vspk_device *d, const vspk_config *wanted);

// Takes over everything but the presence. Returns whether the nominal rate has changed.
bool vspk_device_apply(vspk_device *d, const vspk_config *wanted);

#endif
