#include "ctrv/clipboard.hpp"

#import <AppKit/AppKit.h>

#include <string>
#include <utility>
#include <vector>

namespace ctrv {

struct Clipboard::Impl {
    // NSPasteboard 是进程级全局对象, 没有需要打开的连接。变化检测靠
    // changeCount: 任何应用写入剪贴板都会让它自增。
    unsigned long last_change_count = 0;
    bool initialized = false;

    static ClipboardContent read_pasteboard() {
        ClipboardContent content;
        NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
        // 与 Linux/Windows 一致: 优先文件, 其次文本。
        const NSArray<Class>* classes = @[[NSURL class]];
        NSArray<id<NSPasteboardReading>>* objects =
            [pasteboard readObjectsForClasses:classes options:nil];
        if (objects.count > 0) {
            content.kind = ClipboardContent::Kind::Files;
            for (id<NSPasteboardReading> obj in objects) {
                if (![obj isKindOfClass:[NSURL class]]) continue;
                const NSString* path = [(NSURL*)obj path];
                if (path) content.files.emplace_back(std::string(path.UTF8String));
            }
            if (!content.files.empty()) return content;
        }
        const NSString* text = [pasteboard stringForType:NSPasteboardTypeString];
        if (text && [text length] > 0) {
            content.kind = ClipboardContent::Kind::Text;
            content.text = std::string(text.UTF8String);
        }
        return content;
    }
};

Clipboard::Clipboard() : impl_(new Impl) {}

Clipboard::~Clipboard() { delete impl_; }

bool Clipboard::open(std::string& error) {
    @autoreleasepool {
        (void)error;
        // 记录当前 changeCount, 启动前已存在的内容不视为变化。
        impl_->last_change_count = [[NSPasteboard generalPasteboard] changeCount];
        impl_->initialized = true;
    }
    return true;
}

void Clipboard::poll(const ChangeHandler& on_change) {
    if (!impl_->initialized || !on_change) return;
    @autoreleasepool {
        const unsigned long current = [[NSPasteboard generalPasteboard] changeCount];
        if (current == impl_->last_change_count) return;
        impl_->last_change_count = current;
        const ClipboardContent content = Impl::read_pasteboard();
        if (content.kind == ClipboardContent::Kind::Text) {
            on_change(content);
        } else if (!content.files.empty()) {
            on_change(content);
        }
    }
}

bool Clipboard::set_text(const std::string& text, std::string& error) {
    @autoreleasepool {
        (void)error;
        NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
        [pasteboard clearContents];
        [pasteboard setString:[NSString stringWithUTF8String:text.c_str()]
                       forType:NSPasteboardTypeString];
        // 把基线更新到我们自己写入后的值, 后续 poll 不会把这次写入当成
        // 外部变化 (防止同步回环)。
        impl_->last_change_count = [pasteboard changeCount];
        impl_->initialized = true;
    }
    return true;
}

bool Clipboard::set_files(const std::vector<std::string>& paths, std::string& error) {
    @autoreleasepool {
        if (paths.empty()) {
            error = "File clipboard list is empty";
            return false;
        }
        NSMutableArray<NSURL*>* urls = [NSMutableArray arrayWithCapacity:paths.size()];
        for (const auto& path : paths) {
            if (path.empty() || path[0] != '/') {
                error = "macOS file clipboard paths must be absolute";
                return false;
            }
            NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
            if (!url) {
                error = "Cannot convert path to file URL: " + path;
                return false;
            }
            [urls addObject:url];
        }
        NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
        [pasteboard clearContents];
        if (![pasteboard writeObjects:urls]) {
            error = "Could not write file URLs to pasteboard";
            return false;
        }
        impl_->last_change_count = [pasteboard changeCount];
        impl_->initialized = true;
    }
    return true;
}

} // namespace ctrv
