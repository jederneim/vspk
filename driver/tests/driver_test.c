// SPDX-License-Identifier: BSL-1.0
//
// Runs the whole driver in this process, without coreaudiod: this file plays the HAL and the
// router, and starts a real broker as this user.
//
//   driver_test TEST_BROKER

#include <CoreAudio/AudioServerPlugIn.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "properties.h"
#include "vspk/client.h"

void *VspkDriverCreate(CFAllocatorRef allocator, CFUUIDRef type);
const char *vspk_driver_service;

extern char **environ;

static AudioServerPlugInDriverRef driver;
static const char *broker_path;
static char directory[128], service[64];
static double ticks_per_second;

static double seconds_since(uint64_t start) {
    return (double)(mach_absolute_time() - start) / ticks_per_second;
}

// Waits up to 5 s.
#define EVENTUALLY(condition)                                                        \
    do {                                                                             \
        const uint64_t eventually_start = mach_absolute_time();                      \
        while (!(condition) && seconds_since(eventually_start) < 5) usleep(2000);    \
        CHECK(condition);                                                            \
    } while (0)

// ---- The broker

static pid_t broker_pid;
static int broker_input;

static void start_broker(void) {
    int ends[2];
    posix_spawn_file_actions_t actions;
    char user[32];
    snprintf(user, sizeof user, "%s", getlogin() ? getlogin() : "");
    const char *name = getenv("USER");
    char *arguments[] = {(char *)(uintptr_t)broker_path, service, directory,
                         (char *)(uintptr_t)(name ? name : user), NULL};
    CHECK(pipe(ends) == 0);
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, ends[0], 0);
    posix_spawn_file_actions_addclose(&actions, ends[0]);
    posix_spawn_file_actions_addclose(&actions, ends[1]);
    CHECK(posix_spawn(&broker_pid, broker_path, &actions, NULL, arguments, environ) == 0);
    posix_spawn_file_actions_destroy(&actions);
    close(ends[0]);
    broker_input = ends[1];
}

static void kill_broker(void) {
    kill(broker_pid, SIGKILL);
    waitpid(broker_pid, NULL, 0);
    close(broker_input);
}

// ---- The HAL

typedef enum { PERFORM, REFUSE, ABORT } change_answer;

static pthread_mutex_t storage_lock = PTHREAD_MUTEX_INITIALIZER;
static CFMutableDictionaryRef storage;
static atomic_int list_changes, format_changes, volume_changes, mute_changes, requests, performed;
static atomic_int next_answer;
static atomic_bool io_wanted, io_runs;
static pthread_t io_thread;

static OSStatus get(AudioObjectID object, AudioObjectPropertySelector selector,
                    AudioObjectPropertyScope scope, UInt32 capacity, UInt32 *size, void *data) {
    const AudioObjectPropertyAddress address = {selector, scope, kAudioObjectPropertyElementMain};
    return (*driver)->GetPropertyData(driver, object, 0, &address, 0, NULL, capacity, size, data);
}
static bool present(void) {
    AudioObjectID device = 0;
    UInt32 size = 0;
    CHECK(get(kAudioObjectPlugInObject, kAudioPlugInPropertyDeviceList,
              kAudioObjectPropertyScopeGlobal, sizeof device, &size, &device) == 0);
    CHECK(size == 0 || (size == sizeof device && device == VSPK_OBJECT_DEVICE));
    return size != 0;
}
static double rate(void) {
    Float64 value = 0;
    UInt32 size = 0;
    CHECK(get(VSPK_OBJECT_DEVICE, kAudioDevicePropertyNominalSampleRate,
              kAudioObjectPropertyScopeGlobal, sizeof value, &size, &value) == 0);
    return value;
}
static UInt32 latency(void) {
    UInt32 value = 0, size = 0;
    CHECK(get(VSPK_OBJECT_DEVICE, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput,
              sizeof value, &size, &value) == 0);
    return value;
}
static UInt32 offered_rates(void) {
    AudioValueRange ranges[VSPK_MAX_RATES];
    UInt32 size = 0;
    CHECK(get(VSPK_OBJECT_DEVICE, kAudioDevicePropertyAvailableNominalSampleRates,
              kAudioObjectPropertyScopeGlobal, sizeof ranges, &size, ranges) == 0);
    return size / (UInt32)sizeof *ranges;
}
static pid_t client;  // who sets a property
static OSStatus set(AudioObjectID object, AudioObjectPropertySelector selector, UInt32 size,
                    const void *data) {
    const AudioObjectPropertyAddress address = {selector, kAudioObjectPropertyScopeGlobal,
                                                kAudioObjectPropertyElementMain};
    return (*driver)->SetPropertyData(driver, object, client, &address, 0, NULL, size, data);
}

