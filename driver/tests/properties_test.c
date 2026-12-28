// SPDX-License-Identifier: BSL-1.0
//
// Tests of the objects and properties that the HAL sees. What must be there follows from the
// comments in AudioServerPlugIn.h and AudioHardwareBase.h and from docs/SPEC.md 2.1 and 4.

#include <math.h>

#include "check.h"
#include "io.h"
#include "properties.h"

enum { ANY = 0, LIST = 1, STRING = 2 };

#define GLOBAL kAudioObjectPropertyScopeGlobal
#define OUTPUT kAudioObjectPropertyScopeOutput
#define INPUT  kAudioObjectPropertyScopeInput

#define FILL 0xA5

static const UInt32 layout_size = (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) +
                                           VSPK_CHANNELS * sizeof(AudioChannelDescription));

// The largest property is a list of 16 formats.
typedef union {
    uint8_t bytes[2048];
    UInt32 u32;
    Float32 f32;
    Float64 f64;
    AudioObjectID ids[16];
    AudioValueRange ranges[VSPK_MAX_RATES];
    AudioStreamBasicDescription format;
    AudioStreamRangedDescription formats[VSPK_MAX_RATES];
    AudioChannelLayout layout;
    CFStringRef string;
} value;

static const vspk_device *device;
static vspk_device example;

static void make_example(void) {
    vspk_config c;
    memset(&c, 0, sizeof c);
    c.configured = 1;
    c.rate_count = 3;
    c.rates[0] = 44100;
    c.rates[1] = 48000;
    c.rates[2] = 192000;
    c.output_rate = 48000;
    c.latency_frames = 777;
    vspk_device_init(&example);
    vspk_device_apply(&example, &c);
    example.present = true;
    example.stream_active = true;
    example.volume = 0.5f;
    static CFURLRef icon;
    if (!icon)
        icon = CFURLCreateWithFileSystemPath(NULL, CFSTR("/icon.icns"), kCFURLPOSIXPathStyle, false);
    example.icon = icon;
    device = &example;
}

static AudioObjectPropertyAddress address_of(AudioObjectPropertySelector selector,
                                             AudioObjectPropertyScope scope,
                                             AudioObjectPropertyElement element) {
    AudioObjectPropertyAddress a;
    a.mSelector = selector;
    a.mScope = scope;
    a.mElement = element;
    return a;
}

// The qualifier is the device's UID, which only the translations look at.
static OSStatus get_at(AudioObjectID object, const AudioObjectPropertyAddress *a, UInt32 capacity,
                       UInt32 *size, void *data) {
    const bool translates = a->mSelector == kAudioPlugInPropertyTranslateUIDToDevice ||
                            a->mSelector == kAudioPlugInPropertyTranslateUIDToBox ||
                            a->mSelector == kAudioPlugInPropertyTranslateUIDToClockDevice;
    CFStringRef uid = CFSTR(VSPK_DEVICE_UID);
    return vspk_property_get(device, object, a, translates ? sizeof uid : 0,
                             translates ? &uid : NULL, capacity, size, data);
}

static OSStatus get(AudioObjectID object, AudioObjectPropertySelector selector,
                    AudioObjectPropertyScope scope, UInt32 capacity, UInt32 *size, void *data) {
    const AudioObjectPropertyAddress a =
        address_of(selector, scope, kAudioObjectPropertyElementMain);
    return get_at(object, &a, capacity, size, data);
}

static UInt32 get_u32(AudioObjectID object, AudioObjectPropertySelector selector,
                      AudioObjectPropertyScope scope) {
    UInt32 v = 0, size = 0;
    CHECK(get(object, selector, scope, sizeof v, &size, &v) == 0);
    CHECK(size == sizeof v);
    return v;
}

static float get_f32(AudioObjectID object, AudioObjectPropertySelector selector, float in) {
    Float32 v = in;
    UInt32 size = 0;
    CHECK(get(object, selector, OUTPUT, sizeof v, &size, &v) == 0);
    CHECK(size == sizeof v);
    return v;
}

static void check_string(AudioObjectID object, AudioObjectPropertySelector selector,
                         const char *expected) {
    CFStringRef string = NULL;
    UInt32 size = 0;
    CHECK(get(object, selector, GLOBAL, sizeof string, &size, &string) == 0);
    CHECK(size == sizeof string && string);
    CHECK(CFGetTypeID(string) == CFStringGetTypeID());
    char text[256];
    CHECK(CFStringGetCString(string, text, sizeof text, kCFStringEncodingUTF8));
    if (expected) CHECK(strcmp(text, expected) == 0);
    CFRelease(string);
}

// The list must have exactly these objects, in any order.
static void check_ids(AudioObjectID object, AudioObjectPropertySelector selector,
                      AudioObjectPropertyScope scope, const AudioObjectID *ids, UInt32 count) {
    value v;
    UInt32 size = 0;
    CHECK(get(object, selector, scope, 0, &size, NULL) == 0);
    CHECK(size == count * sizeof(AudioObjectID));
    CHECK(get(object, selector, scope, sizeof v, &size, &v) == 0);
    CHECK(size == count * sizeof(AudioObjectID));
    for (UInt32 i = 0; i < count; i++) {
        UInt32 found = 0;
        for (UInt32 k = 0; k < count; k++) found += v.ids[k] == ids[i];
        CHECK(found == 1);
    }
}

// The input side has nothing of this kind.
static void check_none(AudioObjectID object, AudioObjectPropertySelector selector,
                       AudioObjectPropertyScope scope) {
    value v;
    UInt32 size = 0;
    const OSStatus result = get(object, selector, scope, sizeof v, &size, &v);
    CHECK(result == kAudioHardwareUnknownPropertyError || (result == 0 && size == 0));
}

// ------------------------------------------------------------------------------------------------
// Presence and sizes

typedef struct {
    AudioObjectID object;
    AudioObjectPropertySelector selector;
    AudioObjectPropertyScope scope;
    UInt32 size;     // of an element, for a list
    UInt32 count;    // elements
    int kind;
} property;

