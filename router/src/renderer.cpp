// SPDX-License-Identifier: BSL-1.0
#include "renderer.h"

#include <algorithm>
#include <cstring>

namespace vspk {

Renderer::Renderer() { vspk_record_writer_init(&writer_, 0); }

void Renderer::configure(const Config &config) {
    config_ = config;
    config_.max_frames = std::max(config.max_frames, 1u);
    channels_.assign(std::size_t{config_.max_frames} * VSPK_CHANNELS, 0.0f);
    reader_.configure(
        {config.shared, config.ticks_per_second, config.sample_rate, config.target_frames});
    stage_.configure(config.sample_rate);
    if (config.processor) config.processor->prepare(config.sample_rate, config_.max_frames);

    // What was measured against the old target must not reach the clock control.
    report_.latency_sum = 0;
    report_.latency_count = 0;
    publish();
}

void Renderer::apply_volume() VSPK_REALTIME {
    if (!reader_.has_driver()) return;  // keep the last gain
    const bool muted = vspk_load_u32(&config_.shared->driver.muted) != 0;
    stage_.set_gain(muted ? 0.0f : vspk_volume_load(config_.shared));
}

void Renderer::render(const OutputTime &time, float *out, std::uint32_t frames) VSPK_REALTIME {
    if (!config_.shared || !config_.processor) {
        std::memset(out, 0, std::size_t{frames} * 2 * sizeof *out);
        return;
    }
    reader_.begin(time, vspk_bits_f64(vspk_load_u64(&output_ticks_per_frame_)));
    apply_volume();

    if (reader_.placement() != report_.placement) {
        report_.latency_sum = 0;
        report_.latency_count = 0;
    }
    double latency = 0;
    if (reader_.playing() && reader_.latency(latency)) {
        report_.latency_sum += latency;
        report_.latency_count++;
    }
    if (time.sample_valid && time.host_valid) {
        report_.time_stamps++;
        report_.output_sample = time.sample;
        report_.output_host = time.host;
    }

    for (std::uint32_t done = 0; done < frames;) {
        const std::uint32_t n = std::min(frames - done, config_.max_frames);
        float *stereo = out + std::size_t{done} * 2;
        reader_.read(channels_.data(), n);
        config_.processor->process(channels_.data(), stereo, n);
        stage_.process(stereo, n);
        done += n;
    }
    report_.callbacks++;
    report_.frames += frames;
    publish();
}

void Renderer::publish() VSPK_REALTIME {
    const ReaderCounters &counters = reader_.counters();
    report_.playing = reader_.playing() ? 1 : 0;
    report_.placement = reader_.placement();
    report_.start = reader_.start();
    report_.spare_frames = reader_.spare_frames();
    report_.least_ahead_frames = reader_.least_ahead_frames();
    report_.late_frames = counters.late;
    report_.lost_frames = counters.lost;
    report_.skipped_frames = counters.skipped;
    report_.missed_frames = counters.missed;
    report_.clipped_samples = stage_.clipped();

    std::uint64_t words[kRenderReportWords];
    std::memcpy(words, &report_, sizeof words);
    vspk_record_store(&writer_, &shared_seq_, shared_report_, words, kRenderReportWords);
}

bool Renderer::load_report(RenderReport *out) const {
    std::uint64_t words[kRenderReportWords];
    const vspk_load_result result =
        vspk_record_load(&shared_seq_, shared_report_, words, kRenderReportWords);
    if (result == VSPK_LOAD_BUSY) return false;
    if (result == VSPK_LOAD_NONE) {
        *out = RenderReport();  // no callback yet
    } else {
        std::memcpy(static_cast<void *>(out), words, sizeof words);
    }
    return true;
}

}  // namespace vspk
