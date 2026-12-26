// SPDX-License-Identifier: BSL-1.0
//
// Plays the driver, the output device and the router's control thread against a Renderer, in
// virtual time. Every sample carries its number, so the latency is measured on what comes out,
// against the true clocks, and not taken from the library's own figures.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "clock_control.h"
#include "latency.h"
#include "renderer.h"

namespace sim {

inline constexpr double kTicksPerSecond = 24e6;
inline constexpr std::uint32_t kPeriod = 16384;   // SPEC 4
inline constexpr double kSlewPpm = 2;             // F-19
inline constexpr double kFirstCycle = 0.010;      // F-23

struct FreeShared {
    void operator()(vspk_shared *s) const { std::free(s); }
};

// Hands channels 0 and 1 through, where the driver model puts the sample numbers.
class NumberProcessor final : public vspk::Processor {
public:
    void prepare(double, std::uint32_t) override {}
    std::uint32_t latency_frames() const override { return 0; }
    void process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME override {
        for (std::size_t f = 0; f < frames; f++) {
            out[2 * f] = in[f * VSPK_CHANNELS];
            out[2 * f + 1] = in[f * VSPK_CHANNELS + 1];
        }
    }
};

// 40 bits in two floats of at most 1; silence is no number.
inline std::pair<float, float> encode(std::int64_t number) {
    const auto n = static_cast<std::uint64_t>(number) + 1;
    return {static_cast<float>(n & 0xFFFFF) * 0x1p-20f, static_cast<float>(n >> 20) * 0x1p-20f};
}
inline std::int64_t decode(float low, float high) {
    return static_cast<std::int64_t>(high * 0x1p20f) * 0x100000 +
           static_cast<std::int64_t>(low * 0x1p20f) - 1;
}

class MemoryStore final : public vspk::OffsetStore {
public:
    std::optional<double> load(const std::string &uid, std::uint32_t rate) noexcept override {
        const auto found = offsets.find({uid, rate});
        return found == offsets.end() ? std::nullopt : std::optional(found->second);
    }
    void save(const std::string &uid, std::uint32_t rate, double ppm) noexcept override {
        offsets[{uid, rate}] = ppm;
        saves++;
    }
    std::map<std::pair<std::string, std::uint32_t>, double> offsets;
    int saves = 0;
};

struct Options {
    std::uint32_t rate = 48000;
    std::uint32_t output_buffer = 512;
    std::uint32_t safety_offset = 73;
    std::uint32_t client_buffer = 512;
    double output_ppm = 0;     // of the output's crystal against the host clock
    double jitter = 0;         // of the output's time stamps: uniform, +- frames
    double wander = 0;         // of the same: a sawtooth, +- frames, with a period of 4 s (F-73)
    double wake_jitter = 0.002;  // the driver's IO cycles come up to this late, seconds
    bool control = true;       // close the loop
};

// What came out since the last clear().
struct Heard {
    double min_latency = INFINITY;  // frames, true
    double max_latency = -INFINITY;
    std::int64_t first = -1;  // number of the first and last sample
    std::int64_t last = -1;
    std::uint64_t frames = 0;
    int jumps = 0;  // places where the numbers do not continue, silence included
};

class Simulation {
public:
    explicit Simulation(const Options &options, vspk::OffsetStore *store = nullptr)
        : options_(options), shared_(new_shared()), control_(kTicksPerSecond, store) {
        vspk_store_u64(&shared_->broker.driver, vspk_client_pack(100, 1));
        vspk_store_u32(&shared_->driver.volume_gain, vspk_f32_bits(1.0f));
        vspk_record_writer_init(&time_line_writer_, ticks());
        vspk_ring_writer_init(shared_.get(), &ring_writer_, ticks());
        start_number_ = ticks();
        start_output(options.rate, options.output_buffer);
    }

    // --- Output

    // Builds the output and starts it. Its first callback comes at once.
    void start_output(std::uint32_t rate, std::uint32_t buffer) {
        options_.rate = rate;
        options_.output_buffer = buffer;
        const auto target = vspk::latency_target(buffer, options_.safety_offset);
        CHECK(target);
        target_ = *target;
        renderer_.configure({shared_.get(), kTicksPerSecond, rate, target_, 4096, &processor_});
        control_.configure("device", rate, target_);
        out_.assign(std::size_t{buffer} * 2, 0);
        output_tpf_ = kTicksPerSecond / (rate * (1 + options_.output_ppm * 1e-6));
        output_sample_ = 0;
        output_host_ = now_ + (buffer + options_.safety_offset) * output_tpf_;
        output_running_ = true;
    }
    void stop_output() { output_running_ = false; }

