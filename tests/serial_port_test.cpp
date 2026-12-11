#include "ctrv/serial_port.hpp"

#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <string>
#include <unistd.h>

int main() {
    int master = -1;
    int slave = -1;
    char name[256]{};
    assert(openpty(&master, &slave, name, nullptr, nullptr) == 0);
    close(slave);

    ctrv::SerialPort port;
    ctrv::SerialSettings settings;
    settings.device = name;
    settings.baud_rate = 115200;
    std::string error;
    assert(port.open(settings, error));
    assert(port.is_open());

    const std::uint8_t outbound[] = {0, 1, 2, 0x7E, 0xFF};
    assert(port.write_all(outbound, sizeof(outbound), error));
    pollfd descriptor{master, POLLIN, 0};
    assert(poll(&descriptor, 1, 1000) == 1);
    std::uint8_t received[sizeof(outbound)]{};
    assert(read(master, received, sizeof(received)) == static_cast<ssize_t>(sizeof(outbound)));
    assert(std::memcmp(received, outbound, sizeof(outbound)) == 0);

    const std::uint8_t inbound[] = {9, 8, 7};
    assert(write(master, inbound, sizeof(inbound)) == static_cast<ssize_t>(sizeof(inbound)));
    std::uint8_t read_buffer[16]{};
    const int count = port.read(read_buffer, sizeof(read_buffer), 1000, error);
    assert(count == static_cast<int>(sizeof(inbound)));
    assert(std::memcmp(read_buffer, inbound, sizeof(inbound)) == 0);

    port.close();
    assert(!port.is_open());
    close(master);
    return 0;
}
