#include "ctrv/runtime_ui.hpp"

#import <AppKit/AppKit.h>
#include <CoreFoundation/CoreFoundation.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

// NSMenuItem 点击回调。ObjC target-action 在菜单模态跟踪期间同步执行,
// 这里只记录动作, 由 C++ 侧 poll() 取走 (与其他平台契约一致)。
// 注意: @interface/@implementation 必须在全局作用域 (不能在 C++ 命名空间内)。
@interface CtrvTrayDelegate : NSObject
@property(nonatomic, assign) void* impl;
@end

namespace ctrv {

namespace {

// 与 Linux/Windows 托盘图标一致: 蓝色圆底 + 白色 "CV", 暂停时灰色。
NSImage* make_icon_image(bool paused) {
    const CGFloat size = 16.0;
    NSImage* image = [[NSImage alloc] initWithSize:NSMakeSize(size, size)];
    [image lockFocus];
    const NSColor* circle = paused
                                ? [NSColor colorWithSRGBRed:0x88 / 255.0 green:0x88 / 255.0
                                                       blue:0x88 / 255.0 alpha:1.0]
                                : [NSColor colorWithSRGBRed:0x28 / 255.0 green:0x78 / 255.0
                                                       blue:0xC8 / 255.0 alpha:1.0];
    [circle set];
    NSBezierPath* path = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(1, 1, 14, 14)];
    [path fill];
    NSDictionary<NSString *, id>* attrs =
        @{NSFontAttributeName: [NSFont systemFontOfSize:7.5 weight:NSFontWeightBold],
          NSForegroundColorAttributeName: [NSColor whiteColor]};
    const NSString* text = @"CV";
    const NSSize text_size = [text sizeWithAttributes:attrs];
    [text drawAtPoint:NSMakePoint((size - text_size.width) / 2.0, (size - text_size.height) / 2.0)
       withAttributes:attrs];
    [image unlockFocus];
    return image;
}

} // namespace

struct TrayIcon::Impl {
    NSStatusItem* status_item = nullptr;
    NSMenu* menu = nullptr;
    NSMenuItem* status_label = nullptr;
    NSMenuItem* detail_label = nullptr;
    NSMenuItem* pause_item = nullptr;
    NSMenuItem* autostart_item = nullptr;
    NSMenuItem* version_item = nullptr;
    CtrvTrayDelegate* delegate = nullptr;
    UiAction pending_action = UiAction::NoAction;
    bool paused = false;
};



TrayIcon::TrayIcon() : impl_(new Impl) {}

TrayIcon::~TrayIcon() {
    destroy();
    delete impl_;
}

std::uint64_t TrayIcon::icon_window() const {
    if (!impl_->status_item) return 0;
    const NSWindow* window = impl_->status_item.button.window;
    return window ? static_cast<std::uint64_t>([window windowNumber]) : 0;
}

bool TrayIcon::create(const std::string& status, std::string& error) {
    @autoreleasepool {
        if (impl_->status_item) return true;
        NSStatusBar* bar = [NSStatusBar systemStatusBar];
        NSStatusItem* item = [bar statusItemWithLength:NSVariableStatusItemLength];
        if (!item) {
            error = "Cannot create status bar item (no menu bar available)";
            return false;
        }
        impl_->status_item = item;
        impl_->status_item.button.image = make_icon_image(false);
        impl_->status_item.button.toolTip = [NSString stringWithUTF8String:status.c_str()];

        NSMenu* menu = [[NSMenu alloc] initWithTitle:@"CTRV"];
        impl_->menu = menu;

        impl_->status_label = [[NSMenuItem alloc] initWithTitle:@"状态" action:nullptr
                                                    keyEquivalent:@""];
        impl_->status_label.enabled = NO;
        impl_->detail_label = [[NSMenuItem alloc] initWithTitle:@"" action:nullptr
                                                     keyEquivalent:@""];
        impl_->detail_label.enabled = NO;
        impl_->pause_item = [[NSMenuItem alloc] initWithTitle:@"暂停剪贴板同步"
                                                        action:@selector(pauseClicked:)
                                                 keyEquivalent:@""];
        impl_->autostart_item = [[NSMenuItem alloc] initWithTitle:@"登录时启动"
                                                           action:@selector(autostartClicked:)
                                                    keyEquivalent:@""];
        impl_->version_item = [[NSMenuItem alloc]
            initWithTitle:[NSString stringWithFormat:@"CTRV %s", CTRV_VERSION]
            action:nullptr keyEquivalent:@""];
        impl_->version_item.enabled = NO;

        impl_->delegate = [[CtrvTrayDelegate alloc] init];
        impl_->delegate.impl = impl_;
        impl_->pause_item.target = impl_->delegate;
        impl_->autostart_item.target = impl_->delegate;

        NSMenuItem* quit_item = [[NSMenuItem alloc] initWithTitle:@"退出 CTRV"
                                                           action:@selector(quitClicked:)
                                                    keyEquivalent:@"q"];
        quit_item.target = impl_->delegate;

        [menu addItem:impl_->status_label];
        [menu addItem:impl_->detail_label];
        [menu addItem:[NSMenuItem separatorItem]];
        [menu addItem:impl_->pause_item];
        [menu addItem:impl_->autostart_item];
        [menu addItem:[NSMenuItem separatorItem]];
        [menu addItem:quit_item];
        [menu addItem:impl_->version_item];

        item.menu = menu;
        poll(status, "", false, false);
    }
    return true;
}