static OSStatus host_changed(AudioServerPlugInHostRef host, AudioObjectID object, UInt32 count,
                             const AudioObjectPropertyAddress *addresses) {
    (void)host;
    (void)present();  // the HAL may read properties from within this call
    for (UInt32 i = 0; i < count; i++) {
        switch (addresses[i].mSelector) {
        case kAudioPlugInPropertyDeviceList: list_changes++; break;
        case kAudioDevicePropertyAvailableNominalSampleRates: format_changes++; break;
        case kAudioLevelControlPropertyScalarValue: volume_changes++; break;
        case kAudioBooleanControlPropertyValue: mute_changes++; break;
        default: break;
        }
    }
    CHECK(object != 0);
    return 0;
}
static OSStatus host_read(AudioServerPlugInHostRef host, CFStringRef key, CFPropertyListRef *out) {
    (void)host;
    pthread_mutex_lock(&storage_lock);
    *out = CFDictionaryGetValue(storage, key);
    if (*out) CFRetain(*out);
    pthread_mutex_unlock(&storage_lock);
    return 0;
}
static OSStatus host_write(AudioServerPlugInHostRef host, CFStringRef key, CFPropertyListRef data) {
    (void)host;
    pthread_mutex_lock(&storage_lock);
    CFDictionarySetValue(storage, key, data);
    pthread_mutex_unlock(&storage_lock);
    return 0;
}
static OSStatus host_delete(AudioServerPlugInHostRef host, CFStringRef key) {
    (void)host, (void)key;
    return kAudioHardwareUnsupportedOperationError;
}

// A block's first channel counts frames from the start of the thread; channel c adds c / 16.
#define BLOCK 512
static void *io_main(void *unused) {
    static float block[BLOCK * VSPK_CHANNELS];
    AudioServerPlugInIOCycleInfo cycle;
    Float64 zero_sample = 0;
    UInt64 zero_host = 0, seed = 0;
    int64_t next = 1024;
    uint32_t written = 0;
    (void)unused;
    memset(&cycle, 0, sizeof cycle);
    cycle.mOutputTime.mFlags = kAudioTimeStampSampleHostTimeValid;
    while (io_wanted) {
        CHECK((*driver)->GetZeroTimeStamp(driver, VSPK_OBJECT_DEVICE, 1, &zero_sample, &zero_host,
                                          &seed) == 0);
        const double per_frame = ticks_per_second / rate();
        const double now =
            zero_sample + ((double)mach_absolute_time() - (double)zero_host) / per_frame;
        // Blocks are written 512 frames ahead.
        while ((double)next < now + BLOCK) {
            for (uint32_t f = 0; f < BLOCK; f++, written++)
                for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
                    block[f * VSPK_CHANNELS + c] =
                        (float)(written % 65536 + 1) + (float)c / 16;
            cycle.mOutputTime.mSampleTime = (double)next;
            cycle.mOutputTime.mHostTime =
                zero_host + (uint64_t)(int64_t)(((double)next - zero_sample) * per_frame);
            CHECK((*driver)->DoIOOperation(driver, VSPK_OBJECT_DEVICE, VSPK_OBJECT_STREAM, 1,
                                           kAudioServerPlugInIOOperationWriteMix, BLOCK, &cycle,
                                           block, NULL) == 0);
            next += BLOCK;
        }
        usleep(3000);
    }
    return NULL;
}
static void start_io(void) {
    CHECK((*driver)->StartIO(driver, VSPK_OBJECT_DEVICE, 1) == 0);
    io_wanted = true;
    CHECK(pthread_create(&io_thread, NULL, io_main, NULL) == 0);
    io_runs = true;
}
static void stop_io(void) {
    io_wanted = false;
    pthread_join(io_thread, NULL);
    CHECK((*driver)->StopIO(driver, VSPK_OBJECT_DEVICE, 1) == 0);
    io_runs = false;
}

static OSStatus host_request(AudioServerPlugInHostRef host, AudioObjectID device, UInt64 action,
                             void *info) {
    (void)host;
    requests++;
    const int answer = atomic_exchange(&next_answer, PERFORM);
    if (answer == REFUSE) return kAudioHardwareUnspecifiedError;
    if (answer == ABORT)
        return (*driver)->AbortDeviceConfigurationChange(driver, device, action, info);
    const bool running = io_runs;
    if (running) stop_io();
    CHECK((*driver)->PerformDeviceConfigurationChange(driver, device, action, info) == 0);
    if (running) start_io();
    performed++;
    return 0;
}

