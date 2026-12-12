#include "ctrv/serial_port.hpp"

#include "test_check.hpp"
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
#include <string>
#include <unistd.h>

int main() {
    int master = -1;
    int slave = -1;
    char name[256]{};
    CHECK(openpty(&master, &slave, name, nullptr, nullptr) == 0);
    close(slave);

    ctrv::SerialPort port;
    ctrv::SerialSettings settings;
    settings.device = name;
    settings.baud_rate = 115200;
    std::string error;
    CHECK(port.open(settings, error));
    CHECK(port.is_open());

    const std::uint8_t outbound[] = {0, 1, 2, 0x7E, 0xFF};
    CHECK(port.write_all(outbound, sizeof(outbound), error));
    pollfd descriptor{master, POLLIN, 0};
    CHECK(poll(&descriptor, 1, 1000) == 1);
    std::uint8_t received[sizeof(outbound)]{};
    CHECK(read(master, received, sizeof(received)) == static_cast<ssize_t>(sizeof(outbound)));
    CHECK(std::memcmp(received, outbound, sizeof(outbound)) == 0);

    const std::uint8_t inbound[] = {9, 8, 7};
    CHECK(write(master, inbound, sizeof(inbound)) == static_cast<ssize_t>(sizeof(inbound)));
    std::uint8_t read_buffer[16]{};
    const int count = port.read(read_buffer, sizeof(read_buffer), 1000, error);
    CHECK(count == static_cast<int>(sizeof(inbound)));
    CHECK(std::memcmp(read_buffer, inbound, sizeof(inbound)) == 0);

    port.close();
    CHECK(!port.is_open());
    close(master);
    return 0;
}