#define U32 sizeof(UInt32), 1, ANY
#define F32 sizeof(Float32), 1, ANY
#define CF  sizeof(CFStringRef), 1, STRING

static const property required[] = {
    {VSPK_OBJECT_PLUGIN, kAudioObjectPropertyBaseClass, GLOBAL, U32},
    {VSPK_OBJECT_PLUGIN, kAudioObjectPropertyClass, GLOBAL, U32},
    {VSPK_OBJECT_PLUGIN, kAudioObjectPropertyOwner, GLOBAL, U32},
    {VSPK_OBJECT_PLUGIN, kAudioObjectPropertyManufacturer, GLOBAL, CF},
    {VSPK_OBJECT_PLUGIN, kAudioObjectPropertyOwnedObjects, GLOBAL, 4, 1, LIST},
    {VSPK_OBJECT_PLUGIN, kAudioPlugInPropertyDeviceList, GLOBAL, 4, 1, LIST},
    {VSPK_OBJECT_PLUGIN, kAudioPlugInPropertyTranslateUIDToDevice, GLOBAL, U32},
    {VSPK_OBJECT_PLUGIN, kAudioPlugInPropertyResourceBundle, GLOBAL, CF},

    {VSPK_OBJECT_DEVICE, kAudioObjectPropertyBaseClass, GLOBAL, U32},
    {VSPK_OBJECT_DEVICE, kAudioObjectPropertyClass, GLOBAL, U32},
    {VSPK_OBJECT_DEVICE, kAudioObjectPropertyOwner, GLOBAL, U32},
    {VSPK_OBJECT_DEVICE, kAudioObjectPropertyName, GLOBAL, CF},
    {VSPK_OBJECT_DEVICE, kAudioObjectPropertyManufacturer, GLOBAL, CF},
    {VSPK_OBJECT_DEVICE, kAudioObjectPropertyOwnedObjects, GLOBAL, 4, 3, LIST},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyDeviceUID, GLOBAL, CF},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyModelUID, GLOBAL, CF},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyIcon, GLOBAL, CF},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyTransportType, GLOBAL, U32},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyRelatedDevices, GLOBAL, 4, 1, LIST},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyClockDomain, GLOBAL, U32},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyDeviceIsAlive, GLOBAL, U32},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyDeviceIsRunning, GLOBAL, U32},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyDeviceCanBeDefaultDevice, OUTPUT, U32},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyDeviceCanBeDefaultSystemDevice, OUTPUT, U32},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyLatency, OUTPUT, U32},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyStreams, GLOBAL, 4, 1, LIST},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyStreams, OUTPUT, 4, 1, LIST},
    {VSPK_OBJECT_DEVICE, kAudioObjectPropertyControlList, GLOBAL, 4, 2, LIST},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertySafetyOffset, OUTPUT, U32},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyNominalSampleRate, GLOBAL, sizeof(Float64), 1, ANY},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyAvailableNominalSampleRates, GLOBAL,
     sizeof(AudioValueRange), 3, LIST},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyIsHidden, GLOBAL, U32},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyPreferredChannelsForStereo, OUTPUT,
     2 * sizeof(UInt32), 1, ANY},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyPreferredChannelLayout, OUTPUT, 0, 1, ANY},
    {VSPK_OBJECT_DEVICE, kAudioDevicePropertyZeroTimeStampPeriod, GLOBAL, U32},

    {VSPK_OBJECT_STREAM, kAudioObjectPropertyBaseClass, GLOBAL, U32},
    {VSPK_OBJECT_STREAM, kAudioObjectPropertyClass, GLOBAL, U32},
    {VSPK_OBJECT_STREAM, kAudioObjectPropertyOwner, GLOBAL, U32},
    {VSPK_OBJECT_STREAM, kAudioObjectPropertyOwnedObjects, GLOBAL, 4, 0, LIST},
    {VSPK_OBJECT_STREAM, kAudioStreamPropertyIsActive, GLOBAL, U32},
    {VSPK_OBJECT_STREAM, kAudioStreamPropertyDirection, GLOBAL, U32},
    {VSPK_OBJECT_STREAM, kAudioStreamPropertyTerminalType, GLOBAL, U32},
    {VSPK_OBJECT_STREAM, kAudioStreamPropertyStartingChannel, GLOBAL, U32},
    {VSPK_OBJECT_STREAM, kAudioStreamPropertyLatency, GLOBAL, U32},
    {VSPK_OBJECT_STREAM, kAudioStreamPropertyVirtualFormat, GLOBAL,
     sizeof(AudioStreamBasicDescription), 1, ANY},
    {VSPK_OBJECT_STREAM, kAudioStreamPropertyPhysicalFormat, GLOBAL,
     sizeof(AudioStreamBasicDescription), 1, ANY},
    {VSPK_OBJECT_STREAM, kAudioStreamPropertyAvailableVirtualFormats, GLOBAL,
     sizeof(AudioStreamRangedDescription), 3, LIST},
    {VSPK_OBJECT_STREAM, kAudioStreamPropertyAvailablePhysicalFormats, GLOBAL,
     sizeof(AudioStreamRangedDescription), 3, LIST},

    {VSPK_OBJECT_VOLUME, kAudioObjectPropertyBaseClass, GLOBAL, U32},
    {VSPK_OBJECT_VOLUME, kAudioObjectPropertyClass, GLOBAL, U32},
    {VSPK_OBJECT_VOLUME, kAudioObjectPropertyOwner, GLOBAL, U32},
    {VSPK_OBJECT_VOLUME, kAudioObjectPropertyOwnedObjects, GLOBAL, 4, 0, LIST},
    {VSPK_OBJECT_VOLUME, kAudioControlPropertyScope, GLOBAL, U32},
    {VSPK_OBJECT_VOLUME, kAudioControlPropertyElement, GLOBAL, U32},
    {VSPK_OBJECT_VOLUME, kAudioLevelControlPropertyScalarValue, GLOBAL, F32},
    {VSPK_OBJECT_VOLUME, kAudioLevelControlPropertyDecibelValue, GLOBAL, F32},
    {VSPK_OBJECT_VOLUME, kAudioLevelControlPropertyDecibelRange, GLOBAL, sizeof(AudioValueRange),
     1, ANY},
    {VSPK_OBJECT_VOLUME, kAudioLevelControlPropertyConvertScalarToDecibels, GLOBAL, F32},
    {VSPK_OBJECT_VOLUME, kAudioLevelControlPropertyConvertDecibelsToScalar, GLOBAL, F32},

    {VSPK_OBJECT_MUTE, kAudioObjectPropertyBaseClass, GLOBAL, U32},
    {VSPK_OBJECT_MUTE, kAudioObjectPropertyClass, GLOBAL, U32},
    {VSPK_OBJECT_MUTE, kAudioObjectPropertyOwner, GLOBAL, U32},
    {VSPK_OBJECT_MUTE, kAudioObjectPropertyOwnedObjects, GLOBAL, 4, 0, LIST},
    {VSPK_OBJECT_MUTE, kAudioControlPropertyScope, GLOBAL, U32},
    {VSPK_OBJECT_MUTE, kAudioControlPropertyElement, GLOBAL, U32},
    {VSPK_OBJECT_MUTE, kAudioBooleanControlPropertyValue, GLOBAL, U32},
};

