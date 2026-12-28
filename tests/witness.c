// SPDX-License-Identifier: BSL-1.0
//
// Watches a machine beside the router, and has nothing to do with it: whether threads with realtime scheduling
// wake up when they should, and whether a silent client of a device is called without a gap. If they stop
// too when the router misses frames, the machine had paused (docs/FINDINGS.md F-127).
//
//   vspk-witness SECONDS [UID [FRAMES]]
//
// There is one thread for each processor, all waking up at the same time, because a virtual machine can lose a
// single one of its processors for a while. FRAMES is the IO buffer of the client, by default as it is; a
// small one notices more.
//
// Prints a line for each trouble, with the time of its end in seconds since 1970:
//   TIME wake MS          a thread woke up so many ms late, at least 3
//   TIME cycle FRAMES     so many frames of the device were skipped between two callbacks
//   TIME late MS          a callback came so many ms after the one before, more than twice the usual time
//   TIME end CALLBACKS    at the end
// To run on a device with an input, it must be a job in the user's session (F-40, F-41).

#include <CoreAudio/CoreAudio.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#define SLEEPERS  32  // at the most
#define PERIOD_MS 5.0
#define LATE_MS   3.0
#define SLOTS     1024u

typedef struct {
    const char *what;
    uint64_t host;
    double value;
} trouble;

// One writer each, read by the main thread.
typedef struct {
    trouble slots[SLOTS];
    _Atomic uint32_t written;
    uint32_t read;
} queue;

static queue queues[SLEEPERS + 1];  // the last one is the client's
static uint64_t first_wake;
static double ticks_per_ms;
static atomic_ulong callbacks;

static void put(queue *q, const char *what, uint64_t host, double value) {
    const uint32_t n = atomic_load_explicit(&q->written, memory_order_relaxed);
    q->slots[n % SLOTS] = (trouble){what, host, value};
    atomic_store_explicit(&q->written, n + 1, memory_order_release);
}

static double wall(uint64_t host) {
    struct timeval now;
    gettimeofday(&now, NULL);
    return (double)now.tv_sec + now.tv_usec / 1e6 -
           ((double)mach_absolute_time() - (double)host) / ticks_per_ms / 1000;
}

static void print_all(void) {
    for (int i = 0; i <= SLEEPERS; i++) {
        queue *const q = &queues[i];
        const uint32_t end = atomic_load_explicit(&q->written, memory_order_acquire);
        if (end - q->read > SLOTS) q->read = end - SLOTS;
        for (; q->read != end; q->read++) {
            const trouble *const t = &q->slots[q->read % SLOTS];
            printf("%.3f %s %.1f\n", wall(t->host), t->what, t->value);
        }
    }
}

static void *sleeper(void *own) {
    // As audio threads are scheduled, but with next to nothing to do.
    thread_time_constraint_policy_data_t policy = {
        .period = (uint32_t)(PERIOD_MS * ticks_per_ms),
        .computation = (uint32_t)(0.1 * ticks_per_ms),
        .constraint = (uint32_t)(1.0 * ticks_per_ms),
        .preemptible = 1};
    if (thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                          (thread_policy_t)&policy, THREAD_TIME_CONSTRAINT_POLICY_COUNT))
        fputs("no realtime scheduling\n", stderr);
    uint64_t next = first_wake;
    for (;;) {
        next += (uint64_t)(PERIOD_MS * ticks_per_ms);
        mach_wait_until(next);
        const uint64_t woke = mach_absolute_time();
        const double late = (double)(woke - next) / ticks_per_ms;
        if (late < LATE_MS) continue;
        put(own, "wake", woke, late);
        while (next < woke) next += (uint64_t)(PERIOD_MS * ticks_per_ms);
    }
    return NULL;
}

static OSStatus silent(AudioObjectID device, const AudioTimeStamp *now, const AudioBufferList *input,
                       const AudioTimeStamp *input_time, AudioBufferList *output,
                       const AudioTimeStamp *output_time, void *own) {
    (void)device, (void)input, (void)input_time;
    static double expected, usual;
    static uint64_t before;
    UInt32 frames = 0;
    for (UInt32 i = 0; i < output->mNumberBuffers; i++) {
        AudioBuffer *const b = &output->mBuffers[i];
        memset(b->mData, 0, b->mDataByteSize);
        frames = b->mDataByteSize / (UInt32)sizeof(float) / b->mNumberChannels;
    }
    const uint64_t host = now->mHostTime ? now->mHostTime : mach_absolute_time();
    if (atomic_fetch_add(&callbacks, 1) > 0) {
        const double gap = (double)(host - before) / ticks_per_ms;
        if (output_time->mSampleTime != expected)
            put(own, "cycle", host, output_time->mSampleTime - expected);
        else if (usual > 0 && gap > 2 * usual)
            put(own, "late", host, gap);
        usual = usual > 0 ? usual + (gap - usual) / 100 : gap;
    }
    before = host;
    expected = output_time->mSampleTime + frames;
    return noErr;
}

static int set_buffer(AudioObjectID device, UInt32 frames) {
    const AudioObjectPropertyAddress address = {kAudioDevicePropertyBufferFrameSize,
                                                kAudioObjectPropertyScopeGlobal,
                                                kAudioObjectPropertyElementMain};
    return !AudioObjectSetPropertyData(device, &address, 0, NULL, sizeof frames, &frames);
}

int main(int argc, char **argv) {
    const double seconds = argc > 1 ? atof(argv[1]) : 0;
    if (seconds <= 0) {
        fputs("usage: vspk-witness SECONDS [UID [FRAMES]]\n", stderr);
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    ticks_per_ms = 1e6 * base.denom / base.numer;
    AudioObjectID device = kAudioObjectUnknown;
    AudioDeviceIOProcID procedure = NULL;
    if (argc > 2) {
        CFStringRef const uid = CFStringCreateWithCString(NULL, argv[2], kCFStringEncodingUTF8);
        const AudioObjectPropertyAddress address = {kAudioHardwarePropertyTranslateUIDToDevice,
                                                    kAudioObjectPropertyScopeGlobal,
                                                    kAudioObjectPropertyElementMain};
        UInt32 size = sizeof device;
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof uid, &uid, &size,
                                       &device) || device == kAudioObjectUnknown ||
            (argc > 3 && !set_buffer(device, (UInt32)atoi(argv[3]))) ||
            AudioDeviceCreateIOProcID(device, silent, &queues[SLEEPERS], &procedure) ||
            AudioDeviceStart(device, procedure)) {
            fputs("the device cannot be used\n", stderr);
            return 1;
        }
        CFRelease(uid);
    }
    first_wake = mach_absolute_time() + (uint64_t)(PERIOD_MS * ticks_per_ms);
    const long processors = sysconf(_SC_NPROCESSORS_ONLN);
    for (long i = 0; i < processors && i < SLEEPERS; i++) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, sleeper, &queues[i])) return 1;
    }
    const uint64_t end = mach_absolute_time() + (uint64_t)(seconds * 1000 * ticks_per_ms);
    while (mach_absolute_time() < end) {
        usleep(200000);
        print_all();
    }
    if (procedure) AudioDeviceStop(device, procedure);
    print_all();
    printf("%.3f end %lu\n", wall(mach_absolute_time()), atomic_load(&callbacks));
    return 0;
}
