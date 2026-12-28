// SPDX-License-Identifier: BSL-1.0
//
// RingReader and Renderer against docs/SPEC.md 3.4, 3.5, 5.2 and 5.5, written without knowledge of
// the implementation. A small model of the driver and of the output runs on an invented host clock.
// Every ring frame carries its number, so the latency is measured from what comes out, not taken
// from the library.

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <thread>
#include <vector>

#include "check.h"
#include "downmix.h"
#include "latency.h"
#include "renderer.h"
#include "ring_reader.h"

using namespace vspk;

namespace {

constexpr double kMhz24 = 24e6;
constexpr double kGhz = 1e9;
constexpr double kIdScale = 1.0 / 8388608.0;  // 2^-23: numbers stay exact in a float below 1
constexpr double kTagScale = 1.0 / 1024.0;
constexpr std::uint32_t kSafety = 64;

// xorshift64*
class Random {
public:
    explicit Random(std::uint64_t seed) : state_(seed) {}
    std::uint64_t next() {
        state_ ^= state_ >> 12;
        state_ ^= state_ << 25;
        state_ ^= state_ >> 27;
        return state_ * 0x2545F4914F6CDD1Dull;
    }
    std::uint32_t below(std::uint32_t n) { return static_cast<std::uint32_t>((next() >> 32) % n); }
    double unit() { return static_cast<double>(next() >> 11) / 9007199254740992.0; }

private:
    std::uint64_t state_;
};

std::int64_t difference(std::uint64_t a, std::uint64_t b) {
    return static_cast<std::int64_t>(a - b);
}

// Writes as the real driver does: a time line at the start, then blocks at their presentation time.
class Driver {
public:
    Driver(vspk_shared *shared, double tps) : s_(shared), tps_(tps) {}

    void list(std::uint64_t client) { vspk_store_u64(&s_->broker.driver, client); }

    // A new driver process. `clear`: it also resets the time line, as SPEC 3.4 wants on attach.
    void attach(std::uint64_t client, std::uint64_t host, bool clear) {
        list(client);
        if (clear) {
            vspk_store_u64(&s_->driver.timeline_seq, 0);
            vspk_store_u32(&s_->driver.io_running, 0);
        }
        vspk_ring_writer_init(s_, &ring_, host);
        vspk_record_writer_init(&record_, host);
        next_start_ = host | 1u;
        writing = false;
        started_ = false;
    }

    // Frame 0 is presented at `host`; the first block written begins at `first`.
    void start(std::uint64_t host, std::uint64_t first, double rate, double ppm = 0) {
        t = vspk_timeline{};
        t.start = next_start_++;
        t.sample_rate = rate;
        t.start_position = ring_.end;
        t.start_sample = INT64_C(987654321012);
        t.anchor_sample = t.start_sample;
        t.anchor_host = host;
        t.host_ticks_per_frame = tps_ / rate / (1 + ppm * 1e-6);
        lines_.push_back(t);
        next = first;
        publish();
        vspk_store_u32(&s_->driver.io_running, 1);
        writing = true;
        started_ = true;
    }

    void stop() {
        vspk_store_u32(&s_->driver.io_running, 0);
        writing = false;
        started_ = false;
    }

    // Same start number, but another rate from the next block on.
    void change_rate(double rate) {
        t.anchor_host = present(next);
        t.anchor_sample = t.start_sample + static_cast<std::int64_t>(next);
        t.sample_rate = rate;
        t.host_ticks_per_frame = tps_ / rate;
        publish();
    }

    void run(std::uint64_t wall) {
        if (!started_) return;
        while (difference(wall, present(next)) >= 0) {
            if (writing) write_block(next);
            next += block;
        }
        const std::uint64_t anchor = static_cast<std::uint64_t>(t.anchor_sample - t.start_sample);
        if (reanchor && next >= anchor + 16384 + block) {
            t.anchor_host = present(anchor + 16384);
            t.anchor_sample += 16384;
            publish();
        }
    }

    void write_block(std::uint64_t first) {
        std::vector<float> data(std::size_t{block} * VSPK_CHANNELS);
        for (std::uint32_t f = 0; f < block; f++) {
            float *frame = &data[std::size_t{f} * VSPK_CHANNELS];
            const float id = static_cast<float>(static_cast<double>(first + f + 1) * kIdScale);
            for (std::uint32_t c = 0; c < VSPK_CHANNELS; c++)
                frame[c] = constant ? *constant : (c & 1u) ? -id : id;
            if (!constant) frame[1] = static_cast<float>(static_cast<double>(tag()) * kTagScale);
        }
        vspk_ring_write(s_, &ring_, t.start_position + first, data.data(), block);
    }

    std::uint64_t present(std::uint64_t index) const { return present(t, index); }
    static std::uint64_t present(const vspk_timeline &line, std::uint64_t index) {
        return vspk_timeline_host_time(&line, line.start_sample + static_cast<std::int64_t>(index));
    }

    std::size_t tag() const { return lines_.size(); }
    const vspk_timeline &line(std::size_t tag_number) const { return lines_.at(tag_number - 1); }

    // Frames of the present sound written so far, and the first of them that the ring still holds.
    std::uint64_t written() const {
        return vspk_load_u64(&s_->positions.write_end) - t.start_position;
    }
    std::uint64_t oldest() const {
        const std::uint64_t oldest_position =
            vspk_load_u64(&s_->positions.write_begin) - VSPK_RING_FRAMES;
        return oldest_position > t.start_position ? oldest_position - t.start_position : 0;
    }

    void publish() {
        lines_.back() = t;
        vspk_timeline_store(s_, &record_, &t);
    }

    vspk_timeline t{};
    std::uint32_t block = 512;
    std::uint64_t next = 0;
    bool writing = false;
    bool reanchor = true;
    std::optional<float> constant;  // plays this value instead of the frame numbers

private:
    vspk_shared *s_;
    double tps_;
    vspk_ring_writer ring_{};
    vspk_record_writer record_{};
    std::uint64_t next_start_ = 0;
    bool started_ = false;
    std::vector<vspk_timeline> lines_;
};

// Hands channels 0 and 1 through and checks how it is called.
class PassThrough final : public Processor {
public:
    void prepare(double, std::uint32_t) override {}
    std::uint32_t latency_frames() const override { return 0; }
    void process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME override {
        if (frames > most) most = frames;
        total += frames;
        for (std::size_t f = 0; f < frames; f++) {
            out[2 * f] = in[f * VSPK_CHANNELS];
            out[2 * f + 1] = in[f * VSPK_CHANNELS + 1];
        }
    }
    std::uint32_t most = 0;
    std::uint64_t total = 0;
};

struct Heard {
    std::uint32_t id;   // number of the frame in its sound, from 1; 0 = silence
    std::uint32_t tag;  // which sound
    double latency;     // true latency, in frames
};

struct Stamp {
    double sample_error = 0;
    double host_error = 0;  // ticks
    bool sample_valid = true;
    bool host_valid = true;
};

enum class Via { kReader, kRenderer };

struct Rig {
    Rig(Via v, double ticks_per_second, std::uint32_t sample_rate, std::uint32_t buffer_frames)
        : via(v),
          tps(ticks_per_second),
          rate(sample_rate),
          buffer(buffer_frames),
          target(latency_target(buffer_frames, kSafety).value()),
          shared(new_shared()),
          driver(shared, ticks_per_second),
          base(static_cast<std::uint64_t>(ticks_per_second * 3 * 86400) + 12345),
          tpf(ticks_per_second / sample_rate) {
        driver.attach(vspk_client_pack(501, 1), base - static_cast<std::uint64_t>(tps), true);
        volume(1);
        configure();
    }
    ~Rig() { std::free(shared); }
    Rig(const Rig &) = delete;
    Rig &operator=(const Rig &) = delete;

