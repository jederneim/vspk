// SPDX-License-Identifier: BSL-1.0
//
// The convolver against a direct computation in double precision, for many sequences of callback
// sizes; bad input; even work; no allocation.

#include "convolver.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <random>
#include <vector>

#include "check.h"

// Called by the system's allocator, if set, for every allocation and release.
extern "C" void (*malloc_logger)(uint32_t type, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                 uint32_t);

namespace {

using vspk::Convolver;
using vspk::ImpulseResponses;
using vspk::kEars;

std::mt19937 generator(1);

std::vector<float> noise(std::size_t count, float level) {
    std::uniform_real_distribution<float> uniform(-level, level);
    std::vector<float> x(count);
    for (float &v : x) v = uniform(generator);
    return x;
}

// Responses of different lengths, some with gaps, some empty.
std::shared_ptr<ImpulseResponses> random_responses(std::size_t longest, double rate = 48000) {
    auto responses = std::make_shared<ImpulseResponses>();
    responses->rate = rate;
    responses->latency_frames = 7;
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
        for (std::size_t ear = 0; ear < kEars; ear++) {
            const std::size_t length = longest * (c + 1) / VSPK_CHANNELS;
            auto &h = responses->h[c][ear];
            h = noise(length, 0.1f);
            if (c == 6)
                std::fill(h.begin() + static_cast<std::ptrdiff_t>(length / 4),
                          h.begin() + static_cast<std::ptrdiff_t>(length * 3 / 4), 0.0f);
        }
    }
    responses->h[3][1].clear();
    return responses;
}

std::vector<double> direct(const ImpulseResponses &responses, const std::vector<float> &in) {
    const std::size_t frames = in.size() / VSPK_CHANNELS;
    std::vector<double> out(frames * kEars);
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
        std::vector<double> x(frames);
        for (std::size_t f = 0; f < frames; f++) x[f] = static_cast<double>(in[f * VSPK_CHANNELS + c]);
        for (std::size_t ear = 0; ear < kEars; ear++) {
            const std::vector<double> h(responses.h[c][ear].begin(), responses.h[c][ear].end());
            for (std::size_t f = 0; f < frames; f++) {
                const std::size_t count = std::min(h.size(), f + 1);
                double sum = 0;
                for (std::size_t i = 0; i < count; i++) sum += h[i] * x[f - i];
                out[f * kEars + ear] += sum;
            }
        }
    }
    return out;
}

template <class Size>
std::vector<float> render(Convolver &convolver, const std::vector<float> &in, Size size) {
    const std::size_t frames = in.size() / VSPK_CHANNELS;
    std::vector<float> out(frames * kEars, 99.0f);
    for (std::size_t done = 0; done < frames;) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(size(), frames - done));
        convolver.process(in.data() + done * VSPK_CHANNELS, out.data() + done * kEars, n);
        done += n;
    }
    return out;
}

void check_equal(const std::vector<float> &out, const std::vector<double> &wanted, double error) {
    CHECK(out.size() == wanted.size());
    double worst = 0;
    for (std::size_t i = 0; i < out.size(); i++)
        worst = std::max(worst, std::fabs(static_cast<double>(out[i]) - wanted[i]));
    if (!(worst < error)) std::fprintf(stderr, "error %g instead of %g\n", worst, error);
    CHECK(worst < error);
}

void any_callback_size() {
    const std::vector<float> in = noise(6000 * VSPK_CHANNELS, 1);
    // Only a head, one partition, several, and lengths that are no multiple of anything.
    for (const std::size_t longest : {std::size_t{1}, std::size_t{100}, std::size_t{128},
                                      std::size_t{129}, std::size_t{1000}, std::size_t{2345}}) {
        const auto responses = random_responses(longest);
        const std::vector<double> wanted = direct(*responses, in);
        Convolver convolver(responses, 64);
        CHECK(convolver.latency_frames() == 7);
        for (const std::uint32_t size : {1u, 14u, 63u, 64u, 65u, 128u, 512u, 1000u, 4096u, 6000u}) {
            convolver.prepare(48000, 4096);  // also has to forget what came before
            check_equal(render(convolver, in, [size] { return size; }), wanted, 2e-5);
        }
        for (int round = 0; round < 5; round++) {
            convolver.prepare(48000, 4096);
            std::uniform_int_distribution<std::uint32_t> small(1, 90), large(1, 1500);
            const auto size = [&] { return generator() % 4 ? small(generator) : large(generator); };
            check_equal(render(convolver, in, size), wanted, 2e-5);
        }
    }
}

void every_rate() {
    for (const double rate : {8000., 44100., 48000., 88200., 96000., 176400., 192000.}) {
        const auto responses = random_responses(5000, rate);
        const std::vector<float> in = noise(9000 * VSPK_CHANNELS, 1);
        Convolver convolver(responses);
        convolver.prepare(rate, 512);
        check_equal(render(convolver, in, [] { return 512u; }), direct(*responses, in), 5e-5);
    }
    // Responses for another rate would sound wrong.
    Convolver convolver(random_responses(1000, 44100));
    convolver.prepare(48000, 512);
    for (const float y : render(convolver, noise(1000 * VSPK_CHANNELS, 1), [] { return 512u; }))
        CHECK(y == 0);
}

