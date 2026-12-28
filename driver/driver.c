// SPDX-License-Identifier: BSL-1.0 AND MIT
//
// The plug-in that coreaudiod loads (docs/SPEC.md 4). Derived from Apple's NullAudio sample,
// Copyright © 2024 Apple Inc. (LICENSES/NullAudio.txt).
//
// Threads:
// - The HAL's threads call the interface below. GetZeroTimeStamp and the IO operations are
//   realtime and only use io.h. The others may take state.lock, which nobody holds while calling
//   the HAL or waiting for anything.
// - The link thread attaches to the broker, waits for its messages, and replaces the memory.
// - The control queue compares the memory with the device, and makes all calls into the HAL
//   except in Initialize.

#include <CoreAudio/AudioServerPlugIn.h>
#include <dispatch/dispatch.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <os/log.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "device.h"
#include "io.h"
#include "properties.h"
#include "vspk/client.h"

#ifdef VSPK_DRIVER_TEST
extern const char *vspk_driver_service;
#define SERVICE vspk_driver_service
#else
#define SERVICE VSPK_BROKER_SERVICE
#endif

#define ATTACH_TIMEOUT_MS   5000u
#define RETRY_SECONDS       1u    // attaching, and changes that the HAL has refused
#define CHANGE_LIMIT_SECS   5     // then a requested change counts as forgotten
#define STOP_LIMIT_SECS     1     // for the HAL to stop IO on a device that has disappeared
#define SAVE_DELAY_MS       200   // a volume slider moves many times a second
#define NOTIFY_DELAY_MS     50    // before trying again if the broker's queue is full
#define NOTIFY_TRIES        40

#define VOLUME_KEY CFSTR("volume")
#define MUTED_KEY  CFSTR("muted")

__attribute__((visibility("default"))) void *VspkDriverCreate(CFAllocatorRef allocator,
                                                              CFUUIDRef type);

static AudioServerPlugInDriverInterface interface;
static AudioServerPlugInDriverInterface *interface_ref = &interface;
static atomic_uint_least32_t ref_count;

static struct {
    // Set once, in Initialize
    AudioServerPlugInHostRef host;
    dispatch_queue_t control;
    os_log_t log;

    vspk_io io;

    pthread_mutex_t lock;  // everything below, and the calls that io.h wants one at a time
    vspk_device device;
    vspk_follow follow;
    uint64_t io_count;         // StartIO without StopIO
    bool connected;            // the broker of the link in use is alive
    uint64_t change_number;    // of the last configuration change requested
    bool change_requested;     // and neither performed nor aborted yet
    uint64_t disappeared_at;   // host time
    bool save_scheduled;

    atomic_bool look_scheduled;
    uint64_t configured_link;  // control queue: link that has given a configuration
} state = {.lock = PTHREAD_MUTEX_INITIALIZER};

static void lock(void) { pthread_mutex_lock(&state.lock); }
static void unlock(void) { pthread_mutex_unlock(&state.lock); }

static OSStatus driver_check(AudioServerPlugInDriverRef driver) {
    return driver == &interface_ref ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}
static OSStatus device_check(AudioServerPlugInDriverRef driver, AudioObjectID device) {
    return driver == &interface_ref && device == VSPK_OBJECT_DEVICE ? kAudioHardwareNoError
                                                                    : kAudioHardwareBadObjectError;
}

static dispatch_time_t after_ms(int64_t ms) {
    return dispatch_time(DISPATCH_TIME_NOW, ms * (int64_t)NSEC_PER_MSEC);
}

// ------------------------------------------------------------------------------------------------
// Control queue

static void schedule_look(void);

static void announce(AudioObjectID object, UInt32 count,
                     const AudioObjectPropertyAddress *addresses) {
    state.host->PropertiesChanged(state.host, object, count, addresses);
}

static void announce_presence(void) {
    static const AudioObjectPropertyAddress lists[] = {
        {kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal,
         kAudioObjectPropertyElementMain},
        {kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal,
         kAudioObjectPropertyElementMain}};
    announce(VSPK_OBJECT_PLUGIN, 2, lists);
}

