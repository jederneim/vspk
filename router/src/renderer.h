// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "output_stage.h"
#include "output_time.h"
#include "processor.h"
#include "render_report.h"
#include "ring_reader.h"
#include "vspk/protocol.h"

namespace vspk {

inline constexpr double kProcessorFadeSeconds = 0.020;
inline constexpr std::size_t kLevels = VSPK_CHANNELS + 2;  // the ring's channels, then the output's

// The whole render callback: ring, processor, volume and mute, limiter.
class Renderer {
public:
    struct Config {
        const vspk_shared *shared = nullptr;
        double ticks_per_second = 0;  // of the host clock
        std::uint32_t sample_rate = 0;
        std::uint32_t target_frames = 0;
        std::uint32_t max_frames = 4096;  // longer callbacks are rendered in pieces
        // Prepared, not owned; must outlive its use here. Null plays silence until there is one.
        Processor *processor = nullptr;
    };

    Renderer();

    // Only while no callback runs: the output is stopped or being rebuilt. The next callback places
    // a running sound again. Allocates.
    void configure(const Config &config);

    // out: frames x 2, interleaved.
    void render(const OutputTime &time, float *out, std::uint32_t frames) VSPK_REALTIME;

    // The output's real host ticks per frame, 0 if unknown. From another thread, whenever it likes.
    // configure() leaves it alone, so set it for every new rate.
    void set_output_rate(double ticks_per_frame) {
        vspk_store_u64(&output_ticks_per_frame_, vspk_f64_bits(ticks_per_frame));
    }

    // Fades to another processor, or from silence to the first one. From another thread, while
    // callbacks may run. It must be prepared as configure() says, and be the only change under way: it
    // is over when processor() gives the new one. From then on nothing uses the old one any more.
    void change_processor(Processor *processor) {
        requested_.store(processor, std::memory_order_release);
    }
    Processor *processor() const { return used_.load(std::memory_order_acquire); }

    // The highest absolute sample of each channel since the last call: what came from the ring, then
    // what went to the output. From any one thread.
    void take_levels(float (&levels)[kLevels]);

    // For other threads, whenever they like. False if the callback kept writing in every attempt;
    // *out is unchanged then.
    bool load_report(RenderReport *out) const;

private:
    void apply_volume() VSPK_REALTIME;
    void process(float *stereo, std::uint32_t frames) VSPK_REALTIME;
    void measure(const float *samples, std::uint32_t frames, std::size_t channels,
                 std::size_t first_level) VSPK_REALTIME;
    void publish() VSPK_REALTIME;

    Config config_;
    RingReader reader_;
    OutputStage stage_;
    std::vector<float> channels_;
    std::vector<float> faded_;  // stereo, of the processor that comes
    Processor *current_ = nullptr;
    Processor *next_ = nullptr;  // while it fades
    std::uint32_t fade_frames_ = 1;
    std::uint32_t faded_frames_ = 0;
    RenderReport report_;

    vspk_record_writer writer_{};
    alignas(VSPK_CACHE_LINE) std::atomic<Processor *> requested_{nullptr};
    alignas(VSPK_CACHE_LINE) std::atomic<Processor *> used_{nullptr};
    std::atomic<float> levels_[kLevels] = {};
    static_assert(std::atomic<Processor *>::is_always_lock_free &&
                  std::atomic<float>::is_always_lock_free);
    alignas(VSPK_CACHE_LINE) std::uint64_t output_ticks_per_frame_ = 0;  // double bits
    alignas(VSPK_CACHE_LINE) std::uint64_t shared_seq_ = 0;
    std::uint64_t shared_report_[kRenderReportWords] = {};
};

}  // namespace vspk