// The stages have to meet without a gap, wherever the responses end.
void stages() {
    const std::vector<float> in = noise(12000 * VSPK_CHANNELS, 1);
    for (const std::size_t longest : {std::size_t{500}, std::size_t{1000}, std::size_t{2048},
                                      std::size_t{2049}, std::size_t{8192}, std::size_t{9001}}) {
        const auto responses = random_responses(longest, 192000);
        const std::vector<double> wanted = direct(*responses, in);
        Convolver convolver(responses);
        for (const std::uint32_t size : {14u, 100u, 255u, 256u, 300u, 512u, 1024u, 4096u}) {
            convolver.prepare(192000, 4096);
            check_equal(render(convolver, in, [size] { return size; }), wanted, 5e-5);
        }
        CHECK(convolver.block_frames() == 4096);
        convolver.prepare(192000, 4096);
        std::uniform_int_distribution<std::uint32_t> any(1, 1500);
        check_equal(render(convolver, in, [&] { return any(generator); }), wanted, 5e-5);
    }
}

// One bad sample must not be heard for longer than the responses are.
void bad_input() {
    const auto responses = random_responses(1000);
    const std::vector<float> clean = noise(6000 * VSPK_CHANNELS, 1);
    std::vector<float> in = clean, replaced = clean;
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
        in[500 * VSPK_CHANNELS + c] = std::numeric_limits<float>::quiet_NaN();
        replaced[500 * VSPK_CHANNELS + c] = 0;
    }
    Convolver convolver(responses, 64);
    convolver.prepare(48000, 512);
    check_equal(render(convolver, in, [] { return 100u; }), direct(*responses, replaced), 2e-5);

    in[600 * VSPK_CHANNELS] = std::numeric_limits<float>::infinity();
    in[601 * VSPK_CHANNELS + 1] = -std::numeric_limits<float>::infinity();
    in[602 * VSPK_CHANNELS + 2] = std::numeric_limits<float>::max();
    in[603 * VSPK_CHANNELS + 3] = std::numeric_limits<float>::denorm_min();
    in[604 * VSPK_CHANNELS + 4] = std::numeric_limits<float>::signaling_NaN();
    convolver.prepare(48000, 512);
    const std::vector<float> out = render(convolver, in, [] { return 100u; });
    for (const float y : out) CHECK(std::isfinite(y));
    std::vector<float> late(out.begin() + 2000 * kEars, out.end());
    const std::vector<double> wanted = direct(*responses, clean);
    check_equal(late, std::vector<double>(wanted.begin() + 2000 * kEars, wanted.end()), 2e-5);
}

void even_work(double rate, std::uint32_t block, std::size_t length) {
    const auto responses = random_responses(length, rate);
    const std::vector<float> in(VSPK_CHANNELS * 4096);
    std::vector<float> out(kEars * 4096);
    for (const std::uint32_t size : {14u, 100u, 256u, 300u, 512u, 1024u, 4096u}) {
        Convolver convolver(responses, block);
        convolver.prepare(rate, 4096);
        std::uint64_t least = ~std::uint64_t{0}, most = 0;
        for (int i = 0; i < 500; i++) {
            const std::uint64_t before = convolver.tail_work();
            convolver.process(in.data(), out.data(), size);
            const std::uint64_t work = convolver.tail_work() - before;
            least = std::min(least, work);
            most = std::max(most, work);
        }
        const double mean = static_cast<double>(convolver.tail_work_per_block()) * size / 256;
        // No more than one FFT of each stage from the mean.
        double margin = 9;
        if (block == 0)
            for (const std::uint32_t b : {1024u, 4096u}) margin += 9 * b / 256;
        CHECK(static_cast<double>(most) <= mean + margin);
        CHECK(static_cast<double>(least) >= mean - margin);
    }
}

std::atomic<int> allocations{0};

void no_allocation(double rate) {
    Convolver convolver(random_responses(14400, rate));
    convolver.prepare(rate, 4096);
    const std::vector<float> in = noise(4096 * VSPK_CHANNELS, 1);
    std::vector<float> out(4096 * kEars);
    malloc_logger = [](uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint32_t) {
        allocations++;
    };
    void *volatile memory = std::malloc(100);  // to see that the count works
    std::free(memory);
    const int seen = allocations.exchange(0);
    for (std::uint32_t size = 1; size <= 4096; size = size * 3 / 2 + 1)
        for (int i = 0; i < 10; i++) convolver.process(in.data(), out.data(), size);
    malloc_logger = nullptr;
#if !__has_feature(address_sanitizer)  // which replaces the allocator
    CHECK(seen > 0);
#else
    (void)seen;
#endif
    CHECK(allocations == 0);
}

}  // namespace

int main() {
    any_callback_size();
    every_rate();
    stages();
    bad_input();
    even_work(48000, 256, 14400);
    even_work(192000, 0, 57600);
    no_allocation(48000);
    no_allocation(192000);
    puts("ok");
    return 0;
}
