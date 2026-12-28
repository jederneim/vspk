// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "options.h"

// Development commands (docs/SPEC.md 7.1): not in a release.
int run_router(const RunOptions &options);
int dump(double seconds, const std::string &path);
