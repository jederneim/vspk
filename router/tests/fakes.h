// SPDX-License-Identifier: BSL-1.0
//
// The world around a Router, in real time and without hardware: an audio system whose outputs are
// threads, a real broker run as this user, and the driver's side of the shared memory. Every sample
// of a sound carries its number, so that the latency is measured on what comes out.
#pragma once

#include <fcntl.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "audio_system.h"
#include "check.h"
#include "vspk/client.h"

extern char **environ;

namespace fake {

inline double ticks_per_second() {
    static const double value = [] {
        mach_timebase_info_data_t timebase;
        mach_timebase_info(&timebase);
        return 1e9 * timebase.denom / timebase.numer;
    }();
    return value;
}
inline std::uint64_t now() { return mach_absolute_time(); }
inline double seconds_since(std::uint64_t start) {
    return static_cast<double>(static_cast<std::int64_t>(now() - start)) / ticks_per_second();
}
inline void sleep_seconds(double seconds) { usleep(static_cast<useconds_t>(seconds * 1e6)); }

// Waits for up to 15 s: the machine may be loaded.
#define EVENTUALLY(condition)                                                                    \
    do {                                                                                         \
        const std::uint64_t eventually_start = fake::now();                                      \
        while (!(condition) && fake::seconds_since(eventually_start) < 15) usleep(5000);         \
        CHECK(condition);                                                                        \
    } while (0)

// ---- The audio system

inline constexpr float kNotRendered = 9;

struct Block {
    std::uint64_t host;  // when its first frame is presented
    std::uint32_t rate;
    std::uint32_t frames;
    std::size_t at;  // in the samples
};

struct World {
    std::mutex lock;
    std::map<std::string, vspk::OutputDevice> devices;
    std::map<std::string, vspk::OutputTiming> timings;
    std::set<std::string> refused;
    bool open_fails = false;
    bool start_fails = false;
    double start_delay = 0;  // before the first callback, seconds
    int opens = 0;
    std::string opened;  // UID of the last one
    std::vector<Block> blocks;
    std::vector<float> samples;

    std::atomic<bool> available{true};
    std::atomic<int> silent_up_to{0};  // outputs opened so far that call back no more
    std::atomic<int> outputs{0};       // that exist
    std::atomic<int> threads{0};       // that run
    std::atomic<int> sleep_allowed{0};
    std::atomic<std::uint64_t> output_callbacks{0};  // of the last one opened
    std::atomic<std::uint32_t> last_id{100};

    void add(const std::string &uid, std::uint32_t rate, vspk::OutputTiming timing) {
        const std::lock_guard guard(lock);
        vspk::OutputDevice d;
        d.id = ++last_id;
        d.uid = uid;
        d.name = "Fake " + uid;
        d.rate = rate;
        d.rates = {44100, 48000, 96000};
        devices[uid] = d;
        timings[uid] = timing;
    }
    void remove(const std::string &uid) {
        const std::lock_guard guard(lock);
        devices.erase(uid);
    }
    void set_rate(const std::string &uid, std::uint32_t rate) {
        const std::lock_guard guard(lock);
        devices.at(uid).rate = rate;
    }
    bool exists(const std::string &uid, std::uint32_t id) {
        const std::lock_guard guard(lock);
        const auto found = devices.find(uid);
        return found != devices.end() && found->second.id == id;
    }
    void stall() {
        const std::lock_guard guard(lock);
        silent_up_to = opens;
    }
    int open_count() {
        const std::lock_guard guard(lock);
        return opens;
    }
    std::string opened_uid() {
        const std::lock_guard guard(lock);
        return opened;
    }
    std::size_t block_count() {
        const std::lock_guard guard(lock);
        return blocks.size();
    }
    std::vector<float> all_samples() {
        const std::lock_guard guard(lock);
        return samples;
    }
    // The last frame that was played.
    std::pair<float, float> last_frame() {
        const std::lock_guard guard(lock);
        if (samples.size() < 2) return {kNotRendered, kNotRendered};
        return {samples[samples.size() - 2], samples.back()};
    }
};

class FakeOutput final : public vspk::Output {
public:
    FakeOutput(std::shared_ptr<World> world, vspk::OutputDevice device, vspk::OutputTiming timing,
               vspk::OutputClient *client, int number)
        : world_(std::move(world)), device_(std::move(device)), timing_(timing), client_(client),
          number_(number) {
        world_->outputs++;
    }
    ~FakeOutput() override {
        stop();
        world_->outputs--;
    }
    vspk::OutputTiming timing() const override { return timing_; }
    bool start() override {
        double delay;
        {
            const std::lock_guard guard(world_->lock);
            if (world_->start_fails) return false;
            delay = world_->start_delay;
        }
        CHECK(!thread_.joinable());
        quit_ = false;
        thread_ = std::thread([this, delay] { run(delay); });
        return true;
    }
    void stop() override {
        quit_ = true;
        if (thread_.joinable()) thread_.join();
    }

private:
    void run(double delay) {
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
        world_->threads++;
        const std::uint64_t begun = now();
        while (!quit_ && seconds_since(begun) < delay) usleep(2000);
        const std::uint32_t frames = timing_.buffer_frames;
        const double per_frame = ticks_per_second() / device_.rate;
        const double ahead = (frames + timing_.safety_offset) * per_frame;
        const auto first = static_cast<double>(now());
        std::vector<float> out(std::size_t{frames} * 2);
        // On an even grid, also when this thread wakes up late.
        for (std::uint64_t n = 0; !quit_; n++) {
            const double due = first + static_cast<double>(n * frames) * per_frame;
            mach_wait_until(static_cast<std::uint64_t>(due));
            if (quit_) break;
            if (number_ <= world_->silent_up_to || !world_->exists(device_.uid, device_.id))
                continue;
            const auto host = static_cast<std::uint64_t>(due + ahead);
            std::fill(out.begin(), out.end(), kNotRendered);
            world_->output_callbacks++;
            client_->render({static_cast<double>(n * frames), host, true, true}, out.data(),
                            frames);
            for (const float v : out) CHECK(std::fabs(v) <= 1);
            const std::lock_guard guard(world_->lock);
            world_->blocks.push_back({host, device_.rate, frames, world_->samples.size()});
            world_->samples.insert(world_->samples.end(), out.begin(), out.end());
        }
        world_->threads--;
    }

