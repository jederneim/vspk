// SPDX-License-Identifier: BSL-1.0
//
// Plays test tones to an output device, and shows and sets what a client can see of one. Client
// channel k (from 1) gets a sine of 220 + 110 * (k - 1) Hz, so that a recording shows where each
// channel went (tests/analyze_wav.py). Refuses devices that have an input, because they would ask
// for microphone access (F-40).

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <math.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_DEVICE "io.github.jederneim.vspk.driver.speakers"
#define MAX_CHANNELS   8u

static const char usage_text[] =
    "usage: vspk-tone [--device UID] [--channels N | --layout NAME] [--gain G] [--seconds S]\n"
    "                 [--buffer FRAMES]        IO buffer of this program, default as it is\n"
    "                 [--only K]               a tone on client channel K alone\n"
    "       vspk-tone [--device UID] --show | --wait-present S | --wait-absent S\n"
    "       vspk-tone [--device UID] --set-rate HZ | --set-volume V | --set-mute 0|1\n"
    "       vspk-tone [--device UID] --set-layout LABEL,...   the speaker setup: AudioChannelLabels, as --show prints\n"
    "                                them, 4294967295 for a channel without a speaker\n"
    "       vspk-tone --default              print the UID of the default output\n"
    "       vspk-tone [--device UID] --set-default\n"
    "       vspk-tone --device UID --wrap NEW_UID     make an aggregate that holds only the device\n"
    "       vspk-tone --device UID --unwrap 1         destroy that aggregate\n"
    "Without a layout, N client channels (default 2) go to the first N device channels.\n"
    "Layouts: stereo mpeg51a mpeg51d mpeg71c wave71\n"
    "Exit code: 0 success, 1 failed, 2 usage, 5 device not found.\n";

static const struct {
    const char *name;
    AudioChannelLayoutTag tag;
} layouts[] = {
    {"stereo", kAudioChannelLayoutTag_Stereo},
    {"mpeg51a", kAudioChannelLayoutTag_MPEG_5_1_A},  // L R C LFE Ls Rs
    {"mpeg51d", kAudioChannelLayoutTag_MPEG_5_1_D},  // C L R Ls Rs LFE
    {"mpeg71c", kAudioChannelLayoutTag_MPEG_7_1_C},  // L R C LFE Ls Rs Rls Rrs
    {"wave71", kAudioChannelLayoutTag_WAVE_7_1},     // L R C LFE Rls Rrs Ls Rs
};

static _Noreturn void usage(void) {
    fputs(usage_text, stderr);
    exit(2);
}
static _Noreturn void fail(const char *what, OSStatus status) {
    fprintf(stderr, "%s: %d\n", what, (int)status);
    exit(1);
}
static void check(const char *what, OSStatus status) {
    if (status) fail(what, status);
}

static AudioObjectPropertyAddress global(AudioObjectPropertySelector selector) {
    return (AudioObjectPropertyAddress){selector, kAudioObjectPropertyScopeGlobal,
                                        kAudioObjectPropertyElementMain};
}
static AudioObjectPropertyAddress output(AudioObjectPropertySelector selector) {
    return (AudioObjectPropertyAddress){selector, kAudioObjectPropertyScopeOutput,
                                        kAudioObjectPropertyElementMain};
}

// ---- Devices

static AudioObjectID find(const char *uid) {
    CFStringRef wanted = CFStringCreateWithCString(NULL, uid, kCFStringEncodingUTF8);
    const AudioObjectPropertyAddress address = global(kAudioHardwarePropertyTranslateUIDToDevice);
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof device;
    check("find device", AudioObjectGetPropertyData(kAudioObjectSystemObject, &address,
                                                    sizeof wanted, &wanted, &size, &device));
    CFRelease(wanted);
    return device;
}

static void print_string(const char *label, AudioObjectID object,
                         AudioObjectPropertyAddress address) {
    CFStringRef string = NULL;
    UInt32 size = sizeof string;
    char text[256] = "?";
    if (AudioObjectGetPropertyData(object, &address, 0, NULL, &size, &string) == 0 && string) {
        CFStringGetCString(string, text, sizeof text, kCFStringEncodingUTF8);
        CFRelease(string);
    }
    printf("%s=%s\n", label, text);
}

