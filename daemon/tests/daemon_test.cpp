// SPDX-License-Identifier: BSL-1.0
//
// The daemon as its clients see it (docs/SPEC.md 11 and 12).
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>

#include "client.h"
#include "../../control/src/handle.h"
#include "../../router/src/handle.h"
#include "import_process.h"
#include "offset_file.h"
#include "rig.h"
#include "server.h"
#include "sofa_writer.h"
#include "speaker_setup.h"

using namespace fake;
using vspk::XpcRef;

namespace {

constexpr vspk::OutputTiming kSmall = {64, 73, 31};
constexpr unsigned kValues = VSPK_SETTING_ROOM | VSPK_SETTING_FRONT_ANGLE | VSPK_SETTING_SIDE_ANGLE |
                             VSPK_SETTING_REAR_ANGLE;
std::string program, hrtf_files;  // vspk, and the directory with the shipped HRTFs

// What a client got from its callbacks.
struct Seen {
    std::mutex lock;
    std::vector<vspk_result> connections;
    std::vector<vspk::State> states;
    std::vector<std::vector<std::string>> outputs;
    std::vector<vspk_levels> levels;
    std::atomic<bool> stuck{false};  // the callbacks do not return
    std::atomic<bool> closed{false};
    std::function<void()> inside;

    template <typename Get>
    auto get(Get g) {
        const std::lock_guard guard(lock);
        return g(*this);
    }
    std::size_t state_count() {
        return get([](Seen &s) { return s.states.size(); });
    }
};

vspk::State copy(const vspk_control_state *s) {
    vspk::State to;
    const vspk_settings &from = *s->settings;
    to.version = s->version;
    to.settings.output = from.output ? from.output : "";
    to.settings.output_name = from.output_name ? from.output_name : "";
    to.settings.mode = from.mode;
    to.settings.apps.assign(from.apps, from.apps + from.app_count);
    to.settings.hold = from.hold_seconds;
    to.settings.buffer = {from.buffer, from.buffer_frames};
    to.settings.margin = from.margin_frames;
    to.settings.rendering = from.rendering;
    to.settings.hrtf = from.hrtf;
    to.settings.values.room = from.room;
    to.settings.values.front_angle = from.front_angle;
    to.settings.values.side_angle = from.side_angle;
    to.settings.values.rear_angle = from.rear_angle;
    if (s->status) to.status = *s->status;
    to.rendering_used = s->rendering_used;
    to.error = s->error ? s->error : "";
    to.speaker_setup = s->speaker_setup;
    for (std::size_t i = 0; i < s->hrtf_count; i++)
        to.hrtfs.push_back({s->hrtfs[i].name, s->hrtfs[i].shipped,
                            {s->hrtfs[i].room, s->hrtfs[i].front_angle, s->hrtfs[i].side_angle,
                             s->hrtfs[i].rear_angle}});
    return to;
}

vspk_control_callbacks callbacks_for(Seen *seen) {
    vspk_control_callbacks c{};
    c.size = sizeof c;
    c.context = seen;
    static const auto enter = [](void *context) {
        auto *s = static_cast<Seen *>(context);
        CHECK(!s->closed);
        while (s->stuck) usleep(1000);
        if (s->inside) s->inside();
        return s;
    };
    c.on_connection = [](void *context, vspk_result result) {
        Seen *s = enter(context);
        const std::lock_guard guard(s->lock);
        s->connections.push_back(result);
    };
    c.on_state = [](void *context, const vspk_control_state *state) {
        Seen *s = enter(context);
        const std::lock_guard guard(s->lock);
        s->states.push_back(copy(state));
    };
    c.on_outputs = [](void *context, const vspk_output *outputs, std::size_t count) {
        Seen *s = enter(context);
        const std::lock_guard guard(s->lock);
        s->outputs.emplace_back();
        for (std::size_t i = 0; i < count; i++) s->outputs.back().push_back(outputs[i].uid);
    };
    c.on_levels = [](void *context, const vspk_levels *levels) {
        Seen *s = enter(context);
        const std::lock_guard guard(s->lock);
        s->levels.push_back(*levels);
    };
    return c;
}

// A daemon, everything around it, and a client that only asks.
struct World2 {
    explicit World2(bool with_broker = true) {
        char name[] = "/tmp/vspk-daemon-test.XXXXXX";
        CHECK(mkdtemp(name));
        directory = name;
        world->add("a", 48000, kTiming);
        if (with_broker) start_broker();
        control = open(nullptr);
    }
    ~World2() {
        vspk_control_close(control);
        stop();
        CHECK(world->outputs == 0 && world->threads == 0);
        driver.reset();
        for (const char *file : {"/settings.plist", "/offsets.plist", "/settings.plist.damaged"})
            unlink((directory + file).c_str());
        for (const std::string &name : vspk::HrtfStore(hrtfs()).names())
            unlink(vspk::HrtfStore(hrtfs()).path(name).c_str());
        (void)rmdir(hrtfs().c_str());
        CHECK(rmdir(directory.c_str()) == 0);
    }
    void start_broker() {
        broker.start();
        if (!driver) {
            driver = std::make_unique<Driver>(broker.service);
            driver->watch(world);
        }
        EVENTUALLY(driver->attached());
    }

    void start() {
        vspk::DaemonSystem s;
        s.create_router = [this](const vspk_router_config *config, vspk_router **out) {
            vspk_router_config c = *config;
            const std::string offsets = directory + "/offsets.plist";
            c.offsets_path = offsets.c_str();
            created++;
            sleep_seconds(create_takes);
            return vspk::create_router(
                &c, broker.service,
                [this](const vspk::BufferChoice &buffer, std::uint32_t margin) {
                    last_buffer = buffer.frames;
                    last_step = buffer.step;
                    return vspk::RouterSystems{std::make_unique<FakeAudio>(world, buffer, margin),
                                               std::make_unique<FakePower>(world),
                                               std::make_unique<FakeApps>(world)};
                },
                out);
        };
        s.unconfigure = [this] { return vspk::unconfigure(broker.service); };
        s.list_outputs = [this](std::vector<vspk::OutputInfo> *all) {
            world->wait_for_answer();
            const std::lock_guard guard(world->lock);
            for (const auto &[uid, d] : world->devices)
                if (!world->refused.count(uid) || show_refused)
                    all->push_back({uid, d.name, d.rate, d.rates, d.has_input});
            return VSPK_OK;
        };
        s.watch_outputs = [this](std::function<void()> changed) {
            const std::lock_guard guard(watch_lock);
            outputs_changed = std::move(changed);
        };
        s.read_setup = [this] {
            world->wait_for_answer();
            return setup.load();
        };
        s.watch_setup = [this](std::function<void()> changed) {
            const std::lock_guard guard(watch_lock);
            setup_changed = std::move(changed);
        };
        s.reset_setup = [this] {
            world->wait_for_answer();
            resets++;
            if (setup == VSPK_SPEAKERS_UNKNOWN) return VSPK_ERROR_DEVICE_NOT_FOUND;
            if (setup == VSPK_SPEAKERS_OCTAGONAL) return VSPK_ERROR_DEVICE_REFUSED;
            setup = VSPK_SPEAKERS_7_1_REAR;
            return VSPK_OK;
        };
        s.render = [this](vspk_router *, const vspk::Settings &settings, vspk::RenderingUsed used) {
            rendered++;
            {
                const std::lock_guard guard(log_lock);
                rendered_with = settings;
            }
            if (settings.rendering == VSPK_RENDERING_BINAURAL && !binaural)
                return used(VSPK_RENDERING_DOWNMIX, "no HRTF");
            used(settings.rendering, "");
        };
        if (!shipped.empty())
            s.render = [r = std::make_shared<vspk::Rendering>(shipped, hrtfs())](
                           vspk_router *router, const vspk::Settings &settings,
                           vspk::RenderingUsed used) { r->apply(router, settings, std::move(used)); };
        s.import_hrtf = [this](int file, std::string *error) {
            while (import_hangs) usleep(1000);
            return vspk::import_hrtf(program, file, error);
        };
        s.hrtf_directory = hrtfs();
        s.log = [this](bool error, const std::string &message) {
            const std::lock_guard guard(log_lock);
            log.push_back((error ? "error: " : "") + message);
        };
        s.settings_path = directory + "/settings.plist";
        s.version = "test";
        server = std::make_unique<vspk::Server>(std::move(s));
        {
            const std::lock_guard guard(endpoint_lock);
            endpoint = server->listen_anonymously();
        }
        if (at_once) at_once();
    }
    void stop() { server.reset(); }

