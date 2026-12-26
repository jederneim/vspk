// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "vspk/router.h"

// docs/SPEC.md 7
enum ExitCode {
    kExitOk = 0,
    kExitError = 1,
    kExitUsage = 2,
    kExitRefused = 3,
    kExitBusy = 4,
    kExitNoDevice = 5,
    kExitCheckFailed = 6
};

constexpr int exit_code(vspk_result result) {
    switch (result) {
    case VSPK_OK: return kExitOk;
    case VSPK_ERROR_REFUSED: return kExitRefused;
    case VSPK_ERROR_BUSY: return kExitBusy;
    case VSPK_ERROR_DEVICE_NOT_FOUND: return kExitNoDevice;
    default: return kExitError;
    }
}
