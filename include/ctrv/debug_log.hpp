#pragma once

#include <fstream>
#include <string>

namespace ctrv {

std::string default_log_path();

class DebugLog {
public:
    bool open(const std::string& path, std::string& error);
    void write(const std::string& level, const std::string& message);
    const std::string& path() const noexcept { return path_; }

private:
    bool rotate(std::string& error);

    std::string path_;
    std::ofstream stream_;
};

} // namespace ctrv
