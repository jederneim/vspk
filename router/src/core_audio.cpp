// SPDX-License-Identifier: BSL-1.0
#include "core_audio.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <optional>
#include <type_traits>

#include "cf.h"
#include "vspk/protocol.h"

namespace vspk {
namespace {

constexpr char kVirtualSpeakers[] = "io.github.jederneim.vspk.driver.speakers";

// Longer callbacks than the usual 512 frames, in case the device has them.
constexpr UInt32 kMaxSliceFrames = 4096;

// ---- Properties

AudioObjectPropertyAddress address(AudioObjectPropertySelector selector,
                                   AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    return {selector, scope, kAudioObjectPropertyElementMain};
}

template <typename T>
std::optional<T> get(AudioObjectID object, const AudioObjectPropertyAddress &a) {
    static_assert(std::is_trivially_copyable_v<T>);
    T value{};
    UInt32 size = sizeof value;
    if (AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, &value) != noErr ||
        size != sizeof value)
        return std::nullopt;
    return value;
}

template <typename T>
std::vector<T> get_list(AudioObjectID object, const AudioObjectPropertyAddress &a) {
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(object, &a, 0, nullptr, &size) != noErr) return {};
    std::vector<T> values(size / sizeof(T));
    size = static_cast<UInt32>(values.size() * sizeof(T));
    if (values.empty() ||
        AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, values.data()) != noErr)
        return {};
    values.resize(std::min(values.size(), size / sizeof(T)));
    return values;
}

std::string get_string(AudioObjectID object, AudioObjectPropertySelector selector) {
    const CfRef<CFStringRef> string(get<CFStringRef>(object, address(selector)).value_or(nullptr));
    return to_string(string.get());
}

AudioObjectID device_with_uid(const std::string &uid) {
    const CfRef<CFStringRef> string = to_cf(uid);
    if (!string) return kAudioObjectUnknown;
    const AudioObjectPropertyAddress a = address(kAudioHardwarePropertyTranslateUIDToDevice);
    CFStringRef qualifier = string.get();
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof device;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof qualifier, &qualifier,
                                   &size, &device) != noErr)
        return kAudioObjectUnknown;
    return device;
}

std::vector<AudioObjectID> streams(AudioObjectID device, AudioObjectPropertyScope scope) {
    return get_list<AudioObjectID>(device, address(kAudioDevicePropertyStreams, scope));
}

std::uint32_t nominal_rate(AudioObjectID device) {
    return usable_rate(
        get<Float64>(device, address(kAudioDevicePropertyNominalSampleRate)).value_or(0));
}

OutputTiming timing_of(AudioObjectID device) {
    const auto output = kAudioObjectPropertyScopeOutput;
    const auto number = [](AudioObjectID object, const AudioObjectPropertyAddress &a) {
        return get<UInt32>(object, a).value_or(0);
    };
    OutputTiming t;
    t.buffer_frames = number(device, address(kAudioDevicePropertyBufferFrameSize));
    t.safety_offset = number(device, address(kAudioDevicePropertySafetyOffset, output));
    t.latency = number(device, address(kAudioDevicePropertyLatency, output));
    const std::vector<AudioObjectID> list = streams(device, output);
    if (!list.empty()) t.latency += number(list[0], address(kAudioStreamPropertyLatency));
    return t;
}

std::optional<BufferRange> buffer_range(AudioObjectID device) {
    const auto range = get<AudioValueRange>(device, address(kAudioDevicePropertyBufferFrameSizeRange));
    // Written so that NaN fails.
    if (!range || !(range->mMinimum >= 0 && range->mMinimum <= range->mMaximum && range->mMaximum < UINT32_MAX))
        return std::nullopt;
    return BufferRange{static_cast<std::uint32_t>(range->mMinimum), static_cast<std::uint32_t>(range->mMaximum)};
}

// ---- Which devices can be used

// An aggregate can hold another one. No real one is nested this deep.
constexpr int kMaxNesting = 4;

