#pragma once

#include <cstdint>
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
    // 平台窗口句柄 (X11 Window / Win32 HWND), 0 表示未创建; 测试与集成使用
    std::uint64_t icon_window() const;
    UiAction poll(const std::string& status, const std::string& detail,
                  bool paused, bool autostart);
    void destroy() noexcept;

private:
    Impl* impl_ = nullptr;
};

bool set_autostart(bool enabled, const std::string& executable,
                   const std::string& config_path, std::string& error);
// 安装可从桌面启动器打开的应用入口（~/.local/share/applications/ctrv.desktop）；
// Windows/macOS 为无操作。
bool install_desktop_entry(const std::string& executable,
                           const std::string& config_path, std::string& error);
bool is_autostart_enabled(const std::string& executable,
                          const std::string& config_path);

} // namespace ctrv