    const std::shared_ptr<World> world_;
    const vspk::OutputDevice device_;
    const vspk::OutputTiming timing_;
    vspk::OutputClient *const client_;
    const int number_;
    std::atomic<bool> quit_{false};
    std::thread thread_;
};

class FakeAudio final : public vspk::AudioSystem {
public:
    explicit FakeAudio(std::shared_ptr<World> world) : world_(std::move(world)) {}

    std::vector<vspk::OutputDevice> outputs() override {
        const std::lock_guard guard(world_->lock);
        std::vector<vspk::OutputDevice> all;
        for (const auto &[uid, device] : world_->devices)
            if (!world_->refused.count(uid)) all.push_back(device);
        return all;
    }
    vspk::DeviceResult find(const std::string &uid, vspk::OutputDevice *out) override {
        const std::lock_guard guard(world_->lock);
        const auto found = world_->devices.find(uid);
        if (found == world_->devices.end()) return vspk::DeviceResult::kNotFound;
        if (world_->refused.count(uid)) return vspk::DeviceResult::kRefused;
        *out = found->second;
        return vspk::DeviceResult::kOk;
    }
    bool look(const std::string &uid, std::uint32_t *id, std::uint32_t *rate) override {
        const std::lock_guard guard(world_->lock);
        const auto found = world_->devices.find(uid);
        if (found == world_->devices.end() || world_->refused.count(uid)) return false;
        *id = found->second.id;
        *rate = found->second.rate;
        return true;
    }
    std::unique_ptr<vspk::Output> open(const vspk::OutputDevice &device,
                                       vspk::OutputClient *client) override {
        const std::lock_guard guard(world_->lock);
        const auto found = world_->devices.find(device.uid);
        if (world_->open_fails || found == world_->devices.end() || found->second.id != device.id)
            return nullptr;
        world_->opens++;
        world_->opened = device.uid;
        world_->output_callbacks = 0;
        return std::make_unique<FakeOutput>(world_, device, world_->timings.at(device.uid), client,
                                            world_->opens);
    }
    bool available() override { return world_->available; }
    bool allow_sleep() override {
        world_->sleep_allowed++;
        return true;
    }

private:
    const std::shared_ptr<World> world_;
};

// ---- The broker

class Broker {
public:
    static inline const char *executable = nullptr;
    static constexpr const char *kIdentifier = "io.github.jederneim.vspk.test.router";

    Broker() {
        static std::atomic<int> count{0};
        char name[] = "/tmp/vspk-router-test.XXXXXX";
        CHECK(mkdtemp(name) && chmod(name, 0755) == 0);
        directory_ = name;
        remove_at_exit(directory_);
        service = "vspk.router-test." + std::to_string(getpid()) + "." + std::to_string(++count);
        admit(kIdentifier);
    }
    ~Broker() {
        if (pid_) kill();
        remove(directory_);
    }
    Broker(const Broker &) = delete;
    Broker &operator=(const Broker &) = delete;