static void check_untouched(const value *v, UInt32 from) {
    for (size_t i = from; i < sizeof v->bytes; i++) CHECK(v->bytes[i] == FILL);
}

static void check_required(const property *p) {
    const UInt32 element =
        p->selector == kAudioDevicePropertyPreferredChannelLayout ? layout_size : p->size;
    const UInt32 full = element * p->count;
    value v;
    UInt32 size = 12345;
    CHECK(get(p->object, p->selector, p->scope, 0, &size, NULL) == 0);
    CHECK(size == full);

    // Exactly enough space, and more than enough.
    for (int more = 0; more < 2; more++) {
        memset(&v, FILL, sizeof v);
        size = 12345;
        CHECK(get(p->object, p->selector, p->scope, more ? sizeof v : full, &size, &v) == 0);
        CHECK(size == full);
        check_untouched(&v, full);
        if (p->kind == STRING) CFRelease(v.string);
    }

    // Too little: a list is cut to whole elements, anything else is refused.
    for (UInt32 capacity = 0; capacity < full; capacity++) {
        memset(&v, FILL, sizeof v);
        size = 12345;
        const OSStatus result = get(p->object, p->selector, p->scope, capacity, &size, &v);
        if (p->kind == LIST) {
            CHECK(result == 0);
            CHECK(size == capacity / element * element);
            check_untouched(&v, size);
        } else {
            CHECK(result == kAudioHardwareBadPropertySizeError);
            check_untouched(&v, 0);
        }
    }
}

static void test_required(void) {
    for (size_t i = 0; i < sizeof required / sizeof *required; i++) check_required(&required[i]);
}

// A list that has been cut has the first elements of the whole one.
static void test_cut_lists(void) {
    for (size_t i = 0; i < sizeof required / sizeof *required; i++) {
        const property *p = &required[i];
        if (p->kind != LIST) continue;
        value whole, part;
        UInt32 size = 0;
        CHECK(get(p->object, p->selector, p->scope, sizeof whole, &size, &whole) == 0);
        for (UInt32 n = 0; n <= p->count; n++) {
            CHECK(get(p->object, p->selector, p->scope, n * p->size, &size, &part) == 0);
            CHECK(size == n * p->size);
            CHECK(memcmp(&whole, &part, size) == 0);
        }
    }
}

// The caller gets a reference of its own; without an icon there is no such property.
static void test_icon(void) {
    value v;
    UInt32 size = 0;
    const CFIndex references = CFGetRetainCount(example.icon);
    CHECK(get(VSPK_OBJECT_DEVICE, kAudioDevicePropertyIcon, GLOBAL, sizeof v, &size, &v) == 0);
    CHECK(size == sizeof(CFURLRef));
    CHECK(CFGetTypeID(v.string) == CFURLGetTypeID() && CFEqual(v.string, example.icon));
    CHECK(CFGetRetainCount(example.icon) == references + 1);
    CFRelease(v.string);

    CFURLRef icon = example.icon;
    example.icon = NULL;
    CHECK(get(VSPK_OBJECT_DEVICE, kAudioDevicePropertyIcon, GLOBAL, 0, &size, NULL) ==
          kAudioHardwareUnknownPropertyError);
    CHECK(get(VSPK_OBJECT_DEVICE, kAudioDevicePropertyIcon, GLOBAL, sizeof v, &size, &v) ==
          kAudioHardwareUnknownPropertyError);
    example.icon = icon;
}

static bool is_settable(AudioObjectID object, AudioObjectPropertySelector selector) {
    switch (object) {
        case VSPK_OBJECT_DEVICE: return selector == kAudioDevicePropertyNominalSampleRate;
        case VSPK_OBJECT_STREAM:
            return selector == kAudioStreamPropertyIsActive ||
                   selector == kAudioStreamPropertyVirtualFormat ||
                   selector == kAudioStreamPropertyPhysicalFormat;
        case VSPK_OBJECT_VOLUME:
            return selector == kAudioLevelControlPropertyScalarValue ||
                   selector == kAudioLevelControlPropertyDecibelValue;
        case VSPK_OBJECT_MUTE: return selector == kAudioBooleanControlPropertyValue;
        default: return false;
    }
}

static bool is_cf(AudioObjectPropertySelector selector) {
    switch (selector) {
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyModelName:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyElementName:
        case kAudioObjectPropertyElementCategoryName:
        case kAudioObjectPropertyElementNumberName:
        case kAudioObjectPropertySerialNumber:
        case kAudioObjectPropertyFirmwareVersion:
        case kAudioPlugInPropertyBundleID:
        case kAudioPlugInPropertyResourceBundle:
        case kAudioDevicePropertyConfigurationApplication:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
        case kAudioDevicePropertyIcon: return true;
        default: return false;
    }
}

