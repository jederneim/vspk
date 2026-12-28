// SPDX-License-Identifier: BSL-1.0 AND MIT
//
// Derived from Apple's NullAudio sample, Copyright © 2024 Apple Inc. (LICENSES/NullAudio.txt).
// Reduced to one output stream with a volume and a mute control.

#include "properties.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "io.h"

// The order that the HAL maps the channels of clients to (F-10).
static const struct {
    AudioChannelLabel label;
    const char *name;
} channels[VSPK_CHANNELS] = {
    {kAudioChannelLabel_Left, "Left"},
    {kAudioChannelLabel_Right, "Right"},
    {kAudioChannelLabel_Center, "Center"},
    {kAudioChannelLabel_LFEScreen, "LFE"},
    {kAudioChannelLabel_LeftSurround, "Left Surround"},
    {kAudioChannelLabel_RightSurround, "Right Surround"},
    {kAudioChannelLabel_RearSurroundLeft, "Rear Left"},
    {kAudioChannelLabel_RearSurroundRight, "Rear Right"},
};

// ---- Storing results

typedef struct {
    UInt32 capacity;
    UInt32 *size;
    void *data;  // null: only the size is wanted
} result;

static OSStatus put(const result *r, const void *value, size_t size) {
    *r->size = (UInt32)size;
    if (!r->data) return kAudioHardwareNoError;
    if (r->capacity < size) return kAudioHardwareBadPropertySizeError;
    memcpy(r->data, value, size);
    return kAudioHardwareNoError;
}

static OSStatus put_u32(const result *r, UInt32 value) { return put(r, &value, sizeof value); }
static OSStatus put_f32(const result *r, Float32 value) { return put(r, &value, sizeof value); }

static OSStatus put_string(const result *r, const char *text) {
    CFStringRef string = NULL;
    // Creates it only if it will be handed over.
    if (r->data && r->capacity >= sizeof string) {
        string = CFStringCreateWithCString(NULL, text, kCFStringEncodingUTF8);
        if (!string) return kAudioHardwareUnspecifiedError;
    }
    return put(r, &string, sizeof string);
}

static OSStatus put_url(const result *r, CFURLRef url) {
    const OSStatus status = put(r, &url, sizeof url);
    if (!status && r->data) CFRetain(url);
    return status;
}

// A list may be cut.
static OSStatus put_list(const result *r, const void *items, size_t count, size_t item_size) {
    if (r->data && count > r->capacity / item_size) count = r->capacity / item_size;
    *r->size = (UInt32)(count * item_size);
    if (r->data && count) memcpy(r->data, items, *r->size);
    return kAudioHardwareNoError;
}

static OSStatus put_objects(const result *r, const AudioObjectID *objects, size_t count) {
    return put_list(r, objects, count, sizeof *objects);
}

// Whether an object is of a class or of one derived from it.
static bool is_a(AudioObjectID object, AudioClassID class_id) {
    if (class_id == kAudioObjectClassID) return true;
    switch (object) {
    case VSPK_OBJECT_DEVICE: return class_id == kAudioDeviceClassID;
    case VSPK_OBJECT_STREAM: return class_id == kAudioStreamClassID;
    case VSPK_OBJECT_VOLUME:
        return class_id == kAudioControlClassID || class_id == kAudioLevelControlClassID ||
               class_id == kAudioVolumeControlClassID;
    case VSPK_OBJECT_MUTE:
        return class_id == kAudioControlClassID || class_id == kAudioBooleanControlClassID ||
               class_id == kAudioMuteControlClassID;
    default: return false;
    }
}

// The qualifier may list the classes that are wanted.
static OSStatus put_owned(const result *r, const AudioObjectID *objects, size_t count,
                          UInt32 qualifier_size, const void *qualifier) {
    AudioObjectID wanted[VSPK_OBJECT_MUTE];
    const size_t classes = qualifier ? qualifier_size / sizeof(AudioClassID) : 0;
    size_t found = 0;
    for (size_t i = 0; i < count; i++) {
        bool match = classes == 0;
        for (size_t k = 0; k < classes && !match; k++) {
            AudioClassID class_id;
            memcpy(&class_id, (const char *)qualifier + k * sizeof class_id, sizeof class_id);
            match = is_a(objects[i], class_id);
        }
        if (match) wanted[found++] = objects[i];
    }
    return put_objects(r, wanted, found);
}