    vspk::Client::Connect way() {
        return [this](dispatch_queue_t queue) {
            const std::lock_guard guard(endpoint_lock);
            if (!endpoint) return XpcRef();
            xpc_connection_t const c =
                xpc_connection_create_from_endpoint(static_cast<xpc_endpoint_t>(endpoint.get()));
            xpc_connection_set_target_queue(c, queue);
            return XpcRef::take(c);
        };
    }
    vspk_control *open(Seen *seen) {
        vspk_control *c = nullptr;
        const vspk_control_callbacks callbacks = seen ? callbacks_for(seen) : vspk_control_callbacks{};
        CHECK(vspk::open_control(way(), seen ? &callbacks : nullptr, &c) == VSPK_OK);
        return c;
    }

    vspk::State state() {
        vspk::State s;
        CHECK(vspk_control_get_state(
                  control,
                  [](void *context, const vspk_control_state *now) {
                      *static_cast<vspk::State *>(context) = copy(now);
                  },
                  &s) == VSPK_OK);
        return s;
    }
    vspk_result set(const std::function<void(vspk_settings *)> &fill, unsigned which,
                    std::string *why = nullptr) {
        vspk_settings s{};
        s.size = sizeof s;
        fill(&s);
        char text[200];
        const vspk_result result = vspk_control_set(control, &s, which, text, sizeof text);
        CHECK((result == VSPK_OK) == (text[0] == 0));
        if (why) *why = text;
        return result;
    }
    vspk_result set_output(const char *uid) {
        return set([uid](vspk_settings *s) { s->output = uid; }, VSPK_SETTING_OUTPUT);
    }
    bool in_state(vspk_state wanted) {
        const vspk::State s = state();
        return s.status && s.status->state == wanted &&
               (s.status->attached || wanted == VSPK_STATE_BUSY);
    }
    void play() {
        driver->play(Driver::Signal::kNumbers);
        world->use(true);
        EVENTUALLY(in_state(VSPK_STATE_RUNNING));
        check_sound();
    }
    void check_sound() {
        const std::uint64_t begun = now();
        for (;;) {
            const std::size_t from = world->block_count();
            sleep_seconds(0.3);
            CHECK(seconds_since(begun) < 15);
            const Heard heard = listen(*world, *driver, from);
            if (heard.frames > 1000 && heard.jumps == 0) return;
        }
    }
    void replug(const std::string &uid, bool there) {
        if (there) world->add(uid, 48000, kTiming);
        else world->remove(uid);
        const std::lock_guard guard(watch_lock);
        if (outputs_changed) outputs_changed();
    }
    // What Audio MIDI Setup would do.
    void choose_setup(vspk_speaker_setup now) {
        setup = now;
        const std::lock_guard guard(watch_lock);
        if (setup_changed) setup_changed();
    }
    bool logged(const std::string &text) {
        const std::lock_guard guard(log_lock);
        for (const std::string &line : log)
            if (line.find(text) != std::string::npos) return true;
        return false;
    }

    std::string hrtfs() const { return directory + "/hrtf"; }
    vspk_result import(const char *name, const std::string &content, std::string *why = nullptr) {
        std::FILE *const file = std::tmpfile();
        CHECK(file && std::fwrite(content.data(), 1, content.size(), file) == content.size());
        CHECK(std::fflush(file) == 0 && lseek(fileno(file), 0, SEEK_SET) == 0);
        char text[300];
        const vspk_result result =
            vspk_control_import_hrtf(control, name, fileno(file), text, sizeof text);
        CHECK((result == VSPK_OK) == (text[0] == 0));
        std::fclose(file);
        if (why) *why = text;
        return result;
    }
    vspk_result set_hrtf(const char *name) {
        return set([name](vspk_settings *s) { s->hrtf = name; }, VSPK_SETTING_HRTF);
    }
    // For the HRTF that is chosen then, or for hrtf and with it if that is not null.
    vspk_result set_values(const vspk::HrtfValues &v, const char *hrtf = nullptr) {
        return set([&](vspk_settings *s) {
            s->hrtf = hrtf;
            s->room = v.room, s->front_angle = v.front_angle;
            s->side_angle = v.side_angle, s->rear_angle = v.rear_angle;
        }, kValues | (hrtf ? VSPK_SETTING_HRTF : 0u));
    }
    // What the settings are, and what is rendered with.
    bool has(const std::string &hrtf, const vspk::HrtfValues &values) {
        const vspk::Settings now = state().settings;
        const std::lock_guard guard(log_lock);
        return now.hrtf == hrtf && now.values == values && rendered_with.hrtf == hrtf &&
               rendered_with.values == values;
    }
    std::vector<std::string> hrtf_names() {
        std::vector<std::string> names;
        for (const vspk::HrtfInfo &h : state().hrtfs) names.push_back(h.name);
        return names;
    }

