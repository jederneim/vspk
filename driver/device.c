// SPDX-License-Identifier: BSL-1.0
#include "device.h"

#include <math.h>
#include <string.h>

void vspk_device_init(vspk_device *d) {
    memset(d, 0, sizeof *d);
    d->rate = d->rates[0] = 48000;
    d->rate_count = 1;
    d->stream_active = true;
    d->volume = 1;
}

bool vspk_device_offers(const vspk_device *d, double rate) {
    for (uint32_t i = 0; i < d->rate_count; i++)
        if ((double)d->rates[i] == rate) return true;
    return false;
}

// ---- Volume

// The comparisons are written so that NaN counts as the minimum.
static float within(float value, float low, float high) {
    return !(value > low) ? low : value > high ? high : value;
}

float vspk_volume_to_db(float volume) {
    if (!(volume > 0)) return VSPK_VOLUME_MIN_DB;
    return within(60 * log10f(volume), VSPK_VOLUME_MIN_DB, VSPK_VOLUME_MAX_DB);
}

float vspk_volume_from_db(float db) {
    db = within(db, VSPK_VOLUME_MIN_DB, VSPK_VOLUME_MAX_DB);
    return db <= VSPK_VOLUME_MIN_DB ? 0 : powf(10, db / 60);
}

float vspk_volume_to_gain(float volume) {
    volume = within(volume, 0, 1);
    return vspk_volume_to_db(volume) <= VSPK_VOLUME_MIN_DB ? 0 : volume * volume * volume;
}

// ---- Following the configuration

void vspk_follow_update(vspk_follow *f, const vspk_follow_input *input) {
    if (!input->config) return;
    vspk_config config = *input->config;
    // After a broker restart the output is still the same; the router will publish its latency.
    if (input->saved && f->known && config.output_rate == f->seen.output_rate)
        config.latency_frames = f->seen.latency_frames;
    const bool changed = !f->known || memcmp(&config, &f->seen, sizeof config) != 0;
    f->known = true;
    f->seen = config;
    if (changed || input->router) f->wanted = config;
}

vspk_rate_action vspk_follow_client_rate(vspk_follow *f, const vspk_device *d, uint32_t rate,
                                         bool router) {
    if (router) return VSPK_RATE_ASK_ROUTER;
    // The device may still offer rates that it is about to lose.
    bool offered = false;
    for (uint32_t i = 0; i < f->wanted.rate_count; i++)
        offered = offered || f->wanted.rates[i] == rate;
    if (!offered) return VSPK_RATE_REFUSE;
    if (rate == f->wanted.output_rate && rate == d->rate) return VSPK_RATE_NOTHING;
    f->wanted.output_rate = rate;
    return VSPK_RATE_CHANGE_DEVICE;
}

bool vspk_device_differs(const vspk_device *d, const vspk_config *wanted) {
    return d->rate != wanted->output_rate || d->latency_frames != wanted->latency_frames ||
           d->rate_count != wanted->rate_count ||
           memcmp(d->rates, wanted->rates, sizeof d->rates) != 0;
}

bool vspk_device_apply(vspk_device *d, const vspk_config *wanted) {
    const bool new_rate = d->rate != wanted->output_rate;
    d->rate = wanted->output_rate;
    d->rate_count = wanted->rate_count;
    memcpy(d->rates, wanted->rates, sizeof d->rates);
    d->latency_frames = wanted->latency_frames;
    return new_rate;
}