// ---- The plug-in

static OSStatus get_plugin(const vspk_device *d, const AudioObjectPropertyAddress *address,
                           UInt32 qualifier_size, const void *qualifier, const result *r) {
    static const AudioObjectID device = VSPK_OBJECT_DEVICE;
    switch (address->mSelector) {
    case kAudioObjectPropertyBaseClass: return put_u32(r, kAudioObjectClassID);
    case kAudioObjectPropertyClass: return put_u32(r, kAudioPlugInClassID);
    case kAudioObjectPropertyOwner: return put_u32(r, kAudioObjectUnknown);
    case kAudioObjectPropertyManufacturer: return put_string(r, "vspk");
    case kAudioObjectPropertyOwnedObjects:
        return put_owned(r, &device, d->present ? 1 : 0, qualifier_size, qualifier);
    case kAudioPlugInPropertyDeviceList: return put_objects(r, &device, d->present ? 1 : 0);
    case kAudioPlugInPropertyTranslateUIDToDevice: {
        UInt32 found = kAudioObjectUnknown;
        if (r->data) {
            CFStringRef uid = NULL;
            if (qualifier_size != sizeof uid || !qualifier)
                return kAudioHardwareBadPropertySizeError;
            memcpy(&uid, qualifier, sizeof uid);
            if (d->present && uid && CFEqual(uid, CFSTR(VSPK_DEVICE_UID))) found = device;
        }
        return put_u32(r, found);
    }
    case kAudioPlugInPropertyResourceBundle: return put_string(r, "");  // the driver's own
    default: return kAudioHardwareUnknownPropertyError;
    }
}

// ---- The device

static OSStatus get_layout(const result *r) {
    struct {
        AudioChannelLayout layout;
        AudioChannelDescription more[VSPK_CHANNELS - 1];
    } all;
    memset(&all, 0, sizeof all);
    all.layout.mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
    all.layout.mNumberChannelDescriptions = VSPK_CHANNELS;
    for (UInt32 i = 0; i < VSPK_CHANNELS; i++) {
        const size_t offset = offsetof(AudioChannelLayout, mChannelDescriptions) +
                              i * sizeof(AudioChannelDescription);
        AudioChannelDescription description = {.mChannelLabel = channels[i].label};
        memcpy((char *)&all + offset, &description, sizeof description);
    }
    return put(r, &all, offsetof(AudioChannelLayout, mChannelDescriptions) +
                            VSPK_CHANNELS * sizeof(AudioChannelDescription));
}

