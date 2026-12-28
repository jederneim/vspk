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

// Measured (docs/FINDINGS.md F-109, F-128).
std::vector<std::uint32_t> blocks_for(double rate) {
    if (rate <= 50000) return {256};
    if (rate <= 100000) return {512};
    return {256, 1024, 4096};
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

Convolver::~Convolver() = default;

std::uint64_t Convolver::tail_work_per_block() const {
    std::uint64_t work = 0;
    for (const Stage &stage : stages_) work += stage.block_work;
    return work;
}

DSPSplitComplex Convolver::Stage::split(std::vector<float> &memory, std::size_t index) VSPK_REALTIME {
    float *start = memory.data() + index * 2 * block;
    return {start, start + block};
}

DSPSplitComplex Convolver::Stage::input_spectrum(std::size_t slot, std::size_t channel) VSPK_REALTIME {
    return split(input_spectra, slot * VSPK_CHANNELS + channel);
}

DSPSplitComplex Convolver::Stage::response_spectrum(std::size_t partition, std::size_t channel,
                                                    std::size_t ear) VSPK_REALTIME {
    return split(responses_spectra, (partition * VSPK_CHANNELS + channel) * kEars + ear);
}

Convolver::Stage::Stage(std::uint32_t frames, std::size_t end, const ImpulseResponses &responses,
                        std::size_t input_history)
    : block(frames), history(input_history),
      fft_log2(static_cast<vDSP_Length>(std::countr_zero(2 * frames))),
      setup(vDSP_create_fftsetup(fft_log2, kFFTRadix2)),
      block_start(input_history - frames) {  // the silence before the first block
    if (!setup) throw std::bad_alloc();
    const std::size_t begin = std::size_t{2} * block;
    std::size_t longest = 0;
    for (const auto &channel : responses.h)
        for (const auto &h : channel) longest = std::max(longest, std::min(h.size(), end));
    partitions = longest > begin ? (longest - begin + block - 1) / block : 0;

    responses_spectra.assign(partitions * VSPK_CHANNELS * kEars * 2 * block, 0.0f);
    input_spectra.assign(partitions * VSPK_CHANNELS * 2 * block, 0.0f);
    sums.assign(kEars * 2 * block, 0.0f);
    temporary.assign(std::size_t{2} * block, 0.0f);
    samples.assign(std::size_t{2} * block, 0.0f);
    for (std::size_t ear = 0; ear < kEars; ear++) {
        tail[ear].assign(block, 0.0f);
        next_tail[ear].assign(block, 0.0f);
    }

    // The steps for one block, in an order that lets each input spectrum serve both ears.
    const auto add_step = [this](Step::Kind kind, std::size_t channel, std::size_t ear,
                                 std::size_t partition) {
        steps.push_back({kind, static_cast<std::uint8_t>(channel), static_cast<std::uint8_t>(ear),
                         static_cast<std::uint32_t>(partition), block_work});
        block_work += kind == Step::Kind::kMultiply ? 1 : kFftWork;
    };
    if (partitions > 0)
        for (std::size_t c = 0; c < VSPK_CHANNELS; c++) add_step(Step::Kind::kForward, c, 0, 0);
    // FFTs scale by 2 each way and by their length.
    const float scale = 1.0f / static_cast<float>(4 * 2 * block);
    for (std::size_t p = 0; p < partitions; p++) {
        for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
            for (std::size_t ear = 0; ear < kEars; ear++) {
                const std::vector<float> &h = responses.h[c][ear];
                const std::size_t start = begin + p * block, stop = std::min(h.size(), end);
                if (stop <= start) continue;
                const std::size_t count = std::min<std::size_t>(block, stop - start);
                if (all_zero(h.data() + start, count)) continue;
                std::fill(samples.begin(), samples.end(), 0.0f);
                for (std::size_t i = 0; i < count; i++) samples[i] = h[start + i] * scale;
                vdsp::forward(setup.get(), samples.data(), response_spectrum(p, c, ear),
                              split(temporary, 0), fft_log2);
                add_step(Step::Kind::kMultiply, c, ear, p);
            }
        }
    }
    if (partitions > 0)
        for (std::size_t ear = 0; ear < kEars; ear++) add_step(Step::Kind::kInverse, 0, ear, 0);
}

