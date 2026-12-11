#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include "ctrv/clipboard.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ctrv {
namespace {

#define CTRV_WNDPROC_MEMBER lpfn ## WndProc

std::wstring utf8_to_wide(const std::string& value) {
    if (value.empty()) return {};
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                          value.data(), static_cast<int>(value.size()),
                                          nullptr, 0);
    if (count <= 0) return {};
    std::wstring result(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), count);
    return result;
}

std::string wide_to_utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                                          value.data(), static_cast<int>(value.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (count <= 0) return {};
    std::string result(static_cast<std::size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), count, nullptr, nullptr);
    return result;
}

LRESULT CALLBACK clipboard_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

bool read_files(std::vector<std::string>& files) {
    HDROP drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
    if (!drop) return false;
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
    files.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        const UINT length = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring path(static_cast<std::size_t>(length) + 1, L'\0');
        if (!DragQueryFileW(drop, i, path.data(), length + 1)) return false;
        path.resize(length);
        auto utf8 = wide_to_utf8(path);
        if (utf8.empty()) return false;
        files.push_back(std::move(utf8));
    }
    return !files.empty();
}

} // namespace

struct Clipboard::Impl {
    HWND window = nullptr;
    std::wstring class_name;
    DWORD last_sequence = 0;
    DWORD last_written_sequence = 0;
    std::string owned_text;
    std::vector<std::wstring> owned_files;
};

Clipboard::Clipboard() : impl_(new Impl) {}
Clipboard::~Clipboard() {
    if (!impl_) return;
    if (impl_->window) {
        RemoveClipboardFormatListener(impl_->window);
        DestroyWindow(impl_->window);
    }
    if (!impl_->class_name.empty()) UnregisterClassW(impl_->class_name.c_str(), GetModuleHandleW(nullptr));
    delete impl_;
}

bool Clipboard::open(std::string& error) {
    if (impl_->window) return true;
    impl_->class_name = L"CTRVClipboardWindow";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.CTRV_WNDPROC_MEMBER = clipboard_window_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = impl_->class_name.c_str();
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        error = "Cannot register clipboard listener window";
        return false;
    }
    impl_->window = CreateWindowExW(0, impl_->class_name.c_str(), L"", 0,
                                    0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                    GetModuleHandleW(nullptr), impl_);
    if (!impl_->window) {
        error = "Cannot create clipboard listener window";
        return false;
    }
    if (!AddClipboardFormatListener(impl_->window)) {
        error = "Cannot register for clipboard updates";
        DestroyWindow(impl_->window);
        impl_->window = nullptr;
        return false;
    }
    // Baseline: content already on the clipboard at startup is not a change.
    impl_->last_sequence = GetClipboardSequenceNumber();
    return true;
}

void Clipboard::poll(const ChangeHandler& on_change) {
    if (!impl_->window) return;
    // Keep the listener window responsive. Detection itself is done via the
    // clipboard sequence number below, because WM_CLIPBOARDUPDATE delivery to
    // the message-only window has been observed to be unreliable.
    MSG message{};
    while (PeekMessageW(&message, impl_->window, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    const DWORD sequence = GetClipboardSequenceNumber();
    if (sequence == impl_->last_sequence || sequence == impl_->last_written_sequence) return;
    // The clipboard may be briefly held by another process; retry a few times.
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (!OpenClipboard(impl_->window)) {
            Sleep(25);
            continue;
        }
        ClipboardContent content;
        bool available = false;
        if (IsClipboardFormatAvailable(CF_HDROP)) {
            content.kind = ClipboardContent::Kind::Files;
            available = read_files(content.files);
        } else if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
            HANDLE handle = GetClipboardData(CF_UNICODETEXT);
            const auto* text = handle ? static_cast<const wchar_t*>(GlobalLock(handle)) : nullptr;
            if (text) {
                content.kind = ClipboardContent::Kind::Text;
                content.text = wide_to_utf8(text);
                GlobalUnlock(handle);
                available = true;
            }
        }
        CloseClipboard();
        impl_->last_sequence = sequence;
        if (available && on_change) on_change(content);
        return;
    }
    // Could not open the clipboard: keep the old sequence so the pending
    // change is retried on the next poll instead of being lost.
}

bool Clipboard::set_text(const std::string& text, std::string& error) {
    if (!impl_->window && !open(error)) return false;
    const auto wide = utf8_to_wide(text);
    if (!text.empty() && wide.empty()) {
        error = "Clipboard text is not valid UTF-8";
        return false;
    }
    const std::size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) {
        error = "Cannot allocate Windows clipboard memory";
        return false;
    }
    auto* destination = static_cast<wchar_t*>(GlobalLock(memory));
    if (!destination) {
        GlobalFree(memory);
        error = "Cannot lock Windows clipboard memory";
        return false;
    }
    if (!wide.empty()) std::memcpy(destination, wide.data(), wide.size() * sizeof(wchar_t));
    destination[wide.size()] = L'\0';
    GlobalUnlock(memory);
    if (!OpenClipboard(impl_->window)) {
        GlobalFree(memory);
        error = "Cannot open Windows clipboard";
        return false;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, memory)) {
        CloseClipboard();
        GlobalFree(memory);
        error = "Cannot set Windows clipboard text";
        return false;
    }
    CloseClipboard();
    impl_->owned_text = text;
    impl_->owned_files.clear();
    impl_->last_written_sequence = GetClipboardSequenceNumber();
    return true;
}

bool Clipboard::set_files(const std::vector<std::string>& paths, std::string& error) {
    if (!impl_->window && !open(error)) return false;
    if (paths.empty()) {
        error = "File clipboard list is empty";
        return false;
    }
    std::vector<std::wstring> wide_paths;
    std::size_t chars = 1;
    for (const auto& path : paths) {
        auto wide = utf8_to_wide(path);
        if (wide.empty()) {
            error = "A clipboard file path is not valid UTF-8";
            return false;
        }
        chars += wide.size() + 1;
        wide_paths.push_back(std::move(wide));
    }
    const std::size_t bytes = sizeof(DROPFILES) + chars * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!memory) {
        error = "Cannot allocate Windows file clipboard memory";
        return false;
    }
    auto* block = static_cast<unsigned char*>(GlobalLock(memory));
    if (!block) {
        GlobalFree(memory);
        error = "Cannot lock Windows file clipboard memory";
        return false;
    }
    auto* drop = reinterpret_cast<DROPFILES*>(block);
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    auto* destination = reinterpret_cast<wchar_t*>(block + sizeof(DROPFILES));
    for (const auto& path : wide_paths) {
        std::memcpy(destination, path.data(), path.size() * sizeof(wchar_t));
        destination += path.size();
        *destination++ = L'\0';
    }
    *destination = L'\0';
    GlobalUnlock(memory);

    if (!OpenClipboard(impl_->window)) {
        GlobalFree(memory);
        error = "Cannot open Windows clipboard";
        return false;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_HDROP, memory)) {
        CloseClipboard();
        GlobalFree(memory);
        error = "Cannot set Windows file clipboard";
        return false;
    }
    CloseClipboard();
    impl_->owned_text.clear();
    impl_->owned_files = std::move(wide_paths);
    impl_->last_written_sequence = GetClipboardSequenceNumber();
    return true;
}

} // namespace ctrv