static UInt32 get_u32(AudioObjectID object, AudioObjectPropertyAddress address) {
    UInt32 value = 0, size = sizeof value;
    check("read a property", AudioObjectGetPropertyData(object, &address, 0, NULL, &size, &value));
    return value;
}
static Float64 get_rate(AudioObjectID device) {
    const AudioObjectPropertyAddress address = global(kAudioDevicePropertyNominalSampleRate);
    Float64 value = 0;
    UInt32 size = sizeof value;
    check("read the rate", AudioObjectGetPropertyData(device, &address, 0, NULL, &size, &value));
    return value;
}
static UInt32 stream_count(AudioObjectID device, AudioObjectPropertyScope scope) {
    const AudioObjectPropertyAddress address = {kAudioDevicePropertyStreams, scope,
                                                kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    check("list streams", AudioObjectGetPropertyDataSize(device, &address, 0, NULL, &size));
    return size / (UInt32)sizeof(AudioObjectID);
}

static void show(AudioObjectID device) {
    print_string("name", device, global(kAudioObjectPropertyName));
    print_string("uid", device, global(kAudioDevicePropertyDeviceUID));
    print_string("model_uid", device, global(kAudioDevicePropertyModelUID));
    printf("streams=%u out, %u in\n", stream_count(device, kAudioObjectPropertyScopeOutput),
           stream_count(device, kAudioObjectPropertyScopeInput));

    AudioObjectID stream = 0;
    AudioObjectPropertyAddress address = output(kAudioDevicePropertyStreams);
    UInt32 size = sizeof stream;
    check("list streams", AudioObjectGetPropertyData(device, &address, 0, NULL, &size, &stream));
    AudioStreamBasicDescription format;
    size = sizeof format;
    address = global(kAudioStreamPropertyVirtualFormat);
    check("read the format", AudioObjectGetPropertyData(stream, &address, 0, NULL, &size, &format));
    printf("format=%u ch, %u bit%s%s, %.0f Hz\n", format.mChannelsPerFrame, format.mBitsPerChannel,
           format.mFormatFlags & kAudioFormatFlagIsFloat ? " float" : "",
           format.mFormatFlags & kAudioFormatFlagIsNonInterleaved ? "" : " interleaved",
           format.mSampleRate);

    AudioStreamRangedDescription formats[64];
    size = sizeof formats;
    address = global(kAudioStreamPropertyAvailableVirtualFormats);
    check("list formats", AudioObjectGetPropertyData(stream, &address, 0, NULL, &size, formats));
    printf("format_rates=");
    for (UInt32 i = 0; i < size / sizeof *formats; i++)
        printf("%s%.0f", i ? "," : "", formats[i].mSampleRateRange.mMinimum);

    AudioValueRange ranges[64];
    size = sizeof ranges;
    address = global(kAudioDevicePropertyAvailableNominalSampleRates);
    check("list rates", AudioObjectGetPropertyData(device, &address, 0, NULL, &size, ranges));
    printf("\nrates=");
    for (UInt32 i = 0; i < size / sizeof *ranges; i++)
        printf("%s%.0f", i ? "," : "", ranges[i].mMinimum);
    printf("\nrate=%.0f\n", get_rate(device));
    printf("latency=%u\n", get_u32(device, output(kAudioDevicePropertyLatency)));

    union {
        AudioChannelLayout layout;
        char bytes[1024];
    } all;
    size = sizeof all;
    address = output(kAudioDevicePropertyPreferredChannelLayout);
    check("read the layout", AudioObjectGetPropertyData(device, &address, 0, NULL, &size, &all));
    printf("layout=");
    for (UInt32 i = 0; i < all.layout.mNumberChannelDescriptions; i++) {
        AudioChannelDescription *descriptions = all.layout.mChannelDescriptions;
        printf("%s%u", i ? "," : "", descriptions[i].mChannelLabel);
    }
    address = output(kAudioDevicePropertyVolumeScalar);
    Float32 volume = -1, decibels = 0;
    size = sizeof volume;
    AudioObjectGetPropertyData(device, &address, 0, NULL, &size, &volume);
    address = output(kAudioDevicePropertyVolumeDecibels);
    size = sizeof decibels;
    AudioObjectGetPropertyData(device, &address, 0, NULL, &size, &decibels);
    printf("\nvolume=%.4f\nvolume_db=%.2f\n", (double)volume, (double)decibels);
    printf("muted=%u\n", get_u32(device, output(kAudioDevicePropertyMute)));
}

static void set_layout(AudioObjectID device, const char *labels) {
    union {
        AudioChannelLayout layout;
        char bytes[1024];
    } all = {.layout = {.mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions}};
    AudioChannelDescription *const descriptions = all.layout.mChannelDescriptions;
    UInt32 count = 0;
    for (const char *at = labels; count < MAX_CHANNELS; at++) {
        char *end = NULL;
        descriptions[count++].mChannelLabel = (AudioChannelLabel)strtoul(at, &end, 10);
        if (end == at || (*end && *end != ',')) usage();
        at = end;
        if (!*at) break;
    }
    all.layout.mNumberChannelDescriptions = count;
    const AudioObjectPropertyAddress address = output(kAudioDevicePropertyPreferredChannelLayout);
    const UInt32 size =
        (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) + count * sizeof *descriptions);
    check("set the layout", AudioObjectSetPropertyData(device, &address, 0, NULL, size, &all));
}

