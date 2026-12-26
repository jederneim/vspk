// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstddef>
#include <cstdint>

#include "vspk/client.h"
#include "vspk/router.h"

namespace vspk {

// Looks at the shared memory through a read-only mapping.
class Monitor {
public:
    // Takes over the attachment.
    explicit Monitor(const vspk_attachment &attachment);
    ~Monitor() { vspk_client_detach(&attachment_); }
    Monitor(const Monitor &) = delete;
    Monitor &operator=(const Monitor &) = delete;

    // False if the broker has gone.
    bool status(vspk_system_status *out);
    bool read(float *audio, std::size_t max_frames, std::size_t *frames, std::uint32_t *rate,
              std::uint64_t *lost);

private:
    bool broker_lives();

    vspk_attachment attachment_;
    bool gone_ = false;
    std::uint64_t position_ = 0;  // of the next frame to read
    std::uint32_t rate_ = 0;      // of the frames before it
};

}  // namespace vspk
