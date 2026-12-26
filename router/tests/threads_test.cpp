// SPDX-License-Identifier: BSL-1.0
//
// The render callback, the control thread and the driver at the same time, without any pacing. What
// the control thread reads must belong together, and the output must stay within its limits.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <thread>
#include <vector>

#include "check.h"
#include "downmix.h"
#include "renderer.h"

namespace {

constexpr double kTicksPerSecond = 24e6;
constexpr double kTicksPerFrame = 500;  // 48 kHz
constexpr std::uint32_t kFrames = 64;

std::atomic<bool> stop{false};

// Starts and stops sounds, writes faster than anyone can read, and is replaced now and then.
void drive(vspk_shared *s) {
    vspk_record_writer time_line;
    vspk_record_writer_init(&time_line, 1000);
    vspk_ring_writer ring;
    vspk_ring_writer_init(s, &ring, 1'000'000);
    std::vector<float> block(std::size_t{kFrames} * VSPK_CHANNELS, 0.9f);
    std::uint64_t start = 1000;
    for (std::uint32_t round = 1; !stop; round++) {
        if (round % 50 == 0) vspk_store_u64(&s->broker.driver, vspk_client_pack(100, round));
        const vspk_timeline t = {++start, 48000, ring.end, 0, 0, 1'000'000, kTicksPerFrame};
        vspk_timeline_store(s, &time_line, &t);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        vspk_store_u32(&s->driver.io_running, 1);
        vspk_store_u32(&s->driver.volume_gain, vspk_f32_bits(round % 2 ? 1.0f : 0.3f));
        for (int i = 0; i < 20; i++) vspk_ring_write(s, &ring, ring.end, block.data(), kFrames);
        vspk_store_u32(&s->driver.io_running, 0);
    }
}

void render(vspk::Renderer *renderer) {
    std::vector<float> out(std::size_t{kFrames} * 2);
    vspk::OutputTime time{0, 1'000'000, true, true};
    while (!stop) {
        renderer->render(time, out.data(), kFrames);
        for (const float v : out) CHECK(std::isfinite(v) && std::fabs(v) <= 1);
        time.sample += kFrames;
        time.host += static_cast<std::uint64_t>(kFrames * kTicksPerFrame);
    }
}

void control(const vspk::Renderer *renderer) {
    vspk::RenderReport last;
    int loaded = 0;
    while (!stop) {
        vspk::RenderReport r = last;
        if (!renderer->load_report(&r)) continue;
        loaded++;
        CHECK(r.callbacks >= last.callbacks);
        CHECK(r.time_stamps == r.callbacks);
        if (r.callbacks > 0) {
            const double sample = static_cast<double>(r.callbacks - 1) * kFrames;
            CHECK(std::fabs(r.output_sample - sample) < 0.5);
            CHECK(r.output_host == 1'000'000 + (r.callbacks - 1) * kFrames * 500);
        }
        CHECK(r.placement >= last.placement);
        CHECK(r.late_frames >= last.late_frames);
        CHECK(r.skipped_frames >= last.skipped_frames);
        CHECK(r.clipped_samples >= last.clipped_samples);
        last = r;
    }
    CHECK(loaded > 100);
    CHECK(last.callbacks > 100);
    CHECK(last.placement > 0);
}

}  // namespace

int main() {
    vspk_shared *s = new_shared();
    vspk_store_u64(&s->broker.driver, vspk_client_pack(100, 1));
    vspk::Downmix downmix;
    vspk::Renderer renderer;
    renderer.configure({s, kTicksPerSecond, 48000, 448, kFrames, &downmix});
    std::thread driver(drive, s);
    std::thread callback(render, &renderer);
    std::thread reader(control, &renderer);
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    stop = true;
    driver.join();
    callback.join();
    reader.join();
    std::free(s);
    return 0;
}
