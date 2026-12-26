// SPDX-License-Identifier: BSL-1.0
//
// Placeholder for the driver (milestone M2 replaces it). It exists to exercise installation and
// removal: coreaudiod loads it, finds a plug-in without any device, and has nothing to run.

#include <CoreAudio/AudioServerPlugIn.h>
#include <stdatomic.h>

__attribute__((visibility("default"))) void *VspkDriverCreate(CFAllocatorRef allocator,
                                                              CFUUIDRef type);

static AudioServerPlugInDriverInterface interface;
static AudioServerPlugInDriverInterface *interface_ref = &interface;
static atomic_uint_least32_t ref_count;

static OSStatus driver_check(AudioServerPlugInDriverRef driver) {
    return driver == &interface_ref ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

static ULONG driver_add_ref(void *driver) {
    if (driver != &interface_ref) return 0;
    return (ULONG)atomic_fetch_add(&ref_count, 1) + 1;
}

static ULONG driver_release(void *driver) {
    if (driver != &interface_ref) return 0;
    uint_least32_t count = atomic_load(&ref_count);
    while (count > 0 && !atomic_compare_exchange_weak(&ref_count, &count, count - 1)) {
    }
    return count > 0 ? (ULONG)count - 1 : 0;
}

static HRESULT driver_query_interface(void *driver, REFIID iid, LPVOID *out) {
    if (driver != &interface_ref || !out) return kAudioHardwareIllegalOperationError;
    *out = NULL;
    CFUUIDRef wanted = CFUUIDCreateFromUUIDBytes(NULL, iid);
    if (!wanted) return kAudioHardwareUnspecifiedError;
    const Boolean known =
        CFEqual(wanted, IUnknownUUID) || CFEqual(wanted, kAudioServerPlugInDriverInterfaceUUID);
    CFRelease(wanted);
    if (!known) return E_NOINTERFACE;
    driver_add_ref(driver);
    *out = &interface_ref;
    return S_OK;
}

static OSStatus driver_initialize(AudioServerPlugInDriverRef driver,
                                  AudioServerPlugInHostRef host) {
    (void)host;
    return driver_check(driver);
}

// ---- Properties of the plug-in object, the only object there is

static OSStatus property_size(AudioObjectID object, const AudioObjectPropertyAddress *address,
                              UInt32 *size) {
    if (object != kAudioObjectPlugInObject) return kAudioHardwareBadObjectError;
    if (!address || !size) return kAudioHardwareIllegalOperationError;
    switch (address->mSelector) {
    case kAudioObjectPropertyBaseClass:
    case kAudioObjectPropertyClass: *size = sizeof(AudioClassID); break;
    case kAudioObjectPropertyOwner:
    case kAudioPlugInPropertyTranslateUIDToBox:
    case kAudioPlugInPropertyTranslateUIDToDevice: *size = sizeof(AudioObjectID); break;
    case kAudioObjectPropertyManufacturer:
    case kAudioPlugInPropertyResourceBundle: *size = sizeof(CFStringRef); break;
    case kAudioObjectPropertyOwnedObjects:
    case kAudioPlugInPropertyBoxList:
    case kAudioPlugInPropertyDeviceList: *size = 0; break;
    default: return kAudioHardwareUnknownPropertyError;
    }
    return kAudioHardwareNoError;
}

static Boolean driver_has_property(AudioServerPlugInDriverRef driver, AudioObjectID object,
                                   pid_t client, const AudioObjectPropertyAddress *address) {
    (void)client;
    UInt32 size;
    return !driver_check(driver) && !property_size(object, address, &size);
}

static OSStatus driver_is_settable(AudioServerPlugInDriverRef driver, AudioObjectID object,
                                   pid_t client, const AudioObjectPropertyAddress *address,
                                   Boolean *settable) {
    (void)client;
    UInt32 size;
    OSStatus status = driver_check(driver);
    if (!status) status = property_size(object, address, &size);
    if (status) return status;
    if (!settable) return kAudioHardwareIllegalOperationError;
    *settable = false;
    return kAudioHardwareNoError;
}

static OSStatus driver_get_size(AudioServerPlugInDriverRef driver, AudioObjectID object,
                                pid_t client, const AudioObjectPropertyAddress *address,
                                UInt32 qualifier_size, const void *qualifier, UInt32 *size) {
    (void)client, (void)qualifier_size, (void)qualifier;
    const OSStatus status = driver_check(driver);
    return status ? status : property_size(object, address, size);
}

static OSStatus driver_get_data(AudioServerPlugInDriverRef driver, AudioObjectID object,
                                pid_t client, const AudioObjectPropertyAddress *address,
                                UInt32 qualifier_size, const void *qualifier, UInt32 capacity,
                                UInt32 *size, void *data) {
    (void)client, (void)qualifier_size, (void)qualifier;
    UInt32 needed = 0;
    OSStatus status = driver_check(driver);
    if (!status) status = property_size(object, address, &needed);
    if (status) return status;
    if (!size || (needed && !data)) return kAudioHardwareIllegalOperationError;
    if (capacity < needed) return kAudioHardwareBadPropertySizeError;
    switch (address->mSelector) {
    case kAudioObjectPropertyBaseClass: *(AudioClassID *)data = kAudioObjectClassID; break;
    case kAudioObjectPropertyClass: *(AudioClassID *)data = kAudioPlugInClassID; break;
    case kAudioObjectPropertyOwner:
    case kAudioPlugInPropertyTranslateUIDToBox:
    case kAudioPlugInPropertyTranslateUIDToDevice:
        *(AudioObjectID *)data = kAudioObjectUnknown;
        break;
    case kAudioObjectPropertyManufacturer: *(CFStringRef *)data = CFSTR("vspk"); break;
    case kAudioPlugInPropertyResourceBundle: *(CFStringRef *)data = CFSTR(""); break;
    default: break;  // empty lists
    }
    *size = needed;
    return kAudioHardwareNoError;
}

static OSStatus driver_set_data(AudioServerPlugInDriverRef driver, AudioObjectID object,
                                pid_t client, const AudioObjectPropertyAddress *address,
                                UInt32 qualifier_size, const void *qualifier, UInt32 size,
                                const void *data) {
    (void)client, (void)qualifier_size, (void)qualifier, (void)size, (void)data;
    UInt32 current;
    OSStatus status = driver_check(driver);
    if (!status) status = property_size(object, address, &current);
    return status ? status : kAudioHardwareUnsupportedOperationError;
}

// ---- Everything about devices: there are none

static OSStatus driver_create_device(AudioServerPlugInDriverRef driver, CFDictionaryRef dict,
                                     const AudioServerPlugInClientInfo *client,
                                     AudioObjectID *device) {
    (void)driver, (void)dict, (void)client, (void)device;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus driver_destroy_device(AudioServerPlugInDriverRef driver, AudioObjectID device) {
    (void)driver, (void)device;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus driver_device_client(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                     const AudioServerPlugInClientInfo *client) {
    (void)driver, (void)device, (void)client;
    return kAudioHardwareBadObjectError;
}

static OSStatus driver_config_change(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                     UInt64 action, void *info) {
    (void)driver, (void)device, (void)action, (void)info;
    return kAudioHardwareBadObjectError;
}

static OSStatus driver_start_stop(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                  UInt32 client) {
    (void)driver, (void)device, (void)client;
    return kAudioHardwareBadObjectError;
}

static OSStatus driver_zero_time_stamp(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                       UInt32 client, Float64 *sample_time, UInt64 *host_time,
                                       UInt64 *seed) {
    (void)driver, (void)device, (void)client, (void)sample_time, (void)host_time, (void)seed;
    return kAudioHardwareBadObjectError;
}

static OSStatus driver_will_do_io(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                  UInt32 client, UInt32 operation, Boolean *will_do,
                                  Boolean *in_place) {
    (void)driver, (void)device, (void)client, (void)operation;
    if (will_do) *will_do = false;
    if (in_place) *in_place = true;
    return kAudioHardwareBadObjectError;
}

static OSStatus driver_io_boundary(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                   UInt32 client, UInt32 operation, UInt32 frames,
                                   const AudioServerPlugInIOCycleInfo *cycle) {
    (void)driver, (void)device, (void)client, (void)operation, (void)frames, (void)cycle;
    return kAudioHardwareBadObjectError;
}

static OSStatus driver_do_io(AudioServerPlugInDriverRef driver, AudioObjectID device,
                             AudioObjectID stream, UInt32 client, UInt32 operation, UInt32 frames,
                             const AudioServerPlugInIOCycleInfo *cycle, void *main_buffer,
                             void *secondary_buffer) {
    (void)driver, (void)device, (void)stream, (void)client, (void)operation, (void)frames;
    (void)cycle, (void)main_buffer, (void)secondary_buffer;
    return kAudioHardwareBadObjectError;
}

static AudioServerPlugInDriverInterface interface = {
    .QueryInterface = driver_query_interface,
    .AddRef = driver_add_ref,
    .Release = driver_release,
    .Initialize = driver_initialize,
    .CreateDevice = driver_create_device,
    .DestroyDevice = driver_destroy_device,
    .AddDeviceClient = driver_device_client,
    .RemoveDeviceClient = driver_device_client,
    .PerformDeviceConfigurationChange = driver_config_change,
    .AbortDeviceConfigurationChange = driver_config_change,
    .HasProperty = driver_has_property,
    .IsPropertySettable = driver_is_settable,
    .GetPropertyDataSize = driver_get_size,
    .GetPropertyData = driver_get_data,
    .SetPropertyData = driver_set_data,
    .StartIO = driver_start_stop,
    .StopIO = driver_start_stop,
    .GetZeroTimeStamp = driver_zero_time_stamp,
    .WillDoIOOperation = driver_will_do_io,
    .BeginIOOperation = driver_io_boundary,
    .DoIOOperation = driver_do_io,
    .EndIOOperation = driver_io_boundary,
};

void *VspkDriverCreate(CFAllocatorRef allocator, CFUUIDRef type) {
    (void)allocator;
    if (!CFEqual(type, kAudioServerPlugInTypeUUID)) return NULL;
    driver_add_ref(&interface_ref);
    return &interface_ref;
}
