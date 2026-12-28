// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <optional>
#include <string>

#include "hrtf.h"

namespace vspk {

inline constexpr unsigned kImportSeconds = 10;

// Has a SOFA file read by a process of its own, `program import-hrtf`, which may crash or hang on
// it, and checks what it returns. sofa_file: open for reading; stays open. Blocks for up to `seconds`.
std::optional<Hrtf> import_hrtf(const std::string &program, int sofa_file, std::string *error,
                                double seconds = kImportSeconds,
                                Hrtf::Kind kind = Hrtf::Kind::kFreeField);

}  // namespace vspk
