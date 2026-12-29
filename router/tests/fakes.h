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
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "apps.h"
#include "audio_system.h"
#include "check.h"
#include "power.h"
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
        bool eventually_true = false;                                                            \
        /* Not asked again once it was true: some conditions change what they look at. */        \
        while (!(eventually_true = (condition)) && fake::seconds_since(eventually_start) < 15)   \
            usleep(5000);                                                                        \
        if (!eventually_true) std::fprintf(stderr, "not within 15 s: %s\n", #condition);         \
        CHECK(eventually_true);                                                                  \
    } while (0)

// ---- The audio system

inline constexpr float kNotRendered = 9;

struct Block {
    std::uint64_t host;  // when its first frame is presented
    std::uint32_t rate;
    std::uint32_t frames;
    std::size_t at;  // in the samples
    int output;      // the number of the output that played it, from 1
};

struct World {
    std::mutex lock;
    std::map<std::string, vspk::OutputDevice> devices;
    std::map<std::string, vspk::OutputTiming> timings;
    std::atomic<bool> chooses_buffers{false};  // devices take the buffer that a FakeAudio was made with
    std::set<std::string> refused;
    bool open_fails = false;
    bool start_fails = false;
    double start_delay = 0;  // before the first callback, seconds
    double start_takes = 0;  // the call itself, seconds
    int opens = 0;
    int starts = 0;
    std::vector<std::uint64_t> open_times;
    std::string opened;  // UID of the last one
    std::vector<Block> blocks;
    std::vector<float> samples;

    std::uint64_t epoch = 1;
    std::set<std::uint32_t> refused_rates;
    std::vector<std::uint32_t> asked_rates;  // by set_rate()
    double rate_delay = 0;                   // from set_rate() until the device follows, seconds
    // What look() gives while an output is open, if it is not what that was opened with.
    std::map<std::string, vspk::OutputTiming> shown_timings;
    // What an output has once it is open, if that is not what look() gives while it is closed.
    std::map<std::string, vspk::OutputTiming> open_timings;
    std::function<void()> changed;           // the router's listener
    bool in_use = false;                     // the virtual device, see use()
    std::vector<std::string> apps;           // that run
    std::function<void(std::vector<std::string>)> apps_changed;
    std::function<void(long)> on_sleep;
    std::function<void()> on_wake;
    struct AllowedSleep {
        std::uint64_t at;
        int outputs, threads;  // that were left
    };
    std::map<long, AllowedSleep> allowed_sleeps;
    long last_token = 0;

