// Minimal standalone compatibility header for VfgAmdDmlBackend.
#pragma once

#include <filesystem>
#include <string>

namespace veyra::runtime {

std::filesystem::path applicationRoot();
std::filesystem::path shaderDirectory();
std::filesystem::path localRuntimeDirectory();
std::filesystem::path localDataDirectory();
std::filesystem::path userDataDirectory();
std::filesystem::path logsDirectory();
std::string pathUtf8(const std::filesystem::path& path);

} // namespace veyra::runtime