    void configure() {
        if (via == Via::kReader) {
            RingReader::Config c;
            c.shared = shared;
            c.ticks_per_second = tps;
            c.sample_rate = rate;
            c.target_frames = target;
            reader.configure(c);
        } else {
            Renderer::Config c;
            c.shared = shared;
            c.ticks_per_second = tps;
            c.sample_rate = rate;
            c.target_frames = target;
            c.max_frames = max_frames;
            c.processor = processor;
            renderer.configure(c);
        }
    }

    void volume(float gain) { vspk_store_u32(&shared->driver.volume_gain, vspk_f32_bits(gain)); }
    void mute(bool on) { vspk_store_u32(&shared->driver.muted, on ? 1 : 0); }

    std::uint64_t host() const { return base + static_cast<std::uint64_t>(std::llround(elapsed)); }
    // When the next callback runs: a buffer and the safety offset before its first frame is heard.
    std::uint64_t wall() const {
        return host() - static_cast<std::uint64_t>(std::llround((buffer + kSafety) * tpf));
    }

    // Starts a sound `ago` buffers before the next callback runs.
    void start(std::uint64_t first = 0, double ago = 0.5) {
        const double ticks = ago * buffer * tpf;
        driver.start(wall() - static_cast<std::uint64_t>(std::llround(ticks)), first, rate);
    }

    // The output does nothing for a while; the driver goes on.
    void pass(double seconds) { elapsed += seconds * tps; }

    void callback(const Stamp &stamp = {}) {
        driver.run(wall());
        OutputTime time;
        time.sample = sample + stamp.sample_error;
        time.host = host() + static_cast<std::uint64_t>(std::llround(stamp.host_error));
        time.sample_valid = stamp.sample_valid;
        time.host_valid = stamp.host_valid;

        const std::size_t channels = via == Via::kReader ? VSPK_CHANNELS : 2;
        out.assign(buffer * channels, 99.0f);
        if (via == Via::kReader) {
            reader.begin(time);
            for (std::uint32_t done = 0; done < buffer;) {
                const std::uint32_t n = std::min(piece, buffer - done);
                reader.read(&out[done * channels], n);
                done += n;
            }
            has_latency = reader.latency(latency);
        } else {
            renderer.render(time, out.data(), buffer);
        }
        if (decode) take(channels);
        sample += buffer;
        elapsed += buffer * tpf;
    }

    void callbacks(int n) {
        for (int i = 0; i < n; i++) callback();
    }

    RenderReport report() const {
        RenderReport r;
        CHECK(renderer.load_report(&r));
        return r;
    }

    // Lets both variants be checked in the same way.
    ReaderCounters counters() const {
        if (via == Via::kReader) return reader.counters();
        const RenderReport r = report();
        return {r.late_frames, r.lost_frames, r.skipped_frames, r.missed_frames};
    }
    std::uint64_t placement() const {
        return via == Via::kReader ? reader.placement() : report().placement;
    }
    bool playing() const { return via == Via::kReader ? reader.playing() : report().playing != 0; }
    std::int64_t spare() const {
        return via == Via::kReader ? reader.spare_frames() : report().spare_frames;
    }
    std::uint64_t placed_start() const {
        return via == Via::kReader ? reader.start() : report().start;
    }

    // Checks on what was heard, from index `from` on.
    std::size_t first_sound(std::size_t from = 0) const {
        while (from < heard.size() && heard[from].id == 0) from++;
        return from;
    }
    void check_silent(std::size_t from) const { CHECK(first_sound(from) == heard.size()); }
    void check_contiguous(std::size_t from) const {
        CHECK(from < heard.size() && heard[from].id != 0);
        for (std::size_t i = from + 1; i < heard.size(); i++) {
            CHECK(heard[i].id == heard[i - 1].id + 1);
            CHECK(heard[i].tag == heard[i - 1].tag);
        }
    }
    void check_on_target(std::size_t from, double tolerance = 1.01) const {
        bool any = false;
        for (std::size_t i = from; i < heard.size(); i++) {
            if (heard[i].id == 0) continue;
            any = true;
            CHECK(std::fabs(heard[i].latency - target) <= tolerance);
        }
        CHECK(any);
    }
    void check_no_counts() const {
        const ReaderCounters c = counters();
        CHECK(c.late == 0 && c.lost == 0 && c.skipped == 0 && c.missed == 0);
    }

