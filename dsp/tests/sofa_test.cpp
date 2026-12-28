// SPDX-License-Identifier: BSL-1.0
//
// The import of SOFA files, in this process and in one of its own, with damaged and random files.
// The import process may crash on them; this one must not, and whatever it gets has to be valid.
//
//   sofa_test [FILE.sofa...]      more files to damage; docs/TESTING.md names some

#include "sofa.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "import_process.h"
#include "sofa_writer.h"

namespace {

using vspk::Hrtf;

std::string program;

SofaFile example() {
    SofaFile f;
    f.M = 4;
    f.N = 20;
    f.attributes = {{"Conventions", "SOFA"},
                    {"SOFAConventions", "SimpleFreeFieldHRIR"},
                    {"DataType", "FIR"},
                    {"RoomType", "free field"}};
    f.array("ListenerPosition") = {"ListenerPosition", {0, 0, 0}, {{"DIMENSION_LIST", "I,C"}}};
    f.array("ListenerView") = {
        "ListenerView", {1, 0, 0}, {{"DIMENSION_LIST", "I,C"}, {"Type", "cartesian"}}};
    f.array("ReceiverPosition") = {"ReceiverPosition",
                                   {0, 0.09, 0, 0, -0.09, 0},
                                   {{"DIMENSION_LIST", "R,C,I"}, {"Type", "cartesian"}}};
    f.array("EmitterPosition") = {"EmitterPosition", {0, 0, 0}, {{"DIMENSION_LIST", "E,C,I"}}};
    f.array("SourcePosition") = {"SourcePosition",
                                 {0, 0, 1.2, 30, 0, 1.2, -30, 0, 1.2, 180, 45, 1.2},
                                 {{"DIMENSION_LIST", "M,C"}, {"Type", "spherical"}}};
    f.array("Data.SamplingRate") = {"Data.SamplingRate", {48000}, {{"DIMENSION_LIST", "I"}}};
    f.array("Data.Delay") = {"Data.Delay", {0, 0}, {{"DIMENSION_LIST", "I,R"}}};
    std::vector<double> samples;
    for (unsigned i = 0; i < f.M * f.R * f.N; i++) samples.push_back(i / 1000.0);
    f.array("Data.IR") = {"Data.IR", samples, {{"DIMENSION_LIST", "M,R,N"}}};
    return f;
}

std::optional<Hrtf> read_file(const SofaFile &f, Hrtf::Kind kind = Hrtf::Kind::kFreeField) {
    const std::string data = f.bytes();
    std::string error;
    auto hrtf = vspk::read_sofa(data.data(), data.size(), kind, &error);
    CHECK(hrtf.has_value() == error.empty());
    return hrtf;
}

bool near(float a, double b) { return std::fabs(static_cast<double>(a) - b) < 1e-4; }

void conversion() {
    auto hrtf = read_file(example());
    CHECK(hrtf && hrtf->rate == 48000 && hrtf->taps == 20 && hrtf->directions.size() == 4);
    CHECK(near(hrtf->directions[1].azimuth, 30) && near(hrtf->directions[2].azimuth, 330));
    CHECK(near(hrtf->directions[3].elevation, 45));
    for (std::size_t i = 0; i < hrtf->samples.size(); i++)
        CHECK(near(hrtf->samples[i], static_cast<double>(i) / 1000));

    SofaFile f = example();
    f.array("SourcePosition").values = {2, 0, 0, 0, 2, 0, 0, -2, 0, 0, 0, 2};
    f.array("SourcePosition").attributes = {{"DIMENSION_LIST", "M,C"}, {"Type", "cartesian"}};
    hrtf = read_file(f);
    CHECK(hrtf && near(hrtf->directions[0].azimuth, 0) && near(hrtf->directions[1].azimuth, 90) &&
          near(hrtf->directions[2].azimuth, 270) && near(hrtf->directions[3].elevation, 90));

    // Delays outside the responses, per ear or per direction and ear.
    f = example();
    f.array("Data.Delay").values = {3, 5};
    hrtf = read_file(f);
    CHECK(hrtf && hrtf->taps == 22);
    CHECK(near(hrtf->response(1, 0)[0], 0.040) && near(hrtf->response(1, 1)[2], 0.060) &&
          near(hrtf->response(1, 1)[1], 0));
    f.array("Data.Delay") = {"Data.Delay", {0, 1, 2, 3, 4, 5, 6, 7}, {{"DIMENSION_LIST", "M,R"}}};
    hrtf = read_file(f);
    CHECK(hrtf && hrtf->taps == 27 && near(hrtf->response(3, 1)[7], 0.140));

    // The farther one of two distances.
    f = example();
    f.array("SourcePosition").values = {30, 0, 1, 30, 0, 3, 0, 0, 3, 0, 0, 1};
    hrtf = read_file(f);
    CHECK(hrtf && hrtf->directions.size() == 2);
    CHECK(near(hrtf->response(0, 0)[0], 0.040) && near(hrtf->response(1, 0)[0], 0.080));

    f = example();
    f.attributes[1].second = "SingleRoomSRIR";
    CHECK(!read_file(f));
    CHECK(!read_file(example(), Hrtf::Kind::kRoom));
    hrtf = read_file(f, Hrtf::Kind::kRoom);
    CHECK(hrtf && hrtf->kind == Hrtf::Kind::kRoom);
}

void refused() {
    const auto changed = [](const char *name, auto change) {
        SofaFile f = example();
        change(f.array(name).values);
        return !read_file(f);
    };
    using Values = std::vector<double>;
    CHECK(changed("Data.IR", [](Values &v) { v.pop_back(); }));
    CHECK(changed("Data.IR", [](Values &v) { v.push_back(0); }));
    CHECK(changed("Data.IR", [](Values &v) { v[7] = NAN; }));
    CHECK(changed("Data.IR", [](Values &v) { v[7] = 1e300; }));
    CHECK(changed("Data.IR", [](Values &v) { v.assign(v.size(), 0); }));
    CHECK(changed("SourcePosition", [](Values &v) { v.pop_back(); }));
    CHECK(changed("SourcePosition", [](Values &v) { v[1] = 91; }));
    CHECK(changed("SourcePosition", [](Values &v) { v[0] = INFINITY; }));
    CHECK(changed("Data.SamplingRate", [](Values &v) { v[0] = 0; }));
    CHECK(changed("Data.SamplingRate", [](Values &v) { v[0] = -48000; }));
    CHECK(changed("Data.SamplingRate", [](Values &v) { v[0] = NAN; }));
    CHECK(changed("Data.Delay", [](Values &v) { v.push_back(0); }));
    CHECK(changed("Data.Delay", [](Values &v) { v[1] = 1e9; }));
    CHECK(changed("Data.Delay", [](Values &v) { v[1] = NAN; }));
    SofaFile f = example();
    f.N = 1000000;
    f.M = 1000000;
    CHECK(!read_file(f));
}

int temporary_file(const std::string &content) {
    std::FILE *file = std::tmpfile();
    CHECK(file != nullptr);
    CHECK(std::fwrite(content.data(), 1, content.size(), file) == content.size());
    CHECK(std::fflush(file) == 0);
    const int descriptor = dup(fileno(file));
    std::fclose(file);
    lseek(descriptor, 0, SEEK_SET);
    return descriptor;
}

std::optional<Hrtf> import(const std::string &content, std::string *error, double seconds = 10) {
    const int file = temporary_file(content);
    auto hrtf = vspk::import_hrtf(program, file, error, seconds);
    CHECK(fcntl(file, F_GETFD) >= 0);
    close(file);
    if (hrtf) CHECK(vspk::hrtf_problem(*hrtf).empty());
    else CHECK(!error->empty());
    return hrtf;
}

// What this program does as the import process, if the "file" is one of these words.
void misbehave() {
    char word[16] = {};
    const ssize_t got = pread(STDIN_FILENO, word, sizeof word - 1, 0);
    if (got <= 0) return;
    const std::string text(word);
    const std::vector<unsigned char> good = [] {
        const std::string data = example().bytes();
        std::string error;
        return vspk::encode_hrtf(
            *vspk::read_sofa(data.data(), data.size(), Hrtf::Kind::kFreeField, &error));
    }();
    const auto send = [](const void *data, std::size_t size) {
        if (write(STDOUT_FILENO, data, size) < 0) _exit(1);
    };
    if (text == "crash") {
        signal(SIGABRT, SIG_DFL);
        abort();
    }
    if (text == "hang") pause();
    if (text == "half") {
        send(good.data(), good.size() / 2);
        _exit(0);
    }
    if (text == "half, hang") {
        send(good.data(), good.size() / 2);
        pause();
    }
    if (text == "good, hang") {  // an end of the file is missing
        send(good.data(), good.size());
        pause();
    }
    if (text == "endless") {
        send(good.data(), good.size());
        for (;;) send(good.data(), good.size());
    }
    if (text == "huge") {
        std::vector<unsigned char> data = good;
        const std::uint32_t many = 0xffffffff;
        std::memcpy(data.data() + 20, &many, 4);
        send(data.data(), data.size());
        _exit(0);
    }
    if (text == "chatty") {
        const std::string noise(100000, '\x1b');
        if (write(STDERR_FILENO, noise.data(), noise.size()) < 0) _exit(1);
        _exit(1);
    }
    if (text == "message") {
        dprintf(STDERR_FILENO, "first line\nno \x1b[2J good\n");
        _exit(1);
    }
}

void process() {
    std::string error;
    const auto hrtf = import(example().bytes(), &error);
    if (!hrtf) std::fprintf(stderr, "%s\n", error.c_str());
    CHECK(hrtf && hrtf->directions.size() == 4);
    CHECK(!import("", &error));
    CHECK(!import("crash", &error) && error == "the import crashed");
    CHECK(!import("half", &error));
    CHECK(!import("huge", &error));
    CHECK(!import("message", &error) && error == "no ?[2J good");
    for (const char *word : {"hang", "half, hang", "good, hang", "endless", "chatty"}) {
        const std::uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        CHECK(!import(word, &error, 0.5));
        CHECK(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start < 5000000000u);
    }
    CHECK(!vspk::import_hrtf("/nonexistent/vspk", STDIN_FILENO, &error));
    // No child is left. One that could not be started takes the system a moment to remove.
    for (int i = 0; waitpid(-1, nullptr, WNOHANG) >= 0; i++) {
        CHECK(i < 200);
        usleep(10000);
    }
}

void sandbox() {
    const pid_t child = fork();
    if (child == 0) {
        const int before = open("/etc/hosts", O_RDONLY);
        const bool entered = vspk::enter_sandbox();
        char byte = 0;
        const bool reads = read(before, &byte, 1) == 1;
        const bool closed = open("/etc/hosts", O_RDONLY) < 0 && fork() < 0;
        _exit(entered && reads && closed ? 0 : 1);
    }
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

std::string damaged(const std::string &good, std::mt19937 &generator) {
    std::string data = good;
    // The structure of a file is mostly at its beginning and its end.
    const auto place = [&]() -> std::size_t {
        const std::size_t near_edge = std::min<std::size_t>(data.size(), 8192);
        switch (generator() % 4) {
        case 0: return generator() % data.size();
        case 1: return data.size() - 1 - generator() % near_edge;
        default: return generator() % near_edge;
        }
    };
    switch (generator() % 8) {
    case 0: data.resize(generator() % data.size()); break;
    case 1: {
        const std::size_t from = place(), to = place();
        const std::size_t size = std::min<std::size_t>(generator() % 64, data.size() - std::max(from, to));
        std::memmove(data.data() + to, data.data() + from, size);
        break;
    }
    default:
        for (unsigned i = 0; i <= generator() % 6; i++) {
            constexpr char kSpecial[] = {0, 1, 2, 127, -128, -1};
            data[place()] = generator() % 2 ? kSpecial[generator() % sizeof kSpecial]
                                            : static_cast<char>(generator());
        }
    }
    return data;
}

void damaged_files(const std::vector<std::string> &seeds, int count) {
    std::atomic<int> next{0};
    std::mutex mutex;
    std::map<std::string, int> results;
    const auto work = [&] {
        for (int i; (i = next++) < count;) {
            std::mt19937 generator(static_cast<unsigned>(i));
            std::string data;
            if (i % 20 == 0) {  // random, with or without the right beginning
                data.resize(1 + generator() % 5000);
                for (char &c : data) c = static_cast<char>(generator());
                if (i % 40 == 0) data.replace(0, std::min<std::size_t>(48, data.size()), seeds[0], 0, 48);
            } else {
                data = damaged(seeds[static_cast<std::size_t>(i) % seeds.size()], generator);
            }
            std::string error;
            const auto hrtf = import(data, &error);
            const std::lock_guard<std::mutex> lock(mutex);
            results[hrtf ? "accepted" : error.substr(0, 60)]++;
        }
    };
    std::vector<std::thread> threads;
    for (int i = 0; i < 3; i++) threads.emplace_back(work);
    for (std::thread &thread : threads) thread.join();
    for (const auto &[what, times] : results) std::printf("%6d %s\n", times, what.c_str());
}

}  // namespace

int main(int argc, char **argv) {
    if (argc == 2 && std::strcmp(argv[1], "import-hrtf") == 0) {
        misbehave();
        return vspk::import_hrtf_main(Hrtf::Kind::kFreeField);
    }
    signal(SIGPIPE, SIG_IGN);
    program = argv[0];
    conversion();
    refused();
    sandbox();
    process();
    std::vector<std::string> seeds = {example().bytes()};
    for (int i = 1; i < argc; i++) {
        std::FILE *file = std::fopen(argv[i], "rb");
        CHECK(file != nullptr);
        std::string data(std::size_t{1} << 26, 0);
        data.resize(std::fread(data.data(), 1, data.size(), file));
        std::fclose(file);
        std::string error;
        std::printf("%s: %s\n", argv[i], import(data, &error) ? "accepted" : error.c_str());
        seeds.push_back(data);
    }
    damaged_files(seeds, argc > 1 ? 3000 : 1000);
    puts("ok");
    return 0;
}