// What may have changed while the device was hidden, when the HAL did not hear of it (F-37).
static void announce_format(void) {
    static const AudioObjectPropertyAddress device[] = {
        {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal,
         kAudioObjectPropertyElementMain},
        {kAudioDevicePropertyAvailableNominalSampleRates, kAudioObjectPropertyScopeGlobal,
         kAudioObjectPropertyElementMain},
        {kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput,
         kAudioObjectPropertyElementMain}};
    static const AudioObjectPropertyAddress stream[] = {
        {kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal,
         kAudioObjectPropertyElementMain},
        {kAudioStreamPropertyPhysicalFormat, kAudioObjectPropertyScopeGlobal,
         kAudioObjectPropertyElementMain},
        {kAudioStreamPropertyAvailableVirtualFormats, kAudioObjectPropertyScopeGlobal,
         kAudioObjectPropertyElementMain},
        {kAudioStreamPropertyAvailablePhysicalFormats, kAudioObjectPropertyScopeGlobal,
         kAudioObjectPropertyElementMain}};
    announce(VSPK_OBJECT_DEVICE, 3, device);
    announce(VSPK_OBJECT_STREAM, 4, stream);
}

// With the lock held: makes the device what it should be, except for its presence.
static void apply_wanted(void) {
    if (vspk_device_apply(&state.device, &state.follow.wanted) && state.io_count > 0)
        vspk_io_start(&state.io, state.device.rate, mach_absolute_time());
}

static void change_finished(void) {
    lock();
    state.change_requested = false;
    unlock();
}

static void request_change(uint64_t number) {
    const OSStatus status = state.host->RequestDeviceConfigurationChange(
        state.host, VSPK_OBJECT_DEVICE, number, NULL);
    if (status) {
        os_log_error(state.log, "the HAL refuses a configuration change: %d", (int)status);
        change_finished();
        dispatch_after(after_ms(RETRY_SECONDS * 1000), state.control, ^{ schedule_look(); });
        return;
    }
    dispatch_after(after_ms(CHANGE_LIMIT_SECS * 1000), state.control, ^{
        lock();
        const bool forgotten = state.change_requested && state.change_number == number;
        if (forgotten) state.change_requested = false;
        unlock();
        if (forgotten) {
            os_log_error(state.log, "the HAL has not performed a configuration change");
            schedule_look();
        }
    });
}

// Compares the shared memory with what the device is like, and makes the device follow.
static void look_at_memory(void) {
    vspk_config config;
    vspk_follow_input input = {0};
    bool attached = false;
    vspk_link *link = vspk_io_acquire_link(&state.io);
    if (link) {
        const vspk_shared *s = link->shared;
        attached = vspk_load_u64(&s->broker.router) != 0;
        input.saved = vspk_load_acquire_u64(&s->router.config_seq) == 0;
        if (vspk_config_load(s, &config)) {
            input.config = &config;
        } else if (state.configured_link != link->number && vspk_saved_config_load(s, &config)) {
            input.config = &config;
            input.saved = true;
        }
        if (input.config) state.configured_link = link->number;
    }
    vspk_io_release_link(&state.io);

    enum { NOTHING, APPEAR, DISAPPEAR, CHANGE, WAIT } action = NOTHING;
    lock();
    input.router = attached && state.connected;
    vspk_follow_update(&state.follow, &input);
    const vspk_config wanted = state.follow.wanted;
    if (state.follow.known) {
        if (!wanted.configured) {
            if (state.device.present) {
                action = DISAPPEAR;
                state.device.present = false;
                state.disappeared_at = mach_absolute_time();
                // The HAL may forget the request along with the device.
                state.change_requested = false;
                state.change_number++;
            }
        } else if (!state.device.present) {
            const double gone_for = (double)(mach_absolute_time() - state.disappeared_at) /
                                    state.io.clock.ticks_per_second;
            if (state.io_count == 0) {
                // The HAL does not use the device, so it need not allow the change.
                apply_wanted();
                state.device.present = true;
                action = APPEAR;
            } else if (gone_for < STOP_LIMIT_SECS) {
                // The HAL has not dealt with the disappearance yet. StopIO looks again.
                action = WAIT;
            } else {
                // A difference is then a change like any other.
                state.device.present = true;
                action = APPEAR;
            }
        } else if (vspk_device_differs(&state.device, &wanted) && !state.change_requested) {
            state.change_requested = true;
            state.change_number++;
            action = CHANGE;
        }
    }
    const uint64_t number = state.change_number;
    unlock();

    if (action == NOTHING) return;
    if (action == WAIT) {
        dispatch_after(after_ms(STOP_LIMIT_SECS * 1000), state.control, ^{ schedule_look(); });
        return;
    }
    if (action == CHANGE) {
        os_log(state.log, "changing to %u Hz, %u rates, latency %u frames", wanted.output_rate,
               wanted.rate_count, wanted.latency_frames);
        request_change(number);
        return;
    }
    if (action == APPEAR)
        os_log(state.log, "device appears: %u Hz, %u rates, latency %u frames",
               wanted.output_rate, wanted.rate_count, wanted.latency_frames);
    else
        os_log(state.log, "device disappears: no output is configured");
    announce_presence();
    if (action == APPEAR) {
        announce_format();
        schedule_look();
    }
}