static OSStatus get_device(const vspk_device *d, const AudioObjectPropertyAddress *address,
                           UInt32 qualifier_size, const void *qualifier, const result *r) {
    static const AudioObjectID owned[] = {VSPK_OBJECT_STREAM, VSPK_OBJECT_VOLUME,
                                          VSPK_OBJECT_MUTE};
    const bool input = address->mScope == kAudioObjectPropertyScopeInput;
    const bool output = address->mScope == kAudioObjectPropertyScopeOutput;
    switch (address->mSelector) {
    case kAudioObjectPropertyBaseClass: return put_u32(r, kAudioObjectClassID);
    case kAudioObjectPropertyClass: return put_u32(r, kAudioDeviceClassID);
    case kAudioObjectPropertyOwner: return put_u32(r, VSPK_OBJECT_PLUGIN);
    case kAudioObjectPropertyName: return put_string(r, VSPK_DEVICE_NAME);
    case kAudioObjectPropertyManufacturer: return put_string(r, "vspk");
    case kAudioDevicePropertyDeviceUID: return put_string(r, VSPK_DEVICE_UID);
    case kAudioDevicePropertyModelUID: return put_string(r, VSPK_DEVICE_MODEL_UID);
    case kAudioDevicePropertyIcon:
        if (!d->icon) break;
        return put_url(r, d->icon);
    case kAudioObjectPropertyElementName:
        if (input || address->mElement < 1 || address->mElement > VSPK_CHANNELS) break;
        return put_string(r, channels[address->mElement - 1].name);
    case kAudioObjectPropertyOwnedObjects: 
        return put_owned(r, owned, input ? 0 : 3, qualifier_size, qualifier);
    case kAudioDevicePropertyStreams: return put_objects(r, &owned[0], input ? 0 : 1);
    case kAudioObjectPropertyControlList: return put_objects(r, &owned[1], 2);
    case kAudioDevicePropertyRelatedDevices: {
        const AudioObjectID self = VSPK_OBJECT_DEVICE;
        return put_objects(r, &self, 1);
    }
    case kAudioDevicePropertyTransportType: return put_u32(r, kAudioDeviceTransportTypeVirtual);
    case kAudioDevicePropertyClockDomain: return put_u32(r, 0);  // unknown
    case kAudioDevicePropertyDeviceIsAlive: return put_u32(r, 1);
    case kAudioDevicePropertyDeviceIsRunning: return put_u32(r, d->running);
    case kAudioDevicePropertyIsHidden: return put_u32(r, 0);
    case kAudioDevicePropertyZeroTimeStampPeriod: return put_u32(r, VSPK_ZERO_TIME_STAMP_PERIOD);
    case kAudioDevicePropertyNominalSampleRate: {
        const Float64 rate = d->rate;
        return put(r, &rate, sizeof rate);
    }
    case kAudioDevicePropertyAvailableNominalSampleRates: {
        AudioValueRange ranges[VSPK_MAX_RATES];
        for (UInt32 i = 0; i < d->rate_count; i++)
            ranges[i] = (AudioValueRange){d->rates[i], d->rates[i]};
        return put_list(r, ranges, d->rate_count, sizeof *ranges);
    }
    // These belong to one side of the device.
    case kAudioDevicePropertyDeviceCanBeDefaultDevice:
    case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        if (!input && !output) break;
        return put_u32(r, output);
    case kAudioDevicePropertyLatency:
        if (!input && !output) break;
        return put_u32(r, output ? d->latency_frames : 0);
    case kAudioDevicePropertySafetyOffset:
        if (!input && !output) break;
        return put_u32(r, 0);
    case kAudioDevicePropertyPreferredChannelsForStereo: {
        const UInt32 stereo[2] = {1, 2};
        if (!output) break;
        return put(r, stereo, sizeof stereo);
    }
    case kAudioDevicePropertyPreferredChannelLayout:
        if (!output) break;
        return get_layout(r);
    default: break;
    }
    return kAudioHardwareUnknownPropertyError;
}

// ---- The stream

static AudioStreamBasicDescription format_at(uint32_t rate) {
    const UInt32 frame = VSPK_CHANNELS * (UInt32)sizeof(float);
    return (AudioStreamBasicDescription){
        .mSampleRate = rate,
        .mFormatID = kAudioFormatLinearPCM,
        .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
        .mBytesPerPacket = frame,
        .mFramesPerPacket = 1,
        .mBytesPerFrame = frame,
        .mChannelsPerFrame = VSPK_CHANNELS,
        .mBitsPerChannel = 8 * sizeof(float),
    };
}