static double now(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) * 1e-9; }

static int wait_for_presence(const char *uid, bool wanted, double limit) {
    const double start = now();
    while ((find(uid) != kAudioObjectUnknown) != wanted) {
        if (now() - start > limit) {
            puts("timeout");
            return 1;
        }
        usleep(5000);
    }
    printf("after %.0f ms\n", (now() - start) * 1000);
    return 0;
}

// For --wait-present and --wait-absent. A process whose HAL is still being set up when a device comes or goes can miss
// that for good (macOS 12, F-180), so a new one takes over every second. The time already waited is in the environment.
static int wait_in_new_processes(char **argv, const char *uid, bool wanted, double limit) {
    static const char waited_name[] = "VSPK_TONE_WAITED";
    const char *text = getenv(waited_name);
    const double waited = text ? atof(text) : 0, start = now();
    while ((find(uid) != kAudioObjectUnknown) != wanted) {
        const double here = now() - start;
        if (waited + here > limit) {
            puts("timeout");
            return 1;
        }
        if (here > 1) {
            char total[32];
            snprintf(total, sizeof total, "%.6f", waited + here);
            setenv(waited_name, total, 1);
            execv(argv[0], argv);
            perror(argv[0]);
            return 1;
        }
        usleep(5000);
    }
    printf("after %.0f ms\n", (waited + now() - start) * 1000);
    return 0;
}

static void set_rate(AudioObjectID device, Float64 rate) {
    const AudioObjectPropertyAddress address = global(kAudioDevicePropertyNominalSampleRate);
    check("set the rate",
          AudioObjectSetPropertyData(device, &address, 0, NULL, sizeof rate, &rate));
    const double start = now();
    while (get_rate(device) != rate && now() - start < 3) usleep(5000);
    printf("rate=%.0f after %.0f ms\n", get_rate(device), (now() - start) * 1000);
}

// ---- Aggregates. Making and destroying one looks to everybody like a device that comes and goes.

#define WRAP_PREFIX "io.github.jederneim.vspk.test."

static void wrap(const char *member_uid, const char *new_uid) {
    if (strncmp(new_uid, WRAP_PREFIX, strlen(WRAP_PREFIX))) {
        fputs("the new UID must begin with " WRAP_PREFIX "\n", stderr);
        exit(2);
    }
    CFStringRef member = CFStringCreateWithCString(NULL, member_uid, kCFStringEncodingUTF8);
    CFStringRef uid = CFStringCreateWithCString(NULL, new_uid, kCFStringEncodingUTF8);
    const void *key = CFSTR(kAudioSubDeviceUIDKey), *value = member;
    CFDictionaryRef sub_device =
        CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks,
                           &kCFTypeDictionaryValueCallBacks);
    const void *list = sub_device;
    CFArrayRef members = CFArrayCreate(NULL, &list, 1, &kCFTypeArrayCallBacks);
    const void *keys[] = {CFSTR(kAudioAggregateDeviceUIDKey), CFSTR(kAudioAggregateDeviceNameKey),
                          CFSTR(kAudioAggregateDeviceSubDeviceListKey),
                          CFSTR(kAudioAggregateDeviceMainSubDeviceKey)};
    const void *values[] = {uid, CFSTR("vspk test output"), members, member};
    CFDictionaryRef description =
        CFDictionaryCreate(NULL, keys, values, 4, &kCFTypeDictionaryKeyCallBacks,
                           &kCFTypeDictionaryValueCallBacks);
    AudioObjectID made = kAudioObjectUnknown;
    check("make the aggregate", AudioHardwareCreateAggregateDevice(description, &made));
    CFRelease(description);
    CFRelease(members);
    CFRelease(sub_device);
    CFRelease(uid);
    CFRelease(member);
    exit(wait_for_presence(new_uid, true, 5));
}