UiAction TrayIcon::poll(const std::string& status, const std::string& detail,
                        bool paused, bool autostart) {
    if (!impl_->status_item) return UiAction::NoAction;
    @autoreleasepool {
        // 托盘事件 (菜单点击等) 靠主 runloop 分发。主循环是阻塞式轮询,
        // 这里每次推进一小段, 保证菜单交互及时。
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);

        impl_->status_label.title =
            [@"连接状态: " stringByAppendingString:[NSString stringWithUTF8String:status.c_str()]];
        impl_->detail_label.title = [NSString stringWithUTF8String:detail.c_str()];
        impl_->detail_label.hidden = detail.empty();
        impl_->pause_item.title = paused ? @"恢复剪贴板同步" : @"暂停剪贴板同步";
        impl_->autostart_item.state = autostart ? NSControlStateValueOn : NSControlStateValueOff;
        impl_->status_item.button.toolTip =
            [@"CTRV " stringByAppendingString:
                [NSString stringWithFormat:@"%s · %s", CTRV_VERSION, status.c_str()]];

        if (paused != impl_->paused) {
            impl_->paused = paused;
            impl_->status_item.button.image = make_icon_image(paused);
        }

        const UiAction action = impl_->pending_action;
        impl_->pending_action = UiAction::NoAction;
        return action;
    }
}

void TrayIcon::destroy() noexcept {
    if (!impl_->status_item) return;
    @autoreleasepool {
        [[NSStatusBar systemStatusBar] removeStatusItem:impl_->status_item];
        impl_->status_item = nullptr;
        impl_->menu = nullptr;
        impl_->status_label = nullptr;
        impl_->detail_label = nullptr;
        impl_->pause_item = nullptr;
        impl_->autostart_item = nullptr;
        impl_->version_item = nullptr;
        impl_->delegate = nullptr;
    }
}

namespace {

const char* kLaunchAgentLabel = "com.aerostone.ctrv";

std::filesystem::path launch_agent_file() {
    const char* home = std::getenv("HOME");
    return std::filesystem::u8path(home ? home : ".") / "Library" / "LaunchAgents" /
           (std::string(kLaunchAgentLabel) + ".plist");
}

std::string plist_escape(const std::string& value) {
    std::string out;
    for (char c : value) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out.push_back(c);
        }
    }
    return out;
}

} // namespace

bool set_autostart(bool enabled, const std::string& executable,
                   const std::string& config_path, std::string& error) {
    const std::filesystem::path file = launch_agent_file();
    std::error_code ec;
    if (!enabled) {
        std::filesystem::remove(file, ec);
        if (ec) {
            error = "Cannot remove LaunchAgent: " + ec.message();
            return false;
        }
        return true;
    }
    std::filesystem::create_directories(file.parent_path(), ec);
    if (ec) {
        error = "Cannot create LaunchAgents directory: " + ec.message();
        return false;
    }
    std::ostringstream plist;
    plist << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
          << "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
             "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
          << "<plist version=\"1.0\">\n"
          << "<dict>\n"
          << "  <key>Label</key><string>" << kLaunchAgentLabel << "</string>\n"
          << "  <key>ProgramArguments</key>\n"
          << "  <array>\n"
          << "    <string>" << plist_escape(executable) << "</string>\n"
          << "    <string>--config</string>\n"
          << "    <string>" << plist_escape(config_path) << "</string>\n"
          << "  </array>\n"
          << "  <key>RunAtLoad</key><true/>\n"
          << "  <key>KeepAlive</key><false/>\n"
          << "  <key>ProcessType</key><string>Interactive</string>\n"
          << "</dict>\n"
          << "</plist>\n";
    std::ofstream output(file, std::ios::trunc);
    if (!output) {
        error = "Cannot create LaunchAgent plist";
        return false;
    }
    output << plist.str();
    if (!output) {
        error = "Failed while writing LaunchAgent plist";
        return false;
    }
    return true;
}

bool install_desktop_entry(const std::string&, const std::string&, std::string&) { return true; }

bool is_autostart_enabled(const std::string&, const std::string&) {
    return std::filesystem::exists(launch_agent_file());
}

} // namespace ctrv

@implementation CtrvTrayDelegate
- (void)pauseClicked: (id)sender {
    (void)sender;
    auto* impl = static_cast<ctrv::TrayIcon::Impl*>(_impl);
    impl->pending_action = ctrv::UiAction::TogglePause;
}
- (void)autostartClicked: (id)sender {
    (void)sender;
    auto* impl = static_cast<ctrv::TrayIcon::Impl*>(_impl);
    impl->pending_action = ctrv::UiAction::ToggleAutostart;
}
- (void)quitClicked: (id)sender {
    (void)sender;
    auto* impl = static_cast<ctrv::TrayIcon::Impl*>(_impl);
    impl->pending_action = ctrv::UiAction::Quit;
}
@end
