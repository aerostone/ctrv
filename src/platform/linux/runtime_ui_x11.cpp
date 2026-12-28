#include "ctrv/runtime_ui.hpp"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <algorithm>
#include <array>
#include <cstdarg>
#include <chrono>
#include <cstdio>
#include <thread>
#include <cerrno>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <signal.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#ifndef CTRV_VERSION
#define CTRV_VERSION "0.0.0"
#endif

namespace ctrv {
namespace {

constexpr int kIconSize = 22;
constexpr int kWidgetWidth = 210;
constexpr int kWidgetHeight = 44;
constexpr int kMenuWidth = 280;
constexpr int kMenuRow = 26;
constexpr int kSeparator = 9;
constexpr int kPaddingX = 12;
constexpr unsigned long kBlue = 0x2878C8;
constexpr unsigned long kWhite = 0xFFFFFF;
constexpr unsigned long kDark = 0x2B2F36;

// CJK 优先字体列表 (fontconfig 名字法: 逗号分隔候选族, 冒号后是字号;
// Xft 单字体无回退, 所以把 CJK 族排前面, 选中哪个就全部用它渲染)。
constexpr const char* kXftFontName = "Noto Sans CJK SC, Noto Sans CJK, "
                                     "WenQuanYi Micro Hei, WenQuanYi Zen Hei, "
                                     "Source Han Sans SC, Sans:11";

// ---------------------------------------------------------------------------
// Xft 动态加载: 系统上 libXft 运行时库普遍存在, 但开发头文件未必安装。
// 直接用 dlopen/dlsym 按 ABI 解析符号, 让菜单文字走 fontconfig (支持中文)。
// ---------------------------------------------------------------------------
struct XftSymbols {
    void* handle = nullptr;
    void* render_handle = nullptr;  // libXrender: 必须在 Xft 之前显式初始化 RENDER 屏幕信息
    // 同一符号的两种 ABI 解读。标准 libXft 2.3.x: FontOpenName=(dpy,name) 2 参,
    // DrawString32=(draw,fg,x,y,chars,n) 6 参 (font 存在 XftDraw 内)。
    // 统信 UOS 的 libXft 导出非标准 ABI (实测 2.3.2 命名但签名不同):
    // FontOpenName=(dpy,screen,name) 3 参, DrawString32=(draw,fg,font,x,y,chars,n,extra) 8 参。
    // 哪个成立由子进程探测决定, 两种签名都解析到同一符号地址。
    void* (*font_open_std)(void*, const char*) = nullptr;      // 2 参
    void* (*font_open_uos)(void*, int, const char*) = nullptr;  // 3 参
    void (*font_close)(void*, void*) = nullptr;
    void* (*draw_create)(void*, unsigned long, void*, unsigned long) = nullptr;
    void (*draw_destroy)(void*) = nullptr;
    int (*color_alloc_name)(void*, void*, unsigned long, const char*, void*) = nullptr;
    void (*color_free)(void*, void*, unsigned long, void*) = nullptr;
    void (*draw_string_std)(void*, const void*, int, int, const unsigned int*, int) = nullptr;
    void (*draw_string_uos)(void*, const void*, const void*, int, int,
                             const unsigned int*, int, void*) = nullptr;
    int (*render_query_ext)(void*, int*, int*, int*) = nullptr;  // XRenderQueryExtension
    bool ready = false;

