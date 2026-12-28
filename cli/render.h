// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <string>
#include <vector>

// Renders a file as the router would, without audio or a broker. A development command
// (docs/SPEC.md 7.1). Returns the exit code.
int render(const std::vector<std::string> &arguments);