bool contains_virtual_speakers(AudioObjectID device, const std::string &uid, int depth) {
    if (uid == kVirtualSpeakers) return true;
    if (get<AudioClassID>(device, address(kAudioObjectPropertyClass)) != kAudioAggregateDeviceClassID)
        return false;
    if (depth == 0) return true;
    const CfRef<CFArrayRef> members(
        get<CFArrayRef>(device, address(kAudioAggregateDevicePropertyFullSubDeviceList))
            .value_or(nullptr));
    if (!members) return false;
    for (CFIndex i = 0; i < CFArrayGetCount(members.get()); i++) {
        const auto value = static_cast<CFTypeRef>(CFArrayGetValueAtIndex(members.get(), i));
        if (CFGetTypeID(value) != CFStringGetTypeID()) continue;
        const std::string member = to_string(static_cast<CFStringRef>(value));
        if (contains_virtual_speakers(device_with_uid(member), member, depth - 1)) return true;
    }
    return false;
}

bool alive(AudioObjectID device) {
    return get<UInt32>(device, address(kAudioDevicePropertyDeviceIsAlive)).value_or(0) != 0;
}

DeviceResult describe(AudioObjectID id, OutputDevice *out) {
    OutputDevice d;
    d.id = id;
    d.uid = get_string(id, kAudioDevicePropertyDeviceUID);
    if (d.uid.empty() || !alive(id)) return DeviceResult::kNotFound;
    if (streams(id, kAudioObjectPropertyScopeOutput).empty()) return DeviceResult::kRefused;
    if (contains_virtual_speakers(id, d.uid, kMaxNesting)) return DeviceResult::kRefused;
    d.name = get_string(id, kAudioObjectPropertyName);
    d.has_input = !streams(id, kAudioObjectPropertyScopeInput).empty();
    d.rate = nominal_rate(id);
    std::vector<RateRange> ranges;
    for (const AudioValueRange &r : get_list<AudioValueRange>(
             id, address(kAudioDevicePropertyAvailableNominalSampleRates)))
        ranges.push_back({r.mMinimum, r.mMaximum});
    d.rates = offered_rates(ranges, d.rate);
    d.buffers = buffer_range(id).value_or(BufferRange());
    *out = d;
    return DeviceResult::kOk;
}

// ---- Output

class AuhalOutput final : public Output {
public:
    AuhalOutput(AudioObjectID device, OutputClient *client) : device_(device), client_(client) {}
    ~AuhalOutput() override {
        stop();
        if (!unit_) return;
        AudioUnitUninitialize(unit_);
        AudioComponentInstanceDispose(unit_);
    }
    AuhalOutput(const AuhalOutput &) = delete;
    AuhalOutput &operator=(const AuhalOutput &) = delete;

    bool open(std::uint32_t rate);
    OutputTiming timing() const override;
    bool start() override;
    void stop() override;

private:
    template <typename T>
    bool set(AudioUnitPropertyID property, AudioUnitScope scope, AudioUnitElement element,
             const T &value) {
        return AudioUnitSetProperty(unit_, property, scope, element, &value, sizeof value) == noErr;
    }
    bool map_channels();
    static OSStatus callback(void *context, AudioUnitRenderActionFlags *flags,
                             const AudioTimeStamp *time, UInt32 bus, UInt32 frames,
                             AudioBufferList *buffers) VSPK_REALTIME;

    AudioObjectID device_;
    OutputClient *client_;
    AudioUnit unit_ = nullptr;

    // The audio system does not promise that a callback has ended when the unit has stopped, so
    // the callback says itself that it is there. It raises rendering_ and then reads enabled_;
    // stop() clears enabled_ and then waits for rendering_ to be 0. Only disposing of the unit
    // ends the use of this object.
    std::atomic<bool> enabled_{false};
    std::atomic<int> rendering_{0};
    static_assert(std::atomic<bool>::is_always_lock_free && std::atomic<int>::is_always_lock_free);
};

bool AuhalOutput::open(std::uint32_t rate) {
    const AudioComponentDescription description = {kAudioUnitType_Output, kAudioUnitSubType_HALOutput,
                                                   kAudioUnitManufacturer_Apple, 0, 0};
    const AudioComponent component = AudioComponentFindNext(nullptr, &description);
    if (!component || AudioComponentInstanceNew(component, &unit_) != noErr) return false;

    AudioStreamBasicDescription format{};
    format.mSampleRate = rate;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
    format.mBitsPerChannel = 32;
    format.mChannelsPerFrame = 2;
    format.mFramesPerPacket = 1;
    format.mBytesPerFrame = format.mBytesPerPacket = 2 * sizeof(float);
    const AURenderCallbackStruct render = {&AuhalOutput::callback, this};
    const UInt32 off = 0, on = 1;
    // Input off first: the unit must never ask for the microphone.
    return set(kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, off) &&
           set(kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, on) &&
           set(kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, device_) &&
           set(kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, format) &&
           map_channels() &&
           set(kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0,
               std::max(kMaxSliceFrames, timing().buffer_frames)) &&
           set(kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, render) &&
           AudioUnitInitialize(unit_) == noErr;
}

