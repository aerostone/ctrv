#pragma once

#include "ctrv/serial_port.hpp"

#include <string>

namespace ctrv {

struct AppConfig {
    SerialSettings serial;
    std::string cache_dir;
    bool autostart = false;
    bool tray = true;
    // Linux 默认守护进程（脱离终端）；--foreground / --no-daemon 覆盖。
    bool daemon = true;
};

std::string default_config_path();
bool load_config(const std::string& path, AppConfig& config, bool& found, std::string& error);
bool save_config(const std::string& path, const AppConfig& config, std::string& error);

} // namespace ctrv