    std::atomic<bool> listeners{true};  // off: only the look every second can notice a change
    std::atomic<bool> hung{false};      // the audio system does not answer: every call waits
    std::atomic<int> hanging{0};        // calls that wait
    std::atomic<bool> hang_at_open{false};  // from the next call that opens an output on
    std::atomic<bool> hang_at_stop{false};  // the same with one that stops it
    std::atomic<bool> available{true};
    std::atomic<int> slow_up_to{0};    // that skip most callbacks or some, see slow_down()
    std::atomic<std::uint64_t> slow_share{1}, slow_out_of{1};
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
        announce();
    }
    void remove(const std::string &uid) {
        const std::lock_guard guard(lock);
        devices.erase(uid);
        announce();
    }
    void set_rate(const std::string &uid, std::uint32_t rate) {
        const std::lock_guard guard(lock);
        devices.at(uid).rate = rate;
        announce();
    }
    void set_timing(const std::string &uid, vspk::OutputTiming timing) {
        const std::lock_guard guard(lock);
        timings.at(uid) = timing;
        announce();
    }
    void show_timing(const std::string &uid, vspk::OutputTiming timing) {
        const std::lock_guard guard(lock);
        shown_timings[uid] = timing;
        announce();
    }
    // With the lock held. False if there is no such device.
    bool change_rate(std::uint32_t id, std::uint32_t rate) {
        for (auto &[uid, device] : devices)
            if (device.id == id) {
                device.rate = rate;
                announce();
                return true;
            }
        return false;
    }
    // The audio system restarts: outputs that exist play no more, and devices get other IDs.
    void restart(bool same_ids = false) {
        const std::lock_guard guard(lock);
        epoch++;
        silent_up_to = opens;
        if (!same_ids)
            for (auto &[uid, device] : devices) device.id = ++last_id;
        announce();
    }
    // An app begins or ends to use the virtual device.
    void use(bool used) {
        const std::lock_guard guard(lock);
        in_use = used;
        announce();
    }
    // These are all the apps that run now.
    void run_apps(std::vector<std::string> running) {
        const std::lock_guard guard(lock);
        apps = std::move(running);
        if (apps_changed) apps_changed(apps);
    }
    bool watches_apps() {
        const std::lock_guard guard(lock);
        return apps_changed != nullptr;
    }
    // With the lock held.
    vspk::OutputTiming timing(const std::string &uid, bool is_open) {
        const auto found = open_timings.find(uid);
        return is_open && found != open_timings.end() ? found->second : timings.at(uid);
    }
    // With the lock held.
    void announce() {
        if (changed && listeners) changed();
    }
    // Every call into the audio system passes here, without the lock.
    void wait_for_answer() {
        if (!hung) return;
        hanging++;
        while (hung) usleep(1000);
        hanging--;
    }

    // Returns the token.
    long sleep() {
        const std::lock_guard guard(lock);
        CHECK(on_sleep);
        on_sleep(++last_token);
        return last_token;
    }
    void wake() {
        const std::lock_guard guard(lock);
        CHECK(on_wake);
        on_wake();
    }
    bool may_sleep(long token) {
        const std::lock_guard guard(lock);
        return allowed_sleeps.count(token) != 0;
    }
    AllowedSleep allowed_sleep(long token) {
        const std::lock_guard guard(lock);
        return allowed_sleeps.at(token);
    }
    std::vector<std::uint32_t> rates_asked() {
        const std::lock_guard guard(lock);
        return asked_rates;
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
    // The outputs opened so far make only `share` of `out_of` callbacks (F-43).
    void slow_down(std::uint64_t share, std::uint64_t out_of) {
        const std::lock_guard guard(lock);
        slow_share = share;
        slow_out_of = out_of;
        slow_up_to = opens;
    }
    int open_count() {
        const std::lock_guard guard(lock);
        return opens;
    }
    int start_count() {
        const std::lock_guard guard(lock);
        return starts;
    }
    std::uint64_t open_time(int number) {
        const std::lock_guard guard(lock);
        return open_times.at(static_cast<std::size_t>(number) - 1);
    }
    // Whether an output opened after the first `after_opens` ones now plays the numbered sound at
    // this rate.
    bool sounds(int after_opens, std::uint32_t rate);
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
        world_->wait_for_answer();
        double delay, takes;
        {
            const std::lock_guard guard(world_->lock);
            if (world_->start_fails) return false;
            world_->starts++;
            delay = world_->start_delay;
            takes = world_->start_takes;
        }
        if (takes > 0) sleep_seconds(takes);
        CHECK(!thread_.joinable());
        quit_ = false;
        thread_ = std::thread([this, delay] { run(delay); });
        return true;
    }
    void stop() override {
        if (thread_.joinable()) {
            if (world_->hang_at_stop.exchange(false)) world_->hung = true;
            world_->wait_for_answer();
        }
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
            if (number_ <= world_->slow_up_to && n % world_->slow_out_of >= world_->slow_share)
                continue;
            const auto host = static_cast<std::uint64_t>(due + ahead);
            std::fill(out.begin(), out.end(), kNotRendered);
            world_->output_callbacks++;
            client_->render({static_cast<double>(n * frames), host, true, true}, out.data(),
                            frames);
            for (const float v : out) CHECK(std::fabs(v) <= 1);
            const std::lock_guard guard(world_->lock);
            world_->blocks.push_back({host, device_.rate, frames, world_->samples.size(),
                                      number_});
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
    explicit FakeAudio(std::shared_ptr<World> world, vspk::BufferChoice buffer = {}, std::uint32_t margin = 0)
        : world_(std::move(world)), buffer_(buffer), margin_(margin) {}

    std::vector<vspk::OutputDevice> outputs() override {
        const std::lock_guard guard(world_->lock);
        std::vector<vspk::OutputDevice> all;
        for (const auto &[uid, device] : world_->devices)
            if (!world_->refused.count(uid)) all.push_back(device);
        return all;
    }
    vspk::DeviceResult find(const std::string &uid, vspk::OutputDevice *out) override {
        world_->wait_for_answer();
        const std::lock_guard guard(world_->lock);
        const auto found = world_->devices.find(uid);
        if (found == world_->devices.end()) return vspk::DeviceResult::kNotFound;
        if (world_->refused.count(uid)) return vspk::DeviceResult::kRefused;
        choose_buffer(uid);
        *out = found->second;
        out->epoch = world_->epoch;
        return vspk::DeviceResult::kOk;
    }
    bool look(const std::string &uid, vspk::OutputLook *out) override {
        world_->wait_for_answer();
        const std::lock_guard guard(world_->lock);
        const auto found = world_->devices.find(uid);
        if (found == world_->devices.end() || world_->refused.count(uid)) return false;
        choose_buffer(uid);
        const bool is_open = world_->outputs > 0;
        const auto shown = world_->shown_timings.find(uid);
        *out = {found->second.id, found->second.rate, world_->epoch,
                is_open && shown != world_->shown_timings.end() ? shown->second
                                                                : world_->timing(uid, is_open)};
        return true;
    }
    bool set_rate(std::uint32_t id, std::uint32_t rate) override {
        world_->wait_for_answer();
        const std::lock_guard guard(world_->lock);
        world_->asked_rates.push_back(rate);
        if (world_->refused_rates.count(rate)) return false;
        if (world_->rate_delay == 0) return world_->change_rate(id, rate);
        std::thread([world = world_, id, rate, delay = world_->rate_delay] {
            sleep_seconds(delay);
            const std::lock_guard later(world->lock);
            (void)world->change_rate(id, rate);
        }).detach();
        return true;
    }
    bool in_use() override {
        world_->wait_for_answer();
        const std::lock_guard guard(world_->lock);
        return world_->in_use;
    }
    void watch(std::function<void()> changed) override {
        const std::lock_guard guard(world_->lock);
        world_->changed = std::move(changed);
    }
    std::unique_ptr<vspk::Output> open(const vspk::OutputDevice &device,
                                       vspk::OutputClient *client) override {
        if (world_->hang_at_open.exchange(false)) world_->hung = true;
        world_->wait_for_answer();
        const std::lock_guard guard(world_->lock);
        const auto found = world_->devices.find(device.uid);
        if (world_->open_fails || found == world_->devices.end() || found->second.id != device.id)
            return nullptr;
        world_->opens++;
        world_->open_times.push_back(now());
        world_->opened = device.uid;
        world_->output_callbacks = 0;
        return std::make_unique<FakeOutput>(world_, device, world_->timing(device.uid, true),
                                            client, world_->opens);
    }
    bool allow_sleep() override {
        world_->wait_for_answer();
        world_->sleep_allowed++;
        return true;
    }

private:
    // As CoreAudioSystem does. With the lock held.
    void choose_buffer(const std::string &uid) {
        if (!world_->chooses_buffers) return;
        const vspk::OutputDevice &device = world_->devices.at(uid);
        vspk::OutputTiming &timing = world_->timings.at(uid);
        if (const std::uint32_t frames =
                vspk::wanted_buffer(buffer_, device.rate, device.buffers, timing.safety_offset, margin_))
            timing.buffer_frames = frames;
    }

    const std::shared_ptr<World> world_;
    const vspk::BufferChoice buffer_;
    const std::uint32_t margin_;
};