    void load() {
        handle = dlopen("libXft.so.2", RTLD_NOW | RTLD_GLOBAL);
        if (!handle) return;
        auto resolve = [](void* h, const char* name) { return dlsym(h, name); };
        font_open_std = reinterpret_cast<decltype(font_open_std)>(resolve(handle, "XftFontOpenName"));
        font_open_uos = reinterpret_cast<decltype(font_open_uos)>(resolve(handle, "XftFontOpenName"));
        font_close = reinterpret_cast<decltype(font_close)>(resolve(handle, "XftFontClose"));
        draw_create = reinterpret_cast<decltype(draw_create)>(resolve(handle, "XftDrawCreate"));
        draw_destroy = reinterpret_cast<decltype(draw_destroy)>(resolve(handle, "XftDrawDestroy"));
        color_alloc_name = reinterpret_cast<decltype(color_alloc_name)>(resolve(handle, "XftColorAllocName"));
        color_free = reinterpret_cast<decltype(color_free)>(resolve(handle, "XftColorFree"));
        draw_string_std = reinterpret_cast<decltype(draw_string_std)>(resolve(handle, "XftDrawString32"));
        draw_string_uos = reinterpret_cast<decltype(draw_string_uos)>(resolve(handle, "XftDrawString32"));
        render_handle = dlopen("libXrender.so.1", RTLD_NOW | RTLD_GLOBAL);
        if (render_handle)
            render_query_ext = reinterpret_cast<decltype(render_query_ext)>(
                dlsym(render_handle, "XRenderQueryExtension"));
        ready = font_open_std && font_open_uos && font_close && draw_create && draw_destroy &&
                color_alloc_name && color_free && draw_string_std && draw_string_uos;
    }
    void unload() {
        if (handle) dlclose(handle);
        handle = nullptr;
        if (render_handle) dlclose(render_handle);
        render_handle = nullptr;
        ready = false;
    }
};

// ---------------------------------------------------------------------------
// Xft 可用性 + ABI 探测: 在 fork 出的子进程里跑完整 Xft 初始化 + 试绘。
// 原因有二:
//   1) 个别 X 服务 (无 RENDER / 扩展状态异常) 上 Xft 初始化会段错误,
//      主进程绝不能因此死掉;
//   2) 不同发行版的 libXft 导出 ABI 不同 (标准 2.3.x vs 统信 UOS 的非标准
//      签名), 用错签名必然崩 —— 在子进程里两种签名各试一次, 哪个能真正
//      画出像素 (XGetImage 数非黑点) 就用哪个; 子进程崩了不影响主进程。
// 返回值: 0=不可用 (回落 core font), 1=标准 ABI, 2=UOS ABI。
// 子进程用独立 X 连接, alarm() 兜底防挂起。
// ---------------------------------------------------------------------------
int probe_xft_abi(const XftSymbols& xft) {
    const int kTryAbis = 2;  // 0=标准, 1=UOS
    int results[kTryAbis] = {0, 0};
    for (int which = 0; which < kTryAbis; ++which) {
        pid_t pid = fork();
        if (pid < 0) return 1;  // 无法 fork: 按标准环境处理
        if (pid == 0) {
            alarm(10);
            int rc = 1;
            Display* probe = XOpenDisplay(nullptr);
            if (probe && xft.render_query_ext) {
                int major = 0, evbase = 0, errbase = 0;
                if (xft.render_query_ext(probe, &major, &evbase, &errbase)) {
                    const int screen = DefaultScreen(probe);
                    void* font = which == 0
                        ? xft.font_open_std(probe, kXftFontName)
                        : xft.font_open_uos(probe, screen, kXftFontName);
                    if (font) {
                        void* visual = DefaultVisual(probe, screen);
                        unsigned long colormap = DefaultColormap(probe, screen);
                        unsigned char white_buf[256] = {};
                        if (xft.color_alloc_name(probe, visual, colormap, "#FFFFFF",
                                                 static_cast<void*>(white_buf)) == 1) {
                            // 离屏 Pixmap 绘制 + 读像素: 窗口映射到屏外时服务器
                            // 不保证渲染, XGetImage 会全是背景色; Pixmap 不受影响。
                            Pixmap pm = XCreatePixmap(probe, DefaultRootWindow(probe), 48, 16,
                                                      DefaultDepth(probe, screen));
                            {   // Pixmap 未初始化是垃圾数据: 先清黑, 否则误判 ink
                                GC pm_gc = XCreateGC(probe, pm, 0, nullptr);
                                XFillRectangle(probe, pm, pm_gc, 0, 0, 48, 16);
                                XFreeGC(probe, pm_gc);
                            }
                            void* draw = xft.draw_create(probe, pm, visual, colormap);
                            const unsigned int test_32[] = {0x43, 0x8FDE};  // "C连"
                            if (draw) {
                                if (which == 0)
                                    xft.draw_string_std(draw, static_cast<const void*>(white_buf),
                                                        2, 2, test_32, 2);
                                else
                                    xft.draw_string_uos(draw, static_cast<const void*>(white_buf),
                                                        font, 2, 2, test_32, 2, nullptr);
                                XSync(probe, False);
                                XImage* img = XGetImage(probe, pm, 0, 0, 48, 16,
                                                        AllPlanes, ZPixmap);
                                long ink = 0;
                                if (img) {
                                    for (int yy = 0; yy < 16; ++yy)
                                        for (int xx = 0; xx < 48; ++xx)
                                            if (XGetPixel(img, xx, yy) != 0) ++ink;
                                    XDestroyImage(img);
                                }
                                rc = (ink > 10) ? 0 : 1;  // 真画出像素才算通过
                                xft.draw_destroy(draw);
                            }
                            XFreePixmap(probe, pm);
                            xft.color_free(probe, visual, colormap,
                                           static_cast<void*>(white_buf));
                            xft.font_close(probe, font);
                        }
                    }
                }
            }
            if (probe) XCloseDisplay(probe);
            _exit(rc);
        }
        int status = 0;
        while (waitpid(pid, &status, 0) < 0)
            if (errno != EINTR) break;
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
            results[which] = 1;
    }
    if (results[1]) return 2;  // UOS ABI 优先 (本机实测环境)
    if (results[0]) return 1;
    return 0;
}

struct XftText {
    XftSymbols xft;
    void* font = nullptr;
    void* color_white = nullptr;  // 64 字节, 容纳 XftColor
    void* color_gray = nullptr;
    bool uos_abi = false;  // 8 参 DrawString32 (font 单传) 且 y 语义略有偏移
    std::array<unsigned char, 64> white_storage{};
    std::array<unsigned char, 64> gray_storage{};

    // y 语义差异: 标准 ABI 的 y 是文本顶, UOS ABI 的 y 是基线 (实测 ascender
    // ≈11px @14px 字号)。对齐两端的视觉位置: 菜单行高 26px, 文本约 14px,
    // 顶部留白 6px → UOS 基线 = 行顶 + 6 + 11 = 行顶 + 17。
    int y_offset() const { return uos_abi ? 10 : 0; }

