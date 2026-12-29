// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <vector>

#include "impulse_responses.h"
#include "processor.h"
#include "realtime_vdsp.h"

namespace vspk {

// Convolves 8 channels with the responses for two ears, without a latency of its own.
//
// With a block of B frames, the first 2B samples of each response (the head) are applied directly.
// The rest is cut into partitions of B samples that are applied with FFTs of 2B. The part that needs a
// block of input is due one block after that block is complete, and the work for it is spread over that
// time. So callbacks of the same size do the same work.
//
// Small blocks make the head cheap and the rest expensive. So at high rates there are several stages:
// small blocks from the head to where larger ones can take over, at twice their size.
//
// What a silent channel would add is left out, since it is 0: its head while all samples that the head reaches are
// 0, and in the rest every block that is 0 together with the one before it. So a channel takes less and
// less work while its sound dies away and none after that, and the output is the same.
class Convolver final : public Processor {
public:
    enum class Silence { kLeftOut, kComputed };  // the second is for tests, to compare with
    // block_frames: a power of two from 16 to 8192, for one stage only, or 0 for a choice by the rate.
    explicit Convolver(std::shared_ptr<const ImpulseResponses> responses,
                       std::uint32_t block_frames = 0, Silence silence = Silence::kLeftOut);
    ~Convolver() override;
    Convolver(const Convolver &) = delete;
    Convolver &operator=(const Convolver &) = delete;

    // The responses belong to one rate. Prepared for another one, it renders silence.
    void prepare(double sample_rate, std::uint32_t max_frames) override;
    std::uint32_t latency_frames() const override { return responses_->latency_frames; }
    void process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME override;

    // Of the last stage.
    std::uint32_t block_frames() const { return stages_.empty() ? 0 : stages_.back().block; }
    // Work done with FFTs since prepare(), in multiply_add() of one block of the first stage, and how much
    // of it there is for such a block with sound on all channels. For tests.
    std::uint64_t tail_work() const { return tail_work_; }
    std::uint64_t tail_work_per_block() const;
    // Products of samples in the heads since prepare(). For tests.
    std::uint64_t head_work() const { return head_work_; }

private:
    // For how many frames each channel has been silent. A little less if its sound ended within a callback.
    using Quiet = std::array<std::size_t, VSPK_CHANNELS>;

    struct Step {
        enum class Kind : std::uint8_t { kForward, kMultiply, kInverse };
        Kind kind;
        std::uint8_t channel;
        std::uint8_t ear;
        std::uint32_t partition;
        std::uint64_t work() const VSPK_REALTIME;
    };

    struct ReleaseSetup {
        void operator()(FFTSetup setup) const { vDSP_destroy_fftsetup(setup); }
    };
    // The samples of the responses from 2 * block up to the next stage or to the end.
    struct Stage {
        Stage(std::uint32_t block, std::size_t end, const ImpulseResponses &responses, std::size_t history);

        DSPSplitComplex split(std::vector<float> &memory, std::size_t index) VSPK_REALTIME;
        DSPSplitComplex input_spectrum(std::size_t slot, std::size_t channel) VSPK_REALTIME;
        DSPSplitComplex response_spectrum(std::size_t partition, std::size_t channel,
                                          std::size_t ear) VSPK_REALTIME;
        // Does the share of the block's work that belongs to its first position_ frames. Returns how much.
        std::uint64_t run_steps(const float *input) VSPK_REALTIME;
        void run(const Step &step, const float *input) VSPK_REALTIME;
        void start_block(std::size_t write, const Quiet &quiet) VSPK_REALTIME;
        // Where the block of input is that a partition belongs to.
        std::size_t slot_of(std::size_t partition) const VSPK_REALTIME;
        bool needed(const Step &step) const VSPK_REALTIME;

        const std::uint32_t block;
        const std::size_t history;
        vDSP_Length fft_log2;
        std::unique_ptr<std::remove_pointer_t<FFTSetup>, ReleaseSetup> setup;
        std::size_t partitions = 0;

        std::vector<float> responses_spectra;
        std::vector<float> input_spectra;  // of the last blocks, a ring of partitions slots
        // One bit for each channel. For every slot, which are not silent; the spectra of the others are out of
        // date. For every ear and partition, which have a response there.
        std::vector<std::uint8_t> sounding;
        std::array<std::vector<std::uint8_t>, kEars> responding;
        std::size_t newest_slot = 0;
        std::size_t block_start;  // in the input: the block that is being transformed

        std::vector<Step> steps;
        std::size_t next_step = 0;
        std::uint64_t full_work = 0;   // of a block with sound on all channels
        std::uint64_t block_work = 0;  // of this one
        std::uint64_t work_done = 0;   // of that
        std::uint32_t position = 0;  // in the block

        std::vector<float> sums;       // spectra, one per ear
        std::vector<float> temporary;  // for the FFT
        std::vector<float> samples;    // of one FFT
        std::array<std::vector<float>, kEars> tail;       // being played
        std::array<std::vector<float>, kEars> next_tail;  // being computed
    };

    void read_input(const float *in, std::uint32_t frames) VSPK_REALTIME;
    void add_head(std::uint32_t frames) VSPK_REALTIME;
    std::size_t most_quiet() const VSPK_REALTIME;  // where counting it ends

    const std::shared_ptr<const ImpulseResponses> responses_;
    const std::uint32_t wanted_block_;
    const Silence silence_;
    bool silent_ = true;

    std::vector<Stage> stages_;  // the smallest block first

    // The last samples of each channel, every one stored twice, history_ apart, so that any
    // history_ of them can be read in one piece.
    std::size_t history_ = 0;
    std::vector<float> input_;
    std::size_t write_ = 0;
    Quiet quiet_{};

    std::array<std::array<std::vector<float>, kEars>, VSPK_CHANNELS> head_;  // reversed
    std::uint64_t head_work_ = 0, tail_work_ = 0;
    std::array<std::vector<float>, kEars> mix_;
    std::vector<float> scratch_;
};

}  // namespace vspk
