#include "ctrv/runtime_ui.hpp"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace ctrv {
namespace {

constexpr int kIconSize = 22;
constexpr int kMenuWidth = 250;
constexpr int kMenuRow = 24;
constexpr int kMenuRows = 4;
constexpr unsigned long kBlue = 0x2878C8;
constexpr unsigned long kWhite = 0xFFFFFF;
constexpr unsigned long kDark = 0x20242A;

std::string desktop_escape(const std::string& value) {
    std::string result = "\"";
    for (char c : value) {
        if (c == '\\' || c == '"' || c == '`' || c == '$') result.push_back('\\');
        if (c == '%') result += "%%";
        else result.push_back(c);
    }
    result.push_back('"');
    return result;
}

std::string startup_file() {
    const char* config = std::getenv("XDG_CONFIG_HOME");
    if (config && *config) return std::string(config) + "/autostart/ctrv.desktop";
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/.config/autostart/ctrv.desktop";
}

void draw_icon(Display* display, Window window, GC gc, bool paused) {
    XSetForeground(display, gc, paused ? 0x888888 : kBlue);
    XFillArc(display, window, gc, 1, 1, kIconSize - 2, kIconSize - 2, 0, 360 * 64);
    XSetForeground(display, gc, kWhite);
    XDrawString(display, window, gc, 4, 15, "C", 1);
    XDrawString(display, window, gc, 12, 15, "V", 1);
}

} // namespace

struct TrayIcon::Impl {
    Display* display = nullptr;
    Window window = 0;
    Window menu = 0;
    Window tray_owner = 0;
    Atom tray_selection = None;
    Atom tray_opcode = None;
    Atom xembed_info = None;
    GC gc = 0;
    XFontSet font_set = nullptr;
    int screen = 0;
    int menu_x = 0;
    int menu_y = 0;
    bool menu_open = false;
    std::string status;
};

TrayIcon::TrayIcon() : impl_(new Impl) {}
TrayIcon::~TrayIcon() { destroy(); delete impl_; }

bool TrayIcon::create(const std::string& status, std::string& error) {
    if (impl_->display) return true;
    impl_->display = XOpenDisplay(nullptr);
    if (!impl_->display) {
        error = "Cannot open X11 display for tray icon";
        return false;
    }
    impl_->screen = DefaultScreen(impl_->display);
    impl_->window = XCreateSimpleWindow(impl_->display, RootWindow(impl_->display, impl_->screen),
                                        0, 0, kIconSize, kIconSize, 0, 0, 0);
    XSelectInput(impl_->display, impl_->window, ExposureMask | ButtonPressMask | StructureNotifyMask);
    impl_->gc = XCreateGC(impl_->display, impl_->window, 0, nullptr);
    char** missing = nullptr;
    int missing_count = 0;
    char* default_string = nullptr;
    impl_->font_set = XCreateFontSet(impl_->display, "-*-*-medium-r-normal--14-*-*-*-*-*-*-*",
        &missing, &missing_count, &default_string);
    if (missing) XFreeStringList(missing);
    impl_->tray_selection = XInternAtom(impl_->display,
        ("_NET_SYSTEM_TRAY_S" + std::to_string(impl_->screen)).c_str(), False);
    impl_->tray_opcode = XInternAtom(impl_->display, "_NET_SYSTEM_TRAY_OPCODE", False);
    impl_->xembed_info = XInternAtom(impl_->display, "_XEMBED_INFO", False);
    impl_->tray_owner = XGetSelectionOwner(impl_->display, impl_->tray_selection);
    if (impl_->tray_owner != None) {
        unsigned long info[] = {0, 1};
        XChangeProperty(impl_->display, impl_->window, impl_->xembed_info, impl_->xembed_info,
                        32, PropModeReplace, reinterpret_cast<unsigned char*>(info), 2);
        XEvent dock{};
        dock.xclient.type = ClientMessage;
        dock.xclient.window = impl_->tray_owner;
        dock.xclient.message_type = impl_->tray_opcode;
        dock.xclient.format = 32;
        dock.xclient.data.l[0] = CurrentTime;
        dock.xclient.data.l[1] = 0;
        dock.xclient.data.l[2] = static_cast<long>(impl_->window);
        XSendEvent(impl_->display, impl_->tray_owner, False, NoEventMask, &dock);
    } else {
        // A tray manager may start after the application. The icon remains available as a small window.
            XMapRaised(impl_->display, impl_->window);
    }
    impl_->status = status;
    XFlush(impl_->display);
    return true;
}