    std::string directory;
    std::string shipped;  // where the real rendering finds the shipped HRTF; empty: a stand-in renders
    std::atomic<bool> import_hangs{false};
    Broker broker;
    std::shared_ptr<World> world = std::make_shared<World>();
    std::unique_ptr<Driver> driver;
    std::atomic<int> created{0}, rendered{0};
    std::atomic<std::uint32_t> last_buffer{0};
    std::atomic<vspk_buffer> last_step{VSPK_BUFFER_FRAMES};
    std::atomic<double> create_takes{0};
    std::atomic<bool> show_refused{false}, binaural{true};
    std::mutex watch_lock, log_lock, endpoint_lock;
    std::function<void()> outputs_changed, setup_changed;
    std::atomic<vspk_speaker_setup> setup{VSPK_SPEAKERS_7_1_REAR};
    std::atomic<int> resets{0};
    std::function<void()> at_once;  // as soon as clients can connect
    std::vector<std::string> log;
    vspk::Settings rendered_with;  // the last time, by the stand-in
    XpcRef endpoint;
    std::unique_ptr<vspk::Server> server;
    vspk_control *control = nullptr;
};

// ---- Scenarios

void first_use() {
    World2 w;
    w.start();
    vspk::State s = w.state();
    CHECK(s.version == "test" && s.settings == vspk::Settings() && !s.status && s.error.empty());
    CHECK(!w.driver->device().configured && w.created == 0);
    // Settings can come before the output.
    CHECK(w.set([](vspk_settings *v) { v->hold_seconds = 0.5; }, VSPK_SETTING_HOLD) == VSPK_OK);
    CHECK(!w.state().status);

    CHECK(w.set_output("a") == VSPK_OK);
    s = w.state();
    CHECK(s.settings.output == "a" && s.settings.output_name == "Fake a" && s.settings.hold == 0.5);
    CHECK(w.in_state(VSPK_STATE_IDLE));
    EVENTUALLY(w.driver->device().configured);
    w.play();

    // Again without a word, with what was saved.
    w.stop();
    CHECK(w.driver->device().configured);
    w.start();
    EVENTUALLY(w.in_state(VSPK_STATE_RUNNING));
    CHECK(w.state().settings == s.settings);
    w.check_sound();

    // And off.
    CHECK(w.set_output(nullptr) == VSPK_OK);
    s = w.state();
    CHECK(!s.status && s.settings.output.empty() && s.settings.output_name.empty());
    CHECK(s.settings.hold == 0.5 && s.error.empty());
    EVENTUALLY(!w.driver->device().configured && !w.driver->has_router());
    w.stop();
    w.start();
    CHECK(!w.state().status);
}

void changes() {
    World2 w;
    w.world->add("b", 44100, kSmall);
    w.start();
    CHECK(w.set_output("a") == VSPK_OK);
    w.play();
    const int created = w.created;
    CHECK(w.set([](vspk_settings *s) { s->mode = VSPK_MODE_ALWAYS; }, VSPK_SETTING_MODE) == VSPK_OK);
    CHECK(w.state().status->mode == VSPK_MODE_ALWAYS);
    const char *const apps[] = {"com.example.a", "b"};
    CHECK(w.set(
              [&](vspk_settings *s) {
                  s->mode = VSPK_MODE_APPS;
                  s->apps = apps;
                  s->app_count = 2;
                  s->hold_seconds = 3;
                  s->output = "b";
              },
              VSPK_SETTING_MODE | VSPK_SETTING_APPS | VSPK_SETTING_OUTPUT) == VSPK_OK);
    vspk::State s = w.state();
    CHECK(s.settings.apps == std::vector<std::string>({"com.example.a", "b"}));
    CHECK(s.settings.hold == 10 && s.settings.output == "b" && s.status->mode == VSPK_MODE_APPS);
    CHECK(w.world->opened_uid() == "b" && w.created == created);
    w.check_sound();

    // These need another router.
    CHECK(w.set([](vspk_settings *v) { v->buffer_frames = 128; v->margin_frames = 300; },
                VSPK_SETTING_BUFFER | VSPK_SETTING_MARGIN) == VSPK_OK);
    CHECK(w.created == created + 1 && w.last_buffer == 128 && w.last_step == VSPK_BUFFER_FRAMES);
    EVENTUALLY(w.in_state(VSPK_STATE_RUNNING));
    CHECK(w.state().status->target_latency_frames == 2 * 64 + 73 + 300);
    w.check_sound();

    // The same again changes nothing.
    CHECK(w.set([](vspk_settings *v) { v->buffer_frames = 128; }, VSPK_SETTING_BUFFER) == VSPK_OK);
    CHECK(w.created == created + 1);
}

// The steps of the buffer: at every rate their own frames, and what latency each of them gives.
void buffer_steps() {
    World2 w;
    w.world->chooses_buffers = true;
    w.start();
    CHECK(w.set_output("a") == VSPK_OK);
    CHECK(w.state().settings.buffer == (vspk::Buffer{VSPK_BUFFER_STANDARD, 0}));
    w.play();
    // The output's buffer and the latencies, as they must be with these sizes of the three steps.
    const auto shows = [&w](std::uint32_t rate, std::uint32_t standard, std::uint32_t in_use) {
        const std::optional<vspk_status> s = w.state().status;
        if (!s || s->state != VSPK_STATE_RUNNING || s->sample_rate != rate || s->buffer_frames != in_use) return false;
        const std::uint32_t rest = s->reported_latency_frames - 2 * in_use;
        return s->target_latency_frames == 2 * in_use + kTiming.safety_offset + 256 &&
               s->step_latency_frames[0] == standard + rest && s->step_latency_frames[1] == 2 * standard + rest &&
               s->step_latency_frames[2] == 4 * standard + rest;
    };
    const auto choose = [&w](vspk_buffer step, std::uint32_t frames) {
        return w.set([=](vspk_settings *s) { s->buffer = step, s->buffer_frames = frames; }, VSPK_SETTING_BUFFER);
    };
    EVENTUALLY(shows(48000, 512, 512));
    const int created = w.created;
    w.world->set_rate("a", 96000);  // the same router chooses anew
    EVENTUALLY(shows(96000, 1024, 1024));
    w.check_sound();
    CHECK(w.created == created);
    CHECK(choose(VSPK_BUFFER_STABLE, 0) == VSPK_OK);
    EVENTUALLY(shows(96000, 1024, 2048));
    CHECK(choose(VSPK_BUFFER_LOW_LATENCY, 777) == VSPK_OK);  // the frames do not count
    EVENTUALLY(shows(96000, 1024, 512));
    CHECK(w.state().settings.buffer == (vspk::Buffer{VSPK_BUFFER_LOW_LATENCY, 0}));
    w.world->set_rate("a", 44100);
    EVENTUALLY(shows(44100, 512, 256));
    w.check_sound();
    CHECK(w.created == created + 2);
    // It is there again after a new start, and frames hold at every rate.
    w.stop();
    w.start();
    EVENTUALLY(shows(44100, 512, 256));
    CHECK(choose(VSPK_BUFFER_FRAMES, 300) == VSPK_OK);
    EVENTUALLY(shows(44100, 512, 300));
    w.world->set_rate("a", 96000);
    EVENTUALLY(shows(96000, 1024, 300));
    // 0 frames are the default. Without an output nothing is known about the latency.
    CHECK(choose(VSPK_BUFFER_FRAMES, 0) == VSPK_OK && w.state().settings.buffer == vspk::Buffer());
    EVENTUALLY(shows(96000, 1024, 1024));
    w.world->remove("a");
    EVENTUALLY(w.in_state(VSPK_STATE_MISSING));
    CHECK(w.state().status->step_latency_frames[1] == 0);
}

// The speaker setup is reported, and set only when somebody asks.
void speaker_setup() {
    World2 w;
    w.setup = VSPK_SPEAKERS_STEREO;
    w.start();
    EVENTUALLY(w.state().speaker_setup == VSPK_SPEAKERS_STEREO);
    Seen seen;
    vspk_control *const client = w.open(&seen);
    const auto sees = [&seen](vspk_speaker_setup setup) {
        return seen.get([=](Seen &s) { return !s.states.empty() && s.states.back().speaker_setup == setup; });
    };
    EVENTUALLY(sees(VSPK_SPEAKERS_STEREO));
    w.choose_setup(VSPK_SPEAKERS_7_1);  // without a router nothing else would bring a state
    EVENTUALLY(sees(VSPK_SPEAKERS_7_1));
    const std::size_t states = seen.state_count();
    w.choose_setup(VSPK_SPEAKERS_7_1);
    sleep_seconds(0.2);
    CHECK(seen.state_count() == states && w.resets == 0);

    char why[100];
    CHECK(vspk_control_reset_speaker_setup(client, why, sizeof why) == VSPK_OK && !why[0]);
    CHECK(w.state().speaker_setup == VSPK_SPEAKERS_7_1_REAR && w.resets == 1);
    EVENTUALLY(sees(VSPK_SPEAKERS_7_1_REAR));

    // Refused, and hidden.
    w.choose_setup(VSPK_SPEAKERS_OCTAGONAL);
    CHECK(vspk_control_reset_speaker_setup(client, why, sizeof why) == VSPK_ERROR_DEVICE_REFUSED && why[0]);
    EVENTUALLY(sees(VSPK_SPEAKERS_OCTAGONAL));
    w.choose_setup(VSPK_SPEAKERS_UNKNOWN);
    EVENTUALLY(sees(VSPK_SPEAKERS_UNKNOWN));
    CHECK(vspk_control_reset_speaker_setup(client, why, sizeof why) == VSPK_ERROR_DEVICE_NOT_FOUND && why[0]);
    CHECK(w.resets == 3);
    vspk_control_close(client);

    // The names of the labels (F-143).
    const auto of = [](std::vector<std::uint32_t> labels) { return vspk::speaker_setup_of(labels); };
    constexpr std::uint32_t none = 0xFFFFFFFF;
    CHECK(of({1, 2, 3, 4, 5, 6, 33, 34}) == VSPK_SPEAKERS_7_1_REAR);
    CHECK(of({1, 2, 3, 4, 5, 6, none, none}) == VSPK_SPEAKERS_5_1);
    CHECK(of({1, 2, 3, 4, 5, 6}) == VSPK_SPEAKERS_5_1 && of({1, 2, 3, 4, 5, 6, 0, 0, none}) == VSPK_SPEAKERS_5_1);
    CHECK(of({1, 2, none, none, none, none, none, none}) == VSPK_SPEAKERS_STEREO);
    CHECK(of({1, 2, none, none, 5, 6, none, none}) == VSPK_SPEAKERS_QUADRAPHONIC);
    CHECK(of({1, 2, 3, 4, 5, 6, 9, none}) == VSPK_SPEAKERS_6_1);
    CHECK(of({1, 2, 3, 4, 5, 6, 7, 8}) == VSPK_SPEAKERS_7_1);
    CHECK(of({1, 2, 3, 9, 5, 6, none, none}) == VSPK_SPEAKERS_HEXAGONAL);
    CHECK(of({1, 2, 3, 9, 5, 6, 35, 36}) == VSPK_SPEAKERS_OCTAGONAL);
    // By hand: other channels than usual.
    CHECK(of({2, 1, 3, 4, 5, 6, 33, 34}) == VSPK_SPEAKERS_OTHER && of({}) == VSPK_SPEAKERS_OTHER);
    CHECK(of({1, 2, 3, 4, 5, 6, 33, 34, 9}) == VSPK_SPEAKERS_OTHER);
}

void refusals() {
    World2 w;
    w.world->add("b", 48000, kTiming);
    w.world->refused.insert("b");
    w.show_refused = true;
    w.start();
    // Before there is a router.
    CHECK(w.set_output("nowhere") == VSPK_ERROR_DEVICE_NOT_FOUND);
    CHECK(w.set_output("b") == VSPK_ERROR_DEVICE_REFUSED);
    CHECK(w.state().settings == vspk::Settings() && !w.state().status);
    CHECK(w.set_output("a") == VSPK_OK);
    w.play();
    // All or nothing.
    std::string why;
    const auto both = [](vspk_settings *s) { s->output = "b"; s->hold_seconds = 1; };
    CHECK(w.set(both, VSPK_SETTING_OUTPUT | VSPK_SETTING_HOLD, &why) == VSPK_ERROR_DEVICE_REFUSED);
    CHECK(!why.empty() && w.state().settings.output == "a" && w.state().settings.hold == 10);
    // Also if it takes another router.
    const auto anew = [](vspk_settings *s) { s->output = "b"; s->buffer_frames = 64; };
    CHECK(w.set(anew, VSPK_SETTING_OUTPUT | VSPK_SETTING_BUFFER) == VSPK_ERROR_DEVICE_REFUSED);
    CHECK(w.state().settings.output == "a" && w.state().settings.buffer == vspk::Buffer());
    CHECK(w.last_step == VSPK_BUFFER_STANDARD);
    EVENTUALLY(w.in_state(VSPK_STATE_RUNNING));
    w.check_sound();
    CHECK(w.set([](vspk_settings *s) { s->hrtf = "Mine"; }, VSPK_SETTING_HRTF) == VSPK_ERROR_ARGUMENT);

    // What cannot be saved does not stay.
    CHECK(chmod(w.directory.c_str(), 0500) == 0);
    CHECK(w.set([](vspk_settings *s) { s->mode = VSPK_MODE_ALWAYS; }, VSPK_SETTING_MODE) ==
          VSPK_ERROR_SAVE);
    CHECK(w.state().settings.mode == VSPK_MODE_ON_DEMAND);
    CHECK(w.state().status->mode == VSPK_MODE_ON_DEMAND);
    CHECK(chmod(w.directory.c_str(), 0700) == 0);

    // Those of the HRTFs.
    char text[100];
    CHECK(vspk_control_delete_hrtf(w.control, "Mine", text, sizeof text) == VSPK_ERROR_ARGUMENT);
    CHECK(vspk_control_import_hrtf(w.control, "Mine", 9999, text, sizeof text) ==
          VSPK_ERROR_ARGUMENT);
}

void rendering() {
    World2 w;
    w.binaural = false;
    w.start();
    CHECK(w.set_output("a") == VSPK_OK);
    CHECK(w.rendered == 1);
    vspk::State s = w.state();
    CHECK(s.settings.rendering == VSPK_RENDERING_BINAURAL);
    CHECK(s.rendering_used == VSPK_RENDERING_DOWNMIX && s.error == "no HRTF");
    w.play();
    CHECK(w.set([](vspk_settings *v) { v->rendering = VSPK_RENDERING_DOWNMIX; },
                VSPK_SETTING_RENDERING) == VSPK_OK);
    CHECK(w.rendered == 2 && w.state().error.empty());
    w.binaural = true;
    CHECK(w.set([](vspk_settings *v) { v->rendering = VSPK_RENDERING_BINAURAL; },
                VSPK_SETTING_RENDERING) == VSPK_OK);
    CHECK(w.state().rendering_used == VSPK_RENDERING_BINAURAL);
    CHECK(w.set([](vspk_settings *v) { v->room = 0.1; }, VSPK_SETTING_ROOM) == VSPK_OK);
    CHECK(w.rendered == 4 && w.created == 1 && w.state().settings.values.room == 0.1);

    // Three angles at once are one change, and one bad one spoils them all.
    constexpr unsigned kAngles =
        VSPK_SETTING_FRONT_ANGLE | VSPK_SETTING_SIDE_ANGLE | VSPK_SETTING_REAR_ANGLE;
    const auto angles = [&w](double front, double side, double rear) {
        return w.set([=](vspk_settings *v) {
            v->front_angle = front, v->side_angle = side, v->rear_angle = rear;
        }, kAngles);
    };
    const auto are = [&w](double front, double side, double rear) {
        const vspk::HrtfValues now = w.state().settings.values;
        return now.front_angle == front && now.side_angle == side && now.rear_angle == rear;
    };
    CHECK(are(30, 100, 145));
    CHECK(angles(22, 100, 150) == VSPK_OK);
    CHECK(w.rendered == 5 && are(22, 100, 150));
    CHECK(angles(40, 90, 176) == VSPK_ERROR_ARGUMENT);
    CHECK(w.rendered == 5 && are(22, 100, 150));
    CHECK(w.set([](vspk_settings *v) { v->side_angle = 90; }, VSPK_SETTING_SIDE_ANGLE) == VSPK_OK);
    CHECK(w.rendered == 6 && are(22, 90, 150));
    // With the downmix they are only kept.
    CHECK(w.set([](vspk_settings *v) { v->rendering = VSPK_RENDERING_DOWNMIX; },
                VSPK_SETTING_RENDERING) == VSPK_OK);
    CHECK(angles(22, 100, 150) == VSPK_OK);
    CHECK(w.rendered == 7);
    w.stop();
    w.start();
    CHECK(are(22, 100, 150));
    CHECK(angles(30, 100, 145) == VSPK_OK && are(30, 100, 145));

    vspk::HrtfValues other;
    other.front_angle = 10, other.side_angle = 70, other.rear_angle = 130;
    const vspk::RenderSettings r = vspk::render_settings(other);
    CHECK(r.front_angle == 10 && r.side_angle == 70 && r.rear_angle == 130);
}

// The largest output in the next seconds.
float loudest(World2 &w, double seconds) {
    Seen seen;
    vspk_control *const c = w.open(&seen);
    vspk_control_want_levels(c, true);
    sleep_seconds(seconds);
    vspk_control_close(c);
    return seen.get([](Seen &s) {
        float most = 0;
        for (const vspk_levels &l : s.levels) most = std::max({most, l.output[0], l.output[1]});
        return most;
    });
}

// The real processors.
void binaural() {
    World2 w;
    w.shipped = hrtf_files;
    w.start();
    CHECK(w.set([](vspk_settings *s) { s->mode = VSPK_MODE_ALWAYS; }, VSPK_SETTING_MODE) == VSPK_OK);
    CHECK(w.set_output("a") == VSPK_OK);
    w.driver->play(Driver::Signal::kConstant);
    w.world->use(true);
    EVENTUALLY(w.in_state(VSPK_STATE_RUNNING));
    vspk::State s = w.state();
    CHECK(s.rendering_used == VSPK_RENDERING_BINAURAL && s.error.empty());
    CHECK(s.hrtfs.size() == 1 && s.hrtfs[0].shipped && s.hrtfs[0].name == vspk::kShippedHrtf);
    // Known when the responses are ready, which takes long under a sanitizer.
    const std::uint32_t with = s.status->target_latency_frames + kTiming.latency + 24;  // 0.5 ms
    EVENTUALLY(w.state().status->reported_latency_frames == with);
    CHECK(loudest(w, 0.6) > 0);

    // The downmix has the same latency, so nothing starts anew. The same for another room.
    const std::uint64_t restarts = s.status->output_restarts;
    CHECK(w.set([](vspk_settings *v) { v->rendering = VSPK_RENDERING_DOWNMIX; },
                VSPK_SETTING_RENDERING) == VSPK_OK);
    s = w.state();
    CHECK(s.rendering_used == VSPK_RENDERING_DOWNMIX && s.status->reported_latency_frames == with);
    CHECK(w.set([](vspk_settings *v) { v->rendering = VSPK_RENDERING_BINAURAL; v->room = 0; },
                VSPK_SETTING_RENDERING | VSPK_SETTING_ROOM) == VSPK_OK);
    CHECK(w.set([](vspk_settings *v) { v->room = 1; }, VSPK_SETTING_ROOM) == VSPK_OK);
    s = w.state();
    CHECK(s.rendering_used == VSPK_RENDERING_BINAURAL && s.status->reported_latency_frames == with);
    CHECK(s.status->output_restarts == restarts && s.status->state == VSPK_STATE_RUNNING);
    // And for other angles, of which no frame is lost.
    const std::uint64_t late = s.status->late_frames, lost = s.status->lost_frames;
    CHECK(w.set([](vspk_settings *v) { v->front_angle = 22, v->side_angle = 60, v->rear_angle = 175; },
                VSPK_SETTING_FRONT_ANGLE | VSPK_SETTING_SIDE_ANGLE | VSPK_SETTING_REAR_ANGLE) == VSPK_OK);
    CHECK(w.set([](vspk_settings *v) { v->front_angle = 5; }, VSPK_SETTING_FRONT_ANGLE) == VSPK_OK);
    CHECK(loudest(w, 0.6) > 0);
    s = w.state();
    CHECK(s.settings.values == (vspk::HrtfValues{1, 5, 60, 175}));
    CHECK(s.rendering_used == VSPK_RENDERING_BINAURAL && s.status->reported_latency_frames == with);
    CHECK(s.status->late_frames == late && s.status->lost_frames == lost);
    CHECK(s.status->output_restarts == restarts && s.status->state == VSPK_STATE_RUNNING);
    CHECK(w.created == 1);

    // At another rate with other responses.
    w.world->set_rate("a", 96000);
    EVENTUALLY(w.state().status->sample_rate == 96000 && w.in_state(VSPK_STATE_RUNNING));
    EVENTUALLY(w.state().status->reported_latency_frames ==
               w.state().status->target_latency_frames + kTiming.latency + 48);
    s = w.state();
    CHECK(s.rendering_used == VSPK_RENDERING_BINAURAL && s.error.empty());
    CHECK(loudest(w, 0.6) > 0);
    // Too fast for it: there is still sound, and it is said.
    w.world->set_rate("a", 384000);
    EVENTUALLY(w.state().rendering_used == VSPK_RENDERING_DOWNMIX);
    CHECK(w.state().error.find("384000") != std::string::npos);
    w.world->set_rate("a", 48000);
    EVENTUALLY(w.state().rendering_used == VSPK_RENDERING_BINAURAL && w.state().error.empty());
}

void hrtf_fallback() {
    World2 w;
    w.shipped = hrtf_files;
    w.start();
    CHECK(w.set_output("a") == VSPK_OK);
    CHECK(w.import("Mine", example_sofa().bytes()) == VSPK_OK);
    CHECK(w.set_hrtf("Mine") == VSPK_OK);
    vspk::State s = w.state();
    CHECK(s.error.empty() && s.settings.hrtf == "Mine");
    w.stop();
    // It has gone when the daemon starts.
    CHECK(unlink((w.hrtfs() + "/Mine.vhrtf").c_str()) == 0);
    w.start();
    EVENTUALLY(w.in_state(VSPK_STATE_IDLE));
    s = w.state();
    CHECK(s.settings.hrtf == "Mine" && s.rendering_used == VSPK_RENDERING_BINAURAL);
    CHECK(s.error.find("Mine") != std::string::npos &&
          s.error.find("default one") != std::string::npos && w.logged("error: the HRTF Mine"));
    // The next choice ends the error, and the same name helps too.
    CHECK(w.import("Mine", example_sofa().bytes()) == VSPK_OK);
    CHECK(w.state().error.empty());
    CHECK(w.set_hrtf("") == VSPK_OK);
    w.stop();

    // One that stands in is rendered with its own values. The levels of a constant sound tell them apart.
    w.start();
    w.driver->play(Driver::Signal::kConstant);
    w.world->use(true);
    EVENTUALLY(w.in_state(VSPK_STATE_RUNNING));
    const auto level = [&w] {
        sleep_seconds(1.5);  // until the old room has died away
        return loudest(w, 0.4);
    };
    const vspk::HrtfValues dry = {0, 10, 90, 170}, wet = {1, 60, 60, 120};
    CHECK(w.set_values(wet, "Mine") == VSPK_OK && w.set_values(wet, "") == VSPK_OK);
    const float with_the_others = level();
    CHECK(w.set_values(dry) == VSPK_OK);
    const float own = level();
    CHECK(std::fabs(own - with_the_others) > 0.05f * own);
    CHECK(w.set_hrtf("Mine") == VSPK_OK && w.state().error.empty());
    // Damaged while it plays, and noticed with the next change.
    CHECK(truncate((w.hrtfs() + "/Mine.vhrtf").c_str(), 100) == 0);
    CHECK(w.set([](vspk_settings *v) { v->room = 0.9; }, VSPK_SETTING_ROOM) == VSPK_OK);
    s = w.state();
    CHECK(s.error.find("default one") != std::string::npos && s.settings.hrtf == "Mine");
    CHECK(s.settings.values == (vspk::HrtfValues{0.9, 60, 60, 120}));
    CHECK(std::fabs(level() - own) < 0.005f * own);
    CHECK(w.set_hrtf("") == VSPK_OK && w.state().settings.values == dry);
    w.world->use(false);
    w.stop();

    // Without the shipped one.
    w.shipped = w.directory;
    w.start();
    EVENTUALLY(w.in_state(VSPK_STATE_IDLE));
    s = w.state();
    CHECK(s.rendering_used == VSPK_RENDERING_DOWNMIX && !s.error.empty());
    w.driver->play(Driver::Signal::kConstant);
    w.world->use(true);
    EVENTUALLY(w.in_state(VSPK_STATE_RUNNING));
    CHECK(loudest(w, 0.6) > 0);
    CHECK(w.set([](vspk_settings *v) { v->rendering = VSPK_RENDERING_DOWNMIX; },
                VSPK_SETTING_RENDERING) == VSPK_OK);
    CHECK(w.state().error.empty());
}

void hrtf_import() {
    using Names = std::vector<std::string>;
    World2 w;
    w.start();
    CHECK(w.set_output("a") == VSPK_OK);
    CHECK(w.hrtf_names() == Names{vspk::kShippedHrtf});
    const std::string sofa = example_sofa().bytes();
    std::string why;
    CHECK(w.import("My ears", sofa) == VSPK_OK);
    CHECK(w.import("Eine Ä", sofa) == VSPK_OK);
    CHECK(w.hrtf_names() == Names({vspk::kShippedHrtf, "Eine Ä", "My ears"}));
    CHECK(w.state().settings.hrtf.empty());  // not chosen by that
    // The same name replaces, names that a file system takes for the same are refused.
    CHECK(w.import("My ears", sofa) == VSPK_OK);
    CHECK(w.import("MY EARS", sofa, &why) == VSPK_ERROR_SAVE && why.find("My ears") != std::string::npos);
    CHECK(w.import(vspk::kShippedHrtf, sofa) == VSPK_ERROR_ARGUMENT);
    CHECK(w.import("../x", sofa) == VSPK_ERROR_ARGUMENT);
    CHECK(w.import("Broken", sofa.substr(0, sofa.size() / 2), &why) == VSPK_ERROR_ARGUMENT);
    CHECK(!why.empty() && w.state().hrtfs.size() == 3);

    CHECK(w.set_hrtf("Nobody's") == VSPK_ERROR_ARGUMENT);
    int rendered = w.rendered;
    CHECK(w.set_hrtf("My ears") == VSPK_OK && w.rendered == ++rendered);
    // The chosen one is used at once when it is replaced; another is not.
    CHECK(w.import("My ears", sofa) == VSPK_OK && w.rendered == ++rendered);
    CHECK(w.import("Eine Ä", sofa) == VSPK_OK && w.rendered == rendered);
    CHECK(w.set_hrtf(vspk::kShippedHrtf) == VSPK_OK && w.state().settings.hrtf.empty());
    // A damaged one cannot be chosen.
    CHECK(truncate((w.hrtfs() + "/Eine Ä.vhrtf").c_str(), 100) == 0);
    CHECK(w.set_hrtf("Eine Ä") == VSPK_ERROR_ARGUMENT && w.state().settings.hrtf.empty());

    CHECK(w.set_hrtf("My ears") == VSPK_OK);
    char text[200];
    const auto remove = [&](const char *name) {
        return vspk_control_delete_hrtf(w.control, name, text, sizeof text);
    };
    CHECK(remove("My ears") == VSPK_OK && w.state().settings.hrtf.empty());
    CHECK(remove("My ears") == VSPK_ERROR_ARGUMENT && remove(vspk::kShippedHrtf) == VSPK_ERROR_ARGUMENT);
    CHECK(w.hrtf_names() == Names({vspk::kShippedHrtf, "Eine Ä"}));
    w.stop();
    w.start();
    CHECK(w.hrtf_names() == Names({vspk::kShippedHrtf, "Eine Ä"}));

    // While one takes long, everything else goes on.
    w.import_hangs = true;
    vspk_control *const other = w.open(nullptr);
    Call slow([&] { return vspk_control_import_hrtf(other, "Slow", 0, nullptr, 0); });
    sleep_seconds(0.2);
    const std::uint64_t begun = now();
    CHECK(w.set([](vspk_settings *s) { s->hold_seconds = 3; }, VSPK_SETTING_HOLD) == VSPK_OK);
    CHECK(seconds_since(begun) < 1 && !slow.returned());
    w.import_hangs = false;
    CHECK(slow.result() == VSPK_ERROR_ARGUMENT);
    vspk_control_close(other);
}

// The angles and the room belong to an HRTF.
void hrtf_values() {
    World2 w;
    w.start();
    CHECK(w.set_output("a") == VSPK_OK);
    const std::string sofa = example_sofa().bytes();
    CHECK(w.import("One", sofa) == VSPK_OK && w.import("Two", sofa) == VSPK_OK);
    const vspk::HrtfValues normal, shipped = {0.1, 20, 90, 130}, one = {0.9, 40, 110, 170},
                                   two = {0, 5, 60, 120};
    CHECK(w.set_values(shipped) == VSPK_OK && w.has("", shipped));
    // The first time with the defaults, afterwards as it was.
    CHECK(w.set_hrtf("One") == VSPK_OK && w.has("One", normal));
    CHECK(w.set_values(one) == VSPK_OK && w.has("One", one));
    // Together they are one change, and the values are for the new one.
    int rendered = w.rendered;
    CHECK(w.set_values(two, "Two") == VSPK_OK && w.has("Two", two) && w.rendered == ++rendered);
    CHECK(w.set_hrtf("One") == VSPK_OK && w.has("One", one) && w.rendered == ++rendered);
    CHECK(w.set_hrtf(vspk::kShippedHrtf) == VSPK_OK && w.has("", shipped));
    // What is not named comes from the HRTF that is chosen with it.
    CHECK(w.set([](vspk_settings *s) { s->hrtf = "Two", s->room = 0.3; },
                VSPK_SETTING_HRTF | VSPK_SETTING_ROOM) == VSPK_OK);
    const vspk::HrtfValues two_now = {0.3, 5, 60, 120};
    CHECK(w.has("Two", two_now));
    // The rest is common to all.
    CHECK(w.set([](vspk_settings *s) { s->hold_seconds = 3; }, VSPK_SETTING_HOLD) == VSPK_OK);
    CHECK(w.set_hrtf("One") == VSPK_OK && w.state().settings.hold == 3);

    // For a certain one, chosen or not. Nothing else changes, and nothing is rendered for another.
    const auto set_of = [&w](const char *hrtf, const vspk::HrtfValues &v) {
        return w.set([&](vspk_settings *s) {
            s->hrtf = hrtf;
            s->room = v.room, s->front_angle = v.front_angle;
            s->side_angle = v.side_angle, s->rear_angle = v.rear_angle;
        }, kValues | VSPK_SETTING_OF_HRTF);
    };
    const auto listed = [&w](const vspk::HrtfValues &a, const vspk::HrtfValues &b, const vspk::HrtfValues &c) {
        const vspk::State s = w.state();
        return s.hrtfs.size() == 3 && s.hrtfs[0].values == a && s.hrtfs[1].values == b && s.hrtfs[2].values == c;
    };
    CHECK(listed(shipped, one, two_now));
    rendered = w.rendered;
    CHECK(set_of("Two", two) == VSPK_OK && w.has("One", one) && w.rendered == rendered);
    CHECK(listed(shipped, one, two));
    CHECK(set_of("One", normal) == VSPK_OK && w.has("One", normal) && w.rendered == ++rendered);
    // The shipped one may have to stand in, so its values are always needed.
    CHECK(set_of(vspk::kShippedHrtf, normal) == VSPK_OK && w.has("One", normal) && w.rendered == ++rendered);
    CHECK(listed(normal, normal, two));
    CHECK(set_of("", shipped) == VSPK_OK && set_of("One", one) == VSPK_OK && set_of("Two", two_now) == VSPK_OK);
    CHECK(set_of("Nobody's", two) == VSPK_ERROR_ARGUMENT && listed(shipped, one, two_now));

    // What is refused or cannot be saved leaves everything as it was, also those of the others.
    const auto unchanged = [&] {
        CHECK(w.has("One", one));
        CHECK(w.set_hrtf("Two") == VSPK_OK && w.has("Two", two_now));
        CHECK(w.set_hrtf("") == VSPK_OK && w.has("", shipped));
        CHECK(w.set_hrtf("One") == VSPK_OK && w.has("One", one));
    };
    CHECK(w.set_values(normal, "Nobody's") == VSPK_ERROR_ARGUMENT);
    CHECK(w.set_values({0.5, 30, 100, 180}, "Two") == VSPK_ERROR_ARGUMENT);
    CHECK(w.set([](vspk_settings *s) { s->hrtf = "Two", s->room = 1, s->output = "nowhere"; },
                VSPK_SETTING_HRTF | VSPK_SETTING_ROOM | VSPK_SETTING_OUTPUT) == VSPK_ERROR_DEVICE_NOT_FOUND);
    unchanged();
    char text[200];
    const auto remove = [&](const char *name) {
        return vspk_control_delete_hrtf(w.control, name, text, sizeof text);
    };
    CHECK(chmod(w.directory.c_str(), 0500) == 0);
    CHECK(w.set_values(normal, "Two") == VSPK_ERROR_SAVE && w.has("One", one));
    CHECK(w.set_hrtf("") == VSPK_ERROR_SAVE && w.has("One", one));
    CHECK(remove("One") == VSPK_ERROR_SAVE && w.has("One", one));
    CHECK(remove("Two") == VSPK_ERROR_SAVE);
    CHECK(chmod(w.directory.c_str(), 0700) == 0);
    unchanged();
    // The same if only the file of the HRTF stays.
    CHECK(chmod(w.hrtfs().c_str(), 0500) == 0);
    CHECK(remove("One") == VSPK_ERROR_SAVE && w.has("One", one) && remove("Two") == VSPK_ERROR_SAVE);
    CHECK(chmod(w.hrtfs().c_str(), 0700) == 0);
    CHECK(w.hrtf_names().size() == 3);
    unchanged();

    // They survive a new start and another import, but not that the HRTF is deleted.
    w.stop();
    w.start();
    EVENTUALLY(w.in_state(VSPK_STATE_IDLE));
    unchanged();
    CHECK(w.import("One", sofa) == VSPK_OK && w.import("Two", sofa) == VSPK_OK);
    unchanged();
    CHECK(remove("One") == VSPK_OK && w.has("", shipped));
    CHECK(remove("Two") == VSPK_OK && w.has("", shipped));
    w.stop();
    w.start();
    CHECK(w.import("One", sofa) == VSPK_OK && w.import("Two", sofa) == VSPK_OK);
    CHECK(w.set_hrtf("One") == VSPK_OK && w.has("One", normal));
    CHECK(w.set_hrtf("Two") == VSPK_OK && w.has("Two", normal));
    CHECK(w.set_hrtf("") == VSPK_OK && w.has("", shipped));

    // One that is chosen and has gone can still be tuned.
    CHECK(w.set_hrtf("Two") == VSPK_OK && unlink((w.hrtfs() + "/Two.vhrtf").c_str()) == 0);
    w.stop();
    w.start();
    EVENTUALLY(w.in_state(VSPK_STATE_IDLE));
    CHECK(w.hrtf_names().size() == 2 && set_of("Two", two) == VSPK_OK && w.has("Two", two));
    CHECK(w.set_hrtf("") == VSPK_OK && set_of("Two", one) == VSPK_ERROR_ARGUMENT);
    CHECK(w.import("Two", sofa) == VSPK_OK && w.set_hrtf("Two") == VSPK_OK && w.has("Two", two));

    // One whose file has gone can be deleted too.
    CHECK(w.set_hrtf("One") == VSPK_OK && unlink((w.hrtfs() + "/One.vhrtf").c_str()) == 0);
    CHECK(remove("One") == VSPK_OK && w.has("", shipped));
}

void missing_at_the_start() {
    World2 w;
    w.start();
    CHECK(w.set_output("a") == VSPK_OK);
    w.stop();
    w.world->remove("a");
    w.driver->play(Driver::Signal::kNumbers);
    w.world->use(true);
    w.start();
    EVENTUALLY(w.in_state(VSPK_STATE_MISSING));
    CHECK(w.state().settings.output_name == "Fake a");
    // Other settings are accepted meanwhile.
    CHECK(w.set([](vspk_settings *s) { s->hold_seconds = 2; }, VSPK_SETTING_HOLD) == VSPK_OK);
    CHECK(w.set([](vspk_settings *s) { s->margin_frames = 200; }, VSPK_SETTING_MARGIN) == VSPK_OK);
    CHECK(w.in_state(VSPK_STATE_MISSING));
    w.replug("a", true);
    EVENTUALLY(w.in_state(VSPK_STATE_RUNNING));
    w.check_sound();
}

void without_a_broker() {
    World2 w(false);
    w.start();
    // Not the fault of the settings.
    CHECK(w.set_output("a") == VSPK_OK);
    CHECK(!w.state().status && !w.state().error.empty());
    CHECK(w.set([](vspk_settings *s) { s->hold_seconds = 2; }, VSPK_SETTING_HOLD) == VSPK_OK);
    CHECK(!w.state().error.empty() && w.state().settings.hold == 2);
    w.stop();
    w.start();
    EVENTUALLY(!w.state().error.empty());
    w.start_broker();
    EVENTUALLY(w.in_state(VSPK_STATE_IDLE));
    CHECK(w.state().error.empty());
    w.play();
    // Killed while it plays.
    w.broker.kill();
    EVENTUALLY(!w.state().status->attached);
    CHECK(!w.state().error.empty() && w.logged("error: the broker has gone"));
    w.start_broker();
    EVENTUALLY(w.in_state(VSPK_STATE_RUNNING));
    w.check_sound();
}

void another_router() {
    World2 w;
    vspk_attachment other;
    CHECK(vspk_client_attach(w.broker.service.c_str(), VSPK_ROLE_ROUTER, 2000, &other) == 0);
    w.start();
    CHECK(w.set_output("a") == VSPK_OK);
    EVENTUALLY(w.in_state(VSPK_STATE_BUSY));
    CHECK(w.set_output(nullptr) == VSPK_OK);  // the device stays, for the other one
    CHECK(w.state().error.empty());
    CHECK(w.set_output("a") == VSPK_OK);
    vspk_client_detach(&other);
    EVENTUALLY(w.in_state(VSPK_STATE_IDLE));
}

void damaged_settings() {
    World2 w;
    std::FILE *const file = std::fopen((w.directory + "/settings.plist").c_str(), "w");
    CHECK(file && std::fputs("nonsense", file) >= 0 && std::fclose(file) == 0);
    w.start();
    CHECK(w.state().settings == vspk::Settings());
    CHECK(w.state().error.find(".damaged") != std::string::npos && w.logged("error: the settings"));
    CHECK(w.set_output("a") == VSPK_OK);
    CHECK(w.state().error.empty());
}

void subscription() {
    World2 w;
    Seen seen;
    vspk_control *const c = w.open(&seen);  // before the daemon is there
    EVENTUALLY(seen.get([](Seen &s) { return !s.connections.empty(); }));
    CHECK(seen.get([](Seen &s) { return s.connections[0]; }) == VSPK_ERROR_NO_DAEMON);
    w.start();
    EVENTUALLY(seen.get([](Seen &s) { return !s.states.empty() && !s.outputs.empty(); }));
    seen.get([](Seen &s) {
        CHECK(s.connections == std::vector<vspk_result>({VSPK_ERROR_NO_DAEMON, VSPK_OK}));
        CHECK(!s.states[0].status);
        return 0;
    });
    EVENTUALLY(seen.get([](Seen &s) { return s.outputs.back() == std::vector<std::string>{"a"}; }));
    w.replug("b", true);
    EVENTUALLY(seen.get([](Seen &s) { return s.outputs.back().size() == 2; }));
    // The change of another client.
    CHECK(w.set_output("a") == VSPK_OK);
    EVENTUALLY(seen.get([](Seen &s) { return s.states.back().settings.output == "a"; }));
    // While a router runs, at least once a second.
    const std::size_t before = seen.state_count();
    sleep_seconds(3.5);
    const std::size_t came = seen.state_count() - before;
    CHECK(came >= 3 && came < 15);

    // Levels only if they are asked for.
    CHECK(seen.get([](Seen &s) { return s.levels.empty(); }));
    vspk_control_want_levels(c, true);
    EVENTUALLY(seen.get([](Seen &s) { return !s.levels.empty(); }));
    sleep_seconds(0.3);
    CHECK(seen.get([](Seen &s) { return s.levels.size(); }) <= 2);  // silence
    w.driver->play(Driver::Signal::kConstant);
    w.world->use(true);
    EVENTUALLY(seen.get([](Seen &s) { return s.levels.back().output[0] > 0; }));
    CHECK(seen.get([](Seen &s) { return near(s.levels.back().input[5], constant(5)); }));
    std::size_t levels = seen.get([](Seen &s) { return s.levels.size(); });
    sleep_seconds(1);
    levels = seen.get([](Seen &s) { return s.levels.size(); }) - levels;
    CHECK(levels >= 10 && levels <= 30);

    // One that does not read gets the newest when it does, and not all of the past.
    seen.stuck = true;
    sleep_seconds(1);
    w.driver->play(Driver::Signal::kNone);
    CHECK(w.set([](vspk_settings *s) { s->hold_seconds = 1; }, VSPK_SETTING_HOLD) == VSPK_OK);
    CHECK(w.set([](vspk_settings *s) { s->hold_seconds = 2; }, VSPK_SETTING_HOLD) == VSPK_OK);
    sleep_seconds(1);
    levels = seen.get([](Seen &s) { return s.levels.size(); });
    seen.stuck = false;
    EVENTUALLY(seen.get([](Seen &s) { return s.states.back().settings.hold == 2; }));
    CHECK(seen.get([](Seen &s) { return s.levels.size(); }) - levels <= 5);
    vspk_control_want_levels(c, false);

    // The daemon goes and comes back.
    w.stop();
    EVENTUALLY(seen.get([](Seen &s) { return s.connections.size() == 3; }));
    CHECK(seen.get([](Seen &s) { return s.connections.back(); }) == VSPK_ERROR_NO_DAEMON);
    const std::size_t states = seen.state_count();
    w.start();
    EVENTUALLY(seen.get([](Seen &s) { return s.connections.size() == 4; }));
    EVENTUALLY(seen.state_count() > states);
    vspk_control_close(c);
    seen.closed = true;
    CHECK(w.set([](vspk_settings *s) { s->hold_seconds = 4; }, VSPK_SETTING_HOLD) == VSPK_OK);
    sleep_seconds(0.2);
}

void calls_in_callbacks() {
    World2 w;
    w.start();
    Seen seen;
    std::atomic<int> calls{0};
    seen.inside = [&] {
        if (calls++ < 3) (void)w.state();
    };
    vspk_control *const c = w.open(&seen);
    EVENTUALLY(calls >= 2);
    vspk_control_close(c);
}

void no_daemon() {
    World2 w;
    const std::uint64_t begun = now();
    CHECK(vspk_control_get_state(
              w.control, [](void *, const vspk_control_state *) { CHECK(false); }, nullptr) ==
          VSPK_ERROR_NO_DAEMON);
    CHECK(vspk_control_get_outputs(
              w.control, [](void *, const vspk_output *, std::size_t) { CHECK(false); }, nullptr) ==
          VSPK_ERROR_NO_DAEMON);
    CHECK(seconds_since(begun) < 5);
}

// The state can always be asked for.
void audio_system_hangs() {
    World2 w;
    w.start();
    CHECK(w.set_output("a") == VSPK_OK);
    w.world->hung = true;
    Call list([&] {
        return vspk_control_get_outputs(
            w.control, [](void *, const vspk_output *, std::size_t) {}, nullptr);
    });
    vspk_control *other = w.open(nullptr);
    Call set([&] {
        vspk_settings s{};
        s.size = sizeof s;
        s.margin_frames = 100;
        return vspk_control_set(other, &s, VSPK_SETTING_MARGIN, nullptr, 0);
    });
    sleep_seconds(0.5);
    for (int i = 0; i < 20; i++) {
        const std::uint64_t asked = now();
        CHECK(w.state().settings.margin == 256);
        CHECK(seconds_since(asked) < 0.5);
        usleep(50000);
    }
    CHECK(!list.returned() && !set.returned());
    w.world->hung = false;
    CHECK(list.result() == VSPK_OK && set.result() == VSPK_OK);
    CHECK(w.state().settings.margin == 100);
    vspk_control_close(other);
}

// ---- Clients that do not use the library

struct Raw {
    explicit Raw(World2 &w)
        : connection(w.way()(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0))) {
        xpc_connection_set_event_handler(get(), ^(xpc_object_t){
        });
        xpc_connection_resume(get());
    }
    ~Raw() { xpc_connection_cancel(get()); }
    xpc_connection_t get() { return static_cast<xpc_connection_t>(connection.get()); }
    XpcRef ask(const std::function<void(xpc_object_t)> &fill) {
        const XpcRef message = XpcRef::take(xpc_dictionary_create(nullptr, nullptr, 0));
        xpc_dictionary_set_uint64(message.get(), vspk::key::kVersion, vspk::kControlVersion);
        fill(message.get());
        return XpcRef::take(xpc_connection_send_message_with_reply_sync(get(), message.get()));
    }
    std::int64_t result(const std::function<void(xpc_object_t)> &fill) {
        const XpcRef reply = ask(fill);
        CHECK(xpc_get_type(reply.get()) == XPC_TYPE_DICTIONARY);
        CHECK(xpc_dictionary_get_uint64(reply.get(), vspk::key::kVersion) == vspk::kControlVersion);
        const std::int64_t r = xpc_dictionary_get_int64(reply.get(), vspk::key::kResult);
        CHECK((r == VSPK_OK) == !xpc_dictionary_get_string(reply.get(), vspk::key::kMessage));
        return r;
    }
    XpcRef connection;
};