bool AuhalOutput::map_channels() {
    AudioStreamBasicDescription device{};
    UInt32 size = sizeof device;
    if (AudioUnitGetProperty(unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0,
                             &device, &size) != noErr)
        return false;
    struct Pair {
        UInt32 channels[2];
    };
    const Pair preferred = get<Pair>(device_, address(kAudioDevicePropertyPreferredChannelsForStereo,
                                                      kAudioObjectPropertyScopeOutput))
                               .value_or(Pair{{1, 2}});
    const std::vector<std::int32_t> map =
        stereo_channel_map(device.mChannelsPerFrame, preferred.channels);
    if (map.empty()) return true;
    return AudioUnitSetProperty(unit_, kAudioOutputUnitProperty_ChannelMap, kAudioUnitScope_Input,
                                0, map.data(),
                                static_cast<UInt32>(map.size() * sizeof map[0])) == noErr;
}

OutputTiming AuhalOutput::timing() const { return timing_of(device_); }

bool AuhalOutput::start() {
    enabled_.store(true);
    if (AudioOutputUnitStart(unit_) == noErr) return true;
    stop();
    return false;
}

void AuhalOutput::stop() {
    if (unit_) AudioOutputUnitStop(unit_);
    enabled_.store(false);
    while (rendering_.load() != 0) usleep(200);
}

OSStatus AuhalOutput::callback(void *context, AudioUnitRenderActionFlags *,
                               const AudioTimeStamp *time, UInt32, UInt32 frames,
                               AudioBufferList *buffers) VSPK_REALTIME {
    auto *self = static_cast<AuhalOutput *>(context);
    auto *out = static_cast<float *>(buffers->mBuffers[0].mData);
    self->rendering_.fetch_add(1);
    if (self->enabled_.load()) {
        OutputTime t;
        t.sample = time->mSampleTime;
        t.host = time->mHostTime;
        t.sample_valid = (time->mFlags & kAudioTimeStampSampleTimeValid) != 0;
        t.host_valid = (time->mFlags & kAudioTimeStampHostTimeValid) != 0;
        self->client_->render(t, out, frames);
    } else {
        memset(out, 0, std::size_t{frames} * 2 * sizeof *out);
    }
    self->rendering_.fetch_sub(1);
    return noErr;
}

}  // namespace

std::uint32_t usable_rate(double rate) {
    // Written so that NaN fails.
    if (!(rate >= VSPK_MIN_RATE && rate <= VSPK_MAX_RATE)) return 0;
    const double whole = std::round(rate);
    return std::fabs(rate - whole) < 0.01 ? static_cast<std::uint32_t>(whole) : 0;
}

std::vector<std::uint32_t> offered_rates(const std::vector<RateRange> &ranges,
                                         std::uint32_t current) {
    static constexpr double kUsual[] = {8000,  11025, 12000,  16000,  22050,  24000,  32000, 44100,
                                        48000, 88200, 96000, 176400, 192000, 352800, 384000};
    std::vector<std::uint32_t> rates;
    const auto offer = [&rates](double rate) {
        const std::uint32_t r = usable_rate(rate);
        if (r != 0 && rates.size() < VSPK_MAX_RATES &&
            std::find(rates.begin(), rates.end(), r) == rates.end())
            rates.push_back(r);
    };
    offer(current);
    for (const RateRange &r : ranges)
        if (r.minimum == r.maximum) offer(r.minimum);
    for (const RateRange &r : ranges)
        for (const double rate : kUsual)
            if (r.minimum <= rate && rate <= r.maximum) offer(rate);
    std::sort(rates.begin(), rates.end());
    return rates;
}

std::vector<std::int32_t> stereo_channel_map(std::uint32_t channels,
                                             const std::uint32_t preferred[2]) {
    if (channels < 2) return {};
    std::uint32_t left = preferred[0], right = preferred[1];
    if (left < 1 || right < 1 || left > channels || right > channels || left == right) {
        left = 1;
        right = 2;
    }
    std::vector<std::int32_t> map(channels, -1);
    map[left - 1] = 0;
    map[right - 1] = 1;
    return map;
}

