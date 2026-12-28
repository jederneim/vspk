// SPDX-License-Identifier: BSL-1.0
#include "settings.h"

#include <cstdio>
#include <iterator>
#include <optional>

namespace vspk {
namespace {

constexpr std::int64_t kFileVersion = 1;

// In the order of the enumerations.
constexpr const char *kModes[] = {"always", "on-demand", "apps"};
constexpr const char *kRenderings[] = {"binaural", "downmix"};

std::optional<std::string> text_at(CFDictionaryRef d, CFStringRef key) {
    const auto value = entry<CFStringRef>(d, key, CFStringGetTypeID());
    if (!value) return std::nullopt;
    return to_string(value);
}
std::optional<std::int64_t> integer_at(CFDictionaryRef d, CFStringRef key) {
    const auto value = entry<CFNumberRef>(d, key, CFNumberGetTypeID());
    std::int64_t number = 0;
    // False too if it is not a whole number.
    if (!value || !CFNumberGetValue(value, kCFNumberSInt64Type, &number)) return std::nullopt;
    return number;
}
std::optional<double> real_at(CFDictionaryRef d, CFStringRef key) {
    const auto value = entry<CFNumberRef>(d, key, CFNumberGetTypeID());
    double number = 0;
    if (!value || !CFNumberGetValue(value, kCFNumberDoubleType, &number)) return std::nullopt;
    return number;
}
template <typename Enum, std::size_t N>
void name_at(CFDictionaryRef d, CFStringRef key, const char *const (&names)[N], Enum *out) {
    const std::optional<std::string> text = text_at(d, key);
    for (std::size_t i = 0; text && i < N; i++)
        if (*text == names[i]) *out = static_cast<Enum>(i);
}

void put(CFMutableDictionaryRef d, CFStringRef key, const std::string &text) {
    if (const CfRef<CFStringRef> value = to_cf(text)) CFDictionarySetValue(d, key, value.get());
}
void put(CFMutableDictionaryRef d, CFStringRef key, std::int64_t number) {
    const CfRef<CFNumberRef> value(CFNumberCreate(nullptr, kCFNumberSInt64Type, &number));
    CFDictionarySetValue(d, key, value.get());
}
void put(CFMutableDictionaryRef d, CFStringRef key, double number) {
    const CfRef<CFNumberRef> value(CFNumberCreate(nullptr, kCFNumberDoubleType, &number));
    CFDictionarySetValue(d, key, value.get());
}

}  // namespace

Settings SettingsFile::load(std::string *problem) {
    Settings s;
    bool damaged = false;
    const CfRef<CFDictionaryRef> file = read_plist(path_, &damaged);
    // The settings of a newer version are not understood here, and must not be lost either.
    if (file && integer_at(file.get(), CFSTR("Version")).value_or(kFileVersion) != kFileVersion)
        damaged = true;
    if (damaged) {
        const std::string aside = path_ + ".damaged";
        *problem = "the settings could not be read; the defaults are used";
        if (std::rename(path_.c_str(), aside.c_str()) == 0) *problem += ". The file is now " + aside;
        return s;
    }
    if (!file) return s;
    CFDictionaryRef const d = file.get();
    CFDictionaryApplyFunction(
        d,
        [](const void *key, const void *value, void *to) {
            CFDictionarySetValue(static_cast<CFMutableDictionaryRef>(to), key, value);
        },
        loaded_.get());

    if (const auto uid = text_at(d, CFSTR("Output")); uid && valid_output(*uid)) s.output = *uid;
    if (const auto name = text_at(d, CFSTR("OutputName")); name && name->size() <= kMaxText)
        s.output_name = *name;
    name_at(d, CFSTR("Mode"), kModes, &s.mode);
    if (const auto apps = entry<CFArrayRef>(d, CFSTR("Apps"), CFArrayGetTypeID())) {
        std::vector<std::string> ids;
        for (CFIndex i = 0; i < CFArrayGetCount(apps); i++) {
            const auto id = static_cast<CFTypeRef>(CFArrayGetValueAtIndex(apps, i));
            ids.push_back(CFGetTypeID(id) == CFStringGetTypeID()
                              ? to_string(static_cast<CFStringRef>(id))
                              : std::string());
        }
        if (valid_apps(ids)) s.apps = std::move(ids);
    }
    if (const auto hold = real_at(d, CFSTR("Hold")); hold && valid_hold(*hold)) s.hold = *hold;
    if (const auto buffer = integer_at(d, CFSTR("Buffer")); buffer && valid_buffer(*buffer))
        s.buffer = static_cast<std::uint32_t>(*buffer);
    if (const auto margin = integer_at(d, CFSTR("Margin")); margin && valid_margin(*margin))
        s.margin = static_cast<std::uint32_t>(*margin);
    name_at(d, CFSTR("Rendering"), kRenderings, &s.rendering);
    if (const auto name = text_at(d, CFSTR("HRTF")); name && valid_hrtf(*name)) s.hrtf = *name;
    if (const auto room = real_at(d, CFSTR("Room")); room && valid_room(*room)) s.room = *room;
    if (const auto front = real_at(d, CFSTR("FrontAngle")); front && valid_front_angle(*front))
        s.front_angle = *front;
    if (const auto side = real_at(d, CFSTR("SideAngle")); side && valid_side_angle(*side))
        s.side_angle = *side;
    if (const auto rear = real_at(d, CFSTR("RearAngle")); rear && valid_rear_angle(*rear))
        s.rear_angle = *rear;
    return s;
}

bool SettingsFile::save(const Settings &s) {
    CFMutableDictionaryRef const d = loaded_.get();
    put(d, CFSTR("Version"), kFileVersion);
    if (s.output.empty()) {
        CFDictionaryRemoveValue(d, CFSTR("Output"));
        CFDictionaryRemoveValue(d, CFSTR("OutputName"));
    } else {
        put(d, CFSTR("Output"), s.output);
        put(d, CFSTR("OutputName"), s.output_name);
    }
    put(d, CFSTR("Mode"), std::string(kModes[s.mode]));
    const CfRef<CFMutableArrayRef> apps(CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks));
    for (const std::string &app : s.apps)
        if (const CfRef<CFStringRef> id = to_cf(app)) CFArrayAppendValue(apps.get(), id.get());
    CFDictionarySetValue(d, CFSTR("Apps"), apps.get());
    put(d, CFSTR("Hold"), s.hold);
    put(d, CFSTR("Buffer"), std::int64_t{s.buffer});
    put(d, CFSTR("Margin"), std::int64_t{s.margin});
    put(d, CFSTR("Rendering"), std::string(kRenderings[s.rendering]));
    put(d, CFSTR("HRTF"), s.hrtf);
    put(d, CFSTR("Room"), s.room);
    put(d, CFSTR("FrontAngle"), s.front_angle);
    put(d, CFSTR("SideAngle"), s.side_angle);
    put(d, CFSTR("RearAngle"), s.rear_angle);
    return write_plist(path_, d);
}

}  // namespace vspk