void foreign_messages() {
    World2 w;
    w.start();
    Raw raw(w);
    CHECK(raw.result([](xpc_object_t) {}) == VSPK_ERROR_ARGUMENT);
    CHECK(raw.result([](xpc_object_t m) { xpc_dictionary_set_uint64(m, vspk::key::kVersion, 1); }) ==
          VSPK_ERROR_VERSION);
    CHECK(raw.result([](xpc_object_t m) { xpc_dictionary_set_string(m, vspk::key::kVersion, "1"); }) ==
          VSPK_ERROR_VERSION);
    const auto request = [&](const char *name, const std::function<void(xpc_object_t)> &fill) {
        return raw.result([&](xpc_object_t m) {
            xpc_dictionary_set_string(m, vspk::key::kRequest, name);
            fill(m);
        });
    };
    const auto nothing = [](xpc_object_t) {};
    CHECK(request("state", nothing) == VSPK_OK);
    CHECK(request("audio", nothing) == VSPK_ERROR_ARGUMENT);
    CHECK(request("set", nothing) == VSPK_ERROR_ARGUMENT);
    CHECK(request("subscribe", nothing) == VSPK_ERROR_ARGUMENT);
    CHECK(request("delete-hrtf", nothing) == VSPK_ERROR_ARGUMENT);
    // A path instead of an open file.
    CHECK(request("import-hrtf", [](xpc_object_t m) {
              xpc_dictionary_set_string(m, vspk::key::kName, "x");
              xpc_dictionary_set_string(m, vspk::key::kFile, "/etc/hosts");
          }) == VSPK_ERROR_ARGUMENT);
    CHECK(request("set", [](xpc_object_t m) {
              const XpcRef c = XpcRef::take(xpc_dictionary_create(nullptr, nullptr, 0));
              xpc_dictionary_set_string(c.get(), "hold", "long");
              xpc_dictionary_set_value(m, vspk::key::kChanges, c.get());
          }) == VSPK_ERROR_ARGUMENT);
    // Without a wish for an answer, and not even a dictionary's content.
    const XpcRef empty = XpcRef::take(xpc_dictionary_create(nullptr, nullptr, 0));
    xpc_connection_send_message(raw.get(), empty.get());
    CHECK(request("state", nothing) == VSPK_OK);

    // More at once than is allowed, while nothing gets done.
    w.world->hung = true;
    std::vector<std::unique_ptr<Call>> calls;
    std::atomic<int> busy{0};
    for (int i = 0; i < 12; i++)
        calls.push_back(std::make_unique<Call>([&] {
            const auto r = static_cast<vspk_result>(request("outputs", nothing));
            busy += r == VSPK_ERROR_BUSY;
            return r;
        }));
    EVENTUALLY(busy == 12 - vspk::Server::kMaxPending);
    w.world->hung = false;
    calls.clear();
    CHECK(request("outputs", nothing) == VSPK_OK);

    // Too many clients: the last ones are sent away, and the others stay.
    std::vector<std::unique_ptr<Raw>> many;
    for (std::size_t i = 0; i < vspk::Server::kMaxClients + 5; i++) {
        many.push_back(std::make_unique<Raw>(w));
        (void)many.back()->ask(nothing);
    }
    CHECK(xpc_get_type(many.back()->ask(nothing).get()) == XPC_TYPE_ERROR);
    CHECK(request("state", nothing) == VSPK_OK);
    many.clear();
    EVENTUALLY([&] {
        Raw late(w);
        return xpc_get_type(late.ask(nothing).get()) == XPC_TYPE_DICTIONARY;
    }());
}