    // The output's IO stands still. Its sample time goes on without a gap, or skips the time.
    void stall(double seconds, bool sample_time_jumps) {
        const double frames = std::round(seconds * kTicksPerSecond / output_tpf_);
        output_host_ += frames * output_tpf_;
        if (sample_time_jumps) output_sample_ += frames;
    }

    // The next callback's time stamp is wrong by this much.
    void wild_time_stamp(double seconds) { wild_ = seconds * kTicksPerSecond; }

    // --- Driver

    void start_sound() {
        CHECK(!sounding_);
        const double nominal = kTicksPerSecond / virtual_rate();
        double tpf = nominal;
        vspk_clock_request_load(shared_.get(), ticks(), max_age(), nominal, &tpf);
        time_line_ = {++start_number_, virtual_rate(), ring_writer_.end, 0, 0, ticks(), tpf};
        anchors_.assign(1, {0, now_, tpf});
        vspk_timeline_store(shared_.get(), &time_line_writer_, &time_line_);
        vspk_store_u32(&shared_->driver.io_running, 1);
        sounding_ = true;
        written_ = static_cast<std::int64_t>(virtual_rate() * kFirstCycle);
        first_written_ = written_;
        schedule_write();
    }
    void stop_sound() {
        vspk_store_u32(&shared_->driver.io_running, 0);
        sounding_ = false;
    }
    void set_virtual_rate(std::uint32_t rate) {
        CHECK(!sounding_);
        virtual_rate_ = rate;
    }

    // --- Time

    void run(double seconds) {
        const double end = now_ + seconds * kTicksPerSecond;
        for (;;) {
            const double anchor =
                sounding_ ? anchors_.back().host + kPeriod * anchors_.back().tpf : INFINITY;
            const double write = sounding_ ? write_host_ : INFINITY;
            const double callback =
                output_running_ ? output_host_ - (options_.output_buffer + options_.safety_offset) *
                                                     output_tpf_
                                : INFINITY;
            const double next = std::min({anchor, write, callback, control_host_});
            if (next > end) break;
            now_ = std::max(now_, next);
            if (next == anchor) move_anchor();
            else if (next == write) write_block();
            else if (next == callback) render();
            else update_control();
        }
        now_ = end;
    }

    void clear() { heard_ = Heard(); }
    const Heard &heard() const { return heard_; }
    std::uint32_t target() const { return target_; }
    std::int64_t first_written() const { return first_written_; }
    const vspk::ClockStatus &clock() const { return status_; }
    double applied_ppm() const {
        return (kTicksPerSecond / virtual_rate() / anchors_.back().tpf - 1) * 1e6;
    }
    double virtual_rate() const { return virtual_rate_ ? virtual_rate_ : options_.rate; }
    vspk_shared *shared() { return shared_.get(); }

    vspk::RenderReport report() const {
        vspk::RenderReport r;
        CHECK(renderer_.load_report(&r));
        return r;
    }

    // Largest deviation from the target, in seconds.
    double worst() const {
        return std::max(heard_.max_latency - target_, target_ - heard_.min_latency) / options_.rate;
    }

private:
    struct Anchor {
        double sample;
        double host;
        double tpf;
    };

    std::uint64_t ticks() const { return static_cast<std::uint64_t>(now_); }
    static std::uint64_t max_age() {
        return static_cast<std::uint64_t>(VSPK_CLOCK_STALE_SECONDS * kTicksPerSecond);
    }
    double random(double from, double to) {
        return std::uniform_real_distribution<double>(from, to)(random_);
    }

    void move_anchor() {
        const Anchor &last = anchors_.back();
        const double nominal = kTicksPerSecond / virtual_rate();
        double wanted = nominal;
        vspk_clock_request_load(shared_.get(), ticks(), max_age(), nominal, &wanted);
        const double slew = nominal * kSlewPpm * 1e-6;
        const Anchor next = {last.sample + kPeriod, last.host + kPeriod * last.tpf,
                             last.tpf + std::clamp(wanted - last.tpf, -slew, slew)};
        anchors_.push_back(next);
        if (anchors_.size() > 8) anchors_.pop_front();
        time_line_.anchor_sample = static_cast<std::int64_t>(next.sample);
        time_line_.anchor_host = static_cast<std::uint64_t>(next.host);
        time_line_.host_ticks_per_frame = next.tpf;
        vspk_timeline_store(shared_.get(), &time_line_writer_, &time_line_);
    }

