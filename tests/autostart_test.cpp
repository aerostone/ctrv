#include "ctrv/runtime_ui.hpp"

#include "test_check.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      std::filesystem::u8path("ctrv autostart-test");
    std::filesystem::create_directories(root);
    CHECK(setenv("XDG_CONFIG_HOME", root.c_str(), 1) == 0);
    const std::string executable = "/opt/CTRV App/ctrv%client";
    const std::string config = "/home/user/配置/ctrv.conf";
    std::string error;
    CHECK(ctrv::set_autostart(true, executable, config, error));
    CHECK(ctrv::is_autostart_enabled(executable, config));
    const auto entry = root / "autostart" / "ctrv.desktop";
    std::ifstream input(entry);
    const std::string contents((std::istreambuf_iterator<char>(input)),
                               std::istreambuf_iterator<char>());
    CHECK(contents.find("Exec=\"/opt/CTRV App/ctrv%%client\" --config \"/home/user/配置/ctrv.conf\"") !=
           std::string::npos);
    CHECK(ctrv::set_autostart(false, executable, config, error));
    CHECK(!ctrv::is_autostart_enabled(executable, config));
    std::filesystem::remove_all(root);
    return 0;
}