static OSStatus get_stream(const vspk_device *d, const AudioObjectPropertyAddress *address,
                           const result *r) {
    switch (address->mSelector) {
    case kAudioObjectPropertyBaseClass: return put_u32(r, kAudioObjectClassID);
    case kAudioObjectPropertyClass: return put_u32(r, kAudioStreamClassID);
    case kAudioObjectPropertyOwner: return put_u32(r, VSPK_OBJECT_DEVICE);
    case kAudioObjectPropertyOwnedObjects: return put_objects(r, NULL, 0);
    case kAudioStreamPropertyIsActive: return put_u32(r, d->stream_active);
    case kAudioStreamPropertyDirection: return put_u32(r, 0);  // output
    case kAudioStreamPropertyTerminalType: return put_u32(r, kAudioStreamTerminalTypeSpeaker);
    case kAudioStreamPropertyStartingChannel: return put_u32(r, 1);
    case kAudioStreamPropertyLatency: return put_u32(r, 0);  // the device reports it
    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyPhysicalFormat: {
        const AudioStreamBasicDescription format = format_at(d->rate);
        return put(r, &format, sizeof format);
    }
    case kAudioStreamPropertyAvailableVirtualFormats:
    case kAudioStreamPropertyAvailablePhysicalFormats: {
        AudioStreamRangedDescription formats[VSPK_MAX_RATES];
        for (UInt32 i = 0; i < d->rate_count; i++)
            formats[i] = (AudioStreamRangedDescription){
                format_at(d->rates[i]), {d->rates[i], d->rates[i]}};
        return put_list(r, formats, d->rate_count, sizeof *formats);
    }
    default: return kAudioHardwareUnknownPropertyError;
    }
}

// ---- The controls

static OSStatus get_control(const vspk_device *d, AudioObjectID object,
                            const AudioObjectPropertyAddress *address, const result *r) {
    const bool volume = object == VSPK_OBJECT_VOLUME;
    switch (address->mSelector) {
    case kAudioObjectPropertyBaseClass:
        return put_u32(r, volume ? kAudioLevelControlClassID : kAudioBooleanControlClassID);
    case kAudioObjectPropertyClass:
        return put_u32(r, volume ? kAudioVolumeControlClassID : kAudioMuteControlClassID);
    case kAudioObjectPropertyOwner: return put_u32(r, VSPK_OBJECT_DEVICE);
    case kAudioObjectPropertyOwnedObjects: return put_objects(r, NULL, 0);
    case kAudioControlPropertyScope: return put_u32(r, kAudioObjectPropertyScopeOutput);
    case kAudioControlPropertyElement: return put_u32(r, kAudioObjectPropertyElementMain);
    case kAudioBooleanControlPropertyValue:
        if (volume) break;
        return put_u32(r, d->muted);
    case kAudioLevelControlPropertyScalarValue:
        if (!volume) break;
        return put_f32(r, d->volume);
    case kAudioLevelControlPropertyDecibelValue:
        if (!volume) break;
        return put_f32(r, vspk_volume_to_db(d->volume));
    case kAudioLevelControlPropertyDecibelRange: {
        const AudioValueRange range = {VSPK_VOLUME_MIN_DB, VSPK_VOLUME_MAX_DB};
        if (!volume) break;
        return put(r, &range, sizeof range);
    }
    case kAudioLevelControlPropertyConvertScalarToDecibels:
    case kAudioLevelControlPropertyConvertDecibelsToScalar: {
        // The value to convert comes in the place of the result.
        Float32 value = 0;
        if (!volume) break;
        if (r->data && r->capacity >= sizeof value) memcpy(&value, r->data, sizeof value);
        return put_f32(r, address->mSelector == kAudioLevelControlPropertyConvertScalarToDecibels
                              ? vspk_volume_to_db(value)
                              : vspk_volume_from_db(value));
    }
    default: break;
    }
    return kAudioHardwareUnknownPropertyError;
}

OSStatus vspk_property_get(const vspk_device *d, AudioObjectID object,
                           const AudioObjectPropertyAddress *address, UInt32 qualifier_size,
                           const void *qualifier, UInt32 capacity, UInt32 *size, void *data) {
    if (!address || !size) return kAudioHardwareIllegalOperationError;
    const result r = {.capacity = capacity, .size = size, .data = data};
    switch (object) {
    case VSPK_OBJECT_PLUGIN: return get_plugin(d, address, qualifier_size, qualifier, &r);
    case VSPK_OBJECT_DEVICE: return get_device(d, address, qualifier_size, qualifier, &r);
    case VSPK_OBJECT_STREAM: return get_stream(d, address, &r);
    case VSPK_OBJECT_VOLUME:
    case VSPK_OBJECT_MUTE: return get_control(d, object, address, &r);
    default: return kAudioHardwareBadObjectError;
    }
}