static const AudioServerPlugInHostInterface host = {
    .PropertiesChanged = host_changed,
    .CopyFromStorage = host_read,
    .WriteToStorage = host_write,
    .DeleteFromStorage = host_delete,
    .RequestDeviceConfigurationChange = host_request,
};

// ---- The router

static vspk_record_writer config_writer;

static void attach_router(vspk_attachment *router) {
    const uint64_t start = mach_absolute_time();
    int32_t status;
    do {
        status = vspk_client_attach(service, VSPK_ROLE_ROUTER, 5000, router);
        if (status) usleep(20000);
    } while (status && seconds_since(start) < 10);
    CHECK(status == 0);
    vspk_record_writer_init(&config_writer, mach_absolute_time());
    EVENTUALLY(vspk_load_u64(&router->shared->broker.driver) != 0);
}

static void publish(const vspk_attachment *router, uint32_t output_rate, uint32_t latency_frames) {
    const vspk_config config = {.configured = output_rate != 0,
                                .rate_count = 3,
                                .rates = {44100, 48000, 96000},
                                .output_rate = output_rate,
                                .latency_frames = latency_frames};
    vspk_config_store(router->shared, &config_writer, &config);
    CHECK(vspk_client_notify(router) == KERN_SUCCESS);
}

// Waits for a start other than *start, and checks that the sound arrives where it says.
static void check_sound(const vspk_shared *s, uint64_t *start, double expected_rate) {
    static float frames[4096 * VSPK_CHANNELS];
    vspk_timeline t = {0};
    EVENTUALLY(vspk_timeline_load(s, &t) == VSPK_LOAD_OK && t.start != *start &&
               t.sample_rate == expected_rate);
    CHECK(t.start > *start);
    CHECK(vspk_load_u32(&s->driver.io_running) == 1);
    CHECK(vspk_load_u64(&s->positions.write_end) >= t.start_position);
    *start = t.start;
    EVENTUALLY(vspk_load_u64(&s->positions.write_end) > t.start_position + 8192);

    const uint64_t end = vspk_load_u64(&s->positions.write_end);
    const vspk_ring_read_result result = vspk_ring_read(s, end - 4096, frames, 4096);
    CHECK(result.late == 0 && result.lost == 0);
    for (uint32_t f = 0; f < 4096; f++) {
        CHECK(frames[f * VSPK_CHANNELS] >= 1);
        if (f > 0 && frames[f * VSPK_CHANNELS] != 1)
            CHECK(frames[f * VSPK_CHANNELS] == frames[(f - 1) * VSPK_CHANNELS] + 1);
        for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
            CHECK(frames[f * VSPK_CHANNELS + c] == frames[f * VSPK_CHANNELS] + (float)c / 16);
    }
    // Blocks are written 512 to 1024 frames ahead of the time line, and it may take a moment.
    CHECK(vspk_timeline_load(s, &t) == VSPK_LOAD_OK);
    const int64_t ahead =
        vspk_timeline_sample(&t, vspk_load_u64(&s->positions.write_end)) - t.anchor_sample -
        (int64_t)vspk_timeline_frames_since_anchor(&t, mach_absolute_time());
    CHECK(ahead > -8192 && ahead <= 1024 + BLOCK);
}

static unsigned count_ports(void) {
    mach_port_name_array_t names = NULL;
    mach_port_type_array_t types = NULL;
    mach_msg_type_number_t name_count = 0, type_count = 0;
    CHECK(mach_port_names(mach_task_self(), &names, &name_count, &types, &type_count) == 0);
    vm_deallocate(mach_task_self(), (vm_address_t)names, name_count * sizeof *names);
    vm_deallocate(mach_task_self(), (vm_address_t)types, type_count * sizeof *types);
    return name_count;
}

