#include "ctrv/config.hpp"

#include "test_check.hpp"
#include <filesystem>
#include <string>

int main() {
    const auto path = std::filesystem::temp_directory_path() /
                      std::filesystem::u8path("ctrv-config-test.conf");
    ctrv::AppConfig expected;
    expected.serial.device = "/dev/serial by id/tty\"one";
    expected.serial.baud_rate = 230400;
    expected.serial.flow_control = ctrv::FlowControl::Hardware;
    expected.cache_dir = "/tmp/ctrv cache\\incoming";
    expected.autostart = true;
    expected.tray = false;
    std::string error;
    CHECK(ctrv::save_config(path.u8string(), expected, error));

    ctrv::AppConfig loaded;
    bool found = false;
    CHECK(ctrv::load_config(path.u8string(), loaded, found, error));
    CHECK(found);
    CHECK(loaded.serial.device == expected.serial.device);
    CHECK(loaded.serial.baud_rate == expected.serial.baud_rate);
    CHECK(loaded.serial.flow_control == expected.serial.flow_control);
    CHECK(loaded.cache_dir == expected.cache_dir);
    CHECK(loaded.autostart && !loaded.tray);

    std::filesystem::remove(path);
    loaded = {};
    CHECK(ctrv::load_config(path.u8string(), loaded, found, error));
    CHECK(!found);
    return 0;
}
