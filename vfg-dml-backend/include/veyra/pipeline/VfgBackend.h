// Minimal standalone compatibility header matching Veyra's VfgBackend::runtimeDirectory.
#pragma once

#include <string>

namespace veyra::pipeline {

class VfgBackend {
public:
    static std::wstring runtimeDirectory(const std::wstring& runtimeRoot);
};

} // namespace veyra::pipeline
