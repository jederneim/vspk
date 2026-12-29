// SPDX-License-Identifier: BSL-1.0
#include <cmath>
#include <cstdlib>

#include "set.h"

namespace {

std::optional<double> number(const std::string &text, double low, double high) {
    char *end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (text.empty() || *end || !(value >= low && value <= high)) return std::nullopt;
    return value;
}

std::optional<std::uint32_t> frames(const std::string &text, double low) {
    const std::optional<double> value = number(text, 0, 16384);
    if (!value || *value != std::floor(*value) || (*value != 0 && *value < low)) return std::nullopt;
    return static_cast<std::uint32_t>(*value);
}

}  // namespace

std::optional<BufferOption> parse_buffer(const std::string &text) {
    if (text == "low-latency") return BufferOption{VSPK_BUFFER_LOW_LATENCY};
    if (text == "standard") return BufferOption{VSPK_BUFFER_STANDARD};
    if (text == "stable") return BufferOption{VSPK_BUFFER_STABLE};
    const std::optional<std::uint32_t> number = frames(text, 14);
    if (!number || *number == 0) return std::nullopt;
    return BufferOption{VSPK_BUFFER_FRAMES, *number};
}

namespace {

// "FRONT,SIDE,REAR", or "default".
std::optional<SetOptions::Angles> angles(const std::string &text) {
    if (text == "default") return SetOptions::Angles();
    const std::size_t first = text.find(','), second = text.find(',', first + 1);
    if (first == std::string::npos || second == std::string::npos) return std::nullopt;
    const auto front = number(text.substr(0, first), VSPK_FRONT_ANGLE_MIN, VSPK_FRONT_ANGLE_MAX);
    const auto side = number(text.substr(first + 1, second - first - 1), VSPK_SIDE_ANGLE_MIN,
                             VSPK_SIDE_ANGLE_MAX);
    const auto rear = number(text.substr(second + 1), VSPK_REAR_ANGLE_MIN, VSPK_REAR_ANGLE_MAX);
    if (!front || !side || !rear) return std::nullopt;
    return SetOptions::Angles{*front, *side, *rear};
}

// "dir/Some name.sofa" gives "Some name"; empty if it is not such a file.
std::string sofa_name(const std::string &path) {
    constexpr std::size_t kSuffix = 5;
    if (path.size() <= kSuffix || path.substr(path.size() - kSuffix) != ".sofa") return {};
    const std::size_t slash = path.rfind('/');
    const std::size_t begin = slash == std::string::npos ? 0 : slash + 1;
    return path.substr(begin, path.size() - kSuffix - begin);
}

// False if the value is not valid.
bool take(SetOptions *o, const std::string &option, const std::string &v, bool *known) {
    if (option == "--device") {
        o->device = v == "none" ? "" : v;
    } else if (option == "--mode") {
        if (v == "always") o->mode = VSPK_MODE_ALWAYS;
        else if (v == "on-demand") o->mode = VSPK_MODE_ON_DEMAND;
        else if (v == "apps") o->mode = VSPK_MODE_APPS;
        else return false;
    } else if (option == "--app") {
        if (!o->apps) o->apps.emplace();
        if (v != "none") o->apps->push_back(v);
    } else if (option == "--hold") {
        return bool(o->hold = number(v, 0, 86400));
    } else if (option == "--buffer") {
        return bool(o->buffer = v == "0" ? BufferOption{VSPK_BUFFER_STANDARD} : parse_buffer(v));
    } else if (option == "--margin") {
        return bool(o->margin = frames(v, 0));
    } else if (option == "--rendering") {
        if (v == "binaural") o->rendering = VSPK_RENDERING_BINAURAL;
        else if (v == "downmix") o->rendering = VSPK_RENDERING_DOWNMIX;
        else return false;
    } else if (option == "--hrtf") {
        const std::string name = sofa_name(v);
        o->sofa = name.empty() ? "" : v;
        o->hrtf = !name.empty() ? name : v == "default" ? "" : v;
    } else if (option == "--room") {
        return bool(o->room = number(v, 0, 1));
    } else if (option == "--angles") {
        return bool(o->angles = angles(v));
    } else {
        *known = false;
    }
    return true;
}

}  // namespace

std::optional<SetOptions> parse_set(const std::vector<std::string> &arguments, std::string *error) {
    const auto fail = [error](const std::string &why) {
        *error = why;
        return std::nullopt;
    };
    SetOptions options;
    if (arguments.empty()) return fail("set needs something to change");
    for (std::size_t i = 0; i < arguments.size(); i += 2) {
        const std::string &option = arguments[i];
        const std::string value = i + 1 < arguments.size() ? arguments[i + 1] : "";
        bool known = true;
        const bool valid = take(&options, option, value, &known);
        if (!known) return fail("unexpected: " + option);
        if (value.empty()) return fail(option + " needs a value");
        if (!valid) return fail(option + ": not a valid value: " + value);
    }
    return options;
}