    Via via;
    double tps;
    std::uint32_t rate;
    std::uint32_t buffer;
    std::uint32_t target;
    vspk_shared *shared;
    Driver driver;
    std::uint64_t base;
    double tpf;                // of the output
    double elapsed = 0;        // ticks from base to the next buffer's first frame
    double sample = 1.75e9;    // the output's own time line
    std::uint32_t piece = 1u << 30;
    std::uint32_t max_frames = 4096;
    PassThrough pass_through;
    Processor *processor = &pass_through;
    RingReader reader;
    Renderer renderer;
    std::vector<float> out;
    std::vector<Heard> heard;
    bool decode = true;
    bool has_latency = false;
    double latency = 0;

private:
    void take(std::size_t channels) {
        for (std::uint32_t f = 0; f < buffer; f++) {
            const float *frame = &out[f * channels];
            Heard h{static_cast<std::uint32_t>(std::lround(frame[0] / kIdScale)),
                    static_cast<std::uint32_t>(std::lround(frame[1] / kTagScale)), 0};
            CHECK(static_cast<double>(frame[0]) == h.id * kIdScale);
            CHECK((h.id == 0) == (h.tag == 0));
            for (std::size_t c = 2; c < channels; c++)
                CHECK(frame[c] == ((c & 1u) ? -frame[0] : frame[0]));
            if (h.id != 0) {
                const std::uint64_t presented = Driver::present(driver.line(h.tag), h.id - 1);
                h.latency = static_cast<double>(difference(host(), presented)) / tpf + f;
            }
            heard.push_back(h);
        }
    }
};

// ------------------------------------------------------------------------------------------------
// Starts (SPEC 5.2, F-22, F-23)

// "Places the start's first frame `target` frames after its presentation time: silence before it".
void test_start(Via via, double tps, std::uint32_t rate, std::uint32_t buffer, std::uint64_t first,
                double ago) {
    Rig rig(via, tps, rate, buffer);
    rig.callbacks(5);
    rig.check_silent(0);
    CHECK(rig.placement() == 0);
    CHECK(!rig.playing());

    const std::size_t begin = rig.heard.size();
    rig.start(first, ago);
    rig.callbacks(static_cast<int>(rate / 4 / buffer) + 4);

    const std::size_t sound = rig.first_sound();
    CHECK(sound < rig.heard.size());
    CHECK(rig.heard[sound].id == first + 1);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    // The padding before the first cycle is not counted, also if the reader comes to it first.
    rig.check_no_counts();
    CHECK(rig.placement() == 1);
    CHECK(rig.placed_start() == rig.driver.t.start);
    CHECK(rig.playing());
    // "Frames of silence before its first frame, counted from the first callback that could place
    // it".
    CHECK(rig.spare() + static_cast<std::int64_t>(first) ==
          static_cast<std::int64_t>(sound - begin));
}

void test_starts() {
    for (const Via via : {Via::kReader, Via::kRenderer})
        for (const double tps : {kMhz24, kGhz})
            for (const std::uint32_t buffer : {32u, 128u, 512u, 4096u})
                for (const std::uint64_t first : {std::uint64_t{0}, std::uint64_t{480}})
                    for (const double ago : {0.01, 0.37, 0.99})
                        test_start(via, tps, 48000, buffer, first, ago);
    for (const std::uint32_t rate : {8000u, 44100u, 96000u, 192000u})
        test_start(Via::kReader, kMhz24, rate, 512, 100, 0.61);
}

// "Otherwise the frames already due are skipped", and counted.
void test_late_start(Via via, double tps) {
    Rig rig(via, tps, 48000, 512);
    rig.start();
    rig.pass(0.100);
    rig.callbacks(20);
    CHECK(rig.heard[0].id > 1);
    rig.check_contiguous(0);
    rig.check_on_target(0);
    const ReaderCounters c = rig.counters();
    CHECK(c.skipped == rig.heard[0].id - 1);
    CHECK(c.late == 0 && c.lost == 0 && c.missed == 0);
    CHECK(rig.spare() == -static_cast<std::int64_t>(c.skipped));
    CHECK(rig.placement() == 1);
}

// The same with padding before the first cycle. Whether skipped padding counts is not specified.
void test_late_start_with_padding() {
    Rig rig(Via::kReader, kMhz24, 48000, 512);
    rig.start(480);
    rig.pass(0.100);
    rig.callbacks(20);
    CHECK(rig.heard[0].id > 481);
    rig.check_contiguous(0);
    rig.check_on_target(0);
    const std::uint64_t passed = rig.heard[0].id - 1;
    CHECK(rig.counters().skipped <= passed && rig.counters().skipped >= passed - 480);
}

// "What it asked for before that counts as padding, even if the first cycle was late."
void test_late_first_cycle() {
    Rig rig(Via::kReader, kMhz24, 48000, 512);
    rig.callbacks(5);
    rig.start(9600);  // 200 ms; the reader arrives after about 28 ms
    rig.callbacks(60);
    const std::size_t sound = rig.first_sound();
    CHECK(rig.heard[sound].id == 9601);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    rig.check_no_counts();
}

// A start that lies more than a ring in the future is unusable, until time has passed.
void test_start_in_the_future() {
    Rig rig(Via::kReader, kMhz24, 48000, 512);
    rig.callbacks(5);
    rig.driver.start(rig.wall() + 2 * static_cast<std::uint64_t>(rig.tps), 0, 48000);
    rig.callbacks(20);
    CHECK(rig.placement() == 0);
    rig.callbacks(200);
    const std::size_t sound = rig.first_sound();
    CHECK(sound < rig.heard.size() && rig.heard[sound].id == 1);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    rig.check_no_counts();
}

// "A router that joins a running sound places it in the same way." Skipped frames count "as far as
// the ring still holds them".
void test_join(Via via, double seconds) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.start();
    for (int i = 0; i < static_cast<int>(seconds * 100); i++) {
        rig.pass(0.010);
        rig.driver.run(rig.wall());
    }
    rig.callback();
    const std::uint64_t passed = rig.heard[0].id - 1;
    CHECK(rig.heard[0].id != 0);
    CHECK(rig.counters().skipped == passed - rig.driver.oldest());
    rig.callbacks(50);
    rig.check_contiguous(0);
    rig.check_on_target(0);
    CHECK(rig.counters().late == 0 && rig.counters().lost == 0 && rig.counters().missed == 0);
    CHECK(rig.placement() == 1 && rig.playing());

    // configure() forgets the placement; the next callback places the running sound again.
    const ReaderCounters before = rig.counters();
    const std::size_t from = rig.heard.size();
    rig.configure();
    rig.pass(0.050);
    rig.callbacks(20);
    rig.check_contiguous(from);
    rig.check_on_target(from);
    // Counters only grow, also across configure().
    const ReaderCounters after = rig.counters();
    CHECK(after.late >= before.late && after.lost >= before.lost);
    CHECK(after.skipped >= before.skipped && after.missed >= before.missed);
}

// "A sound that had already ended is not counted."
void test_already_finished(Via via) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.start();
    for (int i = 0; i < 100; i++) {
        rig.pass(0.010);
        rig.driver.run(rig.wall());
    }
    rig.driver.stop();
    rig.pass(0.500);
    rig.callbacks(50);
    rig.check_silent(0);
    rig.check_no_counts();
    CHECK(!rig.playing());

    // The next one plays as usual.
    rig.start();
    rig.callbacks(30);
    const std::size_t sound = rig.first_sound();
    CHECK(rig.heard[sound].id == 1 && rig.heard[sound].tag == 2);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    rig.check_no_counts();
}