// ---- Setting

bool vspk_property_settable(AudioObjectID object, const AudioObjectPropertyAddress *address) {
    switch (object) {
    case VSPK_OBJECT_DEVICE: return address->mSelector == kAudioDevicePropertyNominalSampleRate;
    case VSPK_OBJECT_STREAM:
        return address->mSelector == kAudioStreamPropertyIsActive ||
               address->mSelector == kAudioStreamPropertyVirtualFormat ||
               address->mSelector == kAudioStreamPropertyPhysicalFormat;
    case VSPK_OBJECT_VOLUME:
        return address->mSelector == kAudioLevelControlPropertyScalarValue ||
               address->mSelector == kAudioLevelControlPropertyDecibelValue;
    case VSPK_OBJECT_MUTE: return address->mSelector == kAudioBooleanControlPropertyValue;
    default: return false;
    }
}

static OSStatus set_rate(const vspk_device *d, Float64 rate, OSStatus refusal,
                         vspk_change *change) {
    if (!vspk_device_offers(d, rate)) return refusal;
    change->kind = VSPK_SET_RATE;
    change->rate = (uint32_t)rate;
    return kAudioHardwareNoError;
}

static OSStatus set_format(const vspk_device *d, const AudioStreamBasicDescription *wanted,
                           vspk_change *change) {
    const AudioStreamBasicDescription ours = format_at(d->rate);
    if (wanted->mFormatID != ours.mFormatID || wanted->mFormatFlags != ours.mFormatFlags ||
        wanted->mBytesPerPacket != ours.mBytesPerPacket ||
        wanted->mFramesPerPacket != ours.mFramesPerPacket ||
        wanted->mBytesPerFrame != ours.mBytesPerFrame ||
        wanted->mChannelsPerFrame != ours.mChannelsPerFrame ||
        wanted->mBitsPerChannel != ours.mBitsPerChannel)
        return kAudioDeviceUnsupportedFormatError;
    return set_rate(d, wanted->mSampleRate, kAudioDeviceUnsupportedFormatError, change);
}

OSStatus vspk_property_set(const vspk_device *d, AudioObjectID object,
                           const AudioObjectPropertyAddress *address, UInt32 size,
                           const void *data, vspk_change *change) {
    UInt32 expected = 0;
    if (!address || !data) return kAudioHardwareIllegalOperationError;
    memset(change, 0, sizeof *change);
    const OSStatus status = vspk_property_get(d, object, address, 0, NULL, 0, &expected, NULL);
    if (status) return status;
    if (!vspk_property_settable(object, address)) return kAudioHardwareUnsupportedOperationError;
    if (size != expected) return kAudioHardwareBadPropertySizeError;

    UInt32 number;
    Float32 level;
    Float64 rate;
    AudioStreamBasicDescription format;
    switch (address->mSelector) {
    case kAudioDevicePropertyNominalSampleRate:
        memcpy(&rate, data, sizeof rate);
        return set_rate(d, rate, kAudioHardwareIllegalOperationError, change);
    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyPhysicalFormat:
        memcpy(&format, data, sizeof format);
        return set_format(d, &format, change);
    case kAudioLevelControlPropertyScalarValue:
    case kAudioLevelControlPropertyDecibelValue:
        memcpy(&level, data, sizeof level);
        if (isnan(level)) return kAudioHardwareIllegalOperationError;
        change->kind = VSPK_SET_VOLUME;
        change->volume = address->mSelector == kAudioLevelControlPropertyScalarValue
                             ? fminf(fmaxf(level, 0), 1)
                             : vspk_volume_from_db(level);
        return kAudioHardwareNoError;
    case kAudioBooleanControlPropertyValue:
    case kAudioStreamPropertyIsActive:
        memcpy(&number, data, sizeof number);
        change->kind = object == VSPK_OBJECT_MUTE ? VSPK_SET_MUTE : VSPK_SET_STREAM_ACTIVE;
        change->on = number != 0;
        return kAudioHardwareNoError;
    default: return kAudioHardwareUnsupportedOperationError;
    }
}
