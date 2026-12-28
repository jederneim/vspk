// SPDX-License-Identifier: BSL-1.0
#include "rendering.h"

#include <list>
#include <optional>
#include <utility>
#include <vector>

#include "convolver.h"
#include "downmix.h"
#include "hrtf.h"
#include "hrtf_store.h"
#include "ir_builder.h"

namespace vspk {
namespace {

// Rates whose responses are kept, in case the output returns to one.
constexpr std::size_t kKeptRates = 3;

}  // namespace

// `vspk render` is to sound like the daemon.
static_assert(RenderSettings().front_angle == VSPK_FRONT_ANGLE_DEFAULT &&
              RenderSettings().side_angle == VSPK_SIDE_ANGLE_DEFAULT &&
              RenderSettings().rear_angle == VSPK_REAR_ANGLE_DEFAULT);

RenderSettings render_settings(const Settings &settings) {
    RenderSettings s;
    s.room_amount = settings.room;
    s.front_angle = settings.front_angle;
    s.side_angle = settings.side_angle;
    s.rear_angle = settings.rear_angle;
    return s;
}

// What it renders with is decided for each rate anew.
class Rendering::ChosenProcessor {
public:
    // hrtfs: in the order of preference; none for the downmix. error: why there are not more of them.
    ChosenProcessor(std::vector<Hrtf> hrtfs, std::string error, const RenderSettings &settings,
                    RenderingUsed used)
        : hrtfs_(std::move(hrtfs)), error_(std::move(error)), settings_(settings),
          used_(std::move(used)),
          downmix_(static_cast<float>(settings.gain), settings.lead_ms / 1000) {}

    vspk_processor api() {
        vspk_processor p{};
        p.size = sizeof p;
        p.context = this;
        p.prepare = [](void *context, double rate, std::uint32_t max_frames) {
            static_cast<ChosenProcessor *>(context)->prepare(rate, max_frames);
        };
        p.latency_frames = [](void *context) {
            return static_cast<ChosenProcessor *>(context)->current().latency_frames();
        };
        p.process = process;
        return p;
    }

    // What to expect, until prepare() knows it for the rate.
    void announce() {
        tell(hrtfs_.empty() ? VSPK_RENDERING_DOWNMIX : VSPK_RENDERING_BINAURAL, error_);
    }

private:
    struct Built {
        double rate = 0;
        std::shared_ptr<const ImpulseResponses> responses;  // null: the downmix
        std::string error;
    };

    static void process(void *context, const float *in, float *out,
                        std::uint32_t frames) VSPK_REALTIME {
        static_cast<ChosenProcessor *>(context)->current().process(in, out, frames);
    }
    Processor &current() VSPK_REALTIME {
        if (convolver_) return *convolver_;
        return downmix_;
    }

    void prepare(double rate, std::uint32_t max_frames) {
        const Built &built = responses_for(rate);
        convolver_.reset();
        if (built.responses) convolver_ = std::make_unique<Convolver>(built.responses);
        current().prepare(rate, max_frames);
        tell(built.responses ? VSPK_RENDERING_BINAURAL : VSPK_RENDERING_DOWNMIX, built.error);
    }

    const Built &responses_for(double rate) {
        for (auto it = built_.begin(); it != built_.end(); ++it) {
            if (it->rate != rate) continue;
            built_.splice(built_.begin(), built_, it);
            return built_.front();
        }
        Built next;
        next.rate = rate;
        next.error = error_;
        bool failed = false;
        for (const Hrtf &hrtf : hrtfs_) {
            std::string why;
            auto responses = build_impulse_responses(hrtf, settings_, rate, &why);
            if (responses) {
                next.responses = std::make_shared<const ImpulseResponses>(std::move(*responses));
                if (failed) next.error += "; the default one is used instead";
                break;
            }
            failed = true;
            next.error = "the HRTF cannot be used at " + std::to_string(static_cast<long>(rate)) +
                         " Hz: " + why;
        }
        if (failed && !next.responses) next.error += "; the downmix is used instead";
        built_.push_front(std::move(next));
        if (built_.size() > kKeptRates) built_.pop_back();
        return built_.front();
    }

    void tell(vspk_rendering used, const std::string &error) {
        if (told_ && *told_ == std::pair(used, error)) return;
        told_ = {used, error};
        used_(used, error);
    }

    const std::vector<Hrtf> hrtfs_;
    const std::string error_;
    const RenderSettings settings_;
    const RenderingUsed used_;
    std::optional<std::pair<vspk_rendering, std::string>> told_;
    std::list<Built> built_;  // the last used first
    std::unique_ptr<Convolver> convolver_;
    Downmix downmix_;
};

Rendering::Rendering(std::string shipped, std::string imported)
    : shipped_(std::move(shipped)), imported_(std::move(imported)) {}

Rendering::~Rendering() = default;

void Rendering::apply(vspk_router *router, const Settings &settings, RenderingUsed used) {
    std::vector<Hrtf> hrtfs;
    std::string error, why;
    if (settings.rendering == VSPK_RENDERING_BINAURAL) {
        if (!settings.hrtf.empty()) {
            if (auto chosen = read_hrtf_file(HrtfStore(imported_).path(settings.hrtf), &why))
                hrtfs.push_back(std::move(*chosen));
            else
                error = "the HRTF " + settings.hrtf + " cannot be used: " + why;
        }
        // Also behind a chosen one, which may fail at some rate.
        if (auto shipped = read_hrtf_file(HrtfStore(shipped_).path(kShippedHrtf), &why)) {
            hrtfs.push_back(std::move(*shipped));
            if (!error.empty()) error += "; the default one is used instead";
        } else if (hrtfs.empty()) {
            error += (error.empty() ? "" : "; ") + ("the default HRTF cannot be used: " + why) +
                     "; the downmix is used instead";
        }
    }
    auto next = std::make_unique<ChosenProcessor>(std::move(hrtfs), error, render_settings(settings),
                                                  std::move(used));
    next->announce();
    const vspk_processor api = next->api();
    // It fails only without memory; then the router keeps what it has.
    if (vspk_router_set_processor(router, &api) == VSPK_OK) processor_ = std::move(next);
}

}  // namespace vspk