    // 注意: 探测由 create() 在父进程打开 X 连接之前完成 (传 abi 进来)。
    bool init(Display* display, int screen, int abi) {
        if (abi == 0) return false;
        xft.load();
        if (!xft.ready) return false;
        uos_abi = (abi == 2);
        // 主进程连接上显式初始化 RENDER 扩展。
        if (xft.render_query_ext) {
            int major = 0, evbase = 0, errbase = 0;
            if (!xft.render_query_ext(display, &major, &evbase, &errbase)) return false;
        }
        font = uos_abi
            ? xft.font_open_uos(display, screen, kXftFontName)
            : xft.font_open_std(display, kXftFontName);
        if (!font) return false;
        void* visual = DefaultVisual(display, screen);
        unsigned long colormap = DefaultColormap(display, screen);
        if (xft.color_alloc_name(display, visual, colormap, "#FFFFFF",
                                 static_cast<void*>(white_storage.data())) != 1) {
            xft.font_close(display, font);
            font = nullptr;
            return false;
        }
        color_white = white_storage.data();
        if (xft.color_alloc_name(display, visual, colormap, "#A8B0BA",
                                 static_cast<void*>(gray_storage.data())) != 1) {
            xft.color_free(display, visual, colormap, color_white);
            xft.font_close(display, font);
            font = nullptr;
            color_white = nullptr;
            return false;
        }
        color_gray = gray_storage.data();
        return true;
    }
    bool ready() const { return xft.ready && font != nullptr; }
    void draw_string(void* xft_draw, const std::string& text, int x, int y, bool gray) const {
        std::vector<unsigned int> utf32;
        utf32.reserve(text.size() + 1);
        for (std::size_t i = 0; i < text.size();) {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            unsigned int cp = 0;
            int extra = 0;
            if (c < 0x80) { cp = c; }
            else if ((c >> 5) == 0x6) { cp = c & 0x1F; extra = 1; }
            else if ((c >> 4) == 0xE) { cp = c & 0x0F; extra = 2; }
            else if ((c >> 3) == 0x1E) { cp = c & 0x07; extra = 3; }
            else { utf32.push_back(0xFFFD); ++i; continue; }
            bool bad = false;
            for (int k = 1; k <= extra; ++k) {
                if (i + k >= text.size() ||
                    (static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) { bad = true; break; }
                cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3F);
            }
            if (bad) { utf32.push_back(0xFFFD); ++i; }
            else { utf32.push_back(cp); i += static_cast<std::size_t>(extra) + 1; }
        }
        if (utf32.empty()) return;
        const void* fg = gray ? color_gray : color_white;
        if (uos_abi)
            xft.draw_string_uos(xft_draw, fg, font, x, y + y_offset(),
                                utf32.data(), static_cast<int>(utf32.size()), nullptr);
        else
            xft.draw_string_std(xft_draw, fg, x, y,
                                utf32.data(), static_cast<int>(utf32.size()));
    }
    void cleanup(Display* display, int screen) {
        if (!ready()) return;
        void* visual = DefaultVisual(display, screen);
        unsigned long colormap = DefaultColormap(display, screen);
        if (color_white) xft.color_free(display, visual, colormap, color_white);
        if (color_gray) xft.color_free(display, visual, colormap, color_gray);
        xft.font_close(display, font);
        font = nullptr;
        color_white = nullptr;
        color_gray = nullptr;
        xft.unload();
    }
};

// ---------------------------------------------------------------------------
// StatusNotifierItem (D-Bus)：UOS 的 dde-dock 只认 D-Bus 托盘，
// XEMBED selection 虽然存在但从不收养窗口。libdbus 用 dlopen 按 ABI
// 解析（同 Xft），不依赖 libdbus-1-dev 开发头文件。
// ---------------------------------------------------------------------------
// ── libayatana-appindicator 托盘（dlopen，无需头文件/链接）──
// 内部处理 XEMBED + StatusNotifierItem，dde-dock 直接认。
struct AiSymbols {
    void* gtk = nullptr, * gobj = nullptr, * ai = nullptr;
    int (*gtk_init)(int*, char***) = nullptr;
    int (*gtk_main_iteration_do)(int) = nullptr;
    void* (*gtk_menu_new)() = nullptr;
    void (*gtk_menu_append)(void*, void*) = nullptr; // gtk_menu_shell_append
    void (*gtk_widget_show_all)(void*) = nullptr;
    void* (*gtk_menu_item_new_with_label)(const char*) = nullptr;
    void* (*gtk_separator_menu_item_new)() = nullptr;
    void* (*gtk_check_menu_item_new_with_label)(const char*) = nullptr;
    void (*gtk_check_menu_item_set_active)(void*, int) = nullptr;
    void (*gtk_widget_destroy)(void*) = nullptr;
    unsigned long (*g_signal_connect)(void*, const char*, void*, void*, void*, int) = nullptr; // g_signal_connect_data
    void (*g_object_unref)(void*) = nullptr;
    void* (*app_indicator_new)(const char*, const char*, int) = nullptr;
    void (*app_indicator_set_status)(void*, int) = nullptr;
    void (*app_indicator_set_icon_full)(void*, const char*, const char*) = nullptr;
    void (*app_indicator_set_icon_theme_path)(void*, const char*) = nullptr;
    void (*app_indicator_set_menu)(void*, void*) = nullptr;
    void (*app_indicator_set_label)(void*, const char*, const char*) = nullptr;
    bool load() {
        auto r = [](void* h, const char* n) { return dlsym(h, n); };
        gtk = dlopen("libgtk-3.so.0", RTLD_NOW | RTLD_GLOBAL);
        gobj = dlopen("libgobject-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
        ai = dlopen("libayatana-appindicator3.so.1", RTLD_NOW | RTLD_GLOBAL);
        if (!ai) ai = dlopen("libappindicator3.so.1", RTLD_NOW | RTLD_GLOBAL);
        if (!gtk || !gobj || !ai) return false;
        gtk_init = reinterpret_cast<decltype(gtk_init)>(r(gtk, "gtk_init"));
        gtk_main_iteration_do = reinterpret_cast<decltype(gtk_main_iteration_do)>(r(gtk, "gtk_main_iteration_do"));
        gtk_menu_new = reinterpret_cast<decltype(gtk_menu_new)>(r(gtk, "gtk_menu_new"));
        gtk_menu_append = reinterpret_cast<decltype(gtk_menu_append)>(r(gtk, "gtk_menu_shell_append"));
        gtk_widget_show_all = reinterpret_cast<decltype(gtk_widget_show_all)>(r(gtk, "gtk_widget_show_all"));
        gtk_menu_item_new_with_label = reinterpret_cast<decltype(gtk_menu_item_new_with_label)>(r(gtk, "gtk_menu_item_new_with_label"));
        gtk_separator_menu_item_new = reinterpret_cast<decltype(gtk_separator_menu_item_new)>(r(gtk, "gtk_separator_menu_item_new"));
        gtk_check_menu_item_new_with_label = reinterpret_cast<decltype(gtk_check_menu_item_new_with_label)>(r(gtk, "gtk_check_menu_item_new_with_label"));
        gtk_check_menu_item_set_active = reinterpret_cast<decltype(gtk_check_menu_item_set_active)>(r(gtk, "gtk_check_menu_item_set_active"));
        gtk_widget_destroy = reinterpret_cast<decltype(gtk_widget_destroy)>(r(gtk, "gtk_widget_destroy"));
        g_signal_connect = reinterpret_cast<decltype(g_signal_connect)>(r(gobj, "g_signal_connect_data"));
        g_object_unref = reinterpret_cast<decltype(g_object_unref)>(r(gobj, "g_object_unref"));
        app_indicator_new = reinterpret_cast<decltype(app_indicator_new)>(r(ai, "app_indicator_new"));
        app_indicator_set_status = reinterpret_cast<decltype(app_indicator_set_status)>(r(ai, "app_indicator_set_status"));
        app_indicator_set_icon_full = reinterpret_cast<decltype(app_indicator_set_icon_full)>(r(ai, "app_indicator_set_icon_full"));
        app_indicator_set_icon_theme_path = reinterpret_cast<decltype(app_indicator_set_icon_theme_path)>(r(ai, "app_indicator_set_icon_theme_path"));
        app_indicator_set_menu = reinterpret_cast<decltype(app_indicator_set_menu)>(r(ai, "app_indicator_set_menu"));
        app_indicator_set_label = reinterpret_cast<decltype(app_indicator_set_label)>(r(ai, "app_indicator_set_label"));
        return gtk_init && gtk_main_iteration_do && gtk_menu_new && gtk_menu_append &&
               gtk_widget_show_all && gtk_menu_item_new_with_label && gtk_separator_menu_item_new &&
               gtk_check_menu_item_new_with_label && gtk_check_menu_item_set_active &&
               gtk_widget_destroy && g_signal_connect && g_object_unref &&
               app_indicator_new && app_indicator_set_status && app_indicator_set_icon_full &&
               app_indicator_set_menu && app_indicator_set_label;
    }
    void unload() {
        if (ai) dlclose(ai);
        if (gobj) dlclose(gobj);
        if (gtk) dlclose(gtk);
        ai = gobj = gtk = nullptr;
    }
};

struct AiState {
    AiSymbols sym;
    void* indicator = nullptr;
    void* menu = nullptr;
    UiAction pending = UiAction::NoAction;
    std::string status, detail, last_status, last_detail;
    bool paused = false, autostart = false, last_paused = false, last_autostart = false;
    bool menu_built = false;
};

struct AiItem { AiState* s; UiAction action; };
void ai_on_activate(void*, void* data) {
    auto* it = static_cast<AiItem*>(data);
    it->s->pending = it->action;
}

void ai_build_menu(AiState* s) {
    if (s->menu) { s->sym.gtk_widget_destroy(s->menu); s->menu = nullptr; }
    void* menu = s->sym.gtk_menu_new();
    auto add = [&](void* item, UiAction action) {
        s->sym.g_signal_connect(item, "activate", reinterpret_cast<void*>(ai_on_activate),
                                new AiItem{s, action}, nullptr, 0);
        s->sym.gtk_menu_append(menu, item);
    };
    auto label = [&](const std::string& text, bool sensitive) {
        void* item = s->sym.gtk_menu_item_new_with_label(text.c_str());
        if (!sensitive) { /* 灰色行用普通项即可 */ }
        return item;
    };
    add(label("连接状态: " + s->status, false), UiAction::NoAction);
    add(label(s->detail, false), UiAction::NoAction);
    s->sym.gtk_menu_append(menu, s->sym.gtk_separator_menu_item_new());
    add(label(s->paused ? "恢复剪贴板同步" : "暂停剪贴板同步", true), UiAction::TogglePause);
    void* check = s->sym.gtk_check_menu_item_new_with_label("登录时启动");
    s->sym.gtk_check_menu_item_set_active(check, s->autostart ? 1 : 0);
    add(check, UiAction::ToggleAutostart);
    s->sym.gtk_menu_append(menu, s->sym.gtk_separator_menu_item_new());
    add(label("退出 CTRV", true), UiAction::Quit);
    add(label(std::string("CTRV v") + CTRV_VERSION, false), UiAction::NoAction);
    s->sym.gtk_widget_show_all(menu);
    s->sym.app_indicator_set_menu(s->indicator, menu);
    s->menu = menu;
    s->menu_built = true;
}

bool ai_init(AiState* s, std::string* stage = nullptr) {
    auto fail = [&](const char* n) { if (stage) *stage = n; return false; };
    if (!s->sym.load()) return fail("dlopen");
    char* argv_storage[] = {(char*)"ctrv", nullptr};
    char** argv = argv_storage;
    int argc = 1;
    if (!s->sym.gtk_init(&argc, &argv)) { s->sym.unload(); return fail("gtk_init"); }
    s->indicator = s->sym.app_indicator_new("ctrv", "ctrv", 1 /* APPLICATIONS */);
    if (!s->indicator) { s->sym.unload(); return fail("app_indicator_new"); }
    const char* home = std::getenv("HOME");
    if (home) {
        const std::string theme = std::string(home) + "/.local/share/icons";
        s->sym.app_indicator_set_icon_theme_path(s->indicator, theme.c_str());
    }
    s->sym.app_indicator_set_icon_full(s->indicator, "ctrv", "CTRV");
    s->sym.app_indicator_set_label(s->indicator, "CTRV", "");
    s->sym.app_indicator_set_status(s->indicator, 1 /* ACTIVE */);
    ai_build_menu(s);
    return true;
}

void ai_shutdown(AiState* s) {
    if (s->indicator) {
        s->sym.app_indicator_set_status(s->indicator, 0 /* PASSIVE */);
        if (s->menu) { s->sym.gtk_widget_destroy(s->menu); s->menu = nullptr; }
        s->sym.g_object_unref(s->indicator);
        s->indicator = nullptr;
    }
    s->sym.unload();
}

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

std::string application_file() {
    const char* data = std::getenv("XDG_DATA_HOME");
    if (data && *data) return std::string(data) + "/applications/ctrv.desktop";
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/.local/share/applications/ctrv.desktop";
}

// autostart=true 时 NoDisplay=true（只在登录时静默拉起，不进启动器）；
// 应用入口 NoDisplay=false，带图标，可从桌面启动器/程序菜单打开。
bool write_desktop_entry(const std::string& path, const std::string& executable,
                         const std::string& config_path, bool autostart, std::string& error) {
    const auto file = std::filesystem::u8path(path);
    std::error_code ec;
    if (!file.parent_path().empty()) std::filesystem::create_directories(file.parent_path(), ec);
    if (ec) { error = "Cannot create desktop entry directory: " + ec.message(); return false; }
    std::ofstream output(file, std::ios::trunc);
    if (!output) { error = "Cannot create desktop entry: " + path; return false; }
    output << "[Desktop Entry]\n"
           << "Type=Application\n"
           << "Name=CTRV\n"
           << "Comment=Serial clipboard bridge\n"
           << "Exec=" << desktop_escape(executable) << " --config " << desktop_escape(config_path) << "\n"
           << "Terminal=false\n"
           << "Icon=ctrv\n"
           << "NoDisplay=" << (autostart ? "true" : "false") << "\n"
           << "StartupWMClass=ctrv\n"
           << "X-Deepin-AppID=ctrv\n"
           << "Categories=Utility;\n";
    if (autostart) output << "X-GNOME-Autostart-enabled=true\n";
    output.flush();
    if (!output) { error = "Failed while writing desktop entry: " + path; return false; }
    return true;
}

} // namespace

// 菜单行: 0=状态, 1=详情, 2=暂停, 3=自启动, 4=退出, 5=版本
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
    AiState* sni = nullptr;
    bool sni_active = false;
    bool widget_mode = false;  // 无 XEMBED 托盘管理器时：桌面小窗而非托盘图标
    bool no_owner_at_create = false;  // 仅此情况才允许"后来出现管理器"时切回托盘
    unsigned int owner_checks = 0;
    std::string status;
    std::string detail;
    bool paused = false;
    bool autostart = false;
    XftText xft;
    int xft_abi = 0;  // 0=不可用 1=标准 2=UOS — 在打开 X 连接前探测
    void* xft_draw_icon = nullptr;
    void* xft_draw_menu = nullptr;

