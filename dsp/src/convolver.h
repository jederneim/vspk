// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "impulse_responses.h"
#include "processor.h"
#include "realtime_vdsp.h"

namespace vspk {

// Convolves 8 channels with the responses for two ears, without a latency of its own.
//
// With a block of B frames, the first 2B samples of each response (the head) are applied directly.
// The rest (the tail) is cut into partitions of B samples that are applied with FFTs of 2B. The
// part of the tail that needs a block of input is due one block after that block is complete, and
// the work for it is spread over that time. So callbacks of the same size do the same work.
class Convolver final : public Processor {
public:
    // block_frames: a power of two from 16 to 8192, or 0 for a choice by the rate.
    explicit Convolver(std::shared_ptr<const ImpulseResponses> responses,
                       std::uint32_t block_frames = 0);
    ~Convolver() override;
    Convolver(const Convolver &) = delete;
    Convolver &operator=(const Convolver &) = delete;

    // The responses belong to one rate. Prepared for another one, it renders silence.
    void prepare(double sample_rate, std::uint32_t max_frames) override;
    std::uint32_t latency_frames() const override { return responses_->latency_frames; }
    void process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME override;

    std::uint32_t block_frames() const { return block_; }
    // Work done for the tail since prepare(), in multiply_add() of one block. For tests.
    std::uint64_t tail_work() const { return tail_work_; }
    std::uint64_t tail_work_per_block() const { return block_work_; }

private:
    struct Step {
        enum class Kind : std::uint8_t { kForward, kMultiply, kInverse };
        Kind kind;
        std::uint8_t channel;
        std::uint8_t ear;
        std::uint32_t partition;
        std::uint64_t work_before;  // of the block's steps up to here
    };

    void read_input(const float *in, std::uint32_t frames) VSPK_REALTIME;
    void add_head(std::uint32_t frames) VSPK_REALTIME;
    void run_steps(std::uint32_t position) VSPK_REALTIME;
    void run(const Step &step) VSPK_REALTIME;
    void start_block() VSPK_REALTIME;

    DSPSplitComplex input_spectrum(std::size_t slot, std::size_t channel) VSPK_REALTIME;
    DSPSplitComplex response_spectrum(std::size_t partition, std::size_t channel,
                                      std::size_t ear) VSPK_REALTIME;
    DSPSplitComplex split(std::vector<float> &memory, std::size_t index) VSPK_REALTIME;

    const std::shared_ptr<const ImpulseResponses> responses_;
    const std::uint32_t wanted_block_;
    bool silent_ = true;

    std::uint32_t block_ = 0;
    vDSP_Length fft_log2_ = 0;
    FFTSetup setup_ = nullptr;
    std::size_t partitions_ = 0;

    // The last samples of each channel, every one stored twice, history_ apart, so that any
    // history_ of them can be read in one piece.
    std::size_t history_ = 0;
    std::vector<float> input_;
    std::size_t write_ = 0;

    std::array<std::array<std::vector<float>, kEars>, VSPK_CHANNELS> head_;  // reversed
    std::vector<float> responses_spectra_;
    std::vector<float> input_spectra_;  // of the last blocks, a ring of partitions_ slots
    std::size_t newest_slot_ = 0;
    std::size_t block_start_ = 0;  // in input_: the block that is being transformed

    std::vector<Step> steps_;
    std::size_t next_step_ = 0;
    std::uint64_t block_work_ = 0;
    std::uint64_t tail_work_ = 0;
    std::uint32_t position_ = 0;  // in the block

    std::vector<float> sums_;       // spectra, one per ear
    std::vector<float> temporary_;  // for the FFT
    std::vector<float> samples_;    // of one FFT
    std::array<std::vector<float>, kEars> tail_;       // being played
    std::array<std::vector<float>, kEars> next_tail_;  // being computed
    std::array<std::vector<float>, kEars> mix_;
    std::vector<float> scratch_;
};

}  // namespace vspk
