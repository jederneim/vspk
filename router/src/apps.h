// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace vspk {

// Which apps run in the user's session. None of its functions waits for the system. apps.mm
// implements it; the tests have their own.
class AppSystem {
public:
    virtual ~AppSystem() = default;

    // Calls `changed` with the bundle identifiers of all running apps, soon after this call and
    // again when an app has started or ended. Later calls never bring an older list. It comes on any
    // thread. An empty function ends this: when the call returns, it does not run any more.
    virtual void watch(std::function<void(std::vector<std::string>)> changed) = 0;
};

// After the first list, changes are only noticed while the process's main run loop runs.
std::unique_ptr<AppSystem> make_app_system();

}  // namespace vspk
