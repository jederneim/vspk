// SPDX-License-Identifier: BSL-1.0
#include "renderer.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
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
    faded_.assign(std::size_t{config_.max_frames} * 2, 0.0f);
    fade_frames_ = static_cast<std::uint32_t>(
        std::max(1.0, std::round(config.sample_rate * kProcessorFadeSeconds)));
    current_ = config.processor;
    next_ = nullptr;
    requested_.store(current_, std::memory_order_relaxed);
    used_.store(current_, std::memory_order_release);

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

// channels_ to stereo, with a linear fade while the processor changes: both render the same sound.
void Renderer::process(float *stereo, std::uint32_t frames) VSPK_REALTIME {
    if (!next_) {
        Processor *const requested = requested_.load(std::memory_order_acquire);
        if (requested != current_) {
            next_ = requested;
            faded_frames_ = 0;
        }
    }
    if (current_) current_->process(channels_.data(), stereo, frames);
    else std::memset(stereo, 0, std::size_t{frames} * 2 * sizeof *stereo);
    if (!next_) return;

    float *const next = faded_.data();
    next_->process(channels_.data(), next, frames);
    const float step = 1.0f / static_cast<float>(fade_frames_);
    for (std::size_t f = 0; f < frames; f++) {
        if (faded_frames_ < fade_frames_) faded_frames_++;
        const float share =
            faded_frames_ == fade_frames_ ? 1.0f : static_cast<float>(faded_frames_) * step;
        for (std::size_t c = 0; c < 2; c++) {
            float &v = stereo[2 * f + c];
            // Without the old one's part at the end, in case that is not a number.
            v = share == 1.0f ? next[2 * f + c] : v + share * (next[2 * f + c] - v);
        }
    }
    if (faded_frames_ < fade_frames_) return;
    current_ = next_;
    next_ = nullptr;
    used_.store(current_, std::memory_order_release);
}

void Renderer::measure(const float *samples, std::uint32_t frames, std::size_t channels,
                       std::size_t first_level) VSPK_REALTIME {
    float peaks[VSPK_CHANNELS] = {};
    for (std::size_t f = 0; f < frames; f++) {
        for (std::size_t c = 0; c < channels; c++) {
            const float v = std::fabs(samples[f * channels + c]);
            peaks[c] = v > peaks[c] ? v : peaks[c];  // not if it is not a number
        }
    }
    for (std::size_t c = 0; c < channels; c++) {
        std::atomic<float> &level = levels_[first_level + c];
        const float peak = std::min(peaks[c], FLT_MAX);
        float before = level.load(std::memory_order_relaxed);
        // It fails only if the level has just been taken.
        if (peak > before &&
            !level.compare_exchange_strong(before, peak, std::memory_order_relaxed))
            level.store(peak, std::memory_order_relaxed);
    }
}

void Renderer::take_levels(float (&levels)[kLevels]) {
    for (std::size_t i = 0; i < kLevels; i++)
        levels[i] = levels_[i].exchange(0, std::memory_order_relaxed);
}

void Renderer::render(const OutputTime &time, float *out, std::uint32_t frames) VSPK_REALTIME {
    if (!config_.shared) {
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
        measure(channels_.data(), n, VSPK_CHANNELS, 0);
        process(stereo, n);
        stage_.process(stereo, n);
        measure(stereo, n, 2, VSPK_CHANNELS);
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