// Property listeners on the system, on the output and on Virtual Speakers. The audio system may still
// call one after its removal, so the blocks hold what they need themselves.
class CoreAudioSystem::Listeners {
public:
    explicit Listeners(std::function<void()> changed)
        : queue_(dispatch_queue_create("io.github.jederneim.vspk.listeners", nullptr)) {
        state_->changed = std::move(changed);
        listen_to_system();
    }
    ~Listeners() {
        {
            // Waits for a call that runs, and there will be no other.
            const std::lock_guard guard(state_->lock);
            state_->changed = nullptr;
        }
        for (Group *const group : {&system_, &output_, &virtual_}) remove(*group);
        dispatch_release(queue_);
    }
    Listeners(const Listeners &) = delete;
    Listeners &operator=(const Listeners &) = delete;

    std::uint64_t epoch() const { return state_->epoch; }

    void follow_output(AudioObjectID device) {
        const auto output = kAudioObjectPropertyScopeOutput;
        follow(output_, device,
               {address(kAudioDevicePropertyNominalSampleRate),
                address(kAudioDevicePropertyDeviceIsAlive),
                address(kAudioDevicePropertyBufferFrameSize),
                address(kAudioDevicePropertySafetyOffset, output),
                address(kAudioDevicePropertyLatency, output)});
    }
    void follow_virtual(AudioObjectID device) {
        follow(virtual_, device, {address(kAudioDevicePropertyDeviceIsRunningSomewhere)});
    }

private:
    struct State {
        std::mutex lock;
        std::function<void()> changed;
        std::atomic<std::uint64_t> epoch{1};
    };
    struct Listener {
        AudioObjectPropertyAddress address;
        AudioObjectPropertyListenerBlock block;
    };
    struct Group {
        AudioObjectID object = kAudioObjectUnknown;
        std::uint64_t added_in = 1;  // the epoch
        std::vector<Listener> listeners;
    };

    void listen_to_system() {
        system_.object = kAudioObjectSystemObject;
        system_.added_in = epoch();
        add(system_, address(kAudioHardwarePropertyServiceRestarted));
        add(system_, address(kAudioHardwarePropertyDevices));
    }
    void follow(Group &group, AudioObjectID device,
                const std::vector<AudioObjectPropertyAddress> &addresses) {
        const std::uint64_t now = epoch();
        // After a restart of the audio system nothing says that the old ones still work.
        if (system_.added_in != now) {
            remove(system_);
            listen_to_system();
        }
        if (device == group.object && now == group.added_in) return;
        remove(group);
        group.object = device;
        group.added_in = now;
        if (device == kAudioObjectUnknown) return;
        for (const AudioObjectPropertyAddress &a : addresses) add(group, a);
    }
    void add(Group &group, const AudioObjectPropertyAddress &a) {
        const std::shared_ptr<State> state = state_;
        const bool restarted = a.mSelector == kAudioHardwarePropertyServiceRestarted;
        const AudioObjectPropertyListenerBlock block =
            Block_copy(^(UInt32, const AudioObjectPropertyAddress *) {
              if (restarted) state->epoch++;
              const std::lock_guard guard(state->lock);
              if (state->changed) state->changed();
            });
        if (AudioObjectAddPropertyListenerBlock(group.object, &a, queue_, block) == noErr)
            group.listeners.push_back({a, block});
        else
            Block_release(block);
    }
    void remove(Group &group) {
        for (const Listener &l : group.listeners) {
            AudioObjectRemovePropertyListenerBlock(group.object, &l.address, queue_, l.block);
            Block_release(l.block);
        }
        group.listeners.clear();
    }

    const dispatch_queue_t queue_;
    const std::shared_ptr<State> state_ = std::make_shared<State>();
    Group system_;
    Group output_;
    Group virtual_;
};

CoreAudioSystem::~CoreAudioSystem() = default;

void CoreAudioSystem::watch(std::function<void()> changed) {
    listeners_.reset();
    if (changed) listeners_ = std::make_unique<Listeners>(std::move(changed));
}
std::uint64_t CoreAudioSystem::epoch() const { return listeners_ ? listeners_->epoch() : 0; }
void CoreAudioSystem::follow(std::uint32_t id) {
    if (listeners_) listeners_->follow_output(id);
}

