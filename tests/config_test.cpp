#include "ctrv/config.hpp"

#include <cassert>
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
    assert(ctrv::save_config(path.u8string(), expected, error));

    ctrv::AppConfig loaded;
    bool found = false;
    assert(ctrv::load_config(path.u8string(), loaded, found, error));
    assert(found);
    assert(loaded.serial.device == expected.serial.device);
    assert(loaded.serial.baud_rate == expected.serial.baud_rate);
    assert(loaded.serial.flow_control == expected.serial.flow_control);
    assert(loaded.cache_dir == expected.cache_dir);
    assert(loaded.autostart && !loaded.tray);

    std::filesystem::remove(path);
    loaded = {};
    assert(ctrv::load_config(path.u8string(), loaded, found, error));
    assert(!found);
    return 0;
}
