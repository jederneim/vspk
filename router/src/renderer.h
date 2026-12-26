// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <vector>

#include "output_stage.h"
#include "output_time.h"
#include "processor.h"
#include "render_report.h"
#include "ring_reader.h"
#include "vspk/protocol.h"

namespace vspk {

// The whole render callback: ring, processor, volume and mute, limiter.
class Renderer {
public:
    struct Config {
        const vspk_shared *shared = nullptr;
        double ticks_per_second = 0;  // of the host clock
        std::uint32_t sample_rate = 0;
        std::uint32_t target_frames = 0;
        std::uint32_t max_frames = 4096;  // longer callbacks are rendered in pieces
        Processor *processor = nullptr;   // not owned; must outlive its use here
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

    // For other threads, whenever they like. False if the callback kept writing in every attempt;
    // *out is unchanged then.
    bool load_report(RenderReport *out) const;

private:
    void apply_volume() VSPK_REALTIME;
    void publish() VSPK_REALTIME;

    Config config_;
    RingReader reader_;
    OutputStage stage_;
    std::vector<float> channels_;
    RenderReport report_;

    vspk_record_writer writer_{};
    alignas(VSPK_CACHE_LINE) std::uint64_t output_ticks_per_frame_ = 0;  // double bits
    alignas(VSPK_CACHE_LINE) std::uint64_t shared_seq_ = 0;
    std::uint64_t shared_report_[kRenderReportWords] = {};
};

}  // namespace vspk