// "A sound of which nothing is left to play when the output gets to it is ignored: it is neither
// placed nor counted nor reported." Here one that began and ended while no output ran, and one that
// was played before the output was opened again.
void test_ended_sound_is_ignored(Via via, bool heard_before) {
    Rig rig(via, kMhz24, 48000, 512);
    if (heard_before) {
        rig.start();
        rig.callbacks(50);
        rig.driver.stop();
        rig.callbacks(20);
    } else {
        rig.callbacks(5);
        rig.start();
        for (int i = 0; i < 20; i++) {  // less than a ring
            rig.pass(0.010);
            rig.driver.run(rig.wall());
        }
        rig.driver.stop();
    }
    const std::uint64_t placement = rig.placement();
    const std::uint64_t start = rig.placed_start();
    const std::int64_t spare = rig.spare();
    CHECK(placement == (heard_before ? 1 : 0));
    for (int i = 0; i < 2; i++) {
        rig.pass(0.100);
        rig.configure();
        const std::size_t from = rig.heard.size();
        rig.callbacks(50);
        rig.check_silent(from);
        rig.check_no_counts();
        CHECK(rig.placement() == placement && rig.placed_start() == start);
        CHECK(rig.spare() == spare && !rig.playing());
    }

    // The next one is a normal start.
    const std::size_t from = rig.heard.size();
    rig.start();
    rig.callbacks(30);
    const std::size_t sound = rig.first_sound(from);
    CHECK(rig.heard[sound].id == 1);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    rig.check_no_counts();
    CHECK(rig.placement() == placement + 1 && rig.placed_start() == rig.driver.t.start);
}

// The end of a sound that has stopped is played, as long as some of it is not yet due.
void test_end_is_left(Via via) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.start();
    for (int i = 0; i < 20; i++) {
        rig.pass(0.010);
        rig.driver.run(rig.wall());
    }
    rig.driver.stop();
    const std::uint64_t written = rig.driver.written();
    rig.callbacks(20);
    const std::uint64_t passed = rig.heard[0].id - 1;
    CHECK(rig.heard[0].id > 1 && rig.heard[0].id <= written);
    rig.check_on_target(0);
    const auto left = static_cast<std::size_t>(written - passed);
    for (std::size_t i = 0; i < left; i++) CHECK(rig.heard[i].id == passed + 1 + i);
    rig.check_silent(left);
    const ReaderCounters c = rig.counters();
    CHECK(c.skipped == passed && c.late == 0 && c.lost == 0 && c.missed == 0);
    CHECK(rig.placement() == 1 && rig.spare() == -static_cast<std::int64_t>(passed));
}

// "A new start number means the reader must place the sound again."
void test_new_start_while_playing(Via via, bool io_stops) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.start();
    rig.callbacks(100);
    if (io_stops) rig.driver.stop();
    const std::size_t from = rig.heard.size();
    const auto written = static_cast<std::uint32_t>(rig.driver.written());
    rig.start(0, 0.3);
    rig.callbacks(100);
    // Before its first frame the old sound goes on, as far as it was written, and then silence.
    std::size_t sound = from;
    while (rig.heard[sound].tag != 2) {
        const Heard &h = rig.heard[sound];
        const std::uint32_t next = rig.heard[from - 1].id + static_cast<std::uint32_t>(sound - from) + 1;
        CHECK(h.id == (next <= written ? next : 0));
        sound++;
    }
    CHECK(rig.heard[from].id != 0 && rig.heard[sound].id == 1);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    CHECK(rig.spare() == static_cast<std::int64_t>(sound - from));
    CHECK(rig.placement() == 2);
    CHECK(rig.placed_start() == rig.driver.t.start);
    const ReaderCounters c = rig.counters();
    CHECK(c.late == 0 && c.lost == 0 && c.missed == 0);
}

// The second of two new sounds comes while the end of the first is still played: that is not repeated and
// nothing of the sound in between, which had not begun yet, is heard.
void test_two_new_starts(Via via) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.start();
    rig.callbacks(100);
    rig.driver.stop();
    const std::size_t from = rig.heard.size();
    const auto written = static_cast<std::uint32_t>(rig.driver.written());
    rig.start(0, 0.3);
    rig.callback();
    rig.driver.stop();
    rig.start(0, 0.3);
    rig.callbacks(100);
    std::size_t sound = from;
    while (rig.heard[sound].tag != 3) {
        const std::uint32_t next = rig.heard[from - 1].id + static_cast<std::uint32_t>(sound - from) + 1;
        CHECK(rig.heard[sound].tag != 2 && rig.heard[sound].id == (next <= written ? next : 0));
        sound++;
    }
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    rig.check_no_counts();
}

// ------------------------------------------------------------------------------------------------
// Counters while a sound plays (SPEC 3.5)

// Late frames count while IO runs; the end of a stopped sound is heard and what follows is not
// counted.
void test_late_and_tail(Via via, std::uint32_t piece) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.piece = piece;
    rig.start();
    rig.callbacks(50);
    rig.check_no_counts();

    std::uint64_t expected = 0;
    std::uint64_t position = rig.heard.back().id;
    const std::size_t from = rig.heard.size();
    for (int i = 0; i < 60; i++) {
        rig.driver.writing = i >= 20;
        rig.callback();
        const std::uint64_t end = rig.driver.written();
        if (position + rig.buffer > end)
            expected += std::min<std::uint64_t>(rig.buffer, position + rig.buffer - end);
        position += rig.buffer;
        CHECK(rig.counters().late == expected);
    }
    CHECK(expected > 5000);
    // "The time line is never shifted to catch up."
    rig.check_on_target(from);
    CHECK(rig.heard.back().id == position);
    CHECK(rig.placement() == 1);

    rig.driver.stop();
    const std::uint64_t written = rig.driver.written();
    const std::size_t tail = rig.heard.size();
    rig.callbacks(30);
    CHECK(rig.heard[tail].id == position + 1);
    const std::size_t end = tail + static_cast<std::size_t>(written - position);
    CHECK(rig.heard[end - 1].id == written);
    rig.check_silent(end);
    const ReaderCounters c = rig.counters();
    CHECK(c.late == expected && c.lost == 0 && c.skipped == 0 && c.missed == 0);
    CHECK(!rig.playing());
}

// "Already overwritten: silence, counted as lost frames." A client that jumps ahead by more than a
// ring overwrites what is still to be played; "the time line is kept" (SPEC 8).
void test_lost(Via via) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.start();
    rig.callbacks(50);
    const std::uint64_t jump = rig.driver.next + 40000;
    const std::size_t from = rig.heard.size();
    std::uint64_t position = rig.heard.back().id;
    const std::uint64_t first = position;
    rig.driver.write_block(jump);

    std::uint64_t expected = 0;
    for (int i = 0; i < 120; i++) {
        rig.callback();
        const std::uint64_t oldest = rig.driver.oldest();
        if (oldest > position) expected += std::min<std::uint64_t>(rig.buffer, oldest - position);
        position += rig.buffer;
        CHECK(rig.counters().lost == expected);
    }
    CHECK(expected > 5000);
    const std::size_t sound = rig.first_sound(from);
    CHECK(rig.heard[sound].id == jump + 1);
    CHECK(sound - from == jump - first);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    CHECK(rig.counters().late == 0 && rig.counters().skipped == 0 && rig.counters().missed == 0);
    CHECK(rig.placement() == 1);
}

