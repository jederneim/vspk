// SPDX-License-Identifier: BSL-1.0
//
// The file of the clock offsets, the queue for the recording, and what core_audio.h calculates.
#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "audio_queue.h"
#include "check.h"
#include "core_audio.h"
#include "offset_file.h"

namespace {

using vspk::AudioQueue;
using vspk::OffsetFile;

// ---- Offsets

std::string directory;

void write_file(const std::string &path, const std::string &content) {
    std::FILE *const file = std::fopen(path.c_str(), "w");
    CHECK(file);
    CHECK(std::fwrite(content.data(), 1, content.size(), file) == content.size());
    CHECK(std::fclose(file) == 0);
}
int entries(const std::string &path) {
    DIR *const dir = opendir(path.c_str());
    CHECK(dir);
    int n = 0;
    while (const dirent *const entry = readdir(dir))
        n += std::strcmp(entry->d_name, ".") != 0 && std::strcmp(entry->d_name, "..") != 0;
    closedir(dir);
    return n;
}
bool stored(const std::string &path, const std::string &uid, std::uint32_t rate, double ppm) {
    const std::optional<double> value = OffsetFile(path).load(uid, rate);
    return value && std::fabs(*value - ppm) < 1e-6;
}

// The value at Offsets / uid / rate, read without the class. NaN if there is none.
double raw_offset(const std::string &path, const char *uid, const char *rate) {
    std::FILE *const file = std::fopen(path.c_str(), "r");
    CHECK(file);
    std::vector<UInt8> bytes(1 << 16);
    const std::size_t size = std::fread(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
    const CFDataRef data = CFDataCreate(nullptr, bytes.data(), static_cast<CFIndex>(size));
    const CFPropertyListRef list = CFPropertyListCreateWithData(
        nullptr, data, kCFPropertyListImmutable, nullptr, nullptr);
    CHECK(list && CFGetTypeID(list) == CFDictionaryGetTypeID());
    const auto root = static_cast<CFDictionaryRef>(list);
    int version = 0;
    const auto number = static_cast<CFNumberRef>(CFDictionaryGetValue(root, CFSTR("Version")));
    CHECK(number && CFGetTypeID(number) == CFNumberGetTypeID());
    CHECK(CFNumberGetValue(number, kCFNumberIntType, &version) && version == 1);
    const auto offsets = static_cast<CFDictionaryRef>(CFDictionaryGetValue(root, CFSTR("Offsets")));
    CHECK(offsets && CFGetTypeID(offsets) == CFDictionaryGetTypeID());
    const CFStringRef uid_key = CFStringCreateWithCString(nullptr, uid, kCFStringEncodingUTF8);
    const CFStringRef rate_key = CFStringCreateWithCString(nullptr, rate, kCFStringEncodingUTF8);
    double ppm = std::nan("");
    if (const auto device = static_cast<CFDictionaryRef>(CFDictionaryGetValue(offsets, uid_key))) {
        CHECK(CFGetTypeID(device) == CFDictionaryGetTypeID());
        if (const auto v = static_cast<CFNumberRef>(CFDictionaryGetValue(device, rate_key)))
            CHECK(CFNumberGetValue(v, kCFNumberDoubleType, &ppm));
    }
    CFRelease(rate_key);
    CFRelease(uid_key);
    CFRelease(list);
    CFRelease(data);
    return ppm;
}

std::string plist(const std::string &body) {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\">" + body + "</plist>\n";
}
std::string plist_of_offsets(const std::string &offsets) {
    return plist("<dict><key>Version</key><integer>1</integer><key>Offsets</key>" + offsets +
                 "</dict>");
}

void test_offsets_round_trip() {
    const std::string folder = directory + "/not/yet there";
    const std::string path = folder + "/rate-offsets.plist";
    CHECK(!OffsetFile(path).load("a", 48000));
    CHECK(access(folder.c_str(), F_OK) != 0);  // reading creates nothing

    const char *const uids[] = {
        "a", "AppleUSBAudioEngine:Maker:Some DAC/2:00001:1", "K\xc3\xb6nig \xe9\x9f\xb3 \xf0\x9f\x94\x8a",
        "../../etc", "<key>&amp;\"'", "with\nnewline", " "};
    {
        OffsetFile file(path);
        double ppm = -40.125;
        for (const char *uid : uids) {
            file.save(uid, 44100, ppm);
            file.save(uid, 48000, ppm + 0.5);
            ppm += 13;
        }
        CHECK(file.load("a", 48000).value_or(0) == -39.625);
    }
    double ppm = -40.125;
    for (const char *uid : uids) {
        CHECK(stored(path, uid, 44100, ppm) && stored(path, uid, 48000, ppm + 0.5));
        CHECK(!OffsetFile(path).load(uid, 96000));
        ppm += 13;
    }
    CHECK(!OffsetFile(path).load("b", 48000));
    CHECK(!OffsetFile(path).load("", 48000));
    CHECK(raw_offset(path, "a", "48000") == -39.625);
    CHECK(raw_offset(path, uids[1], "44100") == -27.125);

    // A new value replaces the old one and no other.
    OffsetFile(path).save("a", 48000, 38.25);
    CHECK(stored(path, "a", 48000, 38.25) && stored(path, "a", 44100, -40.125));
    CHECK(stored(path, uids[2], 48000, -13.625));
    CHECK(entries(folder) == 1);

    // A UID that is not UTF-8 cannot be a key, and does no harm.
    OffsetFile(path).save("\xff\xfe", 48000, 1);
    (void)OffsetFile(path).load("\xff\xfe", 48000);
    CHECK(stored(path, "a", 48000, 38.25));
    CHECK(entries(folder) == 1);
}

void test_unreadable_offsets() {
    const std::string folder = directory + "/bad";
    CHECK(mkdir(folder.c_str(), 0755) == 0);
    const std::string path = folder + "/offsets.plist";
    const std::string deep(5000, '[');
    std::string nested;
    for (int i = 0; i < 2000; i++) nested += "<array>";
    const std::string contents[] = {
        "",
        "garbage",
        std::string("bplist00\0\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff", 26),
        std::string(100, '\0'),
        deep,
        plist(nested),
        plist("<string>text</string>"),
        plist("<array/>"),
        plist("<dict/>"),
        plist("<dict><key>Version</key><integer>1</integer></dict>"),
        plist("<dict><key>Version</key><integer>2</integer><key>Offsets</key><dict><key>a</key>"
              "<dict><key>48000</key><real>12</real></dict></dict></dict>"),
        plist_of_offsets("<array/>"),
        plist_of_offsets("<string>a</string>"),
        plist_of_offsets("<dict><key>a</key><real>12</real></dict>"),
        plist_of_offsets("<dict><key>a</key><array><real>12</real></array></dict>"),
        plist_of_offsets("<dict><key>a</key><dict><key>48000</key><string>12</string></dict></dict>"),
        plist_of_offsets("<dict><key>a</key><dict><key>48000</key><true/></dict></dict>"),
        plist_of_offsets("<dict><key>a</key><dict><key>48000</key><dict/></dict></dict>"),
    };
    // The form itself is understood.
    write_file(path, plist_of_offsets(
                         "<dict><key>a</key><dict><key>48000</key><real>12.5</real></dict></dict>"));
    CHECK(stored(path, "a", 48000, 12.5));
    write_file(path, plist_of_offsets(
                         "<dict><key>a</key><dict><key>48000</key><integer>12</integer></dict></dict>"));
    CHECK(stored(path, "a", 48000, 12));

    for (const std::string &content : contents) {
        write_file(path, content);
        const bool empty = !OffsetFile(path).load("a", 48000);
        if (!empty) std::fprintf(stderr, "accepted: %.200s\n", content.c_str());
        CHECK(empty);
        OffsetFile(path).save("a", 48000, 7);
        CHECK(stored(path, "a", 48000, 7));
        CHECK(raw_offset(path, "a", "48000") == 7);
        CHECK(entries(folder) == 1);
    }
}

void test_unusual_places() {
    const std::string folder = directory + "/places";
    CHECK(mkdir(folder.c_str(), 0755) == 0);

    // A huge file, without blocks on the disk.
    const std::string huge = folder + "/huge";
    const int fd = open(huge.c_str(), O_CREAT | O_WRONLY, 0644);
    CHECK(fd >= 0 && ftruncate(fd, off_t{8} << 30) == 0);
    close(fd);
    const auto begun = std::chrono::steady_clock::now();
    CHECK(!OffsetFile(huge).load("a", 48000));
    CHECK(std::chrono::steady_clock::now() - begun < std::chrono::seconds(5));
    unlink(huge.c_str());

    // Nobody writes to this pipe, and it must not matter. SIGALRM ends the test if it does.
    const std::string fifo = folder + "/fifo";
    CHECK(mkfifo(fifo.c_str(), 0644) == 0);
    alarm(10);
    CHECK(!OffsetFile(fifo).load("a", 48000));
    OffsetFile(fifo).save("a", 48000, 1);
    (void)OffsetFile(fifo).load("a", 48000);
    alarm(0);
    unlink(fifo.c_str());

    // A directory in its place.
    const std::string taken = folder + "/taken";
    CHECK(mkdir(taken.c_str(), 0755) == 0);
    CHECK(!OffsetFile(taken).load("a", 48000));
    OffsetFile(taken).save("a", 48000, 1);
    CHECK(!OffsetFile(taken).load("a", 48000));
    CHECK(entries(taken) == 0 && entries(folder) == 1);
    rmdir(taken.c_str());

    // The directory may be a link.
    const std::string real = folder + "/real", link = folder + "/link";
    CHECK(mkdir(real.c_str(), 0755) == 0 && symlink("real", link.c_str()) == 0);
    OffsetFile(link + "/offsets.plist").save("a", 48000, 3);
    CHECK(stored(link + "/offsets.plist", "a", 48000, 3));
    CHECK(stored(real + "/offsets.plist", "a", 48000, 3));
    CHECK(entries(real) == 1);
    // One that leads nowhere is a place that cannot be written.
    const std::string broken = folder + "/broken";
    CHECK(symlink("/nonexistent/place", broken.c_str()) == 0);
    OffsetFile(broken + "/offsets.plist").save("a", 48000, 3);
    CHECK(!OffsetFile(broken + "/offsets.plist").load("a", 48000));

    // Unwritable places are ignored; what is there can still be read.
    if (geteuid() != 0) {
        CHECK(chmod(real.c_str(), 0555) == 0);
        OffsetFile(real + "/offsets.plist").save("a", 48000, 4);
        CHECK(stored(real + "/offsets.plist", "a", 48000, 3));
        OffsetFile(real + "/new/offsets.plist").save("a", 48000, 4);
        CHECK(!OffsetFile(real + "/new/offsets.plist").load("a", 48000));
        CHECK(chmod(real.c_str(), 0755) == 0);
        CHECK(entries(real) == 1);
        CHECK(chmod((real + "/offsets.plist").c_str(), 0) == 0);
        CHECK(!OffsetFile(real + "/offsets.plist").load("a", 48000));
    }
    OffsetFile("/dev/null/offsets.plist").save("a", 48000, 4);
    CHECK(!OffsetFile("/dev/null/offsets.plist").load("a", 48000));
    OffsetFile("").save("a", 48000, 4);  // there is no home directory
    CHECK(!OffsetFile("").load("a", 48000));

    const std::string end = "/Library/Application Support/io.github.jederneim.vspk/rate-offsets.plist";
    const std::string usual = OffsetFile::default_path();
    CHECK(usual.size() > end.size());
    CHECK(usual.compare(usual.size() - end.size(), end.size(), end) == 0 && usual[0] == '/');
}

// ---- Queue

std::vector<float> numbers(std::size_t first, std::size_t frames) {
    std::vector<float> v(frames * 2);
    for (std::size_t f = 0; f < frames; f++) {
        v[2 * f] = static_cast<float>(first + f);
        v[2 * f + 1] = -static_cast<float>(first + f);
    }
    return v;
}
std::vector<float> drained(AudioQueue *queue) {
    std::vector<float> all;
    int pieces = 0;
    queue->drain([&](const float *samples, std::size_t frames) {
        CHECK(frames > 0);
        pieces++;
        all.insert(all.end(), samples, samples + 2 * frames);
    });
    CHECK(pieces <= 2);
    return all;
}

void test_queue() {
    AudioQueue queue(44100, 10);
    CHECK(queue.sample_rate() == 44100 && queue.lost() == 0);
    CHECK(drained(&queue).empty());
    // In order, also around the end.
    std::size_t next = 1;
    for (std::uint32_t frames = 0; frames <= 10; frames++) {
        for (int i = 0; i < 7; i++) {
            const std::vector<float> block = numbers(next, frames);
            queue.push(block.data(), frames);
            CHECK(drained(&queue) == block);
            next += frames;
        }
    }
    CHECK(queue.lost() == 0);

    // The beginning of what does not fit is kept, the rest dropped and counted.
    queue.push(numbers(1, 6).data(), 6);
    queue.push(numbers(7, 6).data(), 6);
    CHECK(queue.lost() == 2);
    queue.push(numbers(50, 3).data(), 3);
    CHECK(queue.lost() == 5);
    CHECK(drained(&queue) == numbers(1, 10));
    queue.push(numbers(1, 25).data(), 25);
    CHECK(queue.lost() == 20);
    CHECK(drained(&queue) == numbers(1, 10));
    CHECK(drained(&queue).empty());
}

void test_queue_between_threads() {
    constexpr std::size_t kFrames = 300'000;  // whole numbers that a float can hold
    AudioQueue queue(48000, 1000);
    std::atomic<bool> done{false};
    std::thread render([&] {
        for (std::size_t next = 1; next <= kFrames;) {
            const std::size_t count = std::min<std::size_t>(1 + next % 97, kFrames + 1 - next);
            queue.push(numbers(next, count).data(), static_cast<std::uint32_t>(count));
            next += count;
            if (next % 20 == 0) std::this_thread::yield();
        }
        done = true;
    });
    std::size_t received = 0;
    float last = 0;
    for (bool ending = false; !ending;) {
        ending = done;
        queue.drain([&](const float *samples, std::size_t frames) {
            for (std::size_t f = 0; f < frames; f++) {
                CHECK(samples[2 * f] > last && samples[2 * f + 1] == -samples[2 * f]);
                last = samples[2 * f];
            }
            received += frames;
        });
    }
    render.join();
    CHECK(received + queue.lost() == kFrames && received > 0);
}

// ---- Core Audio

using Rates = std::vector<std::uint32_t>;

void test_offered_rates() {
    using vspk::offered_rates;
    CHECK(offered_rates({{48000, 48000}, {44100, 44100}}, 44100) == Rates({44100, 48000}));
    CHECK(offered_rates({{48000, 48000}, {48000, 48000}}, 48000) == Rates({48000}));
    // The current one is always there.
    CHECK(offered_rates({}, 48000) == Rates({48000}));
    CHECK(offered_rates({{44100, 44100}}, 50000) == Rates({44100, 50000}));
    // Unusual ones are offered if the output names them.
    CHECK(offered_rates({{12345, 12345}, {48000, 48000}}, 48000) == Rates({12345, 48000}));
    // What the protocol has no room for is left out.
    CHECK(offered_rates({{4000, 4000}, {48000, 48000}, {768000, 768000}}, 48000) == Rates({48000}));

    // The usual ones within a range.
    const Rates range = offered_rates({{44100, 192000}}, 48000);
    for (const std::uint32_t rate : {44100u, 48000u, 88200u, 96000u, 176400u, 192000u})
        CHECK(std::count(range.begin(), range.end(), rate) == 1);
    for (const std::uint32_t rate : range) CHECK(rate >= 44100 && rate <= 192000);

    // Never too many, in order, and with the current one.
    std::vector<vspk::RateRange> many;
    for (int i = 0; i < 40; i++) many.push_back({9000.0 + 1000 * i, 9000.0 + 1000 * i});
    many.push_back({1, 1e9});
    for (const std::uint32_t current : {8000u, 9000u, 29000u, 48000u, 48001u, 384000u}) {
        const Rates rates = offered_rates(many, current);
        CHECK(rates.size() <= VSPK_MAX_RATES);
        CHECK(std::count(rates.begin(), rates.end(), current) == 1);
        for (std::size_t i = 1; i < rates.size(); i++) CHECK(rates[i - 1] < rates[i]);
        CHECK(rates.front() >= VSPK_MIN_RATE && rates.back() <= VSPK_MAX_RATE);
    }

    // Nonsense
    const double nan = std::nan(""), inf = std::numeric_limits<double>::infinity();
    CHECK(offered_rates({{nan, nan}, {-inf, -1}, {96000, 44100}, {nan, 48000}}, 48000).size() >= 1);
}

void test_usable_rate() {
    using vspk::usable_rate;
    for (const std::uint32_t rate : {8000u, 11025u, 44100u, 48000u, 384000u})
        CHECK(usable_rate(rate) == rate);
    CHECK(usable_rate(44100.0000001) == 44100);
    CHECK(usable_rate(47999.9999999) == 48000);
    for (const double rate : {0.0, -48000.0, 7999.0, 384001.0, 44100.5, 1e300, std::nan(""),
                              std::numeric_limits<double>::infinity()})
        CHECK(usable_rate(rate) == 0);
}

void test_buffer_sizes() {
    using vspk::BufferChoice, vspk::BufferRange, vspk::wanted_buffer;
    constexpr vspk_buffer kSteps[] = {VSPK_BUFFER_LOW_LATENCY, VSPK_BUFFER_STANDARD, VSPK_BUFFER_STABLE};
    const struct {
        std::uint32_t rate, frames[3];
    } table[] = {{8000, {32, 64, 128}},        {11025, {64, 128, 256}},       {16000, {64, 128, 256}},
                 {22050, {128, 256, 512}},     {32000, {128, 256, 512}},      {44100, {256, 512, 1024}},
                 {48000, {256, 512, 1024}},    {88200, {512, 1024, 2048}},    {96000, {512, 1024, 2048}},
                 {176400, {1024, 2048, 4096}}, {192000, {1024, 2048, 4096}},  {384000, {1024, 2048, 4096}}};
    const BufferRange usual = {14, 4096};
    for (const auto &row : table)
        for (int i = 0; i < 3; i++) CHECK(wanted_buffer({kSteps[i], 0}, row.rate, usual, 300, 256) == row.frames[i]);
    // What the device allows.
    CHECK(wanted_buffer({VSPK_BUFFER_STABLE, 0}, 192000, {14, 1000}, 300, 256) == 1000);
    CHECK(wanted_buffer({VSPK_BUFFER_LOW_LATENCY, 0}, 48000, {480, 480}, 300, 256) == 480);
    CHECK(wanted_buffer({VSPK_BUFFER_STANDARD, 0}, 48000, BufferRange(), 300, 256) == 512);
    // A step leaves room in the ring for the rest of the target, also if that alone is too much.
    CHECK(wanted_buffer({VSPK_BUFFER_STABLE, 0}, 192000, usual, 384, 10000) == 3000);
    for (const std::uint32_t margin : {0u, 256u, 8000u, 8193u, 16300u, 16384u, UINT32_MAX})
        for (const vspk_buffer step : kSteps) {
            const std::uint64_t frames = wanted_buffer({step, 0}, 192000, usual, 0, margin);
            CHECK(frames >= 14 && (frames == 14 || 2 * frames + margin <= VSPK_RING_FRAMES / 2));
        }
    // A number of frames is the same at every rate, and is refused later if it is too large.
    for (const std::uint32_t rate : {8000u, 48000u, 192000u}) {
        CHECK(wanted_buffer({VSPK_BUFFER_FRAMES, 700}, rate, usual, 300, 16000) == 700);
        CHECK(wanted_buffer({VSPK_BUFFER_FRAMES, 9000}, rate, usual, 300, 256) == 4096);
        CHECK(wanted_buffer({VSPK_BUFFER_FRAMES, 0}, rate, usual, 300, 256) == 0);
    }
}

void test_channel_map() {
    using Map = std::vector<std::int32_t>;
    const auto map = [](std::uint32_t channels, std::uint32_t left, std::uint32_t right) {
        const std::uint32_t preferred[2] = {left, right};
        return vspk::stereo_channel_map(channels, preferred);
    };
    CHECK(map(2, 1, 2) == Map({0, 1}));
    CHECK(map(2, 2, 1) == Map({1, 0}));
    CHECK(map(6, 3, 4) == Map({-1, -1, 0, 1, -1, -1}));
    CHECK(map(4, 4, 1) == Map({1, -1, -1, 0}));
    CHECK(map(1, 1, 2).empty());
    CHECK(map(0, 1, 2).empty());
    // Preferred channels that do not exist: any two, or the audio system's choice.
    const std::uint32_t wrong[][2] = {{0, 0}, {0, 1}, {1, 1}, {7, 8}, {1, 9}, {UINT32_MAX, 1}};
    for (const auto &w : wrong) {
        const Map m = map(4, w[0], w[1]);
        if (m.empty()) continue;
        CHECK(m.size() == 4);
        CHECK(std::count(m.begin(), m.end(), 0) == 1 && std::count(m.begin(), m.end(), 1) == 1);
        CHECK(std::count(m.begin(), m.end(), -1) == 2);
    }
}

}  // namespace

int main() {
    char name[] = "/tmp/vspk-parts-test.XXXXXX";
    CHECK(mkdtemp(name));
    directory = name;
    static const std::string made = directory;
    atexit([] {
        const std::string command = "/bin/chmod -R u+rwX '" + made + "'; /bin/rm -rf '" + made + "'";
        (void)std::system(command.c_str());
    });
    test_offsets_round_trip();
    test_unreadable_offsets();
    test_unusual_places();
    test_queue();
    test_queue_between_threads();
    test_offered_rates();
    test_usable_rate();
    test_buffer_sizes();
    test_channel_map();
    return 0;
}