// Every combination of object and property, most of which do not exist: reading, the size,
// settable and setting agree with each other.
static void test_all_combinations(void) {
    static const AudioObjectPropertySelector others[] = {
        kAudioObjectPropertyModelName, kAudioObjectPropertyElementName,
        kAudioObjectPropertyElementCategoryName, kAudioObjectPropertyElementNumberName,
        kAudioObjectPropertyIdentify, kAudioObjectPropertySerialNumber,
        kAudioObjectPropertyFirmwareVersion, kAudioObjectPropertyCustomPropertyInfoList,
        kAudioPlugInPropertyBundleID, kAudioPlugInPropertyBoxList,
        kAudioPlugInPropertyTranslateUIDToBox, kAudioPlugInPropertyClockDeviceList,
        kAudioPlugInPropertyTranslateUIDToClockDevice,
        kAudioDevicePropertyConfigurationApplication, kAudioDevicePropertyIcon,
        kAudioDevicePropertyWantsControlsRestored, kAudioDevicePropertyWantsStreamFormatsRestored,
        kAudioDevicePropertyClockAlgorithm, kAudioDevicePropertyClockIsStable,
        kAudioBoxPropertyBoxUID, kAudioBoxPropertyAcquired, kAudioSliderControlPropertyValue,
        kAudioSelectorControlPropertyCurrentItem, kAudioStereoPanControlPropertyValue,
        kAudioObjectPropertySelectorWildcard, 0, 0xFFFFFFFF};
    static const AudioObjectPropertyScope scopes[] = {GLOBAL, OUTPUT, INPUT,
                                                      kAudioObjectPropertyScopePlayThrough};
    static const AudioObjectID objects[] = {kAudioObjectUnknown, 1, 2, 3, 4, 5, 6, 7, 1000,
                                            0xFFFFFFFF};
    const size_t table = sizeof required / sizeof *required;
    const size_t count = table + sizeof others / sizeof *others;
    for (size_t i = 0; i < count; i++)
        for (size_t o = 0; o < sizeof objects / sizeof *objects; o++)
            for (size_t s = 0; s < 4; s++)
                for (AudioObjectPropertyElement e = 0; e < 10; e += 3) {
                    const AudioObjectID object = objects[o];
                    const AudioObjectPropertySelector selector =
                        i < table ? required[i].selector : others[i - table];
                    const AudioObjectPropertyAddress a = address_of(selector, scopes[s], e);
                    value v;
                    vspk_change change;
                    UInt32 size = 0, got = 0;
                    memset(&v, FILL, sizeof v);
                    memset(&change, 0, sizeof change);
                    const OSStatus result = get_at(object, &a, 0, &size, NULL);
                    CHECK(get_at(object, &a, sizeof v, &got, &v) == result);
                    const bool settable = vspk_property_settable(object, &a);
                    if (object < 1 || object > 5) CHECK(result != 0);
                    if (result != 0) {
                        if (object >= 1 && object <= 5)
                            CHECK(result == kAudioHardwareUnknownPropertyError);
                        CHECK(!settable);
                        check_untouched(&v, 0);
                    } else {
                        CHECK(size == got);
                        check_untouched(&v, size);
                        if (is_cf(selector)) {
                            CHECK(size == sizeof(CFTypeRef) && v.string);
                            CFRelease(v.string);
                        }
                        if (s == 0 && e == 0) CHECK(settable == is_settable(object, selector));
                    }
                    if (!settable) {
                        memset(&v, 0, sizeof v);
                        CHECK(vspk_property_set(device, object, &a, size, &v, &change) != 0);
                        CHECK(vspk_property_set(device, object, &a, 4, &v, &change) != 0);
                    }
                }
}

// ------------------------------------------------------------------------------------------------
// Objects

static void check_class(AudioObjectID object, AudioClassID class_id, AudioClassID base,
                        AudioObjectID owner) {
    CHECK(get_u32(object, kAudioObjectPropertyClass, GLOBAL) == class_id);
    CHECK(get_u32(object, kAudioObjectPropertyBaseClass, GLOBAL) == base);
    CHECK(get_u32(object, kAudioObjectPropertyOwner, GLOBAL) == owner);
}

static void test_objects(void) {
    check_class(VSPK_OBJECT_PLUGIN, kAudioPlugInClassID, kAudioObjectClassID, kAudioObjectUnknown);
    check_class(VSPK_OBJECT_DEVICE, kAudioDeviceClassID, kAudioObjectClassID, VSPK_OBJECT_PLUGIN);
    check_class(VSPK_OBJECT_STREAM, kAudioStreamClassID, kAudioObjectClassID, VSPK_OBJECT_DEVICE);
    check_class(VSPK_OBJECT_VOLUME, kAudioVolumeControlClassID, kAudioLevelControlClassID,
                VSPK_OBJECT_DEVICE);
    check_class(VSPK_OBJECT_MUTE, kAudioMuteControlClassID, kAudioBooleanControlClassID,
                VSPK_OBJECT_DEVICE);

    const AudioObjectID owned[] = {VSPK_OBJECT_STREAM, VSPK_OBJECT_VOLUME, VSPK_OBJECT_MUTE};
    const AudioObjectID the_device[] = {VSPK_OBJECT_DEVICE};
    check_ids(VSPK_OBJECT_DEVICE, kAudioObjectPropertyOwnedObjects, GLOBAL, owned, 3);
    check_ids(VSPK_OBJECT_DEVICE, kAudioDevicePropertyStreams, GLOBAL, owned, 1);
    check_ids(VSPK_OBJECT_DEVICE, kAudioDevicePropertyStreams, OUTPUT, owned, 1);
    check_ids(VSPK_OBJECT_DEVICE, kAudioObjectPropertyControlList, GLOBAL, owned + 1, 2);
    check_ids(VSPK_OBJECT_DEVICE, kAudioDevicePropertyRelatedDevices, GLOBAL, the_device, 1);
    for (AudioObjectID control = VSPK_OBJECT_VOLUME; control <= VSPK_OBJECT_MUTE; control++) {
        CHECK(get_u32(control, kAudioControlPropertyScope, GLOBAL) == OUTPUT);
        CHECK(get_u32(control, kAudioControlPropertyElement, GLOBAL) ==
              kAudioObjectPropertyElementMain);
    }
}

