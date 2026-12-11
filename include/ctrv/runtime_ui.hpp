#pragma once

#include <string>

namespace ctrv {

enum class UiAction { NoAction, TogglePause, ToggleAutostart, Quit };

class TrayIcon {
public:
    struct Impl;
    TrayIcon();
    ~TrayIcon();
    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool create(const std::string& status, std::string& error);
    UiAction poll(const std::string& status, bool paused, bool autostart);
    void destroy() noexcept;

private:
    Impl* impl_ = nullptr;
};

bool set_autostart(bool enabled, const std::string& executable,
                   const std::string& config_path, std::string& error);
bool is_autostart_enabled(const std::string& executable,
                          const std::string& config_path);

} // namespace ctrv
