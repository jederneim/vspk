// SPDX-License-Identifier: BSL-1.0
//
// Reading SOFA files. The format is complex and the files come from anywhere, so this may run only
// in the process `vspk import-hrtf` (docs/SPEC.md 5.9). Everybody else uses import_process.h.
#pragma once

#include <cstddef>
#include <optional>
#include <string>

#include "hrtf.h"

namespace vspk {

inline constexpr std::size_t kSofaMaxBytes = std::size_t{256} << 20;

// kind: what the file has to contain. Free field: the convention SimpleFreeFieldHRIR. Room:
// SingleRoomSRIR or MultiSpeakerBRIR with two receivers, from different directions.
std::optional<Hrtf> read_sofa(const char *data, std::size_t size, Hrtf::Kind kind,
                              std::string *error);

// From now on this process can only compute and use the files that are open already. The profile is
// spelled out because macOS 27 kills a process that asks for one of the system's by name.
bool enter_sandbox();

// The whole process: gives up all rights but the use of open files, reads a SOFA file from
// standard input and writes the internal format to standard output. Returns the exit code.
int import_hrtf_main(Hrtf::Kind kind);

}  // namespace vspk