    int menu_height() const {
        return kMenuRow * 6 + kSeparator * 2;
    }
    // 可点击行 (2 暂停, 3 自启动, 4 退出) 的起始 y; 分隔线占位
    int row_y(int row) const {
        int offset = 0;
        if (row >= 2) offset += kSeparator;
        if (row >= 4) offset += kSeparator;
        return row * kMenuRow + offset;
    }
    bool in_separator(int y) const {
        return (y >= kMenuRow * 2 && y < kMenuRow * 2 + kSeparator) ||
               (y >= kMenuRow * 4 + kSeparator && y < kMenuRow * 4 + 2 * kSeparator);
    }
    int separator_y(int which) const {
        // 分隔线区域: 行 1/2 之间、行 3/4 之间
        return which == 0 ? kMenuRow * 2 : kMenuRow * 4 + kSeparator;
    }
};

TrayIcon::TrayIcon() : impl_(new Impl) {}
TrayIcon::~TrayIcon() { destroy(); delete impl_; }

std::uint64_t TrayIcon::icon_window() const {
    return impl_->window;
}

namespace {
// 把窗口变成桌面小窗：标题 + UTILITY + 置顶 + 跳过任务栏/切换器 + 所有桌面。
// 无标题小窗口会被 kwin 丢弃，标题是映射的前提。
void apply_widget_properties(Display* display, Window window) {
    XStoreName(display, window, "CTRV");
    const Atom net_name = XInternAtom(display, "_NET_WM_NAME", False);
    const Atom utf8 = XInternAtom(display, "UTF8_STRING", False);
    XChangeProperty(display, window, net_name, utf8, 8, PropModeReplace,
                    reinterpret_cast<const unsigned char*>("CTRV"), 4);
    const Atom type_atom = XInternAtom(display, "_NET_WM_WINDOW_TYPE", False);
    const Atom utility = XInternAtom(display, "_NET_WM_WINDOW_TYPE_UTILITY", False);
    XChangeProperty(display, window, type_atom, XA_ATOM, 32, PropModeReplace,
                    reinterpret_cast<const unsigned char*>(&utility), 1);
    const Atom state_atom = XInternAtom(display, "_NET_WM_STATE", False);
    const Atom above = XInternAtom(display, "_NET_WM_STATE_ABOVE", False);
    const Atom skip_taskbar = XInternAtom(display, "_NET_WM_STATE_SKIP_TASKBAR", False);
    const Atom skip_pager = XInternAtom(display, "_NET_WM_STATE_SKIP_PAGER", False);
    Atom states[] = {above, skip_taskbar, skip_pager};
    XChangeProperty(display, window, state_atom, XA_ATOM, 32, PropModeReplace,
                    reinterpret_cast<const unsigned char*>(states), 3);
    const Atom desktop_atom = XInternAtom(display, "_NET_WM_DESKTOP", False);
    const unsigned long all_desktops = 0xFFFFFFFFUL;
    XChangeProperty(display, window, desktop_atom, XA_CARDINAL, 32,
                    PropModeReplace, reinterpret_cast<const unsigned char*>(&all_desktops), 1);
}
} // namespace

bool TrayIcon::create(const std::string& status, std::string& error) {
    if (impl_->sni_active) return true;
    // 优先 D-Bus StatusNotifierItem（dde-dock 真正的托盘）；成功则不建 X 窗口。
    if (!impl_->sni) impl_->sni = new AiState();
    impl_->sni->status = status;
    std::string stage;
    if (ai_init(impl_->sni, &stage)) { impl_->sni_active = true; return true; }
    std::fprintf(stderr, "ctrv: appindicator unavailable (%s), falling back to XEMBED/widget\n", stage.c_str());
    impl_->sni_active = false;
    if (impl_->display) return true;
    // Xft ABI 探测必须在父进程持有 X 连接之前: fork 出的探测子进程若继承
    // 一个已经交换过协议数据的 X 连接, Xlib 全局状态不一致, 子进程的
    // XOpenDisplay 会失败或错乱, 导致 CJK 字体误判为不可用。
    {
        XftSymbols probe_syms;
        probe_syms.load();
        impl_->xft_abi = probe_syms.ready ? probe_xft_abi(probe_syms) : 0;
    }
    impl_->display = XOpenDisplay(nullptr);
    if (!impl_->display) {
        error = "Cannot open X11 display for tray icon";
        return false;
    }
    impl_->screen = DefaultScreen(impl_->display);
    impl_->tray_selection = XInternAtom(impl_->display,
        ("_NET_SYSTEM_TRAY_S" + std::to_string(impl_->screen)).c_str(), False);
    impl_->tray_opcode = XInternAtom(impl_->display, "_NET_SYSTEM_TRAY_OPCODE", False);
    impl_->xembed_info = XInternAtom(impl_->display, "_XEMBED_INFO", False);
    impl_->tray_owner = XGetSelectionOwner(impl_->display, impl_->tray_selection);
    // 无 XEMBED 托盘管理器时（如 UOS 的 dde-dock 只认 D-Bus
    // StatusNotifierItem），22x22 无标题窗口会被 kwin 永久丢弃、永不映射。
    // 改用带标题的 UTILITY 小窗：桌面上可见、置顶、左键暂停、右键菜单。
    impl_->widget_mode = (impl_->tray_owner == None);
    impl_->no_owner_at_create = impl_->widget_mode;
    const int win_w = impl_->widget_mode ? kWidgetWidth : kIconSize;
    const int win_h = impl_->widget_mode ? kWidgetHeight : kIconSize;
    int win_x = 0, win_y = 0;
    if (impl_->widget_mode) {
        const int screen_w = DisplayWidth(impl_->display, impl_->screen);
        const int screen_h = DisplayHeight(impl_->display, impl_->screen);
        win_x = std::max(0, screen_w - kWidgetWidth - 8);
        win_y = std::max(0, screen_h - kWidgetHeight - 8);
    }
    impl_->window = XCreateSimpleWindow(impl_->display, RootWindow(impl_->display, impl_->screen),
                                        win_x, win_y, win_w, win_h, 0, 0, 0);
    XSelectInput(impl_->display, impl_->window, ExposureMask | ButtonPressMask | StructureNotifyMask);
    impl_->gc = XCreateGC(impl_->display, impl_->window, 0, nullptr);
    if (impl_->widget_mode) apply_widget_properties(impl_->display, impl_->window);
    char** missing = nullptr;
    int missing_count = 0;
    char* default_string = nullptr;
    impl_->font_set = XCreateFontSet(impl_->display, "-*-*-medium-r-normal--14-*-*-*-*-*-*-*",
        &missing, &missing_count, &default_string);
    if (missing) XFreeStringList(missing);
    if (impl_->xft.init(impl_->display, impl_->screen, impl_->xft_abi)) {
        impl_->xft_draw_icon = impl_->xft.xft.draw_create(
            impl_->display, impl_->window,
            DefaultVisual(impl_->display, impl_->screen),
            DefaultColormap(impl_->display, impl_->screen));
    }
    if (impl_->tray_owner != None) {
        // _XEMBED_INFO = {version, flags}; version 必须是 1
        unsigned long info[] = {1, 0};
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
        // 小窗模式：映射并置顶（kwin 异步收养，poll() 里会反复确保映射）。
        XMapRaised(impl_->display, impl_->window);
    }
    impl_->status = status;
    XFlush(impl_->display);
    return true;
}

void draw_icon(Display* display, Window window, GC gc, bool paused,
               const XftText* xft, void* xft_draw) {
    XWindowAttributes attrs{};
    const int side = XGetWindowAttributes(display, window, &attrs)
        ? std::min(attrs.width, attrs.height) : kIconSize;
    if (side > 0) {
        XSetForeground(display, gc, kDark);
        XFillRectangle(display, window, gc, 0, 0, attrs.width, attrs.height);
    }
    const int circle = std::max(4, side - 4);
    XSetForeground(display, gc, paused ? 0x888888 : kBlue);
    XFillArc(display, window, gc, 2, 2, circle, circle, 0, 360 * 64);
    if (xft && xft->ready() && xft_draw) {
        xft->draw_string(xft_draw, "CV", 5, circle / 2 - 6, false);
    } else {
        XSetForeground(display, gc, kWhite);
        XDrawString(display, window, gc, 7, circle / 2 + 5, "CV", 2);
    }
}

void draw_widget(TrayIcon::Impl* self) {
    if (!self->widget_mode) return;
    Display* display = self->display;
    draw_icon(display, self->window, self->gc, self->paused, &self->xft, self->xft_draw_icon);
    const std::string text = self->paused ? "已暂停" : ("CTRV · " + self->status);
    if (self->xft.ready() && self->xft_draw_icon) {
        self->xft.draw_string(self->xft_draw_icon, text, 48, 15, true);
    }
}

namespace {

void draw_menu(TrayIcon::Impl* self) {
    Display* display = self->display;
    Window menu = self->menu;
    const int height = self->menu_height();
    XSetForeground(display, self->gc, kDark);
    XFillRectangle(display, menu, self->gc, 0, 0, kMenuWidth, height);

    std::array<std::string, 6> rows = {
        "连接状态: " + self->status,
        self->detail,
        self->paused ? "恢复剪贴板同步" : "暂停剪贴板同步",
        (self->autostart ? std::string("✓ ") : std::string("  ")) + "登录时启动",
        "退出 CTRV",
        std::string("CTRV v") + CTRV_VERSION,
    };
    // 分隔线
    XSetForeground(display, self->gc, 0x4A5058);
    XFillRectangle(display, menu, self->gc, 0, self->separator_y(0) + 4, kMenuWidth, 1);
    XFillRectangle(display, menu, self->gc, 0, self->separator_y(1) + 4, kMenuWidth, 1);

    if (self->xft.ready() && self->xft_draw_menu) {
        for (int i = 0; i < 6; ++i) {
            const bool gray = (i <= 1) || (i == 5);
            self->xft.draw_string(self->xft_draw_menu, rows[static_cast<std::size_t>(i)],
                                  kPaddingX, self->row_y(i) + 7, gray);
        }
    } else if (self->font_set) {
        for (int i = 0; i < 6; ++i) {
            const auto& row = rows[static_cast<std::size_t>(i)];
            Xutf8DrawString(display, menu, self->font_set, self->gc, kPaddingX,
                            self->row_y(i) + 15, row.c_str(), static_cast<int>(row.size()));
        }
    } else {
        for (int i = 0; i < 6; ++i) {
            const auto& row = rows[static_cast<std::size_t>(i)];
            XDrawString(display, menu, self->gc, kPaddingX,
                        self->row_y(i) + 15, row.c_str(), static_cast<int>(row.size()));
        }
    }
}

} // namespace

UiAction TrayIcon::poll(const std::string& status, const std::string& detail,
                        bool paused, bool autostart) {
    if (impl_->sni_active && impl_->sni) {
        auto* s = impl_->sni;
        s->status = status;
        s->detail = detail;
        s->paused = paused;
        s->autostart = autostart;
        if (!s->menu_built || s->status != s->last_status || s->detail != s->last_detail ||
            s->paused != s->last_paused || s->autostart != s->last_autostart) {
            ai_build_menu(s);
            s->last_status = s->status; s->last_detail = s->detail;
            s->last_paused = s->paused; s->last_autostart = s->autostart;
        }
        for (int i = 0; i < 20 && s->sym.gtk_main_iteration_do(0); ++i) {}
        const UiAction action = s->pending;
        s->pending = UiAction::NoAction;
        return action;
    }
    if (!impl_->display) return UiAction::NoAction;
    impl_->status = status;
    impl_->detail = detail;
    impl_->paused = paused;
    impl_->autostart = autostart;
    UiAction action = UiAction::NoAction;
    while (XPending(impl_->display)) {
        XEvent event{};
        XNextEvent(impl_->display, &event);
        if (event.type == Expose && event.xexpose.window == impl_->window) {
            if (impl_->widget_mode) draw_widget(impl_);
            else draw_icon(impl_->display, impl_->window, impl_->gc, paused,
                      &impl_->xft, impl_->xft_draw_icon);
        } else if (event.type == ButtonPress && event.xbutton.window == impl_->window) {
            if (event.xbutton.button == Button1) {
                action = UiAction::TogglePause;
            } else if (event.xbutton.button == Button3) {
                if (!impl_->menu) {
                    XSetWindowAttributes attributes{};
                    attributes.override_redirect = True;
                    impl_->menu = XCreateWindow(impl_->display,
                        RootWindow(impl_->display, impl_->screen), event.xbutton.x_root,
                        event.xbutton.y_root, kMenuWidth, impl_->menu_height(), 0,
                        CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect,
                        &attributes);
                    XSelectInput(impl_->display, impl_->menu,
                                 ExposureMask | ButtonPressMask | LeaveWindowMask);
                    if (impl_->xft.ready()) {
                        impl_->xft_draw_menu = impl_->xft.xft.draw_create(
                            impl_->display, impl_->menu,
                            DefaultVisual(impl_->display, impl_->screen),
                            DefaultColormap(impl_->display, impl_->screen));
                    }
                }
                impl_->menu_x = event.xbutton.x_root;
                impl_->menu_y = event.xbutton.y_root;
                const int popup_y = impl_->menu_y > impl_->menu_height()
                    ? impl_->menu_y - impl_->menu_height() : impl_->menu_y;
                XMoveResizeWindow(impl_->display, impl_->menu, impl_->menu_x,
                                  popup_y, kMenuWidth, impl_->menu_height());
                XMapRaised(impl_->display, impl_->menu);
                XGrabPointer(impl_->display, impl_->menu, True, ButtonPressMask,
                             GrabModeAsync, GrabModeAsync, None, None, CurrentTime);
                XSetInputFocus(impl_->display, impl_->menu, RevertToPointerRoot, CurrentTime);
                impl_->menu_open = true;
                // 立即绘制一次, 避免首帧黑屏
                draw_menu(impl_);
            }
        } else if (event.type == Expose && impl_->menu_open && event.xexpose.window == impl_->menu) {
            draw_menu(impl_);
        } else if (event.type == ButtonPress && impl_->menu_open && event.xbutton.window == impl_->menu) {
            // 把点击 y 映射到菜单坐标 (菜单可能被上移)
            const int menu_origin_y = impl_->menu_y > impl_->menu_height()
                ? impl_->menu_y - impl_->menu_height() : impl_->menu_y;
            const int y = event.xbutton.y_root - menu_origin_y;
            int row = -1;
            if (y >= 0 && y < impl_->menu_height() && event.xbutton.x >= 0 &&
                event.xbutton.x < kMenuWidth && !impl_->in_separator(y)) {
                for (int r = 0; r < 6; ++r) {
                    const int top = impl_->row_y(r);
                    if (y >= top && y < top + kMenuRow) { row = r; break; }
                }
                if (row == 2) action = UiAction::TogglePause;
                else if (row == 3) action = UiAction::ToggleAutostart;
                else if (row == 4) action = UiAction::Quit;
            }
            XUngrabPointer(impl_->display, CurrentTime);
            XUnmapWindow(impl_->display, impl_->menu);
            impl_->menu_open = false;
        }
    }
    if (impl_->widget_mode) {
        // kwin 异步收养小窗且会按自己的 placement 把它放到中央：
        // 若还没映射（或被收起）重新映射；若位置被挪走，挪回右下角。
        XWindowAttributes attrs{};
        if (!XGetWindowAttributes(impl_->display, impl_->window, &attrs) ||
            attrs.map_state != IsViewable) {
            XMapRaised(impl_->display, impl_->window);
        } else {
            const int target_x = std::max(0, DisplayWidth(impl_->display, impl_->screen) - kWidgetWidth - 8);
            const int target_y = std::max(0, DisplayHeight(impl_->display, impl_->screen) - kWidgetHeight - 8);
            if (attrs.x != target_x || attrs.y != target_y) {
                // kwin 按框架（标题栏）定位：XMoveWindow 的 y 是框架顶，
                // 客户端实际落点要再加 _NET_FRAME_EXTENTS 的 top 偏移。
                int frame_top = 0;
                Window root = 0, parent = 0;
                Window* children = nullptr;
                unsigned int nchildren = 0;
                if (XQueryTree(impl_->display, impl_->window, &root, &parent, &children, &nchildren)) {
                    if (children) XFree(children);
                    if (parent != 0 && parent != RootWindow(impl_->display, impl_->screen)) {
                        const Atom ext_atom = XInternAtom(impl_->display, "_NET_FRAME_EXTENTS", False);
                        Atom actual = None;
                        int format = 0;
                        unsigned long n = 0, bytes_left = 0;
                        unsigned long* data = nullptr;
                        if (XGetWindowProperty(impl_->display, impl_->window, ext_atom, 0, 4, False,
                                               XA_CARDINAL, &actual, &format, &n, &bytes_left,
                                               reinterpret_cast<unsigned char**>(&data)) == Success &&
                            data && n >= 4) frame_top = static_cast<int>(data[2]);
                        if (data) XFree(data);
                    }
                }
                XMoveWindow(impl_->display, impl_->window, target_x, target_y - frame_top);
            }
        }
        draw_widget(impl_);
        // 托盘管理器可能后启动：每 ~2 秒（主循环约每 10ms 一轮）探一次，
        // 出现后把小窗交给它、缩回 22x22 托盘图标。
        if (impl_->no_owner_at_create && ++impl_->owner_checks % 200 == 0) {
            const Window owner = XGetSelectionOwner(impl_->display, impl_->tray_selection);
            if (owner != None) {
                impl_->tray_owner = owner;
                impl_->widget_mode = false;
                XMoveResizeWindow(impl_->display, impl_->window, 0, 0, kIconSize, kIconSize);
                unsigned long info[] = {1, 0};
                XChangeProperty(impl_->display, impl_->window, impl_->xembed_info,
                                impl_->xembed_info, 32, PropModeReplace,
                                reinterpret_cast<unsigned char*>(info), 2);
                XEvent dock{};
                dock.xclient.type = ClientMessage;
                dock.xclient.window = owner;
                dock.xclient.message_type = impl_->tray_opcode;
                dock.xclient.format = 32;
                dock.xclient.data.l[0] = CurrentTime;
                dock.xclient.data.l[1] = 0;
                dock.xclient.data.l[2] = static_cast<long>(impl_->window);
                XSendEvent(impl_->display, owner, False, NoEventMask, &dock);
                XUnmapWindow(impl_->display, impl_->window);
            }
        }
    } else {
        draw_icon(impl_->display, impl_->window, impl_->gc, paused,
                  &impl_->xft, impl_->xft_draw_icon);
        // 收养看门狗：管理器（如 dde-dock）拥有 selection 却不收养窗口时，
        // 1 秒后重发 opcode 并映射；2 秒仍是 root 的未映射子窗口就转小窗。
        Window root = 0, parent = 0;
        Window* children = nullptr;
        unsigned int nchildren = 0;
        XQueryTree(impl_->display, impl_->window, &root, &parent, &children, &nchildren);
        if (children) XFree(children);
        XWindowAttributes attrs{};
        const bool adopted = parent != RootWindow(impl_->display, impl_->screen) &&
                             XGetWindowAttributes(impl_->display, impl_->window, &attrs) &&
                             attrs.map_state == IsViewable;
        if (!adopted && ++impl_->owner_checks == 100) {
            XEvent dock{};
            dock.xclient.type = ClientMessage;
            dock.xclient.window = impl_->tray_owner;
            dock.xclient.message_type = impl_->tray_opcode;
            dock.xclient.format = 32;
            dock.xclient.data.l[0] = CurrentTime;
            dock.xclient.data.l[1] = 0;
            dock.xclient.data.l[2] = static_cast<long>(impl_->window);
            XSendEvent(impl_->display, impl_->tray_owner, False, NoEventMask, &dock);
            // 不 XMapWindow：会让 kwin 把它当普通应用窗收养并放大到 418x166。
        } else if (!adopted && impl_->owner_checks >= 200) {
            impl_->widget_mode = true;
            impl_->owner_checks = 0;
            const int screen_w = DisplayWidth(impl_->display, impl_->screen);
            const int screen_h = DisplayHeight(impl_->display, impl_->screen);
            XMoveResizeWindow(impl_->display, impl_->window,
                              std::max(0, screen_w - kWidgetWidth - 8),
                              std::max(0, screen_h - kWidgetHeight - 8),
                              kWidgetWidth, kWidgetHeight);
            apply_widget_properties(impl_->display, impl_->window);
            XMapRaised(impl_->display, impl_->window);
            draw_widget(impl_);
        }
    }
    XFlush(impl_->display);
    return action;
}

void TrayIcon::destroy() noexcept {
    if (!impl_) return;
    if (impl_->sni_active && impl_->sni) {
        ai_shutdown(impl_->sni);
        delete impl_->sni;
        impl_->sni = nullptr;
        impl_->sni_active = false;
        return;
    }
    if (!impl_->display) return;
    // XftDraw 必须在宿主窗口销毁之前释放: 窗口销毁时服务器已释放其
    // Picture, 之后再 XftDrawDestroy 会触发 RenderBadPicture (默认错误
    // 处理程序直接 exit(1), 导致 CTRV 正常退出也返回非零码)。
    if (impl_->xft_draw_icon) {
        impl_->xft.xft.draw_destroy(impl_->xft_draw_icon);
        impl_->xft_draw_icon = nullptr;
    }
    if (impl_->xft_draw_menu) {
        impl_->xft.xft.draw_destroy(impl_->xft_draw_menu);
        impl_->xft_draw_menu = nullptr;
    }
    if (impl_->menu) XDestroyWindow(impl_->display, impl_->menu);
    impl_->xft.cleanup(impl_->display, impl_->screen);
    if (impl_->font_set) XFreeFontSet(impl_->display, impl_->font_set);
    if (impl_->gc) XFreeGC(impl_->display, impl_->gc);
    if (impl_->window) XDestroyWindow(impl_->display, impl_->window);
    XCloseDisplay(impl_->display);
    impl_->display = nullptr;
    impl_->window = 0;
}

bool set_autostart(bool enabled, const std::string& executable,
                   const std::string& config_path, std::string& error) {
    std::error_code ec;
    if (!enabled) {
        // 只移除登录自启动；启动器里的应用入口保留，方便手动打开。
        std::filesystem::remove(std::filesystem::u8path(startup_file()), ec);
        if (ec) { error = "Cannot remove autostart entry: " + ec.message(); return false; }
        return true;
    }
    if (!write_desktop_entry(startup_file(), executable, config_path, true, error)) return false;
    return install_desktop_entry(executable, config_path, error);
}

bool install_desktop_entry(const std::string& executable,
                           const std::string& config_path, std::string& error) {
    return write_desktop_entry(application_file(), executable, config_path, false, error);
}

bool is_autostart_enabled(const std::string&, const std::string&) {
    return std::filesystem::exists(std::filesystem::u8path(startup_file()));
}

} // namespace ctrv