class FakeApps final : public vspk::AppSystem {
public:
    explicit FakeApps(std::shared_ptr<World> world) : world_(std::move(world)) {}
    void watch(std::function<void(std::vector<std::string>)> changed) override {
        const std::lock_guard guard(world_->lock);
        world_->apps_changed = std::move(changed);
        if (world_->apps_changed) world_->apps_changed(world_->apps);
    }

private:
    const std::shared_ptr<World> world_;
};

class FakePower final : public vspk::PowerSystem {
public:
    explicit FakePower(std::shared_ptr<World> world) : world_(std::move(world)) {}
    void watch(std::function<void(long)> on_sleep, std::function<void()> on_wake) override {
        const std::lock_guard guard(world_->lock);
        world_->on_sleep = std::move(on_sleep);
        world_->on_wake = std::move(on_wake);
    }
    void allow_sleep(long token) override {
        const std::lock_guard guard(world_->lock);
        CHECK(world_->allowed_sleeps
                  .insert({token, {now(), world_->outputs.load(), world_->threads.load()}})
                  .second);
    }
    bool audio_available() override { return world_->available; }

private:
    const std::shared_ptr<World> world_;
};

// ---- Other processes

// Ends at the end of its standard input at the latest, and so with this process.
class Process {
public:
    Process() = default;
    ~Process() { kill(); }
    Process(const Process &) = delete;
    Process &operator=(const Process &) = delete;

    void start(std::vector<std::string> arguments) {
        // One at a time, or a process would inherit the pipe that ends another one.
        static std::mutex spawning;
        const std::lock_guard guard(spawning);
        CHECK(!pid_);
        std::vector<char *> argv;
        for (std::string &argument : arguments) argv.push_back(argument.data());
        argv.push_back(nullptr);
        int ends[2];
        CHECK(pipe(ends) == 0);
        for (const int end : ends) CHECK(fcntl(end, F_SETFD, FD_CLOEXEC) == 0);
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, ends[0], 0);
        CHECK(posix_spawn(&pid_, argv[0], &actions, nullptr, argv.data(), environ) == 0);
        posix_spawn_file_actions_destroy(&actions);
        close(ends[0]);
        input_ = ends[1];
    }
    // As a crash.
    void kill() {
        if (!pid_) return;
        ::kill(pid_, SIGKILL);
        waitpid(pid_, nullptr, 0);
        close(input_);
        pid_ = 0;
    }