static AudioObjectID translate(CFStringRef uid) {
    const AudioObjectPropertyAddress a =
        address_of(kAudioPlugInPropertyTranslateUIDToDevice, GLOBAL, 0);
    AudioObjectID id = 1234;
    UInt32 size = 0;
    CHECK(vspk_property_get(device, VSPK_OBJECT_PLUGIN, &a, sizeof uid, &uid, sizeof id, &size,
                            &id) == 0);
    CHECK(size == sizeof id);
    return id;
}

static void test_presence(void) {
    const AudioObjectID ids[] = {VSPK_OBJECT_DEVICE};
    vspk_device hidden = example;
    hidden.present = false;
    for (UInt32 present = 0; present < 2; present++) {
        device = present ? &example : &hidden;
        check_ids(VSPK_OBJECT_PLUGIN, kAudioPlugInPropertyDeviceList, GLOBAL, ids, present);
        check_ids(VSPK_OBJECT_PLUGIN, kAudioObjectPropertyOwnedObjects, GLOBAL, ids, present);
        CHECK(translate(CFSTR(VSPK_DEVICE_UID)) ==
              (present ? VSPK_OBJECT_DEVICE : kAudioObjectUnknown));
        CHECK(translate(CFSTR("")) == kAudioObjectUnknown);
        CHECK(translate(CFSTR(VSPK_DEVICE_UID "x")) == kAudioObjectUnknown);
        CHECK(translate(CFSTR(VSPK_DEVICE_MODEL_UID)) == kAudioObjectUnknown);
    }

    // A translation without a UID.
    const AudioObjectPropertyAddress a =
        address_of(kAudioPlugInPropertyTranslateUIDToDevice, GLOBAL, 0);
    AudioObjectID id = 0;
    UInt32 size = 0;
    CFStringRef uid = CFSTR(VSPK_DEVICE_UID);
    CHECK(vspk_property_get(device, VSPK_OBJECT_PLUGIN, &a, 0, NULL, sizeof id, &size, &id) != 0);
    CHECK(vspk_property_get(device, VSPK_OBJECT_PLUGIN, &a, 4, &uid, sizeof id, &size, &id) != 0);
}

static void test_no_boxes(void) {
    check_none(VSPK_OBJECT_PLUGIN, kAudioPlugInPropertyBoxList, GLOBAL);
    check_none(VSPK_OBJECT_PLUGIN, kAudioPlugInPropertyClockDeviceList, GLOBAL);
    AudioObjectID id = 1234;
    UInt32 size = 0;
    const OSStatus result = get(VSPK_OBJECT_PLUGIN, kAudioPlugInPropertyTranslateUIDToBox, GLOBAL,
                                sizeof id, &size, &id);
    CHECK(result == kAudioHardwareUnknownPropertyError ||
          (result == 0 && id == kAudioObjectUnknown));
    for (AudioObjectID object = 1; object < 100; object++) {
        const OSStatus known =
            get(object, kAudioObjectPropertyClass, GLOBAL, sizeof id, &size, &id);
        CHECK((known == 0) == (object <= VSPK_OBJECT_MUTE));
        if (known == 0) CHECK(id != kAudioBoxClassID);
    }
}

static void test_no_input(void) {
    check_none(VSPK_OBJECT_DEVICE, kAudioDevicePropertyStreams, INPUT);
    CHECK(get_u32(VSPK_OBJECT_STREAM, kAudioStreamPropertyDirection, GLOBAL) == 0);
    const AudioObjectPropertySelector defaults[] = {
        kAudioDevicePropertyDeviceCanBeDefaultDevice,
        kAudioDevicePropertyDeviceCanBeDefaultSystemDevice};
    for (size_t i = 0; i < 2; i++) {
        UInt32 v = 0, size = 0;
        const OSStatus result =
            get(VSPK_OBJECT_DEVICE, defaults[i], INPUT, sizeof v, &size, &v);
        CHECK(result == kAudioHardwareUnknownPropertyError || (result == 0 && v == 0));
    }
}

// ------------------------------------------------------------------------------------------------
// Values

static void test_names(void) {
    check_string(VSPK_OBJECT_DEVICE, kAudioObjectPropertyName, "Virtual Speakers");
    check_string(VSPK_OBJECT_DEVICE, kAudioDevicePropertyDeviceUID,
                 "io.github.jederneim.vspk.driver.speakers");
    check_string(VSPK_OBJECT_DEVICE, kAudioDevicePropertyModelUID,
                 "io.github.jederneim.vspk.driver.model.speakers");
    check_string(VSPK_OBJECT_DEVICE, kAudioObjectPropertyManufacturer, NULL);
    check_string(VSPK_OBJECT_PLUGIN, kAudioObjectPropertyManufacturer, NULL);
    check_string(VSPK_OBJECT_PLUGIN, kAudioPlugInPropertyResourceBundle, NULL);
}