UiAction TrayIcon::poll(const std::string& status, bool paused, bool autostart) {
    if (!impl_->display) return UiAction::NoAction;
    impl_->status = status;
    UiAction action = UiAction::NoAction;
    while (XPending(impl_->display)) {
        XEvent event{};
        XNextEvent(impl_->display, &event);
        if (event.type == Expose && event.xexpose.window == impl_->window) {
            draw_icon(impl_->display, impl_->window, impl_->gc, paused);
        } else if (event.type == ButtonPress && event.xbutton.window == impl_->window) {
            if (event.xbutton.button == Button1) {
                action = UiAction::TogglePause;
            } else if (event.xbutton.button == Button3) {
                if (!impl_->menu) {
                    XSetWindowAttributes attributes{};
                    attributes.override_redirect = True;
                    impl_->menu = XCreateWindow(impl_->display,
                        RootWindow(impl_->display, impl_->screen), event.xbutton.x_root,
                        event.xbutton.y_root, kMenuWidth, kMenuRow * kMenuRows, 0,
                        CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect,
                        &attributes);
                    XSelectInput(impl_->display, impl_->menu,
                                 ExposureMask | ButtonPressMask | LeaveWindowMask);
                }
                impl_->menu_x = event.xbutton.x_root;
                impl_->menu_y = event.xbutton.y_root;
                const int popup_y = impl_->menu_y > kMenuRow * kMenuRows
                    ? impl_->menu_y - kMenuRow * kMenuRows : impl_->menu_y;
                XMoveResizeWindow(impl_->display, impl_->menu, impl_->menu_x,
                                  popup_y,
                                  kMenuWidth, kMenuRow * kMenuRows);
                XMapRaised(impl_->display, impl_->menu);
                XGrabPointer(impl_->display, impl_->menu, True, ButtonPressMask,
                             GrabModeAsync, GrabModeAsync, None, None, CurrentTime);
                XSetInputFocus(impl_->display, impl_->menu, RevertToPointerRoot, CurrentTime);
                impl_->menu_open = true;
            }
        } else if (event.type == Expose && impl_->menu_open && event.xexpose.window == impl_->menu) {
            XSetForeground(impl_->display, impl_->gc, kDark);
            XFillRectangle(impl_->display, impl_->menu, impl_->gc, 0, 0,
                           kMenuWidth, kMenuRow * kMenuRows);
            XSetForeground(impl_->display, impl_->gc, kWhite);
            std::array<std::string, kMenuRows> rows = {
                impl_->status,
                paused ? "恢复剪贴板同步" : "暂停剪贴板同步",
                autostart ? "关闭登录时启动" : "登录时启动",
                "退出 CTRV",
            };
            for (int i = 0; i < kMenuRows; ++i) {
                const auto& row = rows[static_cast<std::size_t>(i)];
                if (impl_->font_set) Xutf8DrawString(impl_->display, impl_->menu, impl_->font_set,
                    impl_->gc, 10, kMenuRow * (i + 1) - 7, row.c_str(), static_cast<int>(row.size()));
                else XDrawString(impl_->display, impl_->menu, impl_->gc, 10,
                    kMenuRow * (i + 1) - 7, row.c_str(), static_cast<int>(row.size()));
            }
        } else if (event.type == ButtonPress && impl_->menu_open && event.xbutton.window == impl_->menu) {
            const int row = event.xbutton.y / kMenuRow;
            if (event.xbutton.x >= 0 && event.xbutton.x < kMenuWidth && row == 1)
                action = UiAction::TogglePause;
            else if (event.xbutton.x >= 0 && event.xbutton.x < kMenuWidth && row == 2)
                action = UiAction::ToggleAutostart;
            else if (event.xbutton.x >= 0 && event.xbutton.x < kMenuWidth && row == 3)
                action = UiAction::Quit;
            XUngrabPointer(impl_->display, CurrentTime);
            XUnmapWindow(impl_->display, impl_->menu);
            impl_->menu_open = false;
        }
    }
    draw_icon(impl_->display, impl_->window, impl_->gc, paused);
    XFlush(impl_->display);
    return action;
}

void TrayIcon::destroy() noexcept {
    if (!impl_ || !impl_->display) return;
    if (impl_->menu) XDestroyWindow(impl_->display, impl_->menu);
    if (impl_->font_set) XFreeFontSet(impl_->display, impl_->font_set);
    if (impl_->gc) XFreeGC(impl_->display, impl_->gc);
    if (impl_->window) XDestroyWindow(impl_->display, impl_->window);
    XCloseDisplay(impl_->display);
    impl_->display = nullptr;
    impl_->window = 0;
}

bool set_autostart(bool enabled, const std::string& executable,
                   const std::string& config_path, std::string& error) {
    const auto file = std::filesystem::u8path(startup_file());
    std::error_code ec;
    if (!enabled) {
        std::filesystem::remove(file, ec);
        if (ec) { error = "Cannot remove autostart entry: " + ec.message(); return false; }
        return true;
    }
    std::filesystem::create_directories(file.parent_path(), ec);
    if (ec) { error = "Cannot create autostart directory: " + ec.message(); return false; }
    std::ofstream output(file, std::ios::trunc);
    if (!output) { error = "Cannot create autostart desktop entry"; return false; }
    output << "[Desktop Entry]\n"
           << "Type=Application\n"
           << "Name=CTRV\n"
           << "Comment=Serial clipboard bridge\n"
           << "Exec=" << desktop_escape(executable) << " --config " << desktop_escape(config_path) << "\n"
           << "Terminal=false\n"
           << "X-GNOME-Autostart-enabled=true\n";
    if (!output) { error = "Failed while writing autostart desktop entry"; return false; }
    return true;
}

bool is_autostart_enabled(const std::string&, const std::string&) {
    return std::filesystem::exists(std::filesystem::u8path(startup_file()));
}

} // namespace ctrv
