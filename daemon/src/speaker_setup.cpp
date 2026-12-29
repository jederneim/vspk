// SPDX-License-Identifier: BSL-1.0
#include "speaker_setup.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <mutex>
#include <optional>
#include <utility>

namespace vspk {
namespace {

constexpr std::size_t kChannels = 8;
using Labels = std::array<AudioChannelLabel, kChannels>;

constexpr AudioChannelLabel kNone = kAudioChannelLabel_Unknown;
constexpr AudioChannelLabel kL = kAudioChannelLabel_Left, kR = kAudioChannelLabel_Right,
                            kC = kAudioChannelLabel_Center, kLfe = kAudioChannelLabel_LFEScreen,
                            kLs = kAudioChannelLabel_LeftSurround, kRs = kAudioChannelLabel_RightSurround,
                            kCs = kAudioChannelLabel_CenterSurround;

// The order of the ring, and what the driver declares.
constexpr Labels kRearSurround = {kL, kR, kC, kLfe, kLs, kRs, kAudioChannelLabel_RearSurroundLeft,
                                  kAudioChannelLabel_RearSurroundRight};

// F-143
constexpr struct {
    vspk_speaker_setup setup;
    Labels labels;
} kSetups[] = {
    {VSPK_SPEAKERS_7_1_REAR, kRearSurround},
    {VSPK_SPEAKERS_5_1, {kL, kR, kC, kLfe, kLs, kRs, kNone, kNone}},
    {VSPK_SPEAKERS_STEREO, {kL, kR, kNone, kNone, kNone, kNone, kNone, kNone}},
    {VSPK_SPEAKERS_QUADRAPHONIC, {kL, kR, kNone, kNone, kLs, kRs, kNone, kNone}},
    {VSPK_SPEAKERS_6_1, {kL, kR, kC, kLfe, kLs, kRs, kCs, kNone}},
    {VSPK_SPEAKERS_7_1,
     {kL, kR, kC, kLfe, kLs, kRs, kAudioChannelLabel_LeftCenter, kAudioChannelLabel_RightCenter}},
    {VSPK_SPEAKERS_HEXAGONAL, {kL, kR, kC, kCs, kLs, kRs, kNone, kNone}},
    {VSPK_SPEAKERS_OCTAGONAL,
     {kL, kR, kC, kCs, kLs, kRs, kAudioChannelLabel_LeftWide, kAudioChannelLabel_RightWide}},
};

constexpr AudioObjectPropertyAddress global(AudioObjectPropertySelector selector) {
    return {selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
}
constexpr AudioObjectPropertyAddress kSetup = {kAudioDevicePropertyPreferredChannelLayout,
                                               kAudioObjectPropertyScopeOutput,
                                               kAudioObjectPropertyElementMain};

AudioObjectID virtual_speakers() {
    const AudioObjectPropertyAddress a = global(kAudioHardwarePropertyTranslateUIDToDevice);
    CFStringRef uid = CFSTR("io.github.jederneim.vspk.driver.speakers");
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof device;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof uid, &uid, &size, &device) != noErr)
        return kAudioObjectUnknown;
    return device;
}

constexpr std::size_t kHeader = offsetof(AudioChannelLayout, mChannelDescriptions);

// A layout of any size, aligned as one.
struct Layout {
    std::vector<AudioChannelLayout> memory;
    UInt32 size = 0;  // bytes in use
    explicit Layout(UInt32 bytes) : memory(bytes / sizeof(AudioChannelLayout) + 1), size(bytes) {}
    AudioChannelLayout *get() { return memory.data(); }
};

std::optional<std::vector<std::uint32_t>> labels_of(Layout &layout) {
    if (layout.size < kHeader) return std::nullopt;
    const AudioChannelLayoutTag tag = layout.get()->mChannelLayoutTag;
    if (tag != kAudioChannelLayoutTag_UseChannelDescriptions) {
        // Only a name for one. macOS has not been seen to answer so.
        const bool bitmap = tag == kAudioChannelLayoutTag_UseChannelBitmap;
        const AudioFormatPropertyID property =
            bitmap ? kAudioFormatProperty_ChannelLayoutForBitmap : kAudioFormatProperty_ChannelLayoutForTag;
        const UInt32 value = bitmap ? layout.get()->mChannelBitmap : tag;
        UInt32 size = 0;
        if (AudioFormatGetPropertyInfo(property, sizeof value, &value, &size) != noErr) return std::nullopt;
        Layout full(size);
        if (AudioFormatGetProperty(property, sizeof value, &value, &full.size, full.get()) != noErr ||
            full.size < kHeader || full.get()->mChannelLayoutTag != kAudioChannelLayoutTag_UseChannelDescriptions)
            return std::nullopt;
        return labels_of(full);
    }
    const std::size_t count = layout.get()->mNumberChannelDescriptions;
    if (count > (layout.size - kHeader) / sizeof(AudioChannelDescription)) return std::nullopt;
    std::vector<std::uint32_t> labels;
    for (std::size_t i = 0; i < count; i++) labels.push_back(layout.get()->mChannelDescriptions[i].mChannelLabel);
    return labels;
}

}  // namespace

vspk_speaker_setup speaker_setup_of(const std::vector<std::uint32_t> &labels) {
    Labels all;
    all.fill(kNone);
    for (std::size_t i = 0; i < labels.size(); i++) {
        const AudioChannelLabel label = labels[i] == kAudioChannelLabel_Unused ? kNone : labels[i];
        if (i < all.size()) all[i] = label;
        else if (label != kNone) return VSPK_SPEAKERS_OTHER;
    }
    for (const auto &known : kSetups)
        if (known.labels == all) return known.setup;
    return VSPK_SPEAKERS_OTHER;
}