// A client that does not give the daemon any time to start.
void at_once() {
    World2 w;
    w.shipped = hrtf_files;
    w.driver->play(Driver::Signal::kNumbers);
    w.world->use(true);
    w.at_once = [&] {
        CHECK(w.set([](vspk_settings *s) {
            s->output = "a";
            s->mode = VSPK_MODE_ALWAYS;
        }, VSPK_SETTING_OUTPUT | VSPK_SETTING_MODE) == VSPK_OK);
    };
    // Without settings: the client chooses the first output.
    w.start();
    EVENTUALLY(w.in_state(VSPK_STATE_RUNNING));
    sleep_seconds(0.3);
    CHECK(w.created == 1);
    CHECK(w.state().settings.output == "a");
    w.stop();

    // With settings, while the first router takes its time: the change comes after it.
    w.created = 0;
    w.create_takes = 0.3;
    w.at_once = [&] {
        CHECK(w.state().settings.output == "a");
        CHECK(w.set([](vspk_settings *s) { s->hold_seconds = 3; }, VSPK_SETTING_HOLD) == VSPK_OK);
        CHECK(w.created == 1);
    };
    w.start();
    EVENTUALLY(w.in_state(VSPK_STATE_RUNNING));
    sleep_seconds(0.5);
    CHECK(w.created == 1);
    CHECK(w.state().settings.hold == 3);
}

