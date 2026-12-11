#include "ctrv/debug_log.hpp"

#include <chrono>
#include <cstdint>
#include <ctime>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <sstream>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ctrv {
namespace {

constexpr std::uintmax_t kMaxLogBytes = 1024 * 1024;

std::string timestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &time);
#else
    localtime_r(&time, &local);
#endif
    std::ostringstream output;
    output << std::put_time(&local, "%Y-%m-%d %H:%M:%S");
    return output.str();
}

} // namespace

std::string default_log_path() {
#ifdef _WIN32
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (length == 0) return ".\\CTRV\\logs\\ctrv.log";
    std::wstring base(length, L'\0');
    length = GetEnvironmentVariableW(L"LOCALAPPDATA", base.data(), length);
    if (length == 0) return ".\\CTRV\\logs\\ctrv.log";
    base.resize(length);
    return (std::filesystem::path(base) / L"CTRV" / L"logs" / L"ctrv.log").u8string();
#else
    const char* state = std::getenv("XDG_STATE_HOME");
    if (state && *state) return std::string(state) + "/ctrv/ctrv.log";
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/.local/state/ctrv/ctrv.log";
#endif
}

bool DebugLog::open(const std::string& path, std::string& error) {
    path_ = path.empty() ? default_log_path() : path;
    const auto file = std::filesystem::u8path(path_);
    std::error_code ec;
    if (!file.parent_path().empty()) std::filesystem::create_directories(file.parent_path(), ec);
    if (ec) {
        error = "Cannot create log directory: " + ec.message();
        return false;
    }
    if (!rotate(error)) return false;
    stream_.open(file, std::ios::out | std::ios::app);
    if (!stream_) {
        error = "Cannot open log file: " + path_;
        return false;
    }
    write("INFO", "debug logging started");
    return true;
}

bool DebugLog::rotate(std::string& error) {
    const auto file = std::filesystem::u8path(path_);
    std::error_code ec;
    if (!std::filesystem::exists(file, ec) || ec) return true;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec || size < kMaxLogBytes) return true;
    auto previous = file;
    previous += ".1";
    std::filesystem::remove(previous, ec);
    ec.clear();
    std::filesystem::rename(file, previous, ec);
    if (ec) {
        error = "Cannot rotate log file: " + ec.message();
        return false;
    }
    return true;
}

void DebugLog::write(const std::string& level, const std::string& message) {
    if (!stream_) return;
    stream_ << timestamp() << " [" << level << "] " << message << '\n';
    stream_.flush();
}

} // namespace ctrv
