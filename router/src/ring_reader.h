// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>

#include "output_line.h"
#include "output_time.h"
#include "realtime.h"
#include "vspk/protocol.h"

namespace vspk {

// Frame counters. They only grow, also across RingReader::configure.
struct ReaderCounters {
    std::uint64_t late = 0;     // due while IO ran, but not written yet
    std::uint64_t lost = 0;     // overwritten before they were read
    std::uint64_t skipped = 0;  // written, but due before the output could play them, at a start or
                                // when joining a running sound
    std::uint64_t missed = 0;   // written, but passed over because the output itself broke off
};

// Reads the ring so that every frame leaves the output `target` frames after its presentation time
// on the virtual device's time line (SPEC 3.5, 5.2).
//
// The read position is fixed to the output's sample time when a sound is placed, and never shifted
// afterwards. A sound is placed
// - at a new start number, and when the reader meets a running sound (after configure, or when the
//   rates match again);
// - again, when the output's own time line broke: its callbacks stalled or its sample time
//   restarted. What the output passed over in agreement with the host clock keeps the placement;
// - again, when the latency stays implausible.
// A sound of which nothing is left to play is not placed.
//
// If a sound starts so soon after the last one that the end of that has not been played yet, the end is
// still played, in the time before the new sound's first frame.
//
// Everything but configure() is called from the render callback.
class RingReader {
public:
    struct Config {
        const vspk_shared *shared = nullptr;
        double ticks_per_second = 0;  // of the host clock
        std::uint32_t sample_rate = 0;  // of the output; other time lines are not played
        std::uint32_t target_frames = 0;
    };

    // Only while no callback runs. The sound is placed again. If it is the same one as before, what
    // it passes over counts as missed.
    void configure(const Config &config);

    // Starts a callback: takes over the driver's time line and the output's time. The output's real
    // host ticks per frame, if known, else 0: the virtual device's rate serves instead then.
    void begin(const OutputTime &time, double output_ticks_per_frame = 0) VSPK_REALTIME;

    // Copies the callback's next frames, interleaved, VSPK_CHANNELS each. May be called several
    // times per callback. What cannot be played is silence.
    void read(float *dst, std::uint32_t frames) VSPK_REALTIME;

    const ReaderCounters &counters() const VSPK_REALTIME { return counters_; }

    // Counts placements; 0 before the first.
    std::uint64_t placement() const VSPK_REALTIME { return placement_; }

    // Start number of the sound placed last.
    std::uint64_t start() const VSPK_REALTIME { return placed_start_; }

    // At the last new start: frames of silence before its first frame, counted from the first
    // callback that could place it. Negative if frames were already due.
    std::int64_t spare_frames() const VSPK_REALTIME { return spare_frames_; }

    // In the sound placed last: how many frames beyond the callback's last one were already written, in
    // the callback that had the fewest; negative if frames were late. Empty before its first cycle.
    static constexpr std::int64_t kNothingRead = INT64_MAX;
    std::int64_t least_ahead_frames() const VSPK_REALTIME { return least_ahead_; }

    // Whether a sound is placed and the virtual device runs IO.
    bool playing() const VSPK_REALTIME { return placed_ && io_running_; }

    // Whether there is a driver whose fields count.
    bool has_driver() const VSPK_REALTIME { return has_driver_; }

    // Latency of this callback's first frame, in frames. False if there is nothing to measure, or
    // if the output's time stamp is implausible.
    bool latency(double &frames) const VSPK_REALTIME;

private:
    void update_time_line() VSPK_REALTIME;
    bool usable(const vspk_timeline &t) const VSPK_REALTIME;
    bool plausible(double ticks_per_frame) const VSPK_REALTIME;
    void place(std::uint64_t host) VSPK_REALTIME;
    void keep_tail(std::int64_t skipped) VSPK_REALTIME;
    std::uint32_t read_tail(float *dst, std::uint32_t frames) VSPK_REALTIME;
    void measure(std::uint64_t host) VSPK_REALTIME;
    std::uint64_t written_between(std::uint64_t from, std::uint64_t to) const VSPK_REALTIME;

    Config config_;
    double nominal_ticks_per_frame_ = 0;

    // Driver
    bool has_driver_ = false;
    bool io_running_ = false;  // at the beginning of the callback
    bool has_time_line_ = false;
    vspk_timeline time_line_{};
    std::uint64_t owner_ = 0;        // the client that wrote time_line_
    std::uint64_t known_start_ = 0;  // the last start number seen
    std::uint64_t stale_start_ = 0;  // left behind by a driver that has been replaced

    // Placement
    bool placed_ = false;
    std::uint64_t position_ = 0;  // ring position of the next frame; before the start: silence
    std::uint64_t start_position_ = 0;
    std::uint64_t placed_start_ = 0;
    bool has_tail_ = false;  // the end of an earlier sound, which goes on until this one begins
    std::uint64_t tail_position_ = 0;
    std::uint64_t tail_end_ = 0;
    std::uint64_t placement_ = 0;
    std::int64_t spare_frames_ = 0;
    std::int64_t least_ahead_ = kNothingRead;

    // Output
    OutputLine line_;
    int implausible_ = 0;  // latencies in a row that cannot be right
    bool has_latency_ = false;
    double latency_ = 0;

    ReaderCounters counters_;
};

}  // namespace vspk