static void test_device_values(void) {
    CHECK(get_u32(VSPK_OBJECT_DEVICE, kAudioDevicePropertyTransportType, GLOBAL) ==
          kAudioDeviceTransportTypeVirtual);
    CHECK(get_u32(VSPK_OBJECT_DEVICE, kAudioDevicePropertyDeviceIsAlive, GLOBAL) == 1);
    CHECK(get_u32(VSPK_OBJECT_DEVICE, kAudioDevicePropertyIsHidden, GLOBAL) == 0);
    CHECK(get_u32(VSPK_OBJECT_DEVICE, kAudioDevicePropertyDeviceCanBeDefaultDevice, OUTPUT) == 1);
    CHECK(get_u32(VSPK_OBJECT_DEVICE, kAudioDevicePropertyZeroTimeStampPeriod, GLOBAL) ==
          VSPK_ZERO_TIME_STAMP_PERIOD);
    CHECK(get_u32(VSPK_OBJECT_STREAM, kAudioStreamPropertyStartingChannel, GLOBAL) == 1);

    // Apps add both latencies. The sum is what the router has published.
    CHECK(get_u32(VSPK_OBJECT_DEVICE, kAudioDevicePropertyLatency, OUTPUT) +
              get_u32(VSPK_OBJECT_STREAM, kAudioStreamPropertyLatency, GLOBAL) == 777);

    vspk_device d = example;
    device = &d;
    for (UInt32 on = 0; on < 2; on++) {
        d.running = on;
        d.muted = on;
        d.stream_active = on;
        CHECK(get_u32(VSPK_OBJECT_DEVICE, kAudioDevicePropertyDeviceIsRunning, GLOBAL) == on);
        CHECK(get_u32(VSPK_OBJECT_MUTE, kAudioBooleanControlPropertyValue, GLOBAL) == on);
        CHECK(get_u32(VSPK_OBJECT_STREAM, kAudioStreamPropertyIsActive, GLOBAL) == on);
    }
    device = &example;
}

static void test_channels(void) {
    UInt32 stereo[2] = {0, 0};
    UInt32 size = 0;
    CHECK(get(VSPK_OBJECT_DEVICE, kAudioDevicePropertyPreferredChannelsForStereo, OUTPUT,
              sizeof stereo, &size, stereo) == 0);
    CHECK(stereo[0] == 1 && stereo[1] == 2);

    // L R C LFE Ls Rs Rls Rrs (F-10)
    const AudioChannelLabel labels[VSPK_CHANNELS] = {
        kAudioChannelLabel_Left,         kAudioChannelLabel_Right,
        kAudioChannelLabel_Center,       kAudioChannelLabel_LFEScreen,
        kAudioChannelLabel_LeftSurround, kAudioChannelLabel_RightSurround,
        kAudioChannelLabel_RearSurroundLeft, kAudioChannelLabel_RearSurroundRight};
    value v;
    CHECK(get(VSPK_OBJECT_DEVICE, kAudioDevicePropertyPreferredChannelLayout, OUTPUT, sizeof v,
              &size, &v) == 0);
    CHECK(size == layout_size);
    CHECK(v.layout.mChannelLayoutTag == kAudioChannelLayoutTag_UseChannelDescriptions);
    CHECK(v.layout.mChannelBitmap == 0);
    CHECK(v.layout.mNumberChannelDescriptions == VSPK_CHANNELS);
    const uint8_t *descriptions = v.bytes + offsetof(AudioChannelLayout, mChannelDescriptions);
    for (size_t i = 0; i < VSPK_CHANNELS; i++) {
        AudioChannelDescription description;
        memcpy(&description, descriptions + i * sizeof description, sizeof description);
        CHECK(description.mChannelLabel == labels[i]);
        CHECK(description.mChannelFlags == 0);
    }
}

static void check_format(const AudioStreamBasicDescription *f, double rate) {
    CHECK(f->mSampleRate == rate);
    CHECK(f->mFormatID == kAudioFormatLinearPCM);
    CHECK(f->mFormatFlags == (kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian |
                              kAudioFormatFlagIsPacked));
    CHECK(f->mBytesPerPacket == 32 && f->mFramesPerPacket == 1 && f->mBytesPerFrame == 32);
    CHECK(f->mChannelsPerFrame == 8 && f->mBitsPerChannel == 32);
}

static void check_rates(void) {
    value v;
    UInt32 size = 0;
    Float64 rate = 0;
    CHECK(get(VSPK_OBJECT_DEVICE, kAudioDevicePropertyNominalSampleRate, GLOBAL, sizeof rate,
              &size, &rate) == 0);
    CHECK(rate == (double)device->rate);
    CHECK(get(VSPK_OBJECT_DEVICE, kAudioDevicePropertyAvailableNominalSampleRates, GLOBAL,
              sizeof v, &size, &v) == 0);
    CHECK(size == device->rate_count * sizeof(AudioValueRange));
    for (UInt32 i = 0; i < device->rate_count; i++)
        CHECK(v.ranges[i].mMinimum == (double)device->rates[i] &&
              v.ranges[i].mMaximum == (double)device->rates[i]);

    const AudioObjectPropertySelector current[] = {kAudioStreamPropertyVirtualFormat,
                                                   kAudioStreamPropertyPhysicalFormat};
    const AudioObjectPropertySelector available[] = {kAudioStreamPropertyAvailableVirtualFormats,
                                                     kAudioStreamPropertyAvailablePhysicalFormats};
    for (size_t k = 0; k < 2; k++) {
        CHECK(get(VSPK_OBJECT_STREAM, current[k], GLOBAL, sizeof v, &size, &v) == 0);
        check_format(&v.format, (double)device->rate);
        CHECK(get(VSPK_OBJECT_STREAM, available[k], GLOBAL, sizeof v, &size, &v) == 0);
        CHECK(size == device->rate_count * sizeof(AudioStreamRangedDescription));
        for (UInt32 i = 0; i < device->rate_count; i++) {
            check_format(&v.formats[i].mFormat, (double)device->rates[i]);
            CHECK(v.formats[i].mSampleRateRange.mMinimum == (double)device->rates[i]);
            CHECK(v.formats[i].mSampleRateRange.mMaximum == (double)device->rates[i]);
        }
    }
}

static void test_rates(void) {
    check_rates();
    vspk_device d = example;
    device = &d;
    d.rate_count = VSPK_MAX_RATES;
    for (uint32_t i = 0; i < VSPK_MAX_RATES; i++) d.rates[i] = 8000 * (i + 1);
    d.rate = d.rates[15];
    check_rates();
    d.rate_count = 1;
    d.rate = d.rates[0];
    check_rates();
    device = &example;
}

