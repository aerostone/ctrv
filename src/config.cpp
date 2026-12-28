#include "ctrv/config.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ctrv {
namespace {

std::string trim(std::string value) {
    auto not_space = [](unsigned char c) { return !std::isspace(c); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(), value.end());
    return value;
}

bool parse_bool(const std::string& value, bool& result) {
    if (value == "true" || value == "yes" || value == "1") { result = true; return true; }
    if (value == "false" || value == "no" || value == "0") { result = false; return true; }
    return false;
}

bool parse_unsigned(const std::string& value, unsigned int& result) {
    try {
        std::size_t used = 0;
        const auto number = std::stoul(value, &used);
        if (used != value.size() || number > std::numeric_limits<unsigned int>::max()) return false;
        result = static_cast<unsigned int>(number);
        return true;
    } catch (...) { return false; }
}

bool unquote(const std::string& value, std::string& result) {
    if (value.empty() || value.front() != '"') { result = value; return true; }
    if (value.size() < 2 || value.back() != '"') return false;
    result.clear();
    for (std::size_t i = 1; i + 1 < value.size(); ++i) {
        if (value[i] != '\\') { result.push_back(value[i]); continue; }
        if (++i + 1 > value.size()) return false;
        switch (value[i]) {
            case '\\': result.push_back('\\'); break;
            case '"': result.push_back('"'); break;
            case 'n': result.push_back('\n'); break;
            default: return false;
        }
    }
    return true;
}

std::string quote(const std::string& value) {
    std::string result = "\"";
    for (char c : value) {
        if (c == '\\' || c == '"') result.push_back('\\');
        if (c == '\n') result += "\\n";
        else result.push_back(c);
    }
    result.push_back('"');
    return result;
}

} // namespace

std::string default_config_path() {
#ifdef _WIN32
    DWORD size = GetEnvironmentVariableW(L"APPDATA", nullptr, 0);
    if (size == 0) return "ctrv.conf";
    std::wstring value(size, L'\0');
    size = GetEnvironmentVariableW(L"APPDATA", value.data(), size);
    value.resize(size);
    return (std::filesystem::path(value) / L"CTRV" / L"ctrv.conf").u8string();
#else
    const char* base = std::getenv("XDG_CONFIG_HOME");
    if (base && *base) return std::string(base) + "/ctrv/ctrv.conf";
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/.config/ctrv/ctrv.conf";
#endif
}

bool load_config(const std::string& path, AppConfig& config, bool& found, std::string& error) {
    found = false;
    std::ifstream input(std::filesystem::u8path(path));
    if (!input) {
        if (std::filesystem::exists(std::filesystem::u8path(path))) {
            error = "Cannot read config file: " + path;
            return false;
        }
        return true;
    }
    found = true;
    std::map<std::string, std::string> values;
    std::string line;
    unsigned int line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const auto separator = line.find('=');
        if (separator == std::string::npos) {
            error = "Invalid config line " + std::to_string(line_number);
            return false;
        }
        auto key = trim(line.substr(0, separator));
        auto raw_value = trim(line.substr(separator + 1));
        std::string value;
        if (key.empty()) {
            error = "Empty config key on line " + std::to_string(line_number);
            return false;
        }
        if (!unquote(raw_value, value)) {
            error = "Invalid quoted value on line " + std::to_string(line_number);
            return false;
        }
        values[key] = value;
    }
    if (!input.eof()) {
        error = "Error reading config file: " + path;
        return false;
    }

    for (const auto& entry : values) {
        const auto& key = entry.first;
        const auto& value = entry.second;
        if (key == "port") config.serial.device = value;
        else if (key == "baud") {
            if (!parse_unsigned(value, config.serial.baud_rate)) {
                error = "Invalid baud value in config";
                return false;
            }
        } else if (key == "flow") {
            if (value == "none") config.serial.flow_control = FlowControl::None;
            else if (value == "hardware") config.serial.flow_control = FlowControl::Hardware;
            else { error = "Config flow must be none or hardware"; return false; }
        } else if (key == "cache_dir") config.cache_dir = value;
        else if (key == "autostart") {
            if (!parse_bool(value, config.autostart)) { error = "Invalid autostart boolean"; return false; }
        } else if (key == "tray") {
            if (!parse_bool(value, config.tray)) { error = "Invalid tray boolean"; return false; }
        } else if (key == "daemon") {
            if (!parse_bool(value, config.daemon)) { error = "Invalid daemon boolean"; return false; }
        } else {
            error = "Unknown config key: " + key;
            return false;
        }
    }
    return true;
}

bool save_config(const std::string& path, const AppConfig& config, std::string& error) {
    const auto file = std::filesystem::u8path(path);
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    if (ec && !file.parent_path().empty()) {
        error = "Cannot create config directory: " + ec.message();
        return false;
    }
    auto temporary = file;
    temporary += std::filesystem::path(".tmp");
    {
        std::ofstream output(temporary, std::ios::trunc);
        if (!output) { error = "Cannot write config file: " + path; return false; }
        output << "# CTRV configuration\n"
               << "port = " << quote(config.serial.device) << "\n"
               << "baud = " << config.serial.baud_rate << "\n"
               << "flow = " << (config.serial.flow_control == FlowControl::Hardware ? "hardware" : "none") << "\n"
               << "cache_dir = " << quote(config.cache_dir) << "\n"
               << "autostart = " << (config.autostart ? "true" : "false") << "\n"
               << "tray = " << (config.tray ? "true" : "false") << "\n"
               << "daemon = " << (config.daemon ? "true" : "false") << "\n";
        output.flush();
        if (!output) { error = "Failed while writing config file: " + path; return false; }
    }
#ifdef _WIN32
    if (!MoveFileExW(temporary.c_str(), file.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "Cannot replace config file (Windows error " +
                std::to_string(GetLastError()) + ")";
        return false;
    }
#else
    std::filesystem::rename(temporary, file, ec);
    if (ec) {
        error = "Cannot replace config file: " + ec.message();
        return false;
    }
#endif
#ifndef _WIN32
    std::filesystem::permissions(file,
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        std::filesystem::perm_options::replace, ec);
#endif
    return true;
}

} // namespace ctrv