// May be called from any thread but the realtime ones, as often as you like.
static void schedule_look(void) {
    if (atomic_exchange(&state.look_scheduled, true)) return;
    dispatch_async(state.control, ^{
        atomic_store(&state.look_scheduled, false);
        look_at_memory();
    });
}

// Tells the router, through the broker, that a client has asked for a rate.
static void send_notify(int tries) {
    kern_return_t kr = KERN_SUCCESS;
    // The link keeps its ports for as long as it is in use here.
    const vspk_link *link = vspk_io_acquire_link(&state.io);
    if (link) kr = vspk_client_notify(&link->attachment);
    vspk_io_release_link(&state.io);
    if (kr == MACH_SEND_TIMED_OUT && tries > 1)
        dispatch_after(after_ms(NOTIFY_DELAY_MS), state.control, ^{ send_notify(tries - 1); });
    else if (kr != KERN_SUCCESS)
        os_log_error(state.log, "cannot notify the broker: 0x%x", kr);
}

static void save_volume(void) {
    lock();
    const Float32 volume = state.device.volume;
    const bool muted = state.device.muted;
    state.save_scheduled = false;
    unlock();
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberFloat32Type, &volume);
    if (!number) return;
    OSStatus status = state.host->WriteToStorage(state.host, VOLUME_KEY, number);
    if (!status)
        status = state.host->WriteToStorage(state.host, MUTED_KEY,
                                            muted ? kCFBooleanTrue : kCFBooleanFalse);
    if (status) os_log_error(state.log, "cannot save the volume: %d", (int)status);
    CFRelease(number);
}

static void load_volume(void) {
    CFPropertyListRef value = NULL;
    Float32 volume;
    if (state.host->CopyFromStorage(state.host, VOLUME_KEY, &value) == 0 && value) {
        if (CFGetTypeID(value) == CFNumberGetTypeID() &&
            CFNumberGetValue((CFNumberRef)value, kCFNumberFloat32Type, &volume) && volume >= 0 &&
            volume <= 1)
            state.device.volume = volume;
        CFRelease(value);
    }
    value = NULL;
    if (state.host->CopyFromStorage(state.host, MUTED_KEY, &value) == 0 && value) {
        if (CFGetTypeID(value) == CFBooleanGetTypeID())
            state.device.muted = CFBooleanGetValue((CFBooleanRef)value);
        CFRelease(value);
    }
}

// ------------------------------------------------------------------------------------------------
// Link thread