    // When the virtual device presents a sample.
    double presented(std::int64_t sample) const {
        auto anchor = anchors_.rbegin();
        while (std::next(anchor) != anchors_.rend() && anchor->sample > static_cast<double>(sample))
            ++anchor;
        return anchor->host + (static_cast<double>(sample) - anchor->sample) * anchor->tpf;
    }

    // A block is written when its first frame is presented, or a little later. The HAL is earlier.
    void schedule_write() {
        write_host_ = presented(written_) + random(0, options_.wake_jitter) * kTicksPerSecond;
    }

    void write_block() {
        const std::uint32_t frames = options_.client_buffer;
        block_.assign(std::size_t{frames} * VSPK_CHANNELS, 0);
        for (std::uint32_t f = 0; f < frames; f++) {
            const auto [low, high] = encode(written_ + f);
            block_[std::size_t{f} * VSPK_CHANNELS] = low;
            block_[std::size_t{f} * VSPK_CHANNELS + 1] = high;
        }
        vspk_ring_write(shared_.get(), &ring_writer_, vspk_timeline_position(&time_line_, written_),
                        block_.data(), frames);
        written_ += frames;
        schedule_write();
    }

    void render() {
        const std::uint32_t frames = options_.output_buffer;
        const double phase = output_host_ / (4 * kTicksPerSecond);
        const double wander = options_.wander * (1 - 2 * (phase - std::floor(phase)));
        const double stamp =
            output_host_ + (random(-options_.jitter, options_.jitter) + wander) * output_tpf_ +
            wild_;
        wild_ = 0;
        renderer_.render({output_sample_, static_cast<std::uint64_t>(stamp), true, true},
                         out_.data(), frames);
        for (std::uint32_t f = 0; f < frames; f++) {
            const std::int64_t number = decode(out_[2 * f], out_[2 * f + 1]);
            if (number < 0) continue;
            if (heard_.frames == 0) heard_.first = number;
            else if (number != heard_.last + 1) heard_.jumps++;
            heard_.last = number;
            heard_.frames++;
            if (heard_.frames % 64 != 1) continue;
            const double latency =
                (output_host_ + f * output_tpf_ - presented(number)) / output_tpf_;
            heard_.min_latency = std::min(heard_.min_latency, latency);
            heard_.max_latency = std::max(heard_.max_latency, latency);
        }
        output_sample_ += frames;
        output_host_ += frames * output_tpf_;
    }

    void update_control() {
        control_host_ += kTicksPerSecond;
        if (!options_.control) return;
        status_ = control_.update(report(), ticks());
        vspk_clock_request_store(shared_.get(), status_.ticks_per_frame, ticks());
        renderer_.set_output_rate(status_.output_ticks_per_frame);
    }

    Options options_;
    std::unique_ptr<vspk_shared, FreeShared> shared_;
    std::mt19937_64 random_{1};
    double now_ = 1e12;

    vspk::Renderer renderer_;
    NumberProcessor processor_;
    vspk::ClockControl control_;
    vspk::ClockStatus status_;
    double control_host_ = 1e12;
    std::uint32_t target_ = 0;

    bool output_running_ = false;
    double output_tpf_ = 0;
    double output_sample_ = 0;  // of the next callback
    double output_host_ = 0;    // when its first frame is really presented
    double wild_ = 0;
    std::vector<float> out_;
    Heard heard_;

    vspk_record_writer time_line_writer_{};
    vspk_ring_writer ring_writer_{};
    vspk_timeline time_line_{};
    std::deque<Anchor> anchors_;
    std::uint64_t start_number_ = 0;
    std::uint32_t virtual_rate_ = 0;  // 0 = as the output
    bool sounding_ = false;
    std::int64_t written_ = 0;  // next sample to write
    std::int64_t first_written_ = 0;
    double write_host_ = 0;
    std::vector<float> block_;
};

}  // namespace sim