    // Which code may attach as the router.
    void admit(const std::string &identifier) {
        const std::string path = directory_ + "/router.req";
        std::FILE *const file = std::fopen(path.c_str(), "w");
        CHECK(file);
        std::fprintf(file, "identifier \"%s\"\n", identifier.c_str());
        CHECK(std::fclose(file) == 0 && chmod(path.c_str(), 0644) == 0);
    }
    void start() {
        // One at a time, or a broker would inherit the pipe that ends another one.
        static std::mutex spawning;
        const std::lock_guard guard(spawning);
        const char *const user = getenv("USER");
        CHECK(user);
        std::string arguments[] = {executable, service, directory_, user};
        char *argv[] = {arguments[0].data(), arguments[1].data(), arguments[2].data(),
                        arguments[3].data(), nullptr};
        int ends[2];
        CHECK(pipe(ends) == 0);
        for (const int end : ends) CHECK(fcntl(end, F_SETFD, FD_CLOEXEC) == 0);
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, ends[0], 0);
        CHECK(posix_spawn(&pid_, executable, &actions, nullptr, argv, environ) == 0);
        posix_spawn_file_actions_destroy(&actions);
        close(ends[0]);
        input_ = ends[1];
    }
    void kill() {
        ::kill(pid_, SIGKILL);
        waitpid(pid_, nullptr, 0);
        close(input_);
        pid_ = 0;
    }

    std::string service;

private:
    static void remove(const std::string &directory) {
        for (const char *file : {"/router.req", "/state.plist"}) unlink((directory + file).c_str());
        rmdir(directory.c_str());
    }
    // A failed CHECK ends the process without destructors.
    static void remove_at_exit(const std::string &directory) {
        static std::mutex lock;
        static auto *const directories = new std::vector<std::string>;
        const std::lock_guard guard(lock);
        if (directories->empty())
            atexit([] {
                const std::lock_guard exit_guard(lock);
                for (const std::string &d : *directories) remove(d);
            });
        directories->push_back(directory);
    }

    std::string directory_;
    pid_t pid_ = 0;
    int input_ = -1;
};

// ---- The driver

// 40 bits in two floats below 1; silence is no number.
inline std::pair<float, float> encode(std::int64_t number) {
    const auto n = static_cast<std::uint64_t>(number) + 1;
    return {static_cast<float>(n & 0xFFFFF) * 0x1p-20f, static_cast<float>(n >> 20) * 0x1p-20f};
}
inline std::int64_t decode(float low, float high) {
    return static_cast<std::int64_t>(high * 0x1p20f) * 0x100000 +
           static_cast<std::int64_t>(low * 0x1p20f) - 1;
}

// In the constant signal, channel c is this.
constexpr float constant(std::uint32_t c) { return static_cast<float>(c + 1) / 32; }

class Driver {
public:
    enum class Signal { kNone, kNumbers, kConstant };
    static constexpr std::int64_t kFirstWritten = 480;  // the padding, F-23

    explicit Driver(std::string service) : service_(std::move(service)) {
        thread_ = std::thread([this] { run(); });
    }
    ~Driver() {
        quit_ = true;
        thread_.join();
        if (attachment_.shared) vspk_client_detach(&attachment_);
    }
    Driver(const Driver &) = delete;
    Driver &operator=(const Driver &) = delete;

    // Begins a new sound, or ends it.
    void play(Signal signal) {
        const std::lock_guard guard(lock_);
        signal_ = signal;
        begin_ = true;
    }
    void set_volume(float gain, bool muted) {
        const std::lock_guard guard(lock_);
        gain_ = gain;
        muted_ = muted;
    }

    bool attached() {
        const std::lock_guard guard(lock_);
        return attachment_.shared != nullptr;
    }
    // Whether the broker lists a router; false without a broker.
    bool has_router() {
        const std::lock_guard guard(lock_);
        return attachment_.shared && vspk_load_u64(&attachment_.shared->broker.router) != 0;
    }
    std::uint64_t start_number() {
        const std::lock_guard guard(lock_);
        return line_.start;
    }

    // What the router has published in this memory; not configured if nothing.
    vspk_config config() {
        const std::lock_guard guard(lock_);
        return config_;
    }
    // The same, as seen on the last notification.
    vspk_config notified_config() {
        const std::lock_guard guard(lock_);
        return notified_config_;
    }
    // Callbacks of the current output when the last configuration was first seen.
    std::uint64_t callbacks_at_config() {
        const std::lock_guard guard(lock_);
        return callbacks_at_config_;
    }
    void watch(const std::shared_ptr<World> &world) {
        const std::lock_guard guard(lock_);
        world_ = world;
    }

