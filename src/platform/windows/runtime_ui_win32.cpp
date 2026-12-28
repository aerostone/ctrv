#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include "ctrv/runtime_ui.hpp"

#include <filesystem>
#include <string>

#ifndef CTRV_VERSION
#define CTRV_VERSION "0.0.0"
#endif

namespace ctrv {
namespace {

#define CTRV_WNDPROC_MEMBER lpfn ## WndProc

constexpr UINT kTrayMessage = WM_APP + 17;
constexpr UINT kTrayCallback = WM_APP + 18;
constexpr UINT_PTR kPauseCommand = 41001;
constexpr UINT_PTR kAutostartCommand = 41002;
constexpr UINT_PTR kQuitCommand = 41003;
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"CTRV";
constexpr wchar_t kVersion[] = L"CTRV v" CTRV_VERSION;

std::wstring utf8_to_wide(const std::string& value) {
    if (value.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), result.data(), length);
    return result;
}

std::wstring quote_arg(const std::wstring& value) {
    std::wstring result = L"\"";
    for (wchar_t c : value) {
        if (c == L'"') result.push_back(L'\\');
        result.push_back(c);
    }
    result.push_back(L'"');
    return result;
}

std::wstring startup_command(const std::wstring& executable, const std::wstring& config) {
    return quote_arg(executable) + L" --config " + quote_arg(config);
}

} // namespace

struct TrayIcon::Impl {
    HWND window = nullptr;
    NOTIFYICONDATAW icon{};
    bool added = false;
    bool paused = false;
    bool autostart = false;
    UiAction pending = UiAction::NoAction;
    std::wstring status;
    std::wstring detail;
    std::wstring class_name = L"CTRVTrayWindow";
};

namespace {
LRESULT CALLBACK tray_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* self = reinterpret_cast<TrayIcon::Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        self = static_cast<TrayIcon::Impl*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    if (message == kTrayCallback) {
        const UINT callback = LOWORD(lparam) ? LOWORD(lparam) : static_cast<UINT>(lparam);
        if (callback == WM_LBUTTONUP) {
            self->pending = UiAction::TogglePause;
            return 0;
        }
        if (callback == WM_RBUTTONUP || callback == WM_CONTEXTMENU) {
            SetForegroundWindow(window);
            HMENU menu = CreatePopupMenu();
            const std::wstring state = L"连接状态: " + self->status;
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, state.c_str());
            if (!self->detail.empty()) {
                AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, self->detail.c_str());
            }
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, kPauseCommand,
                        self->paused ? L"恢复剪贴板同步" : L"暂停剪贴板同步");
            AppendMenuW(menu, MF_STRING | (self->autostart ? MF_CHECKED : 0),
                        kAutostartCommand, L"登录时启动");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, kQuitCommand, L"退出 CTRV");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, kVersion);
            POINT point{};
            GetCursorPos(&point);
            const UINT selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY |
                TPM_RIGHTBUTTON, point.x, point.y, 0, window, nullptr);
            DestroyMenu(menu);
            if (selected == kPauseCommand) self->pending = UiAction::TogglePause;
            else if (selected == kAutostartCommand) self->pending = UiAction::ToggleAutostart;
            else if (selected == kQuitCommand) self->pending = UiAction::Quit;
            PostMessageW(window, WM_NULL, 0, 0);
            return 0;
        }
    } else if (message == WM_COMMAND) {
        if (LOWORD(wparam) == kPauseCommand) self->pending = UiAction::TogglePause;
        if (LOWORD(wparam) == kAutostartCommand) self->pending = UiAction::ToggleAutostart;
        if (LOWORD(wparam) == kQuitCommand) self->pending = UiAction::Quit;
        return 0;
    } else if (message == kTrayMessage && wparam == 1 && lparam == NIN_BALLOONUSERCLICK) {
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
} // namespace

TrayIcon::TrayIcon() : impl_(new Impl) {}
TrayIcon::~TrayIcon() { destroy(); delete impl_; }

std::uint64_t TrayIcon::icon_window() const {
    return reinterpret_cast<std::uint64_t>(impl_->window);
}