void Convolver::prepare(double sample_rate, std::uint32_t) {
    silent_ = std::fabs(sample_rate - responses_->rate) > 0.5;
    if (silent_) return;

    const std::vector<std::uint32_t> blocks =
        wanted_block_ ? std::vector{std::bit_ceil(std::clamp(wanted_block_, 16u, 8192u))}
                      : blocks_for(sample_rate);
    history_ = std::size_t{4} * blocks.back();
    input_.assign(2 * history_ * VSPK_CHANNELS, 0.0f);
    write_ = 0;
    stages_.clear();
    for (std::size_t i = 0; i < blocks.size(); i++)
        stages_.emplace_back(blocks[i], i + 1 < blocks.size() ? std::size_t{2} * blocks[i + 1] : SIZE_MAX,
                             *responses_, history_);
    tail_work_ = 0;
    scratch_.assign(blocks.front(), 0.0f);
    for (std::vector<float> &mix : mix_) mix.assign(blocks.front(), 0.0f);

    const std::size_t head = std::size_t{2} * blocks.front();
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

void Convolver::Stage::run(const Step &step, const float *input) VSPK_REALTIME {
    switch (step.kind) {
    case Step::Kind::kForward: {
        // The block and the one before it.
        const float *line = input + std::size_t{step.channel} * 2 * history;
        const std::size_t first = (block_start + history - block) & (history - 1);
        vdsp::forward(setup.get(), line + first, input_spectrum(newest_slot, step.channel),
                      split(temporary, 0), fft_log2);
        break;
    }
    case Step::Kind::kMultiply: {
        const std::size_t slot = newest_slot >= step.partition
                                     ? newest_slot - step.partition
                                     : newest_slot + partitions - step.partition;
        const DSPSplitComplex x = input_spectrum(slot, step.channel);
        const DSPSplitComplex h = response_spectrum(step.partition, step.channel, step.ear);
        const DSPSplitComplex sum = split(sums, step.ear);
        // The first element holds two real values.
        const float low = sum.realp[0] + x.realp[0] * h.realp[0];
        const float high = sum.imagp[0] + x.imagp[0] * h.imagp[0];
        vdsp::multiply_add(x, h, sum, block);
        sum.realp[0] = low;
        sum.imagp[0] = high;
        break;
    }
    case Step::Kind::kInverse: {
        const DSPSplitComplex sum = split(sums, step.ear);
        vdsp::inverse(setup.get(), sum, samples.data(), split(temporary, 0), fft_log2);
        std::memcpy(next_tail[step.ear].data(), samples.data() + block, block * sizeof(float));
        std::memset(sum.realp, 0, std::size_t{2} * block * sizeof(float));
        break;
    }
    }
}

std::uint64_t Convolver::Stage::run_steps(const float *input) VSPK_REALTIME {
    const std::uint64_t due = block_work * position;
    std::uint64_t work = 0;
    while (next_step < steps.size() && steps[next_step].work_before * block < due) {
        const Step &step = steps[next_step++];
        run(step, input);
        work += step.kind == Step::Kind::kMultiply ? 1 : kFftWork;
    }
    return work;
}

// All steps are done, and a block of input ends at `write`.
void Convolver::Stage::start_block(std::size_t write) VSPK_REALTIME {
    for (std::size_t ear = 0; ear < kEars; ear++) tail[ear].swap(next_tail[ear]);
    block_start = (write + history - block) & (history - 1);
    if (partitions > 0) newest_slot = newest_slot + 1 == partitions ? 0 : newest_slot + 1;
    next_step = 0;
    position = 0;
}

void Convolver::process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME {
    if (silent_) {
        std::memset(out, 0, std::size_t{frames} * kEars * sizeof *out);
        return;
    }
    while (frames > 0) {
        // Where a block of any stage ends, one of the first stage does too.
        const std::uint32_t n = std::min(frames, stages_.front().block - stages_.front().position);
        read_input(in, n);
        for (std::size_t ear = 0; ear < kEars; ear++) {
            const Stage &first = stages_.front();
            std::memcpy(mix_[ear].data(), first.tail[ear].data() + first.position, n * sizeof(float));
            for (std::size_t i = 1; i < stages_.size(); i++)
                vdsp::add(stages_[i].tail[ear].data() + stages_[i].position, mix_[ear].data(), n);
        }
        add_head(n);
        for (std::size_t f = 0; f < n; f++)
            for (std::size_t ear = 0; ear < kEars; ear++) out[f * kEars + ear] = mix_[ear][f];

        write_ = (write_ + n) & (history_ - 1);
        for (Stage &stage : stages_) {
            stage.position += n;
            tail_work_ += stage.run_steps(input_.data()) * (stage.block / stages_.front().block);
            if (stage.position == stage.block) stage.start_block(write_);
        }
        in += std::size_t{n} * VSPK_CHANNELS;
        out += std::size_t{n} * kEars;
        frames -= n;
    }
}

}  // namespace vspk
