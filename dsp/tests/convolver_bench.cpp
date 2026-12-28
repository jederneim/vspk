// SPDX-License-Identifier: BSL-1.0
//
// Times the convolver's callbacks, as the router would make them: one buffer after the other, each
// at its time, so that the processor's clock and caches behave as they do in use. The times are those
// of the thread on a processor, and in the last two columns the elapsed ones, which also count what
// other programs take in between.
//
//   vspk-convolver-bench [--tail SECONDS] [--block FRAMES] [--buffer FRAMES] [--seconds S]
//                        [--rate HZ] [--flat-out]

#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <time.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "convolver.h"

namespace {

// As Core Audio's IO threads are scheduled.
void be_realtime(double period) {
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    const double ticks = period * 1e9 * base.denom / base.numer;
    thread_time_constraint_policy_data_t policy = {
        .period = static_cast<std::uint32_t>(ticks),
        .computation = static_cast<std::uint32_t>(ticks / 2),
        .constraint = static_cast<std::uint32_t>(ticks),
        .preemptible = 1};
    if (thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                          reinterpret_cast<thread_policy_t>(&policy),
                          THREAD_TIME_CONSTRAINT_POLICY_COUNT) != KERN_SUCCESS)
        std::fputs("no realtime scheduling\n", stderr);
}

}  // namespace

int main(int argc, char **argv) {
    double tail = 0.3, seconds = 4, only_rate = 0;
    std::uint32_t block = 0, buffer = 512;
    bool paced = true;
    for (int i = 1; i < argc; i++) {
        const std::string option = argv[i];
        if (option == "--flat-out") {
            paced = false;
            continue;
        }
        const double value = i + 1 < argc ? std::atof(argv[++i]) : 0;
        if (option == "--tail") tail = value;
        else if (option == "--block") block = static_cast<std::uint32_t>(value);
        else if (option == "--buffer") buffer = static_cast<std::uint32_t>(value);
        else if (option == "--seconds") seconds = value;
        else if (option == "--rate") only_rate = value;
        else return 2;
    }
    if (buffer == 0) return 2;
    std::printf("%8s %6s %6s %6s | %8s %8s %8s us | %6s %6s %% of the buffer | %8s %8s us\n", "rate",
                "taps", "block", "buffer", "mean", "99.9%", "max", "mean", "99.9%", "median", "max");
    for (const double rate : {44100., 48000., 88200., 96000., 176400., 192000.}) {
        if (only_rate != 0 && rate != only_rate) continue;
        std::mt19937 generator(1);
        std::uniform_real_distribution<float> uniform(-0.01f, 0.01f);
        auto responses = std::make_shared<vspk::ImpulseResponses>();
        responses->rate = rate;
        const auto taps = static_cast<std::size_t>(tail * rate);
        for (std::size_t c = 0; c < VSPK_CHANNELS; c++)
            for (auto &h : responses->h[c]) {
                h.resize(c == 3 ? std::min(taps, static_cast<std::size_t>(0.05 * rate)) : taps);
                for (float &v : h) v = uniform(generator);
            }
        vspk::Convolver convolver(responses, block);
        convolver.prepare(rate, buffer);
        std::vector<float> in(std::size_t{buffer} * VSPK_CHANNELS), out(std::size_t{buffer} * 2);
        for (float &v : in) v = uniform(generator);

        const double period = buffer / rate;
        if (paced) be_realtime(period);
        const auto count = static_cast<std::size_t>(seconds / period);
        std::vector<double> times, elapsed;
        times.reserve(count);
        elapsed.reserve(count);
        const std::uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        mach_timebase_info_data_t base;
        mach_timebase_info(&base);
        for (std::size_t i = 0; i < count; i++) {
            if (paced) {
                const auto due = start + static_cast<std::uint64_t>(static_cast<double>(i) * period * 1e9);
                mach_wait_until(due * base.denom / base.numer);
            }
            const std::uint64_t before = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            const std::uint64_t cpu = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
            convolver.process(in.data(), out.data(), buffer);
            times.push_back(
                static_cast<double>(clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) - cpu) / 1e3);
            elapsed.push_back(
                static_cast<double>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - before) / 1e3);
        }
        if (count == 0) return 2;
        double sum = 0;
        for (const double t : times) sum += t;
        std::sort(times.begin(), times.end());
        std::sort(elapsed.begin(), elapsed.end());
        const double mean = sum / static_cast<double>(count);
        const double high = times[std::min(count - 1, count * 999 / 1000)];
        std::printf("%8.0f %6zu %6u %6u | %8.1f %8.1f %8.1f    | %6.1f %6.1f                 | %8.1f %8.1f\n",
                    rate, taps, convolver.block_frames(), buffer, mean, high, times.back(),
                    mean / period / 1e4, high / period / 1e4, elapsed[count / 2], elapsed.back());
        std::fflush(stdout);
    }
    return 0;
}