bool TrayIcon::create(const std::string& status, std::string& error) {
    if (impl_->window) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.CTRV_WNDPROC_MEMBER = tray_window_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = impl_->class_name.c_str();
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = "Cannot register tray window class";
        return false;
    }
    impl_->window = CreateWindowExW(0, impl_->class_name.c_str(), L"CTRV", 0,
        0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, impl_);
    if (!impl_->window) { error = "Cannot create tray window"; return false; }
    impl_->status = utf8_to_wide(status);
    impl_->icon.cbSize = sizeof(impl_->icon);
    impl_->icon.hWnd = impl_->window;
    impl_->icon.uID = 1;
    impl_->icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    impl_->icon.uCallbackMessage = kTrayCallback;
    HMODULE module = GetModuleHandleW(nullptr);
    HICON embedded = LoadIconW(module, MAKEINTRESOURCEW(1));
    impl_->icon.hIcon = embedded ? embedded : LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    const std::wstring tip = std::wstring(kVersion) + L": " + impl_->status;
    wcsncpy_s(impl_->icon.szTip, _countof(impl_->icon.szTip), tip.c_str(), _TRUNCATE);
    impl_->added = Shell_NotifyIconW(NIM_ADD, &impl_->icon) != FALSE;
    if (!impl_->added) {
        error = "Windows could not add the notification area icon";
        DestroyWindow(impl_->window);
        impl_->window = nullptr;
        return false;
    }
    impl_->icon.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &impl_->icon);
    return true;
}

UiAction TrayIcon::poll(const std::string& status, const std::string& detail,
                        bool paused, bool autostart) {
    if (!impl_->window) return UiAction::NoAction;
    impl_->status = utf8_to_wide(status);
    impl_->detail = utf8_to_wide(detail);
    impl_->paused = paused;
    impl_->autostart = autostart;
    impl_->icon.szTip[0] = L'\0';
    const std::wstring tip = std::wstring(kVersion) + L": " + impl_->status +
        (paused ? L" (暂停)" : L"");
    wcsncpy_s(impl_->icon.szTip, _countof(impl_->icon.szTip), tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &impl_->icon);
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    const auto result = impl_->pending;
    impl_->pending = UiAction::NoAction;
    return result;
}

void TrayIcon::destroy() noexcept {
    if (!impl_) return;
    if (impl_->added) Shell_NotifyIconW(NIM_DELETE, &impl_->icon);
    impl_->added = false;
    if (impl_->window) DestroyWindow(impl_->window);
    impl_->window = nullptr;
    UnregisterClassW(impl_->class_name.c_str(), GetModuleHandleW(nullptr));
}

bool set_autostart(bool enabled, const std::string& executable,
                   const std::string& config_path, std::string& error) {
    HKEY key = nullptr;
    const LONG opened = RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &key);
    if (!enabled) {
        if (opened == ERROR_FILE_NOT_FOUND) return true;
        if (opened != ERROR_SUCCESS) { error = "Cannot open Windows login startup registry key"; return false; }
        const LONG deleted = RegDeleteValueW(key, kRunValue);
        RegCloseKey(key);
        if (deleted != ERROR_SUCCESS && deleted != ERROR_FILE_NOT_FOUND) {
            error = "Cannot remove Windows login startup entry";
            return false;
        }
        return true;
    }
    if (opened != ERROR_SUCCESS) { error = "Cannot open Windows login startup registry key"; return false; }
    const auto command = startup_command(utf8_to_wide(executable), utf8_to_wide(config_path));
    const DWORD bytes = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
    const LONG saved = RegSetValueExW(key, kRunValue, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(command.c_str()), bytes);
    RegCloseKey(key);
    if (saved != ERROR_SUCCESS) { error = "Cannot save Windows login startup entry"; return false; }
    return true;
}

bool install_desktop_entry(const std::string&, const std::string&, std::string&) { return true; }

bool is_autostart_enabled(const std::string&, const std::string&) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return false;
    const LONG result = RegQueryValueExW(key, kRunValue, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

} // namespace ctrv
