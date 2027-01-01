// Minimal standalone implementation of Log, RuntimePaths, and
// VfgBackend::runtimeDirectory for vfg_dml_backend.dll.
#include "veyra/Log.h"
#include "veyra/RuntimePaths.h"
#include "veyra/pipeline/VfgBackend.h"

#include <windows.h>

#include <array>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>

namespace {

namespace fs = std::filesystem;

std::mutex g_logMutex;

fs::path getEnvDir(const wchar_t* name) {
    std::array<wchar_t, 32768> buf{};
    DWORD n = GetEnvironmentVariableW(name, buf.data(), static_cast<DWORD>(buf.size()));
    if (!n || n >= buf.size()) return {};
    return fs::path(buf.data()).lexically_normal();
}

fs::path getModuleDir() {
    std::array<wchar_t, 32768> buf{};
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (!n || n >= buf.size()) return fs::current_path();
    return fs::path(buf.data()).parent_path().lexically_normal();
}

void printLog(const char* level, const char* component, const std::string& message) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    std::fprintf(stderr, "[vfg-dml] [%s] [%s] %s\n", level, component ? component : "", message.c_str());
    std::fflush(stderr);
}

bool hasFile(const fs::path& p) {
    std::error_code ec;
    return !p.empty() && fs::is_regular_file(p, ec);
}

} // namespace

namespace veyra::log {

void trace(const char* component, const std::string& message) {
    if (verboseFrameLogs()) printLog("TRACE", component, message);
}

void info(const char* component, const std::string& message) {
    printLog("INFO", component, message);
}

void warn(const char* component, const std::string& message) {
    printLog("WARN", component, message);
}

void error(const char* component, const std::string& message) {
    printLog("ERROR", component, message);
}

bool verboseFrameLogs() {
    static const bool enabled = (GetEnvironmentVariableW(L"VFG_DML_VERBOSE", nullptr, 0) > 0);
    return enabled;
}

} // namespace veyra::log

namespace veyra::runtime {

std::filesystem::path applicationRoot() {
    if (auto overrideRoot = getEnvDir(L"VFG_DML_ROOT"); !overrideRoot.empty())
        return overrideRoot;
    return getModuleDir();
}

std::filesystem::path shaderDirectory() {
    if (auto envDir = getEnvDir(L"VFG_DML_SHADERS_DIR"); !envDir.empty())
        return envDir;
    const fs::path app = applicationRoot();
    for (const fs::path& candidate : {
             app / L"vfg-dml" / L"shaders",
             app / L"shaders" / L"vfg-dml",
             app / L"shaders",
         }) {
        if (hasFile(candidate / L"VfgAmdPreprocess.dxil"))
            return candidate;
    }
    return app / L"shaders";
}

std::filesystem::path localRuntimeDirectory() {
    if (auto envDir = getEnvDir(L"VFG_DML_DIR"); !envDir.empty())
        return envDir;
    const fs::path app = applicationRoot();
    if (hasFile(app / L"vfg-dml" / L"DirectML.dll"))
        return app / L"vfg-dml";
    return app / L"runtime";
}

std::filesystem::path localDataDirectory() {
    return applicationRoot();
}

std::filesystem::path userDataDirectory() {
    if (auto localApp = getEnvDir(L"LOCALAPPDATA"); !localApp.empty())
        return localApp / L"mpv-ai";
    return applicationRoot();
}

std::filesystem::path logsDirectory() {
    return userDataDirectory() / L"logs";
}

std::string pathUtf8(const std::filesystem::path& path) {
    const std::wstring w = path.wstring();
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

} // namespace veyra::runtime

namespace veyra::pipeline {

std::wstring VfgBackend::runtimeDirectory(const std::wstring& runtimeRoot) {
    if (auto envVfx = getEnvDir(L"NV_VIDEO_EFFECTS_PATH"); !envVfx.empty()) {
        if (hasFile(envVfx / L"nvVFXVideoFrameGeneration.dll"))
            return envVfx.wstring();
    }
    const fs::path root = runtimeRoot.empty() ? runtime::applicationRoot() : fs::path(runtimeRoot);
    for (const fs::path& candidate : {
             root / L"vsr-player",
             root / L"vfg-dml",
             root / L"nvidia-vfg",
             root,
         }) {
        if (hasFile(candidate / L"nvVFXVideoFrameGeneration.dll"))
            return candidate.wstring();
    }
    return (root / L"vsr-player").wstring();
}

} // namespace veyra::pipeline
