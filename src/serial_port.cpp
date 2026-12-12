#include "ctrv/serial_port.hpp"

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <devguid.h>
#include <setupapi.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace ctrv {

struct SerialPort::Impl {
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~Impl() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
#else
    int fd = -1;
    ~Impl() { if (fd >= 0) ::close(fd); }
#endif
};

namespace {

#ifdef _WIN32
std::string win_error(DWORD code) {
    char* message = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                        FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD length = FormatMessageA(flags, nullptr, code, 0,
                                        reinterpret_cast<char*>(&message), 0, nullptr);
    std::string result = length && message ? std::string(message, length)
                                           : "Windows error " + std::to_string(code);
    if (message) LocalFree(message);
    while (!result.empty() && (result.back() == '\r' || result.back() == '\n')) result.pop_back();
    return result;
}

bool set_baud(DCB& dcb, unsigned int baud, std::string& error) {
    switch (baud) {
        case 9600: dcb.BaudRate = CBR_9600; break;
        case 19200: dcb.BaudRate = CBR_19200; break;
        case 38400: dcb.BaudRate = CBR_38400; break;
        case 57600: dcb.BaudRate = CBR_57600; break;
        case 115200: dcb.BaudRate = CBR_115200; break;
        case 230400: dcb.BaudRate = 230400; break;
        case 460800: dcb.BaudRate = 460800; break;
        case 921600: dcb.BaudRate = 921600; break;
        default: error = "Unsupported baud rate"; return false;
    }
    return true;
}
#else
bool baud_constant(unsigned int baud, speed_t& result) {
    switch (baud) {
        case 9600: result = B9600; return true;
        case 19200: result = B19200; return true;
        case 38400: result = B38400; return true;
        case 57600: result = B57600; return true;
        case 115200: result = B115200; return true;
#ifdef B230400
        case 230400: result = B230400; return true;
#endif
#ifdef B460800
        case 460800: result = B460800; return true;
#endif
#ifdef B921600
        case 921600: result = B921600; return true;
#endif
        default: return false;
    }
}
#endif

} // namespace

std::vector<SerialPortInfo> enumerate_serial_ports() {
    std::vector<SerialPortInfo> ports;
#ifdef _WIN32
    const HDEVINFO devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS, nullptr, nullptr,
                                                  DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) return ports;

    for (DWORD index = 0;; ++index) {
        SP_DEVINFO_DATA device_info{};
        device_info.cbSize = sizeof(device_info);
        if (!SetupDiEnumDeviceInfo(devices, index, &device_info)) break;

        wchar_t friendly_name[512]{};
        DWORD property_type = 0;
        DWORD required = 0;
        SetupDiGetDeviceRegistryPropertyW(devices, &device_info, SPDRP_FRIENDLYNAME,
            &property_type, reinterpret_cast<PBYTE>(friendly_name), sizeof(friendly_name), &required);

        HKEY key = SetupDiOpenDevRegKey(devices, &device_info, DICS_FLAG_GLOBAL, 0,
                                        DIREG_DEV, KEY_QUERY_VALUE);
        if (key == INVALID_HANDLE_VALUE) continue;
        wchar_t port_name[64]{};
        DWORD value_type = 0;
        DWORD value_bytes = sizeof(port_name);
        const LONG result = RegQueryValueExW(key, L"PortName", nullptr, &value_type,
            reinterpret_cast<BYTE*>(port_name), &value_bytes);
        RegCloseKey(key);
        if (result != ERROR_SUCCESS || value_type != REG_SZ ||
            wcsncmp(port_name, L"COM", 3) != 0) continue;
        const wchar_t* digits = port_name + 3;
        const std::wstring number(digits);
        if (number.empty() || !std::all_of(number.begin(), number.end(),
                [](wchar_t value) { return value >= L'0' && value <= L'9'; })) continue;

        auto to_utf8 = [](const wchar_t* value) {
            const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1,
                                                    nullptr, 0, nullptr, nullptr);
            if (length <= 1) return std::string{};
            std::string result(static_cast<std::size_t>(length), '\0');
            WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1,
                                result.data(), length, nullptr, nullptr);
            result.pop_back();
            return result;
        };
        SerialPortInfo port{to_utf8(port_name), to_utf8(friendly_name)};
        if (!port.device.empty()) ports.push_back(std::move(port));
    }
    SetupDiDestroyDeviceInfoList(devices);
    std::sort(ports.begin(), ports.end(), [](const auto& left, const auto& right) {
        return std::stoul(left.device.substr(3)) < std::stoul(right.device.substr(3));
    });
#else
    namespace fs = std::filesystem;
    std::error_code error;