// Puts a link in use, or none, and gives up the old one.
static void replace_link(vspk_link *link) {
    lock();
    vspk_link *old =
        vspk_io_replace_link(&state.io, link, state.io_count > 0, mach_absolute_time());
    state.connected = link != NULL;
    vspk_io_publish_volume(&state.io, vspk_volume_to_gain(state.device.volume),
                           state.device.muted);
    unlock();
    if (!old) return;
    while (!vspk_io_drained(&state.io)) usleep(500);
    vspk_client_detach(&old->attachment);
    free(old);
}

// Tries once a second until the broker grants the memory.
static vspk_link *attach(void) {
    static uint64_t number;
    int32_t last_status = 0;
    for (;; sleep(RETRY_SECONDS)) {
        vspk_link *link = calloc(1, sizeof *link);
        if (!link) continue;
        const int32_t status = vspk_client_attach(SERVICE, VSPK_ROLE_DRIVER, ATTACH_TIMEOUT_MS,
                                                  &link->attachment);
        if (status == 0) {
            link->shared = link->attachment.shared;
            link->number = ++number;
            vspk_link_init(link, mach_absolute_time());
            os_log(state.log, "attached to the broker");
            return link;
        }
        free(link);
        if (status != last_status)
            os_log_error(state.log, "cannot attach: 0x%x (%{public}s); trying again",
                         (unsigned)status, vspk_status_string(status));
        last_status = status;
    }
}

static void *link_main(void *unused) {
    (void)unused;
    pthread_setname_np("vspk link");
    for (;;) {
        // The old memory stays in use until there is new one.
        vspk_link *link = attach();
        replace_link(link);
        schedule_look();
        vspk_client_event event;
        do {
            event = vspk_client_wait(&link->attachment, UINT32_MAX);
            if (event == VSPK_EVENT_NOTIFY) schedule_look();
        } while (event == VSPK_EVENT_NOTIFY || event == VSPK_EVENT_NONE);
        os_log(state.log, "%{public}s; attaching again",
               event == VSPK_EVENT_BROKER_GONE ? "the broker is gone" : "cannot receive");
        // Unless the broker is gone, the next attach gives the same memory, and it must not have
        // two writers.
        if (event != VSPK_EVENT_BROKER_GONE) replace_link(NULL);
        lock();
        state.connected = false;
        unlock();
    }
    return NULL;
}

// ------------------------------------------------------------------------------------------------
// Inheritance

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

// ------------------------------------------------------------------------------------------------
// Basic operations

// Null if this is not running from the driver's bundle, as in the tests.
static CFURLRef copy_icon_url(void) {
    CFBundleRef bundle = CFBundleGetBundleWithIdentifier(CFSTR("io.github.jederneim.vspk.driver"));
    if (!bundle) return NULL;
    return CFBundleCopyResourceURL(bundle, CFSTR("VirtualSpeakers"), CFSTR("icns"), NULL);
}

static OSStatus driver_initialize(AudioServerPlugInDriverRef driver,
                                  AudioServerPlugInHostRef host) {
    if (driver_check(driver)) return kAudioHardwareBadObjectError;
    if (!host || state.host) return kAudioHardwareIllegalOperationError;
    mach_timebase_info_data_t timebase;
    mach_timebase_info(&timebase);
    state.log = os_log_create("io.github.jederneim.vspk", "driver");
    state.control = dispatch_queue_create("io.github.jederneim.vspk.driver", DISPATCH_QUEUE_SERIAL);
    state.host = host;
    vspk_io_init(&state.io, 1e9 * timebase.denom / timebase.numer);
    vspk_device_init(&state.device);
    state.device.icon = copy_icon_url();
    load_volume();

    // Attaching may take seconds, and the HAL waits for this function. So the device is hidden at
    // first, and appears once the configuration is known.
    pthread_t thread;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    const int error = pthread_create(&thread, &attributes, link_main, NULL);
    pthread_attr_destroy(&attributes);
    return error ? kAudioHardwareUnspecifiedError : kAudioHardwareNoError;
}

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
    (void)client;
    return device_check(driver, device);
}