// It ends while everybody is at it.
void end_under_load() {
    for (int round = 0; round < 3; round++) {
        World2 w;
        w.start();
        CHECK(w.set_output("a") == VSPK_OK);
        w.driver->play(Driver::Signal::kNumbers);
        w.world->use(true);
        Seen seen;
        vspk_control *const c = w.open(&seen);
        vspk_control_want_levels(c, true);
        std::atomic<bool> quit{false};
        std::thread setter([&] {
            for (int i = 0; !quit; i++) {
                vspk_settings s{};
                s.size = sizeof s;
                s.margin_frames = static_cast<std::uint32_t>(200 + i % 50);
                s.hold_seconds = i % 5;
                (void)vspk_control_set(w.control, &s,
                                       i % 4 ? VSPK_SETTING_HOLD : VSPK_SETTING_MARGIN, nullptr, 0);
            }
        });
        sleep_seconds(0.7 + 0.1 * round);
        w.stop();
        quit = true;
        setter.join();
        vspk_control_close(c);
        seen.closed = true;
    }
}

// It ends while clients take their updates and more news waits for them.
void end_with_subscribers() {
    World2 w;
    w.driver->play(Driver::Signal::kNumbers);
    w.world->use(true);
    for (int round = 0; round < 40; round++) {
        w.start();
        CHECK(w.set_output("a") == VSPK_OK);
        std::vector<std::unique_ptr<Seen>> seen;
        std::vector<vspk_control *> clients;
        for (int i = 0; i < 60; i++) {
            seen.push_back(std::make_unique<Seen>());
            clients.push_back(w.open(seen.back().get()));
            vspk_control_want_levels(clients.back(), true);
        }
        for (const auto &one : seen) EVENTUALLY(one->state_count() > 0);
        std::atomic<bool> quit{false};
        std::thread setter([&] {
            for (int i = 0; !quit; i++)
                (void)w.set([i](vspk_settings *v) { v->hold_seconds = i % 5; }, VSPK_SETTING_HOLD);
        });
        sleep_seconds(0.03 + 0.001 * round);
        w.stop();
        quit = true;
        setter.join();
        for (vspk_control *client : clients) vspk_control_close(client);
        for (const auto &one : seen) one->closed = true;
    }
}

}  // namespace