CoreAudioSystem::CoreAudioSystem(BufferChoice buffer, std::uint32_t margin_frames)
    : buffer_(buffer), margin_frames_(margin_frames) {
    // By default the HAL waits for the main thread's run loop to handle its notifications, which a
    // host may not have. It would never see a device come or go then (macOS 12).
    const AudioObjectPropertyAddress a = address(kAudioHardwarePropertyRunLoop);
    const CFRunLoopRef none = nullptr;
    AudioObjectSetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, sizeof none, &none);
}

// Each process has its own buffer size for a device. It is lost when the audio system restarts. A step has
// another size at another rate.
void CoreAudioSystem::choose_buffer(std::uint32_t id, std::uint32_t rate) {
    if (rate == 0 || (buffer_.step == VSPK_BUFFER_FRAMES && buffer_.frames == 0)) return;
    const std::optional<BufferRange> range = buffer_range(id);
    if (!range) return;
    const UInt32 frames =
        wanted_buffer(buffer_, rate, *range, timing_of(id).safety_offset, margin_frames_);
    if (frames == 0) return;
    const AudioObjectPropertyAddress a = address(kAudioDevicePropertyBufferFrameSize);
    const UInt32 current = get<UInt32>(id, a).value_or(0);
    const bool asked = id == asked_id_ && frames == asked_frames_ && epoch() == asked_epoch_ &&
                       current == given_frames_;
    if (current == frames || asked) return;
    AudioObjectSetPropertyData(id, &a, 0, nullptr, sizeof frames, &frames);
    asked_id_ = id;
    asked_frames_ = frames;
    asked_epoch_ = epoch();
    given_frames_ = get<UInt32>(id, a).value_or(0);
}

std::vector<OutputDevice> CoreAudioSystem::outputs() {
    std::vector<OutputDevice> found;
    for (const AudioObjectID id : get_list<AudioObjectID>(
             kAudioObjectSystemObject, address(kAudioHardwarePropertyDevices))) {
        OutputDevice d;
        if (describe(id, &d) == DeviceResult::kOk) found.push_back(d);
    }
    return found;
}

DeviceResult CoreAudioSystem::find(const std::string &uid, OutputDevice *out) {
    // Also while the device is hidden.
    if (uid == kVirtualSpeakers) return DeviceResult::kRefused;
    const std::uint64_t now = epoch();
    const AudioObjectID id = device_with_uid(uid);
    follow(id);
    if (id == kAudioObjectUnknown) return DeviceResult::kNotFound;
    const DeviceResult result = describe(id, out);
    if (result != DeviceResult::kOk) return result;
    choose_buffer(id, out->rate);
    out->epoch = now;
    return result;
}

bool CoreAudioSystem::look(const std::string &uid, OutputLook *out) {
    OutputLook l;
    l.epoch = epoch();  // first: a restart in between then shows the next time
    l.id = device_with_uid(uid);
    follow(l.id);
    if (l.id == kAudioObjectUnknown || !alive(l.id)) return false;
    // An aggregate can be changed while it is in use. No rate: find() has to decide again.
    l.rate = contains_virtual_speakers(l.id, uid, kMaxNesting) ? 0 : nominal_rate(l.id);
    choose_buffer(l.id, l.rate);
    l.timing = timing_of(l.id);
    *out = l;
    return true;
}

bool CoreAudioSystem::set_rate(std::uint32_t id, std::uint32_t rate) {
    const AudioObjectPropertyAddress a = address(kAudioDevicePropertyNominalSampleRate);
    const Float64 value = rate;
    return AudioObjectSetPropertyData(id, &a, 0, nullptr, sizeof value, &value) == noErr;
}

bool CoreAudioSystem::in_use() {
    const AudioObjectID id = device_with_uid(kVirtualSpeakers);
    // First, so that a change after the look is noticed.
    if (listeners_) listeners_->follow_virtual(id);
    return id != kAudioObjectUnknown &&
           get<UInt32>(id, address(kAudioDevicePropertyDeviceIsRunningSomewhere)).value_or(0) != 0;
}

std::unique_ptr<Output> CoreAudioSystem::open(const OutputDevice &device, OutputClient *client) {
    auto output = std::make_unique<AuhalOutput>(device.id, client);
    if (!output->open(device.rate)) return nullptr;
    return output;
}

bool CoreAudioSystem::allow_sleep() {
    const AudioObjectPropertyAddress a = address(kAudioHardwarePropertySleepingIsAllowed);
    const UInt32 yes = 1;
    return AudioObjectSetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, sizeof yes, &yes) ==
           noErr;
}

}  // namespace vspk