// The HAL has stopped IO and allows the change. It may be about an older wish than the present one;
// what counts is what the device should be like now.
static OSStatus driver_perform_change(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                      UInt64 action, void *info) {
    (void)info;
    const OSStatus status = device_check(driver, device);
    if (status) return status;
    lock();
    if (action == state.change_number) state.change_requested = false;
    if (state.follow.known && state.follow.wanted.configured) apply_wanted();
    const uint32_t rate = state.device.rate;
    unlock();
    os_log(state.log, "changed to %u Hz", rate);
    return kAudioHardwareNoError;
}

static OSStatus driver_abort_change(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                    UInt64 action, void *info) {
    (void)info;
    const OSStatus status = device_check(driver, device);
    if (status) return status;
    lock();
    if (action == state.change_number) state.change_requested = false;
    unlock();
    os_log_error(state.log, "the HAL has aborted a configuration change");
    dispatch_after(after_ms(RETRY_SECONDS * 1000), state.control, ^{ schedule_look(); });
    return kAudioHardwareNoError;
}

// ------------------------------------------------------------------------------------------------
// Properties

static vspk_device copy_device(void) {
    lock();
    vspk_device device = state.device;
    device.running = state.io_count > 0;
    unlock();
    return device;
}

static OSStatus driver_get_size(AudioServerPlugInDriverRef driver, AudioObjectID object,
                                pid_t client, const AudioObjectPropertyAddress *address,
                                UInt32 qualifier_size, const void *qualifier, UInt32 *size) {
    (void)client;
    if (driver_check(driver)) return kAudioHardwareBadObjectError;
    const vspk_device device = copy_device();
    return vspk_property_get(&device, object, address, qualifier_size, qualifier, 0, size, NULL);
}

static Boolean driver_has_property(AudioServerPlugInDriverRef driver, AudioObjectID object,
                                   pid_t client, const AudioObjectPropertyAddress *address) {
    UInt32 size;
    return driver_get_size(driver, object, client, address, 0, NULL, &size) == 0;
}

static OSStatus driver_is_settable(AudioServerPlugInDriverRef driver, AudioObjectID object,
                                   pid_t client, const AudioObjectPropertyAddress *address,
                                   Boolean *settable) {
    UInt32 size;
    const OSStatus status = driver_get_size(driver, object, client, address, 0, NULL, &size);
    if (status) return status;
    if (!settable) return kAudioHardwareIllegalOperationError;
    *settable = vspk_property_settable(object, address);
    return kAudioHardwareNoError;
}

static OSStatus driver_get_data(AudioServerPlugInDriverRef driver, AudioObjectID object,
                                pid_t client, const AudioObjectPropertyAddress *address,
                                UInt32 qualifier_size, const void *qualifier, UInt32 capacity,
                                UInt32 *size, void *data) {
    (void)client;
    if (driver_check(driver)) return kAudioHardwareBadObjectError;
    if (!data) {
        // Allowed only for an empty list.
        const OSStatus status = driver_get_size(driver, object, client, address, qualifier_size,
                                                qualifier, size);
        return status ? status : *size ? kAudioHardwareIllegalOperationError : 0;
    }
    const vspk_device device = copy_device();
    return vspk_property_get(&device, object, address, qualifier_size, qualifier, capacity, size,
                             data);
}

// Whether a request comes from coreaudiod itself, which runs as the same user as this process.
// When a device appears, it sets the rate that the device had when it was last seen (F-51). That
// must not change the output.
static bool from_hal(pid_t client) {
    struct proc_bsdshortinfo info;
    return client > 0 &&
           proc_pidinfo(client, PROC_PIDT_SHORTBSDINFO, 0, &info, sizeof info) == sizeof info &&
           info.pbsi_uid == getuid();
}

