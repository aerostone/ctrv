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
    CHECK(setenv("XDG_DATA_HOME", root.c_str(), 1) == 0);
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
    CHECK(contents.find("Terminal=false") != std::string::npos);
    CHECK(contents.find("NoDisplay=true") != std::string::npos);
    // 应用入口：启动器可见、带图标，Exec 与自启动项一致。
    const auto app_entry = root / "applications" / "ctrv.desktop";
    std::ifstream app_input(app_entry);
    const std::string app_contents((std::istreambuf_iterator<char>(app_input)),
                                   std::istreambuf_iterator<char>());
    CHECK(app_contents.find("NoDisplay=false") != std::string::npos);
    CHECK(app_contents.find("Icon=ctrv") != std::string::npos);
    CHECK(app_contents.find("Terminal=false") != std::string::npos);
    CHECK(app_contents.find("Exec=\"/opt/CTRV App/ctrv%%client\"") != std::string::npos);
    CHECK(ctrv::set_autostart(false, executable, config, error));
    CHECK(!ctrv::is_autostart_enabled(executable, config));
    CHECK(std::filesystem::exists(app_entry));  // 应用入口保留
    std::filesystem::remove_all(root);
    return 0;
}