// ------------------------------------------------------------------------------------------------
// The output's time line (SPEC 5.2)

// "Its sample time jumps, and the host clock agrees within 5 ms": passes over the same number of
// frames, which count as missed.
void test_output_skips(Via via, double disagreement_seconds) {
    constexpr std::uint32_t kJump = 3000;
    Rig rig(via, kMhz24, 48000, 512);
    rig.start();
    rig.callbacks(100);
    const std::uint32_t last = rig.heard.back().id;
    const std::size_t from = rig.heard.size();
    rig.sample += kJump;
    rig.elapsed += kJump * rig.tpf + disagreement_seconds * rig.tps;
    rig.callbacks(100);
    CHECK(rig.heard[from].id == last + kJump + 1);
    rig.check_contiguous(from);
    rig.check_on_target(from, 1.01 + std::fabs(disagreement_seconds) * rig.rate);
    CHECK(rig.placement() == 1);
    const ReaderCounters c = rig.counters();
    CHECK(c.missed == kJump);
    CHECK(c.late == 0 && c.lost == 0 && c.skipped == 0);
}

// The same in the silence before a sound: its first frame stays where it was; nothing was missed.
void test_output_skips_before_the_sound() {
    Rig rig(Via::kReader, kMhz24, 48000, 512);
    rig.callbacks(5);
    rig.start(0, 0.0);
    rig.callback();
    CHECK(rig.placement() == 1);
    rig.sample += 100;
    rig.elapsed += 100 * rig.tpf;
    rig.callbacks(20);
    const std::size_t sound = rig.first_sound();
    CHECK(rig.heard[sound].id == 1);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    rig.check_no_counts();
}

// "Three time stamps in a row are more than 5 ms away from where the earlier ones lead."
void test_output_stalls(Via via) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.start();
    rig.callbacks(100);
    const std::size_t from = rig.heard.size() - 1;
    rig.pass(0.100);  // the output's sample time does not notice
    rig.callbacks(2);
    rig.check_contiguous(from);
    CHECK(rig.placement() == 1);

    const std::uint32_t last = rig.heard.back().id;
    const std::size_t again = rig.heard.size();
    rig.callbacks(100);
    rig.check_contiguous(again);
    rig.check_on_target(again);
    CHECK(rig.placement() == 2);
    const ReaderCounters c = rig.counters();
    CHECK(c.missed == rig.heard[again].id - last - 1);
    CHECK(c.missed > 4000);
    CHECK(c.late == 0 && c.lost == 0);
}

// "When the sample time goes back or jumps without the host clock agreeing": placed at once.
void test_output_restarts(Via via, double new_sample, double pause) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.start();
    rig.callbacks(100);
    const std::uint32_t last = rig.heard.back().id;
    const std::size_t from = rig.heard.size();
    rig.sample = new_sample;
    rig.pass(pause);
    rig.callbacks(100);
    rig.check_contiguous(from);
    rig.check_on_target(from);
    CHECK(rig.placement() == 2);
    const ReaderCounters c = rig.counters();
    if (rig.heard[from].id > last) CHECK(c.missed == rig.heard[from].id - last - 1);
    CHECK(c.late == 0 && c.lost == 0);
}

// "A single one is taken as wrong and ignored", also two, as long as there are not three in a row.
void test_wild_time_stamps() {
    Rig rig(Via::kReader, kMhz24, 48000, 512);
    rig.start();
    rig.callbacks(100);
    const std::size_t from = rig.heard.size();
    for (const double seconds : {0.050, -0.050, 0.006, 5000.0, -5000.0}) {
        for (int in_a_row = 1; in_a_row <= 2; in_a_row++) {
            for (int i = 0; i < in_a_row; i++) {
                Stamp wild;
                wild.host_error = seconds * rig.tps;
                rig.callback(wild);
                CHECK(!rig.has_latency);  // "false ... if the output's time stamp is implausible"
            }
            rig.callback();
            CHECK(rig.has_latency && std::fabs(rig.latency - rig.target) <= 1.01);
        }
    }
    rig.check_contiguous(from);
    rig.check_on_target(from);
    CHECK(rig.placement() == 1);
    rig.check_no_counts();
}

// "Without both valid parts the callback goes on from the previous one."
void test_invalid_time_stamps(Via via) {
    Rig rig(via, kMhz24, 48000, 512);
    Stamp invalid[3];
    for (Stamp &stamp : invalid) {
        stamp.sample_error = 1e8;
        stamp.host_error = -1e10;
        stamp.sample_valid = stamp.host_valid = false;
    }
    invalid[1].sample_valid = true;
    invalid[2].host_valid = true;

    // Nothing can be placed before the first valid one.
    for (const Stamp &stamp : invalid) rig.callback(stamp);
    rig.check_silent(0);
    CHECK(rig.placement() == 0);

    rig.start();
    for (int i = 0; i < 100; i++) rig.callback();
    const std::size_t sound = rig.first_sound();
    for (int i = 0; i < 90; i++) rig.callback(i % 10 == 9 ? Stamp{} : invalid[i % 3]);
    rig.callbacks(5);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    CHECK(rig.placement() == 1);
    CHECK(rig.counters().missed == 0 && rig.counters().late == 0 && rig.counters().lost == 0);
}

// Drift moves the latency slowly. The library's number must follow the true one, and the sound must
// not be placed again although the total exceeds 5 ms. The latency is
// measured with single time stamps and does not lag behind.
void test_drift(double ppm, double jitter_seconds) {
    Rig rig(Via::kReader, kMhz24, 48000, 512);
    Random random(7);
    const double tolerance =
        1.01 + (1.5 * std::fabs(ppm) * 1e-6 + jitter_seconds) * static_cast<double>(rig.rate);
    rig.start();
    rig.callbacks(20);
    rig.tpf = rig.tps / rig.rate / (1 + ppm * 1e-6);
    const std::size_t from = rig.heard.size();
    for (int i = 0; i < 3750; i++) {  // 40 s
        Stamp stamp;
        stamp.host_error = jitter_seconds * (2 * random.unit() - 1) * rig.tps;
        const std::size_t begin = rig.heard.size();
        rig.callback(stamp);
        CHECK(rig.has_latency);
        CHECK(std::fabs(rig.latency - rig.heard[begin].latency) <= tolerance);
    }
    rig.check_contiguous(from);
    CHECK(rig.placement() == 1);
    const double moved = rig.heard.back().latency - rig.target;
    CHECK(std::fabs(moved + ppm * 1e-6 * 40 * rig.rate) < 3);
    rig.check_no_counts();
}