static void test_volume_values(void) {
    vspk_device d = example;
    device = &d;
    const float positions[] = {0.0f, 0.01f, 0.5f, 0.9f, 1.0f};
    for (size_t i = 0; i < 5; i++) {
        d.volume = positions[i];
        CHECK(get_f32(VSPK_OBJECT_VOLUME, kAudioLevelControlPropertyScalarValue, 0.0f) ==
              positions[i]);
        CHECK(get_f32(VSPK_OBJECT_VOLUME, kAudioLevelControlPropertyDecibelValue, 0.0f) ==
              vspk_volume_to_db(positions[i]));
    }
    device = &example;

    value v;
    UInt32 size = 0;
    CHECK(get(VSPK_OBJECT_VOLUME, kAudioLevelControlPropertyDecibelRange, GLOBAL, sizeof v, &size,
              &v) == 0);
    CHECK(v.ranges[0].mMinimum == -96.0 && v.ranges[0].mMaximum == 0.0);

    // The conversions take their input from the buffer, and it may be anything.
    const AudioObjectPropertySelector to_db = kAudioLevelControlPropertyConvertScalarToDecibels;
    const AudioObjectPropertySelector from_db = kAudioLevelControlPropertyConvertDecibelsToScalar;
    const float inputs[] = {0.0f, 0.5f, 1.0f, 7.0f, -1.0f, -18.0f, -96.0f, -200.0f};
    for (size_t i = 0; i < 8; i++) {
        CHECK(get_f32(VSPK_OBJECT_VOLUME, to_db, inputs[i]) == vspk_volume_to_db(inputs[i]));
        CHECK(get_f32(VSPK_OBJECT_VOLUME, from_db, inputs[i]) == vspk_volume_from_db(inputs[i]));
    }
    const float db = get_f32(VSPK_OBJECT_VOLUME, to_db, NAN);
    CHECK(db >= -96.0f && db <= 0.0f);
    const float position = get_f32(VSPK_OBJECT_VOLUME, from_db, NAN);
    CHECK(position >= 0.0f && position <= 1.0f);
}

// ------------------------------------------------------------------------------------------------
// Setting

static OSStatus set(AudioObjectID object, AudioObjectPropertySelector selector, UInt32 size,
                    const void *data, vspk_change *change) {
    const AudioObjectPropertyAddress a = address_of(selector, GLOBAL, 0);
    const vspk_device before = *device;
    memset(change, 0, sizeof *change);
    CHECK(vspk_property_settable(object, &a));
    const OSStatus result = vspk_property_set(device, object, &a, size, data, change);
    CHECK(memcmp(&before, device, sizeof before) == 0);
    return result;
}

// Values of the wrong size are refused. `data` is a good one.
static void check_sizes(AudioObjectID object, AudioObjectPropertySelector selector, UInt32 size,
                        const void *data) {
    value v;
    vspk_change change;
    memset(&v, 0, sizeof v);
    memcpy(&v, data, size);
    CHECK(set(object, selector, size, &v, &change) == 0);
    CHECK(set(object, selector, 0, &v, &change) == kAudioHardwareBadPropertySizeError);
    CHECK(set(object, selector, size - 1, &v, &change) == kAudioHardwareBadPropertySizeError);
    CHECK(set(object, selector, size + 4, &v, &change) == kAudioHardwareBadPropertySizeError);
}

static void test_set_rate(void) {
    vspk_change change;
    const double good = 44100.0;
    check_sizes(VSPK_OBJECT_DEVICE, kAudioDevicePropertyNominalSampleRate, sizeof good, &good);
    for (uint32_t i = 0; i < example.rate_count; i++) {
        const double rate = (double)example.rates[i];
        CHECK(set(VSPK_OBJECT_DEVICE, kAudioDevicePropertyNominalSampleRate, sizeof rate, &rate,
                  &change) == 0);
        // Whether the current rate is a change is for the caller or for this function to say.
        if (example.rates[i] != example.rate || change.kind != VSPK_SET_NOTHING)
            CHECK(change.kind == VSPK_SET_RATE && change.rate == example.rates[i]);
    }
    const double bad[] = {88200.0, 0.0, -48000.0, 48000.5, 1e300, 48000.0 + 4294967296.0,
                          (double)NAN, (double)INFINITY, -(double)INFINITY};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        CHECK(set(VSPK_OBJECT_DEVICE, kAudioDevicePropertyNominalSampleRate, sizeof bad[i],
                  &bad[i], &change) != 0);
        CHECK(change.kind == VSPK_SET_NOTHING);
    }
}

static void test_set_format(void) {
    const AudioObjectPropertySelector selectors[] = {kAudioStreamPropertyVirtualFormat,
                                                     kAudioStreamPropertyPhysicalFormat};
    for (size_t k = 0; k < 2; k++) {
        const AudioObjectPropertySelector selector = selectors[k];
        value v;
        UInt32 size = 0;
        vspk_change change;
        CHECK(get(VSPK_OBJECT_STREAM, selector, GLOBAL, sizeof v, &size, &v) == 0);
        const AudioStreamBasicDescription now = v.format;
        CHECK(set(VSPK_OBJECT_STREAM, selector, sizeof now, &now, &change) == 0);
        CHECK(change.kind == VSPK_SET_NOTHING ||
              (change.kind == VSPK_SET_RATE && change.rate == example.rate));
        check_sizes(VSPK_OBJECT_STREAM, selector, sizeof now, &now);

        // Only the rate can be another one.
        AudioStreamBasicDescription f = now;
        f.mSampleRate = 192000.0;
        CHECK(set(VSPK_OBJECT_STREAM, selector, sizeof f, &f, &change) == 0);
        CHECK(change.kind == VSPK_SET_RATE && change.rate == 192000);

        AudioStreamBasicDescription bad[12];
        for (size_t i = 0; i < 12; i++) bad[i] = now;
        bad[0].mSampleRate = 88200.0;
        bad[1].mSampleRate = (double)NAN;
        bad[2].mSampleRate = -48000.0;
        bad[3].mFormatID = kAudioFormatAC3;
        bad[4].mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
        bad[5].mFormatFlags |= kAudioFormatFlagIsBigEndian;
        bad[6].mFormatFlags |= kAudioFormatFlagIsNonInterleaved;
        bad[7].mBytesPerPacket = 64;
        bad[8].mFramesPerPacket = 2;
        bad[9].mBytesPerFrame = 16;
        bad[10].mChannelsPerFrame = 2;
        bad[11].mBitsPerChannel = 16;
        for (size_t i = 0; i < 12; i++) {
            CHECK(set(VSPK_OBJECT_STREAM, selector, sizeof bad[i], &bad[i], &change) != 0);
            CHECK(change.kind == VSPK_SET_NOTHING);
        }
        // A stereo format that is consistent in itself.
        f = now;
        f.mChannelsPerFrame = 2;
        f.mBytesPerFrame = f.mBytesPerPacket = 8;
        CHECK(set(VSPK_OBJECT_STREAM, selector, sizeof f, &f, &change) != 0);
    }
}

