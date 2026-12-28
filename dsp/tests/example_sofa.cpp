// SPDX-License-Identifier: BSL-1.0
//
// Writes a small valid SOFA file to standard output, for tests/daemon-checks.sh.

#include <cstdio>

#include "sofa_writer.h"

int main() {
    const std::string file = example_sofa().bytes();
    return std::fwrite(file.data(), file.size(), 1, stdout) == 1 && std::fflush(stdout) == 0 ? 0 : 1;
}