// "The placement uses the output's time stamps smoothed over 10 s, not that of a single callback."
// Uniform jitter of +-30 frames has a standard deviation of 17.3. The mean of the 94 time stamps of
// the first second has 1.8, later ones less. Limits: five times 1.8 plus rounding for each start,
// and 3 for the root mean square.
void test_jitter_at_the_start() {
    constexpr int kStarts = 100;
    Rig rig(Via::kReader, kMhz24, 48000, 512);
    Random random(11);
    const auto jittered = [&](int callbacks) {
        for (int i = 0; i < callbacks; i++) {
            Stamp stamp;
            stamp.host_error = 30 * (2 * random.unit() - 1) * rig.tpf;
            rig.callback(stamp);
        }
    };
    jittered(300);
    double square = 0;
    for (int i = 0; i < kStarts; i++) {
        const std::size_t from = rig.heard.size();
        rig.start(0, random.unit());
        jittered(15);
        std::size_t sound = from;  // after the end of the last one
        while (sound < rig.heard.size() && rig.heard[sound].tag != rig.driver.tag()) sound++;
        CHECK(sound < rig.heard.size() && rig.heard[sound].id == 1);
        rig.check_contiguous(sound);
        const double error = rig.heard[sound].latency - rig.target;
        CHECK(std::fabs(error) < 10);
        square += error * error;
        rig.driver.stop();
    }
    CHECK(std::sqrt(square / kStarts) < 3);
    CHECK(rig.placement() == kStarts);
}

// ------------------------------------------------------------------------------------------------
// Unusable time lines (SPEC 5.2, 3.4)

// "Its rate is not the output's": silence until the virtual device has followed.
void test_rate_mismatch(Via via, bool new_number) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.callbacks(5);
    rig.driver.start(rig.wall(), 0, 44100);
    rig.callbacks(50);
    rig.check_silent(0);
    rig.check_no_counts();
    CHECK(!rig.playing());

    const std::size_t from = rig.heard.size();
    if (new_number)
        rig.start();
    else
        rig.driver.change_rate(48000);
    rig.callbacks(50);
    const std::size_t sound = rig.first_sound(from);
    CHECK(sound < rig.heard.size());
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    CHECK(rig.playing());
    CHECK(rig.counters().late == 0 && rig.counters().lost == 0);
    if (new_number) CHECK(rig.heard[sound].id == 1);
}

// "Its ticks per frame are more than 1000 ppm from nominal."
void test_ticks_per_frame() {
    for (const double ppm : {800.0, -800.0, 1200.0, -1200.0}) {
        Rig rig(Via::kReader, kGhz, 48000, 512);
        rig.callbacks(5);
        rig.driver.start(rig.wall(), 0, 48000, ppm);
        rig.callbacks(20);
        if (std::fabs(ppm) > 1000) {
            rig.check_silent(0);
            CHECK(rig.placement() == 0 && !rig.playing());
            rig.check_no_counts();
        } else {
            const std::size_t sound = rig.first_sound();
            CHECK(rig.heard[sound].id == 1);
            // SPEC 9 allows 2 frames; the clocks drift by 0.6 between placement and first frame.
            CHECK(std::fabs(rig.heard[sound].latency - rig.target) <= 2);
            rig.check_contiguous(sound);
        }
    }
}

// "The router ignores the fields of a driver that the broker no longer lists as attached."
void test_no_driver(Via via) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.driver.list(0);
    rig.start();
    rig.callbacks(50);
    rig.check_silent(0);
    rig.check_no_counts();
    CHECK(!rig.playing());
    CHECK(rig.placement() == 0);
    if (via == Via::kReader) CHECK(!rig.reader.has_driver());
}

// "Left behind by a driver that has been replaced": silent although the record is still there.
void test_replaced_driver(Via via, bool gap_between, bool clears, bool rebuilt = false) {
    Rig rig(via, kMhz24, 48000, 512);
    rig.start();
    rig.callbacks(100);
    CHECK(rig.playing());
    if (via == Via::kReader) CHECK(rig.reader.has_driver());

    // The old process is gone; IO running and its time line stay in the memory.
    rig.driver.writing = false;
    rig.driver.reanchor = false;
    const std::size_t from = rig.heard.size();
    if (gap_between) {
        rig.driver.list(0);
        rig.callbacks(10);
    }
    if (rebuilt) rig.configure();  // no callback before the new driver is there
    const std::uint64_t client = vspk_client_pack(777, 2);
    rig.driver.list(client);
    rig.callbacks(20);
    rig.check_silent(from);
    CHECK(!rig.playing());
    rig.check_no_counts();

    rig.driver.attach(client, rig.wall(), clears);
    rig.callbacks(10);
    rig.check_silent(from);

    rig.start();
    rig.callbacks(50);
    const std::size_t sound = rig.first_sound(from);
    CHECK(sound < rig.heard.size());
    CHECK(rig.heard[sound].id == 1 && rig.heard[sound].tag == 2);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    CHECK(rig.playing());
    rig.check_no_counts();
}

// "If it fails, it goes on with its last record, or plays silence until the next callback if it has
// no valid one." On VSPK_LOAD_NONE the reader drops the time line (protocol.h).
void test_unreadable_record() {
    Rig rig(Via::kReader, kMhz24, 48000, 512);
    std::uint64_t *seq = &rig.shared->driver.timeline_seq;
    rig.driver.reanchor = false;
    rig.start();
    const std::uint64_t even = vspk_load_u64(seq);
    vspk_store_u64(seq, even + 1);
    rig.callbacks(3);
    rig.check_silent(0);
    vspk_store_u64(seq, even);
    rig.callbacks(50);
    const std::size_t sound = rig.first_sound();
    CHECK(sound < rig.heard.size());
    vspk_store_u64(seq, even + 1);
    rig.callbacks(20);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    CHECK(rig.placement() == 1);

    vspk_store_u64(seq, 0);
    const std::size_t from = rig.heard.size();
    rig.callbacks(5);
    rig.check_silent(from);
    CHECK(!rig.playing());
}

// "Otherwise the end of the last sound could count as late": IO starts again in the middle of a
// callback, after the reader has looked at the time line.
void test_start_during_callback() {
    Rig rig(Via::kReader, kMhz24, 48000, 512);
    rig.start();
    rig.callbacks(50);
    rig.driver.stop();
    rig.callbacks(10);
    rig.check_no_counts();
    std::vector<float> frames(std::size_t{512} * VSPK_CHANNELS);
    rig.reader.begin({rig.sample, rig.host(), true, true});
    rig.driver.start(rig.host(), 480, rig.rate);
    rig.reader.read(frames.data(), 512);
    CHECK(!rig.reader.playing());
    rig.check_no_counts();
}