#ifdef __APPLE__
    // macOS: /dev/cu.* 是 "拨号" 设备 (连接时不等载波信号, 适合直连串口);
    // /dev/tty.* 是同一设备的镜像 (连接时等载波)。按 cu.* 优先枚举,
    // 没有对应 cu 条目的再用 tty.* 补全。
    std::set<std::string> covered;
    for (const char* prefix : {"cu.", "tty."}) {
        const fs::path dev("/dev");
        if (!fs::exists(dev, error) || error) break;
        for (fs::directory_iterator it(dev, error), end; !error && it != end;
             it.increment(error)) {
            const std::string name = it->path().filename().string();
            error.clear();
            if (name.rfind(prefix, 0) != 0 || !fs::is_character_file(it->path(), error)) {
                continue;
            }
            const std::string base = name.substr(std::strlen(prefix));
            if (std::strcmp(prefix, "tty.") == 0 && covered.count(base)) continue;
            covered.insert(base);
            ports.push_back({it->path().u8string(), name});
        }
        error.clear();
    }
#else
    const fs::path by_id("/dev/serial/by-id");
    if (fs::exists(by_id, error) && !error) {
        for (fs::directory_iterator it(by_id, error), end; !error && it != end; it.increment(error)) {
            ports.push_back({it->path().u8string(), it->path().filename().u8string()});
        }
    }
    error.clear();
    const fs::path dev("/dev");
    if (fs::exists(dev, error) && !error) {
        for (fs::directory_iterator it(dev, error), end; !error && it != end; it.increment(error)) {
            const auto name = it->path().filename().string();
            const bool serial_name = name.rfind("ttyUSB", 0) == 0 || name.rfind("ttyACM", 0) == 0 ||
                                     name.rfind("ttyS", 0) == 0 || name.rfind("ttyAMA", 0) == 0 ||
                                     name.rfind("rfcomm", 0) == 0;
            if (serial_name && fs::is_character_file(it->path(), error)) {
                ports.push_back({it->path().u8string(), name});
            }
            error.clear();
        }
    }
#endif
    std::sort(ports.begin(), ports.end(), [](const auto& left, const auto& right) {
        return left.device < right.device;
    });
    ports.erase(std::unique(ports.begin(), ports.end(), [](const auto& left, const auto& right) {
        return left.device == right.device;
    }), ports.end());
#endif
    return ports;
}

SerialPort::SerialPort() : impl_(new Impl) {}
SerialPort::~SerialPort() { close(); }
SerialPort::SerialPort(SerialPort&&) noexcept = default;
SerialPort& SerialPort::operator=(SerialPort&&) noexcept = default;

bool SerialPort::open(const SerialSettings& settings, std::string& error) {
    close();
    if (settings.device.empty()) {
        error = "Serial device path is empty";
        return false;
    }

#ifdef _WIN32
    std::string path = settings.device;
    if (path.rfind("\\\\.\\", 0) != 0) path = "\\\\.\\" + path;
    impl_->handle = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (impl_->handle == INVALID_HANDLE_VALUE) {
        error = "Cannot open " + settings.device + ": " + win_error(GetLastError());
        return false;
    }

    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(impl_->handle, &dcb)) {
        error = "Cannot read serial settings: " + win_error(GetLastError());
        close();
        return false;
    }
    if (!set_baud(dcb, settings.baud_rate, error)) {
        close();
        return false;
    }
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = settings.flow_control == FlowControl::Hardware;
    dcb.fRtsControl = settings.flow_control == FlowControl::Hardware ? RTS_CONTROL_HANDSHAKE
                                                                    : RTS_CONTROL_ENABLE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    if (!SetCommState(impl_->handle, &dcb)) {
        error = "Cannot configure serial port: " + win_error(GetLastError());
        close();
        return false;
    }

    COMMTIMEOUTS timeouts{};
    timeouts.ReadIntervalTimeout = MAXDWORD;
    timeouts.ReadTotalTimeoutConstant = 50;
    timeouts.ReadTotalTimeoutMultiplier = 0;
    timeouts.WriteTotalTimeoutConstant = 5000;
    timeouts.WriteTotalTimeoutMultiplier = 100;
    if (!SetCommTimeouts(impl_->handle, &timeouts)) {
        error = "Cannot configure serial timeouts: " + win_error(GetLastError());
        close();
        return false;
    }
    PurgeComm(impl_->handle, PURGE_RXCLEAR | PURGE_TXCLEAR);
