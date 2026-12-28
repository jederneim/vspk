// SPDX-License-Identifier: BSL-1.0
#include "convolver.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <new>
#include <utility>

namespace vspk {
namespace {

// Compared with one multiply_add(), roughly, on both kinds of processor.
constexpr std::uint64_t kFftWork = 8;

// Far above any sound, and small enough that nothing overflows.
constexpr float kLargest = 1e6f;
// Far below any sound (-400 dB). Smaller numbers would become denormal, which some processors
// handle a hundred times slower.
constexpr float kSmallest = 1e-20f;

// Measured (docs/FINDINGS.md F-109).
std::uint32_t block_for(double rate) {
    return rate <= 50000 ? 256 : rate <= 100000 ? 512 : 1024;
}

float usable(float x) VSPK_REALTIME {
    const float size = std::fabs(x);
    if (!(size >= kSmallest)) return 0;  // also if it is not a number
    return size > kLargest ? std::copysign(kLargest, x) : x;
}

bool all_zero(const float *x, std::size_t count) {
    return std::all_of(x, x + count, [](float v) { return v == 0; });
}

}  // namespace

Convolver::Convolver(std::shared_ptr<const ImpulseResponses> responses, std::uint32_t block_frames)
    : responses_(std::move(responses)), wanted_block_(block_frames) {}

Convolver::~Convolver() {
    if (setup_) vDSP_destroy_fftsetup(setup_);
}

DSPSplitComplex Convolver::split(std::vector<float> &memory, std::size_t index) VSPK_REALTIME {
    float *start = memory.data() + index * 2 * block_;
    return {start, start + block_};
}

DSPSplitComplex Convolver::input_spectrum(std::size_t slot, std::size_t channel) VSPK_REALTIME {
    return split(input_spectra_, slot * VSPK_CHANNELS + channel);
}

DSPSplitComplex Convolver::response_spectrum(std::size_t partition, std::size_t channel,
                                             std::size_t ear) VSPK_REALTIME {
    return split(responses_spectra_, (partition * VSPK_CHANNELS + channel) * kEars + ear);
}

void Convolver::prepare(double sample_rate, std::uint32_t) {
    silent_ = std::fabs(sample_rate - responses_->rate) > 0.5;
    if (silent_) return;

    block_ = wanted_block_ ? std::bit_ceil(std::clamp(wanted_block_, 16u, 8192u))
                           : block_for(sample_rate);
    const std::size_t block = block_, head = 2 * block;
    fft_log2_ = static_cast<vDSP_Length>(std::countr_zero(2 * block_));
    if (setup_) vDSP_destroy_fftsetup(setup_);
    setup_ = vDSP_create_fftsetup(fft_log2_, kFFTRadix2);
    if (!setup_) throw std::bad_alloc();

    std::size_t longest = 0;
    for (const auto &channel : responses_->h)
        for (const auto &h : channel) longest = std::max(longest, h.size());
    partitions_ = longest > head ? (longest - head + block - 1) / block : 0;

    history_ = 4 * block;
    input_.assign(2 * history_ * VSPK_CHANNELS, 0.0f);
    write_ = 0;
    block_start_ = history_ - block;  // the silence before the first block
    responses_spectra_.assign(partitions_ * VSPK_CHANNELS * kEars * 2 * block, 0.0f);
    input_spectra_.assign(partitions_ * VSPK_CHANNELS * 2 * block, 0.0f);
    newest_slot_ = 0;
    sums_.assign(kEars * 2 * block, 0.0f);
    temporary_.assign(2 * block, 0.0f);
    samples_.assign(2 * block, 0.0f);
    scratch_.assign(block, 0.0f);
    for (std::size_t ear = 0; ear < kEars; ear++) {
        tail_[ear].assign(block, 0.0f);
        next_tail_[ear].assign(block, 0.0f);
        mix_[ear].assign(block, 0.0f);
    }

    // The steps for one block, in an order that lets each input spectrum serve both ears.
    steps_.clear();
    block_work_ = 0;
    const auto add_step = [this](Step::Kind kind, std::size_t channel, std::size_t ear,
                                 std::size_t partition) {
        steps_.push_back({kind, static_cast<std::uint8_t>(channel), static_cast<std::uint8_t>(ear),
                          static_cast<std::uint32_t>(partition), block_work_});
        block_work_ += kind == Step::Kind::kMultiply ? 1 : kFftWork;
    };
    if (partitions_ > 0)
        for (std::size_t c = 0; c < VSPK_CHANNELS; c++) add_step(Step::Kind::kForward, c, 0, 0);
    // FFTs scale by 2 each way and by their length.
    const float scale = 1.0f / static_cast<float>(4 * 2 * block);
    for (std::size_t p = 0; p < partitions_; p++) {
        for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
            for (std::size_t ear = 0; ear < kEars; ear++) {
                const std::vector<float> &h = responses_->h[c][ear];
                const std::size_t start = head + p * block;
                if (h.size() <= start) continue;
                const std::size_t count = std::min(block, h.size() - start);
                if (all_zero(h.data() + start, count)) continue;
                std::fill(samples_.begin(), samples_.end(), 0.0f);
                for (std::size_t i = 0; i < count; i++) samples_[i] = h[start + i] * scale;
                vdsp::forward(setup_, samples_.data(), response_spectrum(p, c, ear),
                              split(temporary_, 0), fft_log2_);
                add_step(Step::Kind::kMultiply, c, ear, p);
            }
        }
    }
    if (partitions_ > 0)
        for (std::size_t ear = 0; ear < kEars; ear++) add_step(Step::Kind::kInverse, 0, ear, 0);
    next_step_ = 0;
    tail_work_ = 0;
    position_ = 0;