static void unwrap(const char *uid, AudioObjectID device) {
    if (strncmp(uid, WRAP_PREFIX, strlen(WRAP_PREFIX))) {
        fputs("not an aggregate of this program\n", stderr);
        exit(2);
    }
    check("destroy the aggregate", AudioHardwareDestroyAggregateDevice(device));
    exit(wait_for_presence(uid, false, 5));
}

// ---- Tones

static struct {
    UInt32 channels, only;  // only: the one channel with a tone, from 1; 0 = all
    double phase[MAX_CHANNELS], step[MAX_CHANNELS];
    float gain;
    atomic_ulong frames;
} tones;

static OSStatus render(void *context, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time,
                       UInt32 bus, UInt32 frames, AudioBufferList *buffers) {
    (void)context, (void)flags, (void)time, (void)bus;
    for (UInt32 c = 0; c < buffers->mNumberBuffers && c < tones.channels; c++) {
        float *samples = buffers->mBuffers[c].mData;
        for (UInt32 f = 0; f < frames; f++) {
            samples[f] = tones.only == 0 || tones.only == c + 1
                             ? tones.gain * (float)sin(tones.phase[c]) : 0;
            tones.phase[c] = fmod(tones.phase[c] + tones.step[c], 2 * M_PI);
        }
    }
    atomic_fetch_add(&tones.frames, frames);
    return noErr;
}

static void play(AudioObjectID device, const char *layout, double seconds, UInt32 buffer) {
    if (stream_count(device, kAudioObjectPropertyScopeInput) != 0) {
        fputs("the device has an input; not used\n", stderr);
        exit(1);
    }
    if (buffer) {
        // Holds for this process only.
        const AudioObjectPropertyAddress address = global(kAudioDevicePropertyBufferFrameSize);
        check("set the buffer",
              AudioObjectSetPropertyData(device, &address, 0, NULL, sizeof buffer, &buffer));
        if (get_u32(device, address) != buffer) fail("the buffer has another size", -1);
    }
    const Float64 rate = get_rate(device);
    AudioChannelLayout client = {0};
    if (layout) {
        for (size_t i = 0; i < sizeof layouts / sizeof *layouts; i++)
            if (!strcmp(layouts[i].name, layout)) client.mChannelLayoutTag = layouts[i].tag;
        if (!client.mChannelLayoutTag) usage();
        tones.channels = AudioChannelLayoutTag_GetNumberOfChannels(client.mChannelLayoutTag);
    }
    for (UInt32 c = 0; c < tones.channels; c++)
        tones.step[c] = 2 * M_PI * (220.0 + 110.0 * c) / rate;

    const AudioComponentDescription description = {kAudioUnitType_Output,
                                                   kAudioUnitSubType_HALOutput,
                                                   kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent component = AudioComponentFindNext(NULL, &description);
    AudioUnit unit;
    if (!component) fail("find the output unit", -1);
    check("create the output unit", AudioComponentInstanceNew(component, &unit));
    check("select the device",
          AudioUnitSetProperty(unit, kAudioOutputUnitProperty_CurrentDevice,
                               kAudioUnitScope_Global, 0, &device, sizeof device));
    const AudioStreamBasicDescription format = {
        .mSampleRate = rate,
        .mFormatID = kAudioFormatLinearPCM,
        .mFormatFlags = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved,
        .mBytesPerPacket = sizeof(float),
        .mFramesPerPacket = 1,
        .mBytesPerFrame = sizeof(float),
        .mChannelsPerFrame = tones.channels,
        .mBitsPerChannel = 8 * sizeof(float)};
    check("set the format", AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat,
                                                 kAudioUnitScope_Input, 0, &format, sizeof format));
    if (layout)
        check("set the layout",
              AudioUnitSetProperty(unit, kAudioUnitProperty_AudioChannelLayout,
                                   kAudioUnitScope_Input, 0, &client, sizeof client));
    const AURenderCallbackStruct callback = {render, NULL};
    check("set the callback",
          AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input,
                               0, &callback, sizeof callback));
    const UInt32 slice = buffer > 4096 ? buffer : 4096;
    check("set the largest buffer",
          AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice,
                               kAudioUnitScope_Global, 0, &slice, sizeof slice));
    check("initialize", AudioUnitInitialize(unit));
    const double start = now();
    check("start", AudioOutputUnitStart(unit));
    printf("playing %u channels at %.0f Hz, start took %.0f ms\n", tones.channels, rate,
           (now() - start) * 1000);
    fflush(stdout);
    usleep((useconds_t)(seconds * 1e6));
    AudioOutputUnitStop(unit);
    AudioUnitUninitialize(unit);
    AudioComponentInstanceDispose(unit);
    printf("rendered %lu frames\n", atomic_load(&tones.frames));
    if (atomic_load(&tones.frames) == 0) exit(1);
}

