// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "apps.h"
#include "audio_system.h"
#include "power.h"
#include "router.h"
#include "vspk/router.h"

struct vspk_router {
    vspk::Router router;
};

namespace vspk {

// What the C API does with the real systems and the installed broker, and the tests of the daemon with
// others.
struct RouterSystems {
    std::unique_ptr<AudioSystem> audio;
    std::unique_ptr<PowerSystem> power;
    std::unique_ptr<AppSystem> apps;
};
// `systems` gets the buffer and the margin of the configuration.
vspk_result create_router(const vspk_router_config *config, const std::string &service,
                          const std::function<RouterSystems(const BufferChoice &, std::uint32_t)> &systems,
                          vspk_router **out);
vspk_result unconfigure(const std::string &service);

}  // namespace vspk
