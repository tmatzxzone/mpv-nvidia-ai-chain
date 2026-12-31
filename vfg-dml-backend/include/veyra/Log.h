// Minimal standalone compatibility header for VfgAmdDmlBackend.
#pragma once

#include <string>

namespace veyra::log {

void trace(const char* component, const std::string& message);
void info(const char* component, const std::string& message);
void warn(const char* component, const std::string& message);
void error(const char* component, const std::string& message);
bool verboseFrameLogs();

} // namespace veyra::log
