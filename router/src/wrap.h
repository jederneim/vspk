// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>

namespace vspk {

// a - b for ring positions, sample times and host times. Wraps on nonsense input.
constexpr std::int64_t distance(std::uint64_t a, std::uint64_t b) noexcept {
    return static_cast<std::int64_t>(a - b);
}
constexpr std::int64_t distance(std::int64_t a, std::int64_t b) noexcept {
    return distance(static_cast<std::uint64_t>(a), static_cast<std::uint64_t>(b));
}

constexpr std::int64_t advanced(std::int64_t sample, std::int64_t frames) noexcept {
    return static_cast<std::int64_t>(static_cast<std::uint64_t>(sample) +
                                     static_cast<std::uint64_t>(frames));
}

}  // namespace vspk