#else
    speed_t speed{};
    if (!baud_constant(settings.baud_rate, speed)) {
        error = "Unsupported baud rate";
        return false;
    }

    impl_->fd = ::open(settings.device.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (impl_->fd < 0) {
        error = "Cannot open " + settings.device + ": " + std::strerror(errno);
        return false;
    }

    termios options{};
    if (tcgetattr(impl_->fd, &options) != 0) {
        error = "Cannot read serial settings: " + std::string(std::strerror(errno));
        close();
        return false;
    }
    cfmakeraw(&options);
    options.c_cflag &= ~(CSIZE | PARENB | CSTOPB);
    options.c_cflag |= CS8 | CLOCAL | CREAD;
    options.c_iflag &= ~(INPCK | ISTRIP);
    options.c_cc[VMIN] = 0;
    options.c_cc[VTIME] = 0;
    if (settings.flow_control == FlowControl::Hardware) {
#ifdef CRTSCTS
        options.c_cflag |= CRTSCTS;
#else
        error = "Hardware flow control is unavailable on this platform";
        close();
        return false;
#endif
    } else {
#ifdef CRTSCTS
        options.c_cflag &= ~CRTSCTS;
#endif
    }
    options.c_iflag &= ~(IXON | IXOFF | IXANY);

    if (cfsetispeed(&options, speed) != 0 || cfsetospeed(&options, speed) != 0 ||
        tcsetattr(impl_->fd, TCSANOW, &options) != 0) {
        error = "Cannot configure serial port: " + std::string(std::strerror(errno));
        close();
        return false;
    }
    tcflush(impl_->fd, TCIOFLUSH);
#endif
    return true;
}

void SerialPort::close() noexcept {
    if (!impl_) return;
#ifdef _WIN32
    if (impl_->handle != INVALID_HANDLE_VALUE) {
        CloseHandle(impl_->handle);
        impl_->handle = INVALID_HANDLE_VALUE;
    }
#else
    if (impl_->fd >= 0) {
        ::close(impl_->fd);
        impl_->fd = -1;
    }
#endif
}

bool SerialPort::is_open() const noexcept {
    if (!impl_) return false;
#ifdef _WIN32
    return impl_->handle != INVALID_HANDLE_VALUE;
#else
    return impl_->fd >= 0;
#endif
}

int SerialPort::read(std::uint8_t* data, std::size_t capacity, unsigned int timeout_ms,
                     std::string& error) {
    if (!is_open() || !data || capacity == 0) {
        error = "Serial port is not open or read buffer is invalid";
        return -1;
    }
#ifdef _WIN32
    COMMTIMEOUTS timeouts{};
    if (!GetCommTimeouts(impl_->handle, &timeouts)) {
        error = win_error(GetLastError());
        return -1;
    }
    timeouts.ReadTotalTimeoutConstant = timeout_ms;
    if (!SetCommTimeouts(impl_->handle, &timeouts)) {
        error = win_error(GetLastError());
        return -1;
    }
    DWORD read_count = 0;
    const DWORD request = static_cast<DWORD>(std::min<std::size_t>(capacity, MAXDWORD));
    if (!ReadFile(impl_->handle, data, request, &read_count, nullptr)) {
        error = win_error(GetLastError());
        return -1;
    }
    return static_cast<int>(read_count);
#else
    pollfd descriptor{impl_->fd, POLLIN, 0};
    int ready;
    do {
        ready = poll(&descriptor, 1, static_cast<int>(timeout_ms));
    } while (ready < 0 && errno == EINTR);
    if (ready == 0) return 0;
    if (ready < 0 || (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL))) {
        error = ready < 0 ? std::strerror(errno) : "Serial device disconnected";
        return -1;
    }
    const ssize_t count = ::read(impl_->fd, data, capacity);
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
    if (count < 0) {
        error = std::strerror(errno);
        return -1;
    }
    return static_cast<int>(count);
#endif
}

bool SerialPort::write_all(const std::uint8_t* data, std::size_t size, std::string& error) {
    if (!is_open() || (!data && size != 0)) {
        error = "Serial port is not open or write buffer is invalid";
        return false;
    }
    std::size_t written = 0;
    while (written < size) {
#ifdef _WIN32
        DWORD count = 0;
        const DWORD request = static_cast<DWORD>(std::min<std::size_t>(size - written, MAXDWORD));
        if (!WriteFile(impl_->handle, data + written, request, &count, nullptr)) {
            error = win_error(GetLastError());
            return false;
        }
        if (count == 0) {
            error = "Serial write timed out";
            return false;
        }
#else
        const ssize_t count = ::write(impl_->fd, data + written, size - written);
        if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            pollfd descriptor{impl_->fd, POLLOUT, 0};
            if (poll(&descriptor, 1, 5000) <= 0) {
                error = "Serial write timed out";
                return false;
            }
            continue;
        }
        if (count < 0) {
            error = std::strerror(errno);
            return false;
        }
        if (count == 0) {
            error = "Serial write returned no data";
            return false;
        }
#endif
        written += static_cast<std::size_t>(count);
    }
    return true;
}

} // namespace ctrv
