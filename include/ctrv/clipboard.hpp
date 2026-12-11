#pragma once

#include <functional>
#include <string>
#include <vector>

namespace ctrv {

struct ClipboardContent {
    enum class Kind { Text, Files } kind = Kind::Text;
    std::string text;
    std::vector<std::string> files;
};

class Clipboard {
public:
    using ChangeHandler = std::function<void(const ClipboardContent&)>;

    Clipboard();
    ~Clipboard();
    Clipboard(const Clipboard&) = delete;
    Clipboard& operator=(const Clipboard&) = delete;

    bool open(std::string& error);
    // Polls for X11 owner/request events; use from the application's main thread.
    void poll(const ChangeHandler& on_change);
    bool set_text(const std::string& text, std::string& error);
    bool set_files(const std::vector<std::string>& paths, std::string& error);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace ctrv