// Property listeners on the system and on Virtual Speakers. The audio system may still call one after its removal, so
// the blocks hold what they need themselves.
class SpeakerSetup::Listeners {
public:
    explicit Listeners(std::function<void()> changed)
        : queue_(dispatch_queue_create("vspk.daemon.setup", DISPATCH_QUEUE_SERIAL)) {
        state_->changed = std::move(changed);
        listen_to_system();
    }
    ~Listeners() {
        {
            // Waits for a call that runs, and there will be no other.
            const std::lock_guard guard(state_->lock);
            state_->changed = nullptr;
        }
        remove(system_);
        remove(device_);
        dispatch_release(queue_);
    }
    Listeners(const Listeners &) = delete;
    Listeners &operator=(const Listeners &) = delete;

    // Before the setup is read, so that a later change is noticed. Returns the device.
    AudioObjectID follow() {
        const std::uint64_t now = state_->epoch;
        // After a restart of the audio system the old ones do not work any more, also if the device has the
        // same number again (F-32).
        if (now != epoch_) {
            remove(system_);
            remove(device_);
            object_ = kAudioObjectUnknown;
            epoch_ = now;
            listen_to_system();
        }
        const AudioObjectID device = virtual_speakers();
        if (device != object_) {
            remove(device_);
            object_ = device;
            if (device != kAudioObjectUnknown) add(device_, device, kSetup);
        }
        return device;
    }

private:
    struct State {
        std::mutex lock;
        std::function<void()> changed;
        std::atomic<std::uint64_t> epoch{0};
    };
    struct Listener {
        AudioObjectID object;
        AudioObjectPropertyAddress address;
        AudioObjectPropertyListenerBlock block;
    };
    using Group = std::vector<Listener>;

    void listen_to_system() {
        add(system_, kAudioObjectSystemObject, global(kAudioHardwarePropertyServiceRestarted));
        add(system_, kAudioObjectSystemObject, global(kAudioHardwarePropertyDevices));
    }
    void add(Group &group, AudioObjectID object, const AudioObjectPropertyAddress &a) {
        const std::shared_ptr<State> state = state_;
        const bool restarted = a.mSelector == kAudioHardwarePropertyServiceRestarted;
        const AudioObjectPropertyListenerBlock block = Block_copy(^(UInt32, const AudioObjectPropertyAddress *) {
          if (restarted) state->epoch++;
          const std::lock_guard guard(state->lock);
          if (state->changed) state->changed();
        });
        if (AudioObjectAddPropertyListenerBlock(object, &a, queue_, block) == noErr)
            group.push_back({object, a, block});
        else
            Block_release(block);
    }
    void remove(Group &group) {
        for (const Listener &l : group) {
            AudioObjectRemovePropertyListenerBlock(l.object, &l.address, queue_, l.block);
            Block_release(l.block);
        }
        group.clear();
    }

    const dispatch_queue_t queue_;
    const std::shared_ptr<State> state_ = std::make_shared<State>();
    std::uint64_t epoch_ = 0;
    AudioObjectID object_ = kAudioObjectUnknown;
    Group system_, device_;
};

SpeakerSetup::SpeakerSetup() {
    // As the router does it: without a run loop of its own the audio system would tell nothing (macOS 12).
    const AudioObjectPropertyAddress a = global(kAudioHardwarePropertyRunLoop);
    const CFRunLoopRef none = nullptr;
    AudioObjectSetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, sizeof none, &none);
}
SpeakerSetup::~SpeakerSetup() = default;

void SpeakerSetup::watch(std::function<void()> changed) {
    listeners_.reset();
    if (changed) listeners_ = std::make_unique<Listeners>(std::move(changed));
}

vspk_speaker_setup SpeakerSetup::read() {
    const AudioObjectID device = listeners_ ? listeners_->follow() : virtual_speakers();
    if (device == kAudioObjectUnknown) return VSPK_SPEAKERS_UNKNOWN;
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &kSetup, 0, nullptr, &size) != noErr) return VSPK_SPEAKERS_UNKNOWN;
    Layout layout(size);
    if (AudioObjectGetPropertyData(device, &kSetup, 0, nullptr, &layout.size, layout.get()) != noErr)
        return VSPK_SPEAKERS_UNKNOWN;
    const std::optional<std::vector<std::uint32_t>> labels = labels_of(layout);
    return labels ? speaker_setup_of(*labels) : VSPK_SPEAKERS_UNKNOWN;
}

vspk_result SpeakerSetup::reset() {
    const AudioObjectID device = virtual_speakers();
    if (device == kAudioObjectUnknown) return VSPK_ERROR_DEVICE_NOT_FOUND;
    Layout layout(static_cast<UInt32>(kHeader + kChannels * sizeof(AudioChannelDescription)));
    layout.get()->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
    layout.get()->mNumberChannelDescriptions = kChannels;
    for (std::size_t i = 0; i < kChannels; i++)
        layout.get()->mChannelDescriptions[i].mChannelLabel = kRearSurround[i];
    return AudioObjectSetPropertyData(device, &kSetup, 0, nullptr, layout.size, layout.get()) == noErr
               ? VSPK_OK
               : VSPK_ERROR_DEVICE_REFUSED;
}

}  // namespace vspk