static double number(const char *text, double low, double high) {
    char *end = NULL;
    const double value = strtod(text ? text : "", &end);
    if (!text || end == text || *end || !(value >= low && value <= high)) usage();
    return value;
}

int main(int argc, char **argv) {
    const char *uid = DEFAULT_DEVICE, *layout = NULL, *action = NULL, *value = NULL;
    double seconds = 3;
    UInt32 buffer = 0;
    tones.channels = 2;
    tones.gain = 0.1f;
    (void)argc;
    for (char **a = argv + 1; *a; a++) {
        if (!strcmp(*a, "--device")) uid = *++a;
        else if (!strcmp(*a, "--channels")) tones.channels = (UInt32)number(*++a, 1, MAX_CHANNELS);
        else if (!strcmp(*a, "--layout")) layout = *++a;
        else if (!strcmp(*a, "--only")) tones.only = (UInt32)number(*++a, 1, MAX_CHANNELS);
        else if (!strcmp(*a, "--gain")) tones.gain = (float)number(*++a, 0, 1);
        else if (!strcmp(*a, "--seconds")) seconds = number(*++a, 0, 3600);
        else if (!strcmp(*a, "--buffer")) buffer = (UInt32)number(*++a, 1, 65536);
        else if (!strcmp(*a, "--show") || !strcmp(*a, "--default") || !strcmp(*a, "--set-default"))
            action = *a;
        else if (!strcmp(*a, "--wrap") || !strcmp(*a, "--unwrap")) {
            action = *a;
            value = *++a;
        } else if (!strncmp(*a, "--set-", 6) || !strncmp(*a, "--wait-", 7)) {
            action = *a;
            value = *++a;
        } else usage();
        if (!*a) usage();
    }
    if (!uid) usage();

    // Let the HAL handle its notifications on a thread of its own. By default it waits for the main
    // thread's run loop, and this program would never see a device come or go (macOS 12).
    const AudioObjectPropertyAddress run_loop = global(kAudioHardwarePropertyRunLoop);
    CFRunLoopRef none = NULL;
    AudioObjectSetPropertyData(kAudioObjectSystemObject, &run_loop, 0, NULL, sizeof none, &none);

    const AudioObjectPropertyAddress default_output =
        global(kAudioHardwarePropertyDefaultOutputDevice);
    if (action && !strcmp(action, "--default")) {
        print_string("default", get_u32(kAudioObjectSystemObject, default_output),
                     global(kAudioDevicePropertyDeviceUID));
        return 0;
    }
    if (action && !strcmp(action, "--wait-present"))
        return wait_in_new_processes(argv, uid, true, number(value, 0, 60));
    if (action && !strcmp(action, "--wait-absent"))
        return wait_in_new_processes(argv, uid, false, number(value, 0, 60));

    const AudioObjectID device = find(uid);
    if (device == kAudioObjectUnknown) {
        fputs("device not found\n", stderr);
        return 5;
    }
    if (!action) {
        play(device, layout, seconds, buffer);
    } else if (!strcmp(action, "--show")) {
        show(device);
    } else if (!strcmp(action, "--set-default")) {
        check("set the default", AudioObjectSetPropertyData(kAudioObjectSystemObject,
                                                            &default_output, 0, NULL,
                                                            sizeof device, &device));
    } else if (!strcmp(action, "--wrap")) {
        wrap(uid, value);
    } else if (!strcmp(action, "--unwrap")) {
        unwrap(uid, device);
    } else if (!strcmp(action, "--set-rate")) {
        set_rate(device, number(value, 1, 1e6));
    } else if (!strcmp(action, "--set-layout")) {
        set_layout(device, value);
    } else if (!strcmp(action, "--set-volume")) {
        const AudioObjectPropertyAddress address = output(kAudioDevicePropertyVolumeScalar);
        const Float32 volume = (Float32)number(value, 0, 1);
        check("set the volume",
              AudioObjectSetPropertyData(device, &address, 0, NULL, sizeof volume, &volume));
    } else if (!strcmp(action, "--set-mute")) {
        const AudioObjectPropertyAddress address = output(kAudioDevicePropertyMute);
        const UInt32 muted = (UInt32)number(value, 0, 1);
        check("set mute",
              AudioObjectSetPropertyData(device, &address, 0, NULL, sizeof muted, &muted));
    } else {
        usage();
    }
    return 0;
}
