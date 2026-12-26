// SPDX-License-Identifier: BSL-1.0 AND MIT
//
// The driver's objects and their properties. Derived from Apple's NullAudio sample,
// Copyright © 2024 Apple Inc. (LICENSES/NullAudio.txt).
//
// Pure functions on a copy of the device's state: no locks, and no calls into the HAL.

#ifndef VSPK_DRIVER_PROPERTIES_H
#define VSPK_DRIVER_PROPERTIES_H

#include <CoreAudio/AudioServerPlugIn.h>

#include "device.h"

#define VSPK_DEVICE_NAME      "Virtual Speakers"
#define VSPK_DEVICE_UID       "io.github.jederneim.vspk.driver.speakers"
#define VSPK_DEVICE_MODEL_UID "io.github.jederneim.vspk.driver.model.speakers"

enum {
    VSPK_OBJECT_PLUGIN = kAudioObjectPlugInObject,
    VSPK_OBJECT_DEVICE = 2,
    VSPK_OBJECT_STREAM = 3,
    VSPK_OBJECT_VOLUME = 4,
    VSPK_OBJECT_MUTE = 5
};

// Reads a property. With a null `data` it only stores the size. Properties that hold a list are
// cut to the capacity; the caller owns the CF objects it gets. The result is
// kAudioHardwareUnknownPropertyError if the object has no such property.
OSStatus vspk_property_get(const vspk_device *d, AudioObjectID object,
                           const AudioObjectPropertyAddress *address, UInt32 qualifier_size,
                           const void *qualifier, UInt32 capacity, UInt32 *size, void *data);

bool vspk_property_settable(AudioObjectID object, const AudioObjectPropertyAddress *address);

typedef enum {
    VSPK_SET_NOTHING,
    VSPK_SET_RATE,
    VSPK_SET_VOLUME,
    VSPK_SET_MUTE,
    VSPK_SET_STREAM_ACTIVE
} vspk_change_kind;

typedef struct {
    vspk_change_kind kind;
    uint32_t rate;
    float volume;
    bool on;
} vspk_change;

// Checks the value a client wants to set and says what it means. Changes nothing.
OSStatus vspk_property_set(const vspk_device *d, AudioObjectID object,
                           const AudioObjectPropertyAddress *address, UInt32 size,
                           const void *data, vspk_change *change);

#endif