// "Copies are validated": any content gives finite output, and a sane driver plays afterwards.
void test_garbage(bool use_downmix, std::uint64_t seed) {
    Downmix downmix;
    Rig rig(Via::kRenderer, kMhz24, 48000, 256);
    if (use_downmix) rig.processor = &downmix;
    rig.decode = !use_downmix;  // the downmix does not keep the frame numbers
    rig.configure();
    rig.start();
    rig.callbacks(20);
    rig.decode = false;

    Random random(seed);
    const double odd[10] = {0.0, -0.0, -1.0, 1e-300, 1e300, 48000.0, 500.0, HUGE_VAL, -HUGE_VAL,
                          std::nan("")};
    const auto any_double = [&] { return odd[random.below(10)]; };
    const auto any_u32 = [&] { return static_cast<std::uint32_t>(random.next()); };
    vspk_driver_block &d = rig.shared->driver;
    RenderReport last = rig.report();
    for (int i = 0; i < 6000; i++) {
        rig.driver.run(rig.wall());
        std::uint64_t words[VSPK_TIMELINE_WORDS];
        memcpy(words, &rig.driver.t, sizeof words);
        const std::uint32_t kind = random.below(4);
        if (kind == 0) {
            for (std::uint64_t &word : words) word = random.next();
        } else if (kind == 1) {  // plausible but for one word
            words[random.below(VSPK_TIMELINE_WORDS)] = random.next();
        } else if (kind == 2) {
            words[random.below(2) == 0 ? 1 : 6] = vspk_f64_bits(any_double());
            words[random.below(VSPK_TIMELINE_WORDS)] = random.next() >> random.below(64);
        }  // else: the valid one
        for (std::size_t w = 0; w < VSPK_TIMELINE_WORDS; w++)
            vspk_store_u64(&d.timeline[w], words[w]);
        const std::uint64_t seq = random.next();
        vspk_store_u64(&d.timeline_seq, random.below(8) == 0 ? seq : seq & ~1ull);
        vspk_store_u32(&d.io_running, any_u32() >> random.below(32));
        vspk_store_u32(&d.volume_gain, random.below(2) == 0 ? vspk_f32_bits(1.0f) : any_u32());
        vspk_store_u32(&d.muted, random.below(4) == 0 ? any_u32() : 0);
        vspk_store_u64(&d.rate_request, random.next());
        vspk_store_u64(&d.io_cycles, random.next());
        vspk_store_u64(&d.gap_frames, random.next());
        vspk_store_u64(&d.dropped_frames, random.next());
        if (random.below(3) == 0)
            vspk_store_u64(&rig.shared->positions.write_begin, random.next() >> random.below(64));
        if (random.below(3) == 0)
            vspk_store_u64(&rig.shared->positions.write_end, random.next() >> random.below(64));
        const std::uint32_t where = random.below(VSPK_RING_FRAMES * VSPK_CHANNELS - 512);
        for (std::uint32_t k = 0; k < 512; k++)
            vspk_store_u32(&rig.shared->ring[where + k], any_u32());

        rig.callback();
        for (const float x : rig.out) CHECK(std::isfinite(x) && std::fabs(x) <= 1.0f);
        const RenderReport r = rig.report();
        CHECK(r.late_frames >= last.late_frames && r.lost_frames >= last.lost_frames);
        CHECK(r.skipped_frames >= last.skipped_frames && r.missed_frames >= last.missed_frames);
        CHECK(r.clipped_samples >= last.clipped_samples && r.placement >= last.placement);
        last = r;
    }
    if (use_downmix) return;

    rig.driver.attach(vspk_client_pack(900, 3), rig.wall(), true);
    rig.volume(1);
    rig.mute(false);
    rig.callbacks(20);  // also ends the gain ramp
    rig.decode = true;
    rig.callbacks(5);
    rig.start();
    const std::size_t from = rig.heard.size();
    rig.callbacks(100);
    const std::size_t sound = rig.first_sound(from);
    CHECK(sound < rig.heard.size() && rig.heard[sound].id == 1);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
}

// ------------------------------------------------------------------------------------------------
// Renderer (SPEC 5.5)

// Longer callbacks are rendered in pieces; the processor never gets more than max_frames, and is
// "called also for silence".
void test_long_callbacks() {
    Rig rig(Via::kRenderer, kMhz24, 48000, 1000);
    rig.max_frames = 256;
    rig.configure();
    rig.callbacks(5);
    rig.start();
    rig.callbacks(30);
    const std::size_t sound = rig.first_sound();
    CHECK(rig.heard[sound].id == 1);
    rig.check_contiguous(sound);
    rig.check_on_target(sound);
    rig.check_no_counts();
    CHECK(rig.pass_through.most <= 256);
    CHECK(rig.pass_through.total == 35u * 1000u);
    CHECK(rig.report().callbacks == 35);
}

// The next callbacks' left channel, after a change of the gain or mute. Both channels are alike.
std::vector<float> left(Rig &rig, int callbacks) {
    std::vector<float> samples;
    for (int i = 0; i < callbacks; i++) {
        rig.callback();
        for (std::size_t f = 0; f < rig.buffer; f++) {
            CHECK(rig.out[2 * f] == rig.out[2 * f + 1]);
            samples.push_back(rig.out[2 * f]);
        }
    }
    return samples;
}

// "A ramp of about 10 ms on changes": from a to b, monotonic and without a step.
void check_ramp(const std::vector<float> &x, float a, float b, std::uint32_t rate) {
    const double frames = 0.010 * rate;
    const double step = std::fabs(static_cast<double>(b) - static_cast<double>(a)) / frames;
    float previous = a;
    std::size_t reached = x.size();
    for (std::size_t i = 0; i < x.size(); i++) {
        CHECK(b > a ? x[i] >= previous - 1e-6f : x[i] <= previous + 1e-6f);
        CHECK(std::fabs(static_cast<double>(x[i]) - static_cast<double>(previous)) <= 1.2 * step);
        if (std::fabs(x[i] - b) < 1e-6f) reached = std::min(reached, i);
        previous = x[i];
    }
    CHECK(static_cast<double>(reached) > 0.85 * frames);
    CHECK(static_cast<double>(reached) < 1.15 * frames);
    CHECK(std::fabs(x.back() - b) < 1e-6f);
}

void test_volume() {
    Rig rig(Via::kRenderer, kMhz24, 48000, 128);
    rig.decode = false;
    rig.driver.constant = 0.5f;
    rig.start();
    rig.callbacks(50);
    for (const float x : left(rig, 4)) CHECK(x == 0.5f);

    rig.volume(0.25f);
    check_ramp(left(rig, 10), 0.5f, 0.125f, rig.rate);
    rig.mute(true);
    check_ramp(left(rig, 10), 0.125f, 0.0f, rig.rate);
    for (const float x : left(rig, 4)) CHECK(x == 0.0f);
    rig.volume(1.0f);  // still muted
    for (const float x : left(rig, 10)) CHECK(x == 0.0f);
    rig.mute(false);
    check_ramp(left(rig, 10), 0.0f, 0.5f, rig.rate);
    // Anything but 0 to 1 counts as silence (vspk_volume_load).
    rig.volume(std::nanf(""));
    check_ramp(left(rig, 10), 0.5f, 0.0f, rig.rate);
    CHECK(rig.report().clipped_samples == 0);
}

