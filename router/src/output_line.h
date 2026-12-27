// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>

#include "output_time.h"
#include "realtime.h"

namespace vspk {

// The output device's time line, from the render callbacks' time stamps. Smooths their jitter
// (F-14), ignores single wrong ones, and notices when the line breaks.
class OutputLine {
public:
    // A step that is taken for a break, and how many in a row it takes. USB time stamps stay within
    // 0.5 ms of the line. Smaller steps are left to the clock correction.
    static constexpr double kBreakSeconds = 0.005;
    static constexpr int kBreakCallbacks = 3;
    // USB time stamps wander with a period of some seconds (F-73), so smooth them for long. But the
    // line falls behind by the error of the rate over that time, so not before the rate is known.
    static constexpr double kSmoothingSeconds = 10;
    static constexpr double kRoughSmoothingSeconds = 1;

    enum class Step {
        kNone,      // no time stamp that could be used; the line goes on as before
        kFollowed,  // see skipped
        kBroken     // the line has begun again here
    };
    struct Result {
        Step step;
        std::int64_t skipped;  // frames that the output left out before this callback
    };

    void configure(double sample_rate, double ticks_per_second);

    // At the beginning of a callback. ticks_per_frame: the best known rate, to extrapolate; exact
    // if it is the output's own.
    Result update(const OutputTime &time, double ticks_per_frame, bool exact) VSPK_REALTIME;

    // Forgets the earlier time stamps in favor of this callback's, which update() has followed.
    void begin_again(std::uint64_t host) VSPK_REALTIME { restart(next_sample_, host); }

    // The callback has taken this many frames.
    void advance(std::uint32_t frames) VSPK_REALTIME;

    // Whether there has been a usable time stamp.
    bool known() const VSPK_REALTIME { return count_ > 0; }

    // When the next frame is presented, in host ticks.
    std::uint64_t host(double ticks_per_frame) const VSPK_REALTIME;

private:
    void restart(std::int64_t sample, std::uint64_t host) VSPK_REALTIME;

    double sample_rate_ = 0;
    double ticks_per_second_ = 0;
    std::int64_t next_sample_ = 0;
    std::int64_t sample_ = 0;  // a point on the smoothed line
    std::uint64_t host_ = 0;
    // The rest of a tick, 0 to 1. Without it the line creeps away from the truth, since what is rounded
    // off at every callback can be more than the smoothing takes back.
    double fraction_ = 0;
    std::uint32_t count_ = 0;  // time stamps in the line, up to a limit
    int deviations_ = 0;       // time stamps in a row that contradict it
};

}  // namespace vspk