    for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
        for (std::size_t ear = 0; ear < kEars; ear++) {
            const std::vector<float> &h = responses_->h[c][ear];
            std::size_t length = std::min(head, h.size());
            while (length > 0 && h[length - 1] == 0) length--;
            head_[c][ear].assign(h.begin(), h.begin() + static_cast<std::ptrdiff_t>(length));
            std::reverse(head_[c][ear].begin(), head_[c][ear].end());
        }
    }
}

void Convolver::read_input(const float *in, std::uint32_t frames) VSPK_REALTIME {
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
        float *line = input_.data() + c * 2 * history_;
        for (std::size_t f = 0; f < frames; f++) {
            const std::size_t at = (write_ + f) & (history_ - 1);
            const float x = usable(in[f * VSPK_CHANNELS + c]);
            line[at] = x;
            line[at + history_] = x;
        }
    }
}

void Convolver::add_head(std::uint32_t frames) VSPK_REALTIME {
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
        const float *line = input_.data() + c * 2 * history_;
        for (std::size_t ear = 0; ear < kEars; ear++) {
            const std::size_t length = head_[c][ear].size();
            if (length == 0) continue;
            const std::size_t first = (write_ + history_ - (length - 1)) & (history_ - 1);
            vdsp::correlate(line + first, head_[c][ear].data(), scratch_.data(), frames, length);
            vdsp::add(scratch_.data(), mix_[ear].data(), frames);
        }
    }
}

void Convolver::run(const Step &step) VSPK_REALTIME {
    switch (step.kind) {
    case Step::Kind::kForward: {
        // The block and the one before it.
        const float *line = input_.data() + std::size_t{step.channel} * 2 * history_;
        const std::size_t first = (block_start_ + history_ - block_) & (history_ - 1);
        vdsp::forward(setup_, line + first, input_spectrum(newest_slot_, step.channel),
                      split(temporary_, 0), fft_log2_);
        break;
    }
    case Step::Kind::kMultiply: {
        const std::size_t slot = newest_slot_ >= step.partition
                                     ? newest_slot_ - step.partition
                                     : newest_slot_ + partitions_ - step.partition;
        const DSPSplitComplex x = input_spectrum(slot, step.channel);
        const DSPSplitComplex h = response_spectrum(step.partition, step.channel, step.ear);
        const DSPSplitComplex sum = split(sums_, step.ear);
        // The first element holds two real values.
        const float low = sum.realp[0] + x.realp[0] * h.realp[0];
        const float high = sum.imagp[0] + x.imagp[0] * h.imagp[0];
        vdsp::multiply_add(x, h, sum, block_);
        sum.realp[0] = low;
        sum.imagp[0] = high;
        break;
    }
    case Step::Kind::kInverse: {
        const DSPSplitComplex sum = split(sums_, step.ear);
        vdsp::inverse(setup_, sum, samples_.data(), split(temporary_, 0), fft_log2_);
        std::memcpy(next_tail_[step.ear].data(), samples_.data() + block_, block_ * sizeof(float));
        std::memset(sum.realp, 0, std::size_t{2} * block_ * sizeof(float));
        break;
    }
    }
}

// Does the share of the block's work that belongs to its first `position` frames.
void Convolver::run_steps(std::uint32_t position) VSPK_REALTIME {
    const std::uint64_t due = block_work_ * position;
    while (next_step_ < steps_.size() && steps_[next_step_].work_before * block_ < due) {
        const Step &step = steps_[next_step_++];
        run(step);
        tail_work_ += step.kind == Step::Kind::kMultiply ? 1 : kFftWork;
    }
}

// All steps are done, and a block of input is complete.
void Convolver::start_block() VSPK_REALTIME {
    for (std::size_t ear = 0; ear < kEars; ear++) tail_[ear].swap(next_tail_[ear]);
    block_start_ = (write_ + history_ - block_) & (history_ - 1);
    if (partitions_ > 0) newest_slot_ = newest_slot_ + 1 == partitions_ ? 0 : newest_slot_ + 1;
    next_step_ = 0;
    position_ = 0;
}

void Convolver::process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME {
    if (silent_) {
        std::memset(out, 0, std::size_t{frames} * kEars * sizeof *out);
        return;
    }
    while (frames > 0) {
        const std::uint32_t n = std::min(frames, block_ - position_);
        read_input(in, n);
        for (std::size_t ear = 0; ear < kEars; ear++)
            std::memcpy(mix_[ear].data(), tail_[ear].data() + position_, n * sizeof(float));
        add_head(n);
        for (std::size_t f = 0; f < n; f++)
            for (std::size_t ear = 0; ear < kEars; ear++) out[f * kEars + ear] = mix_[ear][f];

        write_ = (write_ + n) & (history_ - 1);
        position_ += n;
        run_steps(position_);
        if (position_ == block_) start_block();
        in += std::size_t{n} * VSPK_CHANNELS;
        out += std::size_t{n} * kEars;
        frames -= n;
    }
}

}  // namespace vspk