// With the lock held.
static OSStatus client_sets_rate(uint32_t rate) {
    vspk_link *link = vspk_io_acquire_link(&state.io);
    const bool router =
        link && state.connected && vspk_load_u64(&link->shared->broker.router) != 0;
    const vspk_rate_action action =
        vspk_follow_client_rate(&state.follow, &state.device, rate, router);
    if (action == VSPK_RATE_ASK_ROUTER)
        vspk_store_u64(&link->shared->driver.rate_request,
                       vspk_rate_request_pack(rate, ++link->rate_request_counter));
    vspk_io_release_link(&state.io);
    if (action == VSPK_RATE_ASK_ROUTER)
        dispatch_async(state.control, ^{ send_notify(NOTIFY_TRIES); });
    if (action == VSPK_RATE_CHANGE_DEVICE) schedule_look();
    return action == VSPK_RATE_REFUSE ? kAudioHardwareIllegalOperationError : 0;
}

static OSStatus driver_set_data(AudioServerPlugInDriverRef driver, AudioObjectID object,
                                pid_t client, const AudioObjectPropertyAddress *address,
                                UInt32 qualifier_size, const void *qualifier, UInt32 size,
                                const void *data) {
    (void)qualifier_size, (void)qualifier;
    if (driver_check(driver)) return kAudioHardwareBadObjectError;
    vspk_change change;
    bool changed = false;
    const bool restoring =
        (object == VSPK_OBJECT_DEVICE || object == VSPK_OBJECT_STREAM) && from_hal(client);
    lock();
    OSStatus status =
        vspk_property_set(&state.device, object, address, size, data, &change);
    if (status == 0) {
        switch (change.kind) {
        case VSPK_SET_NOTHING: break;
        case VSPK_SET_RATE:
            if (!restoring) status = client_sets_rate(change.rate);
            break;
        case VSPK_SET_VOLUME:
            changed = state.device.volume != change.volume;
            state.device.volume = change.volume;
            break;
        case VSPK_SET_MUTE:
            changed = state.device.muted != change.on;
            state.device.muted = change.on;
            break;
        case VSPK_SET_STREAM_ACTIVE:
            changed = state.device.stream_active != change.on;
            state.device.stream_active = change.on;
            break;
        }
    }
    if (changed && change.kind != VSPK_SET_STREAM_ACTIVE) {
        vspk_io_publish_volume(&state.io, vspk_volume_to_gain(state.device.volume),
                               state.device.muted);
        if (!state.save_scheduled) {
            state.save_scheduled = true;
            dispatch_after(after_ms(SAVE_DELAY_MS), state.control, ^{ save_volume(); });
        }
    }
    unlock();
    if (status == 0 && change.kind == VSPK_SET_RATE)
        os_log(state.log, "process %d sets %u Hz%{public}s", (int)client, change.rate,
               restoring ? "; ignored, it is the HAL" : "");
    if (!changed) return status;

    const AudioObjectPropertyAddress first = *address;
    dispatch_async(state.control, ^{
        const bool volume = object == VSPK_OBJECT_VOLUME;
        const AudioObjectPropertyAddress addresses[2] = {
            {volume ? kAudioLevelControlPropertyScalarValue : first.mSelector,
             kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
            {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal,
             kAudioObjectPropertyElementMain}};
        announce(object, volume ? 2 : 1, addresses);
    });
    return kAudioHardwareNoError;
}

// ------------------------------------------------------------------------------------------------
// IO

// Never waits for the router (F-20).
static OSStatus driver_start_io(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                UInt32 client) {
    const OSStatus status = device_check(driver, device);
    if (status) return status;
    lock();
    if (state.io_count++ == 0)
        vspk_io_start(&state.io, state.device.rate, mach_absolute_time());
    const uint64_t count = state.io_count;
    unlock();
    os_log_info(state.log, "client %u starts IO, %llu running", client, count);
    return kAudioHardwareNoError;
}

static OSStatus driver_stop_io(AudioServerPlugInDriverRef driver, AudioObjectID device,
                               UInt32 client) {
    const OSStatus status = device_check(driver, device);
    if (status) return status;
    vspk_io_statistics now = {0};
    lock();
    if (state.io_count == 0) {
        unlock();
        return kAudioHardwareNotRunningError;
    }
    if (--state.io_count == 0) {
        vspk_io_stop(&state.io);
        now = vspk_io_read_statistics(&state.io);
    }
    const uint64_t count = state.io_count;
    const bool hidden = !state.device.present;
    unlock();
    if (count == 0 && hidden) schedule_look();
    os_log_info(state.log,
                "client %u stops IO, %llu running; since attaching %llu cycles, %llu frames of "
                "gaps, %llu dropped; origin %lld, largest error %.1f frames",
                client, count, now.cycles, now.gap_frames, now.dropped_frames, now.host_offset,
                now.largest_error);
    return kAudioHardwareNoError;
}

static OSStatus driver_zero_time_stamp(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                       UInt32 client, Float64 *sample_time, UInt64 *host_time,
                                       UInt64 *seed) {
    (void)client;
    const OSStatus status = device_check(driver, device);
    if (status) return status;
    const vspk_clock_pair pair = vspk_io_zero_time_stamp(&state.io, mach_absolute_time());
    *sample_time = (Float64)pair.sample;
    *host_time = pair.host;
    *seed = 1;  // the time line never jumps; its rate changes too slowly to matter (F-13)
    return kAudioHardwareNoError;
}

static OSStatus driver_will_do_io(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                  UInt32 client, UInt32 operation, Boolean *will_do,
                                  Boolean *in_place) {
    (void)client;
    if (will_do) *will_do = operation == kAudioServerPlugInIOOperationWriteMix;
    if (in_place) *in_place = true;
    return device_check(driver, device);
}

static OSStatus driver_io_boundary(AudioServerPlugInDriverRef driver, AudioObjectID device,
                                   UInt32 client, UInt32 operation, UInt32 frames,
                                   const AudioServerPlugInIOCycleInfo *cycle) {
    (void)client, (void)operation, (void)frames, (void)cycle;
    return device_check(driver, device);
}

static OSStatus driver_do_io(AudioServerPlugInDriverRef driver, AudioObjectID device,
                             AudioObjectID stream, UInt32 client, UInt32 operation, UInt32 frames,
                             const AudioServerPlugInIOCycleInfo *cycle, void *main_buffer,
                             void *secondary_buffer) {
    (void)client, (void)secondary_buffer;
    const OSStatus status = device_check(driver, device);
    if (status) return status;
    if (stream != VSPK_OBJECT_STREAM) return kAudioHardwareBadObjectError;
    if (operation != kAudioServerPlugInIOOperationWriteMix || !main_buffer || !cycle)
        return kAudioHardwareNoError;
    const AudioTimeStamp *time = &cycle->mOutputTime;
    vspk_io_write(&state.io,
                  time->mFlags & kAudioTimeStampSampleTimeValid ? time->mSampleTime
                                                                : (double)__builtin_nanf(""),
                  time->mFlags & kAudioTimeStampHostTimeValid ? time->mHostTime : 0,
                  (const float *)main_buffer, frames);
    return kAudioHardwareNoError;
}

// ------------------------------------------------------------------------------------------------

static AudioServerPlugInDriverInterface interface = {
    .QueryInterface = driver_query_interface,
    .AddRef = driver_add_ref,
    .Release = driver_release,
    .Initialize = driver_initialize,
    .CreateDevice = driver_create_device,
    .DestroyDevice = driver_destroy_device,
    .AddDeviceClient = driver_device_client,
    .RemoveDeviceClient = driver_device_client,
    .PerformDeviceConfigurationChange = driver_perform_change,
    .AbortDeviceConfigurationChange = driver_abort_change,
    .HasProperty = driver_has_property,
    .IsPropertySettable = driver_is_settable,
    .GetPropertyDataSize = driver_get_size,
    .GetPropertyData = driver_get_data,
    .SetPropertyData = driver_set_data,
    .StartIO = driver_start_io,
    .StopIO = driver_stop_io,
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
