// Minimal standalone compatibility header for VfgAmdDmlBackend.
#pragma once

#include <cstdint>

namespace veyra::engine {

inline uint32_t validVfgHighFlowResolution(uint32_t res) {
    switch (res) {
    case 384u:
    case 416u:
    case 448u:
    case 480u:
    case 540u:
        return res;
    default:
        return 540u;
    }
}

inline uint32_t validVfgMediumFlowResolution(uint32_t res) {
    switch (res) {
    case 540u:
    case 720u:
    case 864u:
    case 1080u:
        return res;
    default:
        return 540u;
    }
}

} // namespace veyra::engine