static void test_set_volume(void) {
    vspk_change change;
    const AudioObjectPropertySelector scalar = kAudioLevelControlPropertyScalarValue;
    const AudioObjectPropertySelector decibel = kAudioLevelControlPropertyDecibelValue;
    const float quarter = 0.25f, minus = -30.0f;
    check_sizes(VSPK_OBJECT_VOLUME, scalar, sizeof quarter, &quarter);
    check_sizes(VSPK_OBJECT_VOLUME, decibel, sizeof minus, &minus);
    for (int i = 0; i <= 100; i++) {
        const float p = (float)i / 100.0f;
        CHECK(set(VSPK_OBJECT_VOLUME, scalar, sizeof p, &p, &change) == 0);
        CHECK(change.kind == VSPK_SET_VOLUME || (change.kind == VSPK_SET_NOTHING && i == 50));
        if (change.kind == VSPK_SET_VOLUME) CHECK(change.volume == p);
        const float db = -96.0f + 0.96f * (float)i;
        CHECK(set(VSPK_OBJECT_VOLUME, decibel, sizeof db, &db, &change) == 0);
        CHECK(change.kind == VSPK_SET_VOLUME);
        CHECK(fabsf(vspk_volume_to_db(change.volume) - db) < 0.001f);
    }
    // Beyond the ends: refused or limited, but never passed on.
    const float beyond[] = {-0.1f, 1.1f, 1e30f, -1e30f, -97.0f, INFINITY, -INFINITY, NAN};
    for (size_t i = 0; i < 8; i++)
        for (int k = 0; k < 2; k++) {
            const OSStatus result = set(VSPK_OBJECT_VOLUME, k ? decibel : scalar,
                                        sizeof beyond[i], &beyond[i], &change);
            if (result == 0) CHECK(change.volume >= 0.0f && change.volume <= 1.0f);
            else CHECK(change.kind == VSPK_SET_NOTHING);
        }
}

static void test_set_switches(void) {
    for (UInt32 on = 0; on < 3; on++) {  // anything but 0 is on
        vspk_change change;
        CHECK(set(VSPK_OBJECT_MUTE, kAudioBooleanControlPropertyValue, sizeof on, &on, &change) ==
              0);
        CHECK(change.kind == VSPK_SET_MUTE || (change.kind == VSPK_SET_NOTHING && on == 0));
        CHECK(change.on == (on != 0));
        CHECK(set(VSPK_OBJECT_STREAM, kAudioStreamPropertyIsActive, sizeof on, &on, &change) == 0);
        CHECK(change.kind == VSPK_SET_STREAM_ACTIVE ||
              (change.kind == VSPK_SET_NOTHING && on != 0));
        if (change.kind != VSPK_SET_NOTHING) CHECK(change.on == (on != 0));
    }
    const UInt32 on = 1;
    check_sizes(VSPK_OBJECT_MUTE, kAudioBooleanControlPropertyValue, sizeof on, &on);
    check_sizes(VSPK_OBJECT_STREAM, kAudioStreamPropertyIsActive, sizeof on, &on);
}

// AudioHardwareBase.h: with a list of classes as the qualifier, only objects of these classes or
// of their subclasses are returned.
static void test_owned_by_class(void) {
    const struct {
        AudioClassID class_id;
        UInt32 count;
        AudioObjectID first;
    } cases[] = {{kAudioStreamClassID, 1, VSPK_OBJECT_STREAM},
                 {kAudioVolumeControlClassID, 1, VSPK_OBJECT_VOLUME},
                 {kAudioLevelControlClassID, 1, VSPK_OBJECT_VOLUME},
                 {kAudioMuteControlClassID, 1, VSPK_OBJECT_MUTE},
                 {kAudioControlClassID, 2, VSPK_OBJECT_VOLUME},
                 {kAudioObjectClassID, 3, VSPK_OBJECT_STREAM},
                 {kAudioBoxClassID, 0, 0}};
    const AudioObjectPropertyAddress a = address_of(kAudioObjectPropertyOwnedObjects, GLOBAL, 0);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        value v;
        UInt32 size = 0;
        CHECK(vspk_property_get(device, VSPK_OBJECT_DEVICE, &a, sizeof(AudioClassID),
                                &cases[i].class_id, 0, &size, NULL) == 0);
        CHECK(size == cases[i].count * sizeof(AudioObjectID));
        CHECK(vspk_property_get(device, VSPK_OBJECT_DEVICE, &a, sizeof(AudioClassID),
                                &cases[i].class_id, sizeof v, &size, &v) == 0);
        CHECK(size == cases[i].count * sizeof(AudioObjectID));
        if (size > 0) CHECK(v.ids[0] == cases[i].first);
    }
}

int main(void) {
    make_example();
    test_required();
    test_cut_lists();
    test_icon();
    test_all_combinations();
    test_objects();
    test_presence();
    test_no_boxes();
    test_no_input();
    test_names();
    test_device_values();
    test_channels();
    test_rates();
    test_volume_values();
    test_set_rate();
    test_set_format();
    test_set_volume();
    test_set_switches();
    test_owned_by_class();
    return 0;
}
