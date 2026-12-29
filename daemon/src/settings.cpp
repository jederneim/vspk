// SPDX-License-Identifier: BSL-1.0
#include "settings.h"

#include <cstdio>
#include <iterator>
#include <map>
#include <optional>

#include "hrtf_store.h"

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

// ---- What belongs to an HRTF: for the chosen one at the top of the file, for the others in kOthers by name

const CFStringRef kOthers = CFSTR("HRTFSettings");

HrtfValues values_at(CFDictionaryRef d) {
    HrtfValues v;
    if (const auto room = real_at(d, CFSTR("Room")); room && valid_room(*room)) v.room = *room;
    if (const auto front = real_at(d, CFSTR("FrontAngle")); front && valid_front_angle(*front))
        v.front_angle = *front;
    if (const auto side = real_at(d, CFSTR("SideAngle")); side && valid_side_angle(*side))
        v.side_angle = *side;
    if (const auto rear = real_at(d, CFSTR("RearAngle")); rear && valid_rear_angle(*rear))
        v.rear_angle = *rear;
    return v;
}
void put(CFMutableDictionaryRef d, const HrtfValues &v) {
    put(d, CFSTR("Room"), v.room);
    put(d, CFSTR("FrontAngle"), v.front_angle);
    put(d, CFSTR("SideAngle"), v.side_angle);
    put(d, CFSTR("RearAngle"), v.rear_angle);
}

// Calls take(key, value) for each entry.
template <typename Take>
void for_each(CFDictionaryRef d, Take take) {
    CFDictionaryApplyFunction(
        d,
        [](const void *key, const void *value, void *context) {
            // A property list has no other keys.
            (*static_cast<Take *>(context))(static_cast<CFStringRef>(key), static_cast<CFTypeRef>(value));
        },
        &take);
}

// In the file the shipped one has its real name. Nothing if it is no name of an HRTF.
std::optional<std::string> hrtf_from_file(CFStringRef key) {
    std::string name = to_string(key);
    if (name.empty() || !valid_hrtf(name)) return std::nullopt;
    if (name == kShippedHrtf) name.clear();
    return name;
}

std::map<std::string, HrtfValues> others_at(CFDictionaryRef d, const std::string &chosen) {
    std::map<std::string, HrtfValues> others;
    if (const auto all = entry<CFDictionaryRef>(d, kOthers, CFDictionaryGetTypeID()))
        for_each(all, [&](CFStringRef key, CFTypeRef value) {
            const std::optional<std::string> name = hrtf_from_file(key);
            if (name && *name != chosen && CFGetTypeID(value) == CFDictionaryGetTypeID())
                others[*name] = values_at(static_cast<CFDictionaryRef>(value));
        });
    return others;
}
void put_others(CFMutableDictionaryRef d, const Settings &s) {
    const auto old = entry<CFDictionaryRef>(d, kOthers, CFDictionaryGetTypeID());
    const CfRef<CFMutableDictionaryRef> all = new_dictionary(old);
    if (old)
        for_each(old, [&](CFStringRef key, CFTypeRef value) {
            const std::optional<std::string> name = hrtf_from_file(key);
            if (!name || s.others.count(*name)) return;
            CFDictionaryRemoveValue(all.get(), key);
            // The values of the chosen one are elsewhere, but not what this version does not know.
            if (*name != s.hrtf || CFGetTypeID(value) != CFDictionaryGetTypeID()) return;
            const CfRef<CFMutableDictionaryRef> rest = new_dictionary(static_cast<CFDictionaryRef>(value));
            for (CFStringRef known : {CFSTR("Room"), CFSTR("FrontAngle"), CFSTR("SideAngle"), CFSTR("RearAngle")})
                CFDictionaryRemoveValue(rest.get(), known);
            if (CFDictionaryGetCount(rest.get()) > 0) CFDictionarySetValue(all.get(), key, rest.get());
        });
    for (const auto &[name, values] : s.others) {
        const CfRef<CFStringRef> key = to_cf(name.empty() ? kShippedHrtf : name);
        if (!key) continue;
        const CfRef<CFMutableDictionaryRef> item =
            new_dictionary(entry<CFDictionaryRef>(all.get(), key.get(), CFDictionaryGetTypeID()));
        put(item.get(), values);
        CFDictionarySetValue(all.get(), key.get(), item.get());
    }
    if (CFDictionaryGetCount(all.get()) > 0) CFDictionarySetValue(d, kOthers, all.get());
    else CFDictionaryRemoveValue(d, kOthers);
}

void replace(CFMutableDictionaryRef to, CFDictionaryRef from) {
    CFDictionaryRemoveAllValues(to);
    for_each(from, [to](CFStringRef key, CFTypeRef value) { CFDictionarySetValue(to, key, value); });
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
    replace(loaded_.get(), d);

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
    // 0 was once "as the output has it", and stands for the default now.
    if (const auto frames = integer_at(d, CFSTR("Buffer")); frames && valid_buffer(*frames))
        s.buffer = {VSPK_BUFFER_FRAMES, static_cast<std::uint32_t>(*frames)};
    else if (const auto name = text_at(d, CFSTR("Buffer")); name && buffer_step(*name))
        s.buffer = {*buffer_step(*name), 0};
    if (const auto margin = integer_at(d, CFSTR("Margin")); margin && valid_margin(*margin))
        s.margin = static_cast<std::uint32_t>(*margin);
    name_at(d, CFSTR("Rendering"), kRenderings, &s.rendering);
    if (const auto name = text_at(d, CFSTR("HRTF")); name && valid_hrtf(*name))
        s.hrtf = *name == kShippedHrtf ? "" : *name;
    s.values = values_at(d);
    s.others = others_at(d, s.hrtf);
    return s;
}

bool SettingsFile::save(const Settings &s) {
    const CfRef<CFMutableDictionaryRef> next = new_dictionary(loaded_.get());
    CFMutableDictionaryRef const d = next.get();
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
    if (s.buffer.step == VSPK_BUFFER_FRAMES) put(d, CFSTR("Buffer"), std::int64_t{s.buffer.frames});
    else put(d, CFSTR("Buffer"), buffer_step_name(s.buffer.step));
    put(d, CFSTR("Margin"), std::int64_t{s.margin});
    put(d, CFSTR("Rendering"), std::string(kRenderings[s.rendering]));
    put(d, CFSTR("HRTF"), s.hrtf);
    put(d, s.values);
    put_others(d, s);
    if (!write_plist(path_, d)) return false;
    replace(loaded_.get(), d);
    return true;
}

}  // namespace vspk