    // The clock request: how often it was refreshed and how old it became since clear_clock().
    struct Clock {
        int refreshes = 0;
        double max_age = 0;
        bool valid = false;
        double ticks_per_frame = 0;
    };
    Clock clock() {
        const std::lock_guard guard(lock_);
        return clock_;
    }
    void clear_clock() {
        const std::lock_guard guard(lock_);
        clock_ = Clock();
    }

    struct Status {
        std::uint32_t mode, state, target;
        std::uint64_t restarts;
    };
    Status status() {
        const std::lock_guard guard(lock_);
        CHECK(attachment_.shared);
        const vspk_router_block &r = attachment_.shared->router;
        return {vspk_load_u32(&r.mode), vspk_load_u32(&r.output_state),
                vspk_load_u32(&r.target_latency_frames), vspk_load_u64(&r.output_restarts)};
    }

    // When the virtual device presented the sample with this number.
    double presented(std::int64_t number, double *ticks_per_frame) {
        const std::lock_guard guard(lock_);
        const auto index = static_cast<std::size_t>(number >> kSoundShift);
        CHECK(index < sounds_.size());
        *ticks_per_frame = sounds_[index].per_frame;
        return sounds_[index].host +
               static_cast<double>(number & ((1 << kSoundShift) - 1)) * sounds_[index].per_frame;
    }

private:
    static constexpr int kSoundShift = 24;
    static constexpr double kLead = 0.2;  // seconds that are written ahead, against load
    static constexpr std::uint32_t kBlock = 512;
    struct Sound {
        double host;
        double per_frame;
    };

    void run() {
        while (!quit_) {
            if (!attached()) {
                attach();
                continue;
            }
            const vspk_client_event event = vspk_client_wait(&attachment_, 4);
            CHECK(event != VSPK_EVENT_ERROR);
            const std::lock_guard guard(lock_);
            if (event == VSPK_EVENT_BROKER_GONE) {
                vspk_client_detach(&attachment_);
                config_ = notified_config_ = {};
                config_seq_ = 0;
                continue;
            }
            look_at_config(event == VSPK_EVENT_NOTIFY);
            look_at_clock();
            vspk_shared *const s = attachment_.shared;
            vspk_store_u32(&s->driver.volume_gain, vspk_f32_bits(gain_));
            vspk_store_u32(&s->driver.muted, muted_);
            if (begin_) begin_sound();
            if (signal_ != Signal::kNone) go_on();
        }
    }

    void attach() {
        vspk_attachment a;
        if (vspk_client_attach(service_.c_str(), VSPK_ROLE_DRIVER, 2000, &a) != 0) {
            usleep(20000);
            return;
        }
        const std::lock_guard guard(lock_);
        attachment_ = a;
        vspk_store_u32(&a.shared->driver.io_running, 0);
        vspk_store_u32(&a.shared->driver.volume_gain, vspk_f32_bits(gain_));
        vspk_store_u32(&a.shared->driver.muted, muted_);
        vspk_record_writer_init(&line_writer_, now());
        vspk_ring_writer_init(a.shared, &ring_, now());
        line_.start = std::max(line_.start, now());
        begin_ = true;
    }

    void look_at_config(bool notified) {
        vspk_shared *const s = attachment_.shared;
        const std::uint64_t seq = vspk_load_acquire_u64(&s->router.config_seq);
        if (seq != 0 && seq != config_seq_ && vspk_config_load(s, &config_)) {
            config_seq_ = seq;
            if (world_) callbacks_at_config_ = world_->output_callbacks;
            // As the driver does, the virtual device follows the output's rate.
            if (config_.configured && config_.output_rate != rate_) {
                rate_ = config_.output_rate;
                begin_ = true;
            }
        }
        if (notified) notified_config_ = config_;
    }

    void look_at_clock() {
        const vspk_shared *const s = attachment_.shared;
        const std::uint64_t time = vspk_load_acquire_u64(&s->router.clock_request_time);
        const std::uint64_t t = now();
        clock_.valid = vspk_clock_request_load(
            s, t, static_cast<std::uint64_t>(VSPK_CLOCK_STALE_SECONDS * ticks_per_second()),
            ticks_per_second() / rate_, &clock_.ticks_per_frame);
        if (time == 0) return;
        if (time != clock_time_) clock_.refreshes++;
        clock_time_ = time;
        if (t > time)
            clock_.max_age =
                std::max(clock_.max_age, static_cast<double>(t - time) / ticks_per_second());
    }