//   daemon_test TEST_BROKER VSPK DIRECTORY_OF_THE_HRTFS [SCENARIO]
int main(int argc, char **argv) {
    CHECK(argc >= 4);
    program = argv[2];
    hrtf_files = argv[3];
    char *arguments[] = {argv[0], argv[1], argc > 4 ? argv[4] : nullptr, nullptr};
    return run_scenarios(
        argc - 2, arguments,
        {
            {"", {{"first_use", first_use}, {"rendering", rendering}}},
            {"", {{"changes", changes}, {"calls", calls_in_callbacks}}},
            {"", {{"buffer", buffer_steps}, {"setup", speaker_setup}}},
            {"", {{"refusals", refusals}, {"damaged", damaged_settings}}},
            {"", {{"missing", missing_at_the_start}, {"no_daemon", no_daemon}}},
            {"", {{"broker", without_a_broker}}},
            {"", {{"binaural", binaural}, {"fallback", hrtf_fallback}}},
            {"", {{"import", hrtf_import}, {"values", hrtf_values}}},
            {"", {{"busy", another_router}, {"hangs", audio_system_hangs}}},
            {"", {{"subscription", subscription}}},
            {"", {{"foreign", foreign_messages}, {"end", end_under_load}}},
            {"", {{"at_once", at_once}, {"subscribers", end_with_subscribers}}},
        });
}
