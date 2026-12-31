// Minimal standalone compatibility header matching Veyra's FrameBatch::Capacity.
#pragma once

#include <cstdint>

namespace veyra::pipeline {

struct FrameBatch {
    static constexpr uint32_t Capacity = 8;
};

} // namespace veyra::pipeline