    void begin_sound() {
        vspk_shared *const s = attachment_.shared;
        begin_ = false;
        vspk_store_u32(&s->driver.io_running, 0);
        if (signal_ == Signal::kNone) return;
        const double per_frame = ticks_per_second() / rate_;
        // Presented a little later, so that no router comes too late for the beginning.
        const std::uint64_t host = now() + static_cast<std::uint64_t>(0.1 * ticks_per_second());
        line_ = {line_.start + 1, static_cast<double>(rate_), ring_.end, 0, 0, host, per_frame};
        sounds_.push_back({static_cast<double>(host), per_frame});
        next_ = kFirstWritten;
        vspk_timeline_store(s, &line_writer_, &line_);
        __atomic_store_n(&s->driver.io_running, 1u, __ATOMIC_RELEASE);
    }

    void go_on() {
        vspk_shared *const s = attachment_.shared;
        const Sound &sound = sounds_.back();
        const double at = (static_cast<double>(now()) - sound.host) / sound.per_frame;
        while (static_cast<double>(next_) < at + kLead * rate_) {
            float block[kBlock * VSPK_CHANNELS] = {};
            const std::int64_t base = static_cast<std::int64_t>(sounds_.size() - 1) << kSoundShift;
            for (std::uint32_t f = 0; f < kBlock; f++) {
                float *const frame = block + std::size_t{f} * VSPK_CHANNELS;
                if (signal_ == Signal::kNumbers) {
                    std::tie(frame[0], frame[1]) = encode(base + next_ + f);
                } else {
                    for (std::uint32_t c = 0; c < VSPK_CHANNELS; c++) frame[c] = constant(c);
                }
            }
            vspk_ring_write(s, &ring_, vspk_timeline_position(&line_, next_), block, kBlock);
            next_ += kBlock;
        }
        const std::int64_t period = 16384;
        if (at >= static_cast<double>(line_.anchor_sample + period)) {
            line_.anchor_sample += period;
            line_.anchor_host = static_cast<std::uint64_t>(
                sound.host + static_cast<double>(line_.anchor_sample) * sound.per_frame);
            vspk_timeline_store(s, &line_writer_, &line_);
        }
    }

    const std::string service_;
    std::mutex lock_;
    vspk_attachment attachment_{};  // changed by the thread only
    std::shared_ptr<World> world_;
    Signal signal_ = Signal::kNone;
    bool begin_ = false;
    float gain_ = 1;
    bool muted_ = false;
    std::uint32_t rate_ = 48000;
    vspk_record_writer line_writer_{};
    vspk_ring_writer ring_{};
    vspk_timeline line_{};
    std::vector<Sound> sounds_;
    std::int64_t next_ = 0;

    vspk_config config_{};
    vspk_config notified_config_{};
    std::uint64_t config_seq_ = 0;
    std::uint64_t callbacks_at_config_ = 0;
    Clock clock_;
    std::uint64_t clock_time_ = 0;

    std::atomic<bool> quit_{false};
    std::thread thread_;
};

// ---- What came out

struct Heard {
    std::uint64_t frames = 0;  // that carried a number
    std::int64_t first = -1;
    int jumps = 0;  // where the numbers do not go on
    double min_latency = INFINITY;  // frames
    double max_latency = -INFINITY;
};

// For the signal kNumbers at full volume, through the downmix with its default gain.
inline Heard listen(World &world, Driver &driver, std::size_t from_block) {
    Heard heard;
    std::int64_t last = -1;
    const std::lock_guard guard(world.lock);
    for (std::size_t b = from_block; b < world.blocks.size(); b++) {
        const Block &block = world.blocks[b];
        for (std::uint32_t f = 0; f < block.frames; f++) {
            const float *const frame = &world.samples[block.at + std::size_t{f} * 2];
            const std::int64_t number = decode(2 * frame[0], 2 * frame[1]);
            if (number < 0) {
                if (last >= 0) heard.jumps++;
                last = -1;
                continue;
            }
            if (heard.frames++ == 0) heard.first = number;
            else if (last >= 0 && number != last + 1) heard.jumps++;
            last = number;
            if (heard.frames % 32 != 1) continue;
            double per_frame = 0;
            const double presented = driver.presented(number, &per_frame);
            const double played = static_cast<double>(block.host) +
                                  f * ticks_per_second() / block.rate;
            heard.min_latency = std::min(heard.min_latency, (played - presented) / per_frame);
            heard.max_latency = std::max(heard.max_latency, (played - presented) / per_frame);
        }
    }
    return heard;
}

}  // namespace fake
