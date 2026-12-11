#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ctrv {

enum class FlowControl {
    None,
    Hardware,
};

struct SerialSettings {
    std::string device;
    unsigned int baud_rate = 115200;
    FlowControl flow_control = FlowControl::None;
};

struct SerialPortInfo {
    std::string device;
    std::string description;
};

std::vector<SerialPortInfo> enumerate_serial_ports();

class SerialPort {
public:
    SerialPort();
    ~SerialPort();
    SerialPort(SerialPort&&) noexcept;
    SerialPort& operator=(SerialPort&&) noexcept;
    SerialPort(const SerialPort&) = delete;
    SerialPort& operator=(const SerialPort&) = delete;

    bool open(const SerialSettings& settings, std::string& error);
    void close() noexcept;
    bool is_open() const noexcept;

    // Returns bytes read, 0 on timeout, or -1 on error.
    int read(std::uint8_t* data, std::size_t capacity, unsigned int timeout_ms,
             std::string& error);
    bool write_all(const std::uint8_t* data, std::size_t size, std::string& error);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ctrv