// F-11: with everything at full scale a gain of 0.5 clips, but not at a lower volume, because the
// limiter comes after the volume.
void test_clipping_with_downmix() {
    Downmix downmix;
    Rig rig(Via::kRenderer, kMhz24, 48000, 128);
    rig.processor = &downmix;
    rig.configure();
    rig.decode = false;
    rig.driver.constant = 1.0f;
    rig.volume(0.5f);
    rig.start();
    rig.callbacks(50);
    for (const float x : left(rig, 4)) CHECK(std::fabs(x - 0.78f) < 0.001f);
    CHECK(rig.report().clipped_samples == 0);
    rig.volume(1.0f);
    rig.callbacks(10);
    const std::uint64_t before = rig.report().clipped_samples;
    CHECK(before > 0);
    for (const float x : left(rig, 4)) CHECK(x == 1.0f);
    CHECK(rig.report().clipped_samples == before + 4 * 128 * 2);
}

// "The render callback measures the peak of each of the 8 input channels and of both output channels."
void test_levels() {
    const float inf = INFINITY;
    for (const auto &[in, level] : {std::pair(-0.25f, 0.25f), std::pair(2.0f, 2.0f),
                                    std::pair(std::nanf(""), 0.0f), std::pair(inf, FLT_MAX)}) {
        Rig rig(Via::kRenderer, kMhz24, 48000, 128);
        rig.decode = false;
        rig.driver.constant = in;
        rig.volume(0.5f);
        rig.start();
        rig.callbacks(50);
        float levels[kLevels];
        rig.renderer.take_levels(levels);
        for (std::size_t c = 0; c < VSPK_CHANNELS; c++) CHECK(levels[c] == level);
        const float out = std::fmin(level * 0.5f, 1.0f);
        CHECK(levels[VSPK_CHANNELS] == out && levels[VSPK_CHANNELS + 1] == out);
        rig.renderer.take_levels(levels);
        for (const float l : levels) CHECK(l == 0);
    }
}

void test_report() {
    Rig rig(Via::kRenderer, kMhz24, 48000, 512);
    RenderReport r;
    if (rig.renderer.load_report(&r)) CHECK(r.callbacks == 0 && r.placement == 0);
    rig.callbacks(3);
    r = rig.report();
    CHECK(r.callbacks == 3 && r.time_stamps == 3 && r.playing == 0 && r.placement == 0);
    CHECK(r.latency_count == 0);

    rig.start();
    for (std::uint64_t i = 4; i <= 100; i++) {
        const double sample = rig.sample;
        const std::uint64_t host = rig.host();
        rig.callback();
        r = rig.report();
        CHECK(r.callbacks == i && r.time_stamps == i);
        CHECK(r.output_sample == sample && r.output_host == host);
        CHECK(r.playing == 1 && r.placement == 1 && r.start == rig.driver.t.start);
    }
    CHECK(r.latency_count > 80 && r.latency_count <= 97);
    CHECK(std::fabs(r.latency_sum / static_cast<double>(r.latency_count) - rig.target) <= 1.01);

    // An invalid time stamp leaves the last valid one.
    Stamp invalid;
    invalid.sample_valid = invalid.host_valid = false;
    invalid.sample_error = 12345;
    rig.callback(invalid);
    const RenderReport after = rig.report();
    CHECK(after.callbacks == 101 && after.time_stamps == 100);
    CHECK(after.output_sample == r.output_sample && after.output_host == r.output_host);

    // Sum and number are "since this placement": they start over.
    rig.start();
    rig.callback();
    r = rig.report();
    CHECK(r.placement == 2 && r.latency_count <= 1);
    rig.driver.stop();
    rig.callback();
    CHECK(rig.report().playing == 0);
}

// "Published as a whole": another thread never sees a mixture of two callbacks.
void test_report_from_another_thread() {
    Rig rig(Via::kRenderer, kMhz24, 48000, 32);
    rig.decode = false;
    const double first = rig.sample;
    std::atomic<bool> done{false};
    std::atomic<bool> good{true};
    std::thread control([&] {
        std::uint64_t last = 0;
        while (!done.load()) {
            RenderReport r;
            if (!rig.renderer.load_report(&r) || r.callbacks == 0) continue;
            const double expected = first + static_cast<double>(r.callbacks - 1) * 32;
            if (r.output_sample != expected || r.time_stamps != r.callbacks || r.callbacks < last)
                good = false;
            last = r.callbacks;
        }
    });
    rig.callbacks(50000);
    done = true;
    control.join();
    CHECK(good.load());
}

}  // namespace

int main() {
    test_starts();
    for (const Via via : {Via::kReader, Via::kRenderer}) {
        test_late_start(via, kMhz24);
        test_late_start(via, kGhz);
        test_join(via, 0.3);
        test_join(via, 5);
        test_already_finished(via);
        test_ended_sound_is_ignored(via, false);
        test_ended_sound_is_ignored(via, true);
        test_end_is_left(via);
        test_new_start_while_playing(via, true);
        test_new_start_while_playing(via, false);
        test_two_new_starts(via);
        test_late_and_tail(via, 1u << 30);
        test_lost(via);
        test_output_skips(via, 0);
        test_output_skips(via, 0.002);
        test_output_stalls(via);
        test_output_restarts(via, 0, 0.100);
        test_output_restarts(via, 1.75e9, 0);        // back to where it began
        test_output_restarts(via, 1.75e9 + 1e6, 0);   // forward, the host clock disagrees
        test_invalid_time_stamps(via);
        test_rate_mismatch(via, true);
        test_rate_mismatch(via, false);
        test_no_driver(via);
        for (const bool gap : {false, true})
            for (const bool clears : {false, true}) test_replaced_driver(via, gap, clears);
        test_replaced_driver(via, true, true, true);
        test_replaced_driver(via, false, false, true);
    }
    test_late_and_tail(Via::kReader, 100);
    test_late_start_with_padding();
    test_late_first_cycle();
    test_start_in_the_future();
    test_output_skips_before_the_sound();
    test_wild_time_stamps();
    test_jitter_at_the_start();
    test_drift(-200, 0);
    test_drift(100, 0);
    test_drift(-200, 0.0003);
    test_ticks_per_frame();
    test_unreadable_record();
    test_start_during_callback();
    test_garbage(false, 1);
    test_garbage(true, 2);
    test_long_callbacks();
    test_volume();
    test_clipping_with_downmix();
    test_levels();
    test_report();
    test_report_from_another_thread();
    return 0;
}
