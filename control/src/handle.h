// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <memory>

#include "client.h"
#include "vspk/control.h"

struct vspk_control {
    std::shared_ptr<vspk::Client> client;
};

namespace vspk {
// vspk_control_open with another way to the daemon.
vspk_result open_control(Client::Connect connect, const vspk_control_callbacks *callbacks,
                         vspk_control **out);
}  // namespace vspk