private:
    pid_t pid_ = 0;
    int input_ = -1;
};

// ---- The broker

class Broker {
public:
    static inline const char *executable = nullptr;
    static constexpr const char *kOtherVersion = "-v2";  // the suffix of one with another protocol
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
        kill();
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
    void start(bool other_version = false) {
        const char *const user = getenv("USER");
        CHECK(user);
        process_.start({std::string(executable) + (other_version ? kOtherVersion : ""), service,
                        directory_, user});
    }
    void kill() { process_.kill(); }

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
    Process process_;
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

    // A client sets the rate of the virtual device: a request to the router. One in this process
    // notices it only when it looks: the broker takes the notification for the router's own.
    void request_rate(std::uint32_t rate) {
        const std::lock_guard guard(lock_);
        CHECK(attachment_.shared);
        vspk_store_u64(&attachment_.shared->driver.rate_request,
                       vspk_rate_request_pack(rate, ++requests_));
        CHECK(vspk_client_notify(&attachment_) == KERN_SUCCESS);
    }
    // It ends with the audio system and is loaded again after a while.
    void restart(double away) {
        const std::lock_guard guard(lock_);
        away_ = away;
        restart_ = true;
    }
    // How long the virtual device takes to follow another rate of the output.
    void set_follow_delay(double seconds) {
        const std::lock_guard guard(lock_);
        follow_delay_ = seconds;
    }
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
    // What the virtual device goes by: the same, or what the broker has saved.
    vspk_config device() {
        const std::lock_guard guard(lock_);
        vspk_config c{};
        if (attachment_.shared && !vspk_config_load(attachment_.shared, &c) &&
            !vspk_saved_config_load(attachment_.shared, &c))
            c = {};
        return c;
    }
    // The same as config(), as seen on the last notification.
    vspk_config notified_config() {
        const std::lock_guard guard(lock_);
        return notified_config_;
    }
    // Every rate and latency that the router has published, without repetitions. A change that is
    // taken back within some milliseconds may be missing.
    struct Published {
        std::uint32_t rate, latency;
        friend bool operator==(const Published &, const Published &) = default;
    };
    std::vector<Published> published() {
        const std::lock_guard guard(lock_);
        return published_;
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

    std::uint32_t rate() {
        const std::lock_guard guard(lock_);
        return rate_;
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
            std::unique_lock guard(lock_);
            if (event == VSPK_EVENT_BROKER_GONE || restart_) {
                vspk_client_detach(&attachment_);
                config_ = notified_config_ = {};
                config_seq_ = 0;
                const double away = std::exchange(restart_, false) ? away_ : 0;
                guard.unlock();
                sleep_seconds(away);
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
            const Published p = {config_.output_rate, config_.latency_frames};
            if (published_.empty() || !(published_.back() == p)) published_.push_back(p);
            if (world_) callbacks_at_config_ = world_->output_callbacks;
            // As the driver does, the virtual device follows the output's rate.
            follow_from_ = now();
        }
        if (config_.configured && config_.output_rate != rate_ &&
            seconds_since(follow_from_) >= follow_delay_) {
            rate_ = config_.output_rate;
            begin_ = true;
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
    double follow_delay_ = 0;
    std::uint64_t follow_from_ = 0;
    bool restart_ = false;
    double away_ = 0;
    vspk_record_writer line_writer_{};
    vspk_ring_writer ring_{};
    vspk_timeline line_{};
    std::vector<Sound> sounds_;
    std::int64_t next_ = 0;

    vspk_config config_{};
    vspk_config notified_config_{};
    std::uint64_t config_seq_ = 0;
    std::vector<Published> published_;
    std::uint64_t callbacks_at_config_ = 0;
    Clock clock_;
    std::uint64_t clock_time_ = 0;
    std::uint32_t requests_ = 1000;

    std::atomic<bool> quit_{false};
    std::thread thread_;
};

// ---- What came out

inline bool World::sounds(int after_opens, std::uint32_t rate) {
    const std::lock_guard guard(lock);
    if (blocks.empty() || blocks.back().output <= after_opens || blocks.back().rate != rate)
        return false;
    return decode(2 * samples[samples.size() - 2], 2 * samples.back()) >= 0;
}

struct Heard {
    std::uint64_t frames = 0;  // that carried a number
    std::int64_t first = -1;
    std::int64_t last = -1;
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
            last = heard.last = number;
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