static void remove_directory(void) {
    char path[256];
    if (broker_pid > 0) kill(broker_pid, SIGKILL);
    snprintf(path, sizeof path, "%s/router.req", directory);
    unlink(path);
    snprintf(path, sizeof path, "%s/state.plist", directory);
    unlink(path);
    rmdir(directory);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    broker_path = argv[1];
    mach_timebase_info_data_t timebase;
    mach_timebase_info(&timebase);
    ticks_per_second = 1e9 * timebase.denom / timebase.numer;
    setvbuf(stdout, NULL, _IOLBF, 0);

    snprintf(directory, sizeof directory, "/tmp/vspk-driver-test.XXXXXX");
    CHECK(mkdtemp(directory) && chmod(directory, 0755) == 0);
    atexit(remove_directory);
    snprintf(service, sizeof service, "vspk.driver-test.%d", (int)getpid());
    vspk_driver_service = service;
    char path[256];
    snprintf(path, sizeof path, "%s/router.req", directory);
    FILE *requirement = fopen(path, "w");
    CHECK(requirement);
    fputs("identifier \"io.github.jederneim.vspk.test.driver\"\n", requirement);
    CHECK(fclose(requirement) == 0 && chmod(path, 0644) == 0);

    const Float32 saved_volume = 0.5f;
    storage = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                        &kCFTypeDictionaryValueCallBacks);
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberFloat32Type, &saved_volume);
    CFDictionarySetValue(storage, CFSTR("volume"), number);
    CFDictionarySetValue(storage, CFSTR("muted"), kCFBooleanTrue);

    // Without a broker the driver initializes at once, and works.
    driver = (AudioServerPlugInDriverRef)VspkDriverCreate(NULL, kAudioServerPlugInTypeUUID);
    CHECK(driver);
    uint64_t start = mach_absolute_time();
    CHECK((*driver)->Initialize(driver, &host) == 0);
    CHECK(seconds_since(start) < 0.5);
    usleep(200000);
    CHECK(!present() && list_changes == 0);
    puts("ok   without a broker: hidden");

    start_broker();
    vspk_attachment router;
    attach_router(&router);
    usleep(100000);
    CHECK(!present() && list_changes == 0);
    puts("ok   not configured: hidden");

    const vspk_shared *s = router.shared;
    publish(&router, 48000, 1000);
    EVENTUALLY(present() && list_changes == 1 && format_changes == 1);
    CHECK(rate() == 48000 && offered_rates() == 3 && latency() == 1000 && requests == 0);
    puts("ok   configured: appears");

    // Volume and mute come from the storage, and go back there.
    CHECK(fabsf(vspk_volume_load(s) - 0.125f) < 1e-6f && vspk_load_u32(&s->driver.muted) == 1);
    const Float32 volume = 0.25f;
    const UInt32 off = 0;
    CHECK(set(VSPK_OBJECT_VOLUME, kAudioLevelControlPropertyScalarValue, 4, &volume) == 0);
    CHECK(set(VSPK_OBJECT_MUTE, kAudioBooleanControlPropertyValue, 4, &off) == 0);
    CHECK(fabsf(vspk_volume_load(s) - 0.015625f) < 1e-6f && vspk_load_u32(&s->driver.muted) == 0);
    EVENTUALLY(volume_changes == 1 && mute_changes == 1);
    usleep(400000);
    CFPropertyListRef value = NULL;
    Float32 stored = 0;
    host_read(&host, CFSTR("volume"), &value);
    CHECK(value && CFNumberGetValue((CFNumberRef)value, kCFNumberFloat32Type, &stored));
    CHECK(stored == volume);
    host_read(&host, CFSTR("muted"), &value);
    CHECK(value == kCFBooleanFalse);
    puts("ok   volume and mute: restored, published, announced, saved");

    uint64_t sound = 0;
    for (int i = 0; i < 3; i++) {
        start_io();
        check_sound(s, &sound, 48000);
        stop_io();
        CHECK(vspk_load_u32(&s->driver.io_running) == 0);
    }
    puts("ok   3 starts: the sound is where the time line says");

    // The router decides about the rate.
    start_io();
    check_sound(s, &sound, 48000);
    Float64 wanted = 44100;
    const uint64_t request = vspk_load_u64(&s->driver.rate_request);
    CHECK(set(VSPK_OBJECT_DEVICE, kAudioDevicePropertyNominalSampleRate, 8, &wanted) == 0);
    // Not checked here: that the router is notified. The broker tells clients apart by process, and
    // takes this one for the router.
    CHECK(vspk_rate_request_rate(vspk_load_u64(&s->driver.rate_request)) == 44100);
    CHECK(vspk_rate_request_counter(vspk_load_u64(&s->driver.rate_request)) ==
          vspk_rate_request_counter(request) + 1);
    CHECK(rate() == 48000 && requests == 0);
    // The driver takes processes of its own user for coreaudiod, which only restores an old rate.
    const uint64_t served = vspk_load_u64(&s->driver.rate_request);
    client = getpid();
    CHECK(set(VSPK_OBJECT_DEVICE, kAudioDevicePropertyNominalSampleRate, 8, &wanted) == 0);
    client = 0;
    CHECK(vspk_load_u64(&s->driver.rate_request) == served);
    wanted = 22050;
    CHECK(set(VSPK_OBJECT_DEVICE, kAudioDevicePropertyNominalSampleRate, 8, &wanted) != 0);
    publish(&router, 44100, 900);
    EVENTUALLY(performed == 1);
    CHECK(rate() == 44100 && latency() == 900 && requests == 1);
    check_sound(s, &sound, 44100);
    puts("ok   rate change through the router");

    next_answer = REFUSE;
    publish(&router, 48000, 1000);
    EVENTUALLY(performed == 2);
    CHECK(requests == 3 && rate() == 48000);
    next_answer = ABORT;
    publish(&router, 44100, 900);
    EVENTUALLY(performed == 3);
    CHECK(requests == 5 && rate() == 44100);
    check_sound(s, &sound, 44100);
    puts("ok   a refused and an aborted change are tried again");

    // Without a router nobody else can.
    vspk_client_detach(&router);
    vspk_attachment monitor;
    CHECK(vspk_client_attach(service, VSPK_ROLE_MONITOR, 5000, &monitor) == 0);
    s = monitor.shared;
    EVENTUALLY(vspk_load_u64(&s->broker.router) == 0);
    wanted = 96000;
    CHECK(set(VSPK_OBJECT_DEVICE, kAudioDevicePropertyNominalSampleRate, 8, &wanted) == 0);
    EVENTUALLY(performed == 4);
    CHECK(rate() == 96000);
    check_sound(s, &sound, 96000);
    usleep(200000);
    CHECK(rate() == 96000 && performed == 4);
    puts("ok   rate change without a router");

    // A router that comes decides again, although its configuration is the old one.
    attach_router(&router);
    EVENTUALLY(performed == 5 && rate() == 44100);
    check_sound(s, &sound, 44100);
    vspk_client_detach(&monitor);
    vspk_client_detach(&router);
    puts("ok   the device follows a router that attaches");

    // The broker dies during IO, again and again.
    unsigned ports = 0;
    for (int i = 0; i < 6; i++) {
        kill_broker();
        usleep(50000);
        start_broker();
        attach_router(&router);
        check_sound(router.shared, &sound, 44100);
        CHECK(fabsf(vspk_volume_load(router.shared) - 0.015625f) < 1e-6f);
        vspk_client_detach(&router);
        if (i == 1) ports = count_ports();
    }
    CHECK(count_ports() <= ports + 1);
    CHECK(performed == 5 && latency() == 900 && present());
    puts("ok   the broker dies 6 times during IO: the sound goes on, nothing leaks");

    // Garbage, everywhere the driver looks, while it runs.
    attach_router(&router);
    uint32_t *words = (uint32_t *)router.shared;
    uint32_t random = 1;
    for (int round = 0; round < 300; round++) {
        const size_t count = round % 10 ? 896 / 4 : sizeof(vspk_shared) / 4;
        for (size_t i = 0; i < count; i++) {
            random = random * 1664525 + 1013904223;
            vspk_store_u32(&words[i], round % 3 == 2 ? 0xffffffffu : random ^ random >> 16);
        }
        vspk_client_notify(&router);
        usleep(3000);
        (void)rate();
    }
    vspk_client_detach(&router);
    kill_broker();
    start_broker();
    attach_router(&router);
    publish(&router, 48000, 1000);
    EVENTUALLY(present() && rate() == 48000);
    check_sound(router.shared, &sound, 48000);
    stop_io();
    puts("ok   garbage in the memory: survived, and works again with new memory");

    // Hidden, with IO running, and back at another rate. The HAL stops IO when it notices.
    int lists = list_changes, formats = format_changes, done = performed;
    start_io();
    check_sound(router.shared, &sound, 48000);
    publish(&router, 0, 0);
    EVENTUALLY(!present() && list_changes == lists + 1);
    publish(&router, 96000, 2000);
    usleep(300000);
    CHECK(!present() && rate() == 48000);
    stop_io();
    EVENTUALLY(present() && list_changes == lists + 2 && format_changes == formats + 1);
    CHECK(rate() == 96000 && latency() == 2000 && performed == done);
    start_io();
    check_sound(router.shared, &sound, 96000);
    puts("ok   unconfigured during IO, and configured again at another rate");

    // And if the HAL never does, the device comes back all the same, and asks for the change.
    lists = list_changes;
    publish(&router, 0, 0);
    EVENTUALLY(!present() && list_changes == lists + 1);
    publish(&router, 44100, 900);
    EVENTUALLY(present() && performed == done + 1);
    CHECK(rate() == 44100 && latency() == 900);
    check_sound(router.shared, &sound, 44100);
    stop_io();
    puts("ok   the same without StopIO");

    vspk_client_detach(&router);
    puts("all checks passed");
    return 0;
}
