#include "ctrv/clipboard.hpp"
#include "ctrv/config.hpp"
#include "ctrv/daemon.hpp"
#include "ctrv/debug_log.hpp"
#include "ctrv/file_transfer.hpp"
#include "ctrv/protocol.hpp"
#include "ctrv/runtime_ui.hpp"
#include "ctrv/serial_port.hpp"

#include <array>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#endif

namespace {

volatile std::sig_atomic_t running = 1;
ctrv::DebugLog* active_log = nullptr;
void handle_signal(int) { running = 0; }

void print_usage() {
    std::cout << "Usage: ctrv [--config <file>] [--port <COMx|/dev/tty*>] [--baud <rate>]\n"
                 "       [--flow none|hardware] [--cache <path>] [--no-tray]\n"
                 "       [--daemon | --foreground] [--quit | --status]\n"
                 "       ctrv --install-autostart | --remove-autostart\n"
                 "       ctrv --write-config | --list-ports | --help\n"
                 "       ctrv --debug [--log <file>]\n"
                 "\n"
                 "首次运行会生成配置文件并显示设置步骤。\n"
                 "保存串口: ctrv --port <COMx|/dev/tty*> --write-config\n"
                 "安装登录启动: ctrv --install-autostart [--port <device>]\n"
                 "移除登录启动: ctrv --remove-autostart\n"
                 "Linux 默认守护进程运行（关终端不退出）: ctrv [--foreground] [--quit] [--status]\n"
                 "调试日志: ctrv --debug [--log <file>]\n";
}

void print_serial_ports() {
    const auto ports = ctrv::enumerate_serial_ports();
    if (ports.empty()) {
        std::cout << "未发现可用串口。请连接串口设备后重试。\n";
        return;
    }
    std::cout << "发现以下串口:\n";
    for (const auto& port : ports) {
        std::cout << "  " << port.device;
        if (!port.description.empty() && port.description != port.device) {
            std::cout << " - " << port.description;
        }
        std::cout << "\n";
    }
}

void print_port_setup(const std::string& config_path, bool first_run) {
    if (first_run) std::cout << "\nCTRV 配置文件已创建，请设置串口后启动。\n";
    else std::cout << "\n尚未配置串口。\n";
    std::cout << "配置文件: " << config_path << "\n"
                 "设置并保存端口，例如:\n"
                 "  Linux:   ctrv --port /dev/ttyUSB0 --write-config\n"
                 "  Windows: ctrv.exe --port COM3 --write-config\n"
                 "然后运行 ctrv（Windows 运行 ctrv.exe）。\n"
                 "也可用一条命令保存端口并安装登录启动:\n"
                 "  ctrv --port <设备名> --install-autostart\n";
    print_serial_ports();
    std::cout << "查看串口列表: ctrv --list-ports\n";
}

std::string executable_path() {
#ifdef _WIN32
    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, path.data(), static_cast<int>(length),
                                          nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, path.data(), static_cast<int>(length), result.data(),
                        bytes, nullptr, nullptr);
    return result;
#else
    std::vector<char> path(4096);
    const auto length = readlink("/proc/self/exe", path.data(), path.size() - 1);
    if (length <= 0) return {};
    return std::string(path.data(), static_cast<std::size_t>(length));
#endif
}

std::string default_cache_dir() {
#ifdef _WIN32
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    const wchar_t* variable = L"LOCALAPPDATA";
    if (length == 0) {
        variable = L"TEMP";
        length = GetEnvironmentVariableW(variable, nullptr, 0);
    }
    if (length == 0) return ".\\CTRV\\received";
    std::vector<wchar_t> base(length);
    if (!GetEnvironmentVariableW(variable, base.data(), length)) return ".\\CTRV\\received";
    return (std::filesystem::path(base.data()) / L"CTRV" / L"received").u8string();
#else
    const char* base = std::getenv("XDG_CACHE_HOME");
    if (!base || !*base) {
        base = std::getenv("HOME");
        return std::string(base ? base : ".") + "/.cache/ctrv/received";
    }
    return std::string(base) + "/ctrv/received";
#endif
}

bool parse_uint(const std::string& text, unsigned int& result) {
    try {
        std::size_t used = 0;
        const auto value = std::stoul(text, &used);
        if (used != text.size() || value > std::numeric_limits<unsigned int>::max()) return false;
        result = static_cast<unsigned int>(value);
        return true;
    } catch (...) {
        return false;
    }
}

ctrv::Frame make_frame(const ctrv::Frame& identity, ctrv::MessageType type,
                       std::uint64_t event_id = 0) {
    ctrv::Frame frame = identity;
    frame.type = type;
    frame.event_id = event_id;
    frame.sequence = 0;
    frame.payload.clear();
    return frame;
}

bool send_frame(ctrv::SerialPort& serial, const ctrv::Frame& frame, std::string& error) {
    const auto bytes = ctrv::encode_frame(frame);
    if (bytes.empty()) {
        error = "Frame exceeds the protocol size limit";
        return false;
    }
    return serial.write_all(bytes.data(), bytes.size(), error);
}

ctrv::Frame make_ack(const ctrv::Frame& identity, const ctrv::Frame& received) {
    auto ack = make_frame(identity, ctrv::MessageType::Ack, received.event_id);
    ack.sequence = received.sequence;
    ack.payload.push_back(static_cast<std::uint8_t>(received.type));
    return ack;
}

void report_error(const std::string& message) {
    std::cerr << "ctrv: " << message << '\n';
    if (active_log) active_log->write("ERROR", message);
}

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    // All user-facing narrow string literals are UTF-8. Match the attached
    // console code page so Chinese text is rendered correctly on Windows.
    SetConsoleOutputCP(CP_UTF8);
#endif
    ctrv::AppConfig config;
    config.serial.baud_rate = 115200;
    config.cache_dir = default_cache_dir();
    std::string config_path = ctrv::default_config_path();
    bool list_ports = false;
    bool debug_enabled = false;
    bool foreground = false;
    bool quit_daemon = false;
    bool show_status = false;
    std::string log_path;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--help" || std::string(argv[i]) == "-h") {
            print_usage();
            return 0;
        }
        if (std::string(argv[i]) == "--config") {
            if (i + 1 >= argc) { print_usage(); return 2; }
            config_path = argv[++i];
        } else if (std::string(argv[i]) == "--list-ports") {
            list_ports = true;
        } else if (std::string(argv[i]) == "--debug") {
            debug_enabled = true;
        } else if (std::string(argv[i]) == "--log") {
            if (i + 1 >= argc) { print_usage(); return 2; }
            debug_enabled = true;
            log_path = argv[++i];
        } else if (std::string(argv[i]) == "--foreground" || std::string(argv[i]) == "--no-daemon") {
            foreground = true;
        } else if (std::string(argv[i]) == "--daemon") {
            foreground = false;
        } else if (std::string(argv[i]) == "--quit" || std::string(argv[i]) == "--stop") {
            quit_daemon = true;
        } else if (std::string(argv[i]) == "--status") {
            show_status = true;
        }
    }
    if (quit_daemon) {
        std::string err;
        pid_t pid = 0;
        if (!ctrv::is_daemon_running(ctrv::default_pid_file(), pid)) {
            std::cout << "ctrv is not running\n";
            return 0;
        }
        if (!ctrv::stop_daemon(ctrv::default_pid_file(), err)) { report_error(err); return 1; }
        std::cout << "ctrv stopped (pid " << pid << ")\n";
        return 0;
    }
    if (show_status) {
        pid_t pid = 0;
        if (ctrv::is_daemon_running(ctrv::default_pid_file(), pid)) {
            std::cout << "ctrv is running (pid " << pid << ")\n";
            return 0;
        }
        std::cout << "ctrv is not running\n";
        return 0;
    }
    if (list_ports) {
        print_serial_ports();
        return 0;
    }
    std::string error;
    ctrv::DebugLog debug_log;
    if (debug_enabled) {
        if (!debug_log.open(log_path, error)) {
            report_error(error);
            return 1;
        }
        active_log = &debug_log;
        debug_log.write("INFO", "process started; config=" + config_path);
        std::cout << "Debug log: " << debug_log.path() << '\n';
    }
    bool config_found = false;
    if (!ctrv::load_config(config_path, config, config_found, error)) {
        report_error(error);
        return 2;
    }
    if (debug_enabled) {
        debug_log.write("INFO", "config loaded=" + std::string(config_found ? "yes" : "no") +
            "; port=" + (config.serial.device.empty() ? "<unset>" : config.serial.device) +
            "; baud=" + std::to_string(config.serial.baud_rate) +
            "; flow=" + (config.serial.flow_control == ctrv::FlowControl::Hardware ? "hardware" : "none") +
            "; tray=" + (config.tray ? "enabled" : "disabled"));
    }
    if (!config_found) {
        if (!ctrv::save_config(config_path, config, error)) {
            report_error(error);
            return 1;
        }
        std::cout << "Created config file: " << config_path << '\n';
    }

    bool install_startup = false;
    bool remove_startup = false;
    bool write_config = false;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--config") { ++i; continue; }
        if (argument == "--debug") continue;
        if (argument == "--log") { ++i; continue; }
        if (argument == "--list-ports" || argument == "--quit" || argument == "--stop" ||
            argument == "--status") continue;
        if (argument == "--foreground" || argument == "--no-daemon") { foreground = true; continue; }
        if (argument == "--daemon") { config.daemon = true; foreground = false; continue; }
        if ((argument == "--port" || argument == "--baud" || argument == "--flow" ||
             argument == "--cache") && i + 1 >= argc) {
            print_usage();
            return 2;
        }
        if (argument == "--port") {
            config.serial.device = argv[++i];
        } else if (argument == "--baud") {
            if (!parse_uint(argv[++i], config.serial.baud_rate)) {
                report_error("invalid baud rate");
                return 2;
            }
        } else if (argument == "--flow") {
            const std::string flow = argv[++i];
            if (flow == "none") config.serial.flow_control = ctrv::FlowControl::None;
            else if (flow == "hardware") config.serial.flow_control = ctrv::FlowControl::Hardware;
            else { report_error("flow must be none or hardware"); return 2; }
        } else if (argument == "--cache") {
            config.cache_dir = argv[++i];
        } else if (argument == "--no-tray") {
            config.tray = false;
        } else if (argument == "--tray") {
            config.tray = true;
        } else if (argument == "--install-autostart") {
            install_startup = true;
        } else if (argument == "--remove-autostart") {
            remove_startup = true;
        } else if (argument == "--write-config") {
            write_config = true;
        } else {
            print_usage();
            return 2;
        }
    }
    if (install_startup && remove_startup) {
        report_error("choose either --install-autostart or --remove-autostart");
        return 2;
    }
    if (install_startup && config.serial.device.empty()) {
        report_error("set 'port' in the config before enabling login startup");
        return 2;
    }
    if (write_config || install_startup || remove_startup) {
        config.autostart = install_startup || (config.autostart && !remove_startup);
        if (!ctrv::save_config(config_path, config, error)) {
            report_error(error);
            return 1;
        }
        if (install_startup || remove_startup) {
            const auto executable = executable_path();
            if (executable.empty() || !ctrv::set_autostart(install_startup, executable, config_path, error)) {
                report_error(executable.empty() ? "cannot determine executable path" : error);
                return 1;
            }
        }
        if (debug_enabled) debug_log.write("INFO", "configuration/startup command completed");
        if (write_config) std::cout << "Saved config: " << config_path << '\n';
        return 0;
    }
    if (config.serial.device.empty()) {
        print_port_setup(config_path, !config_found);
        return config_found ? 2 : 0;
    }
    if (config.cache_dir.empty()) config.cache_dir = default_cache_dir();
    if (config.autostart) {
        const auto executable = executable_path();
        if (!executable.empty() && !ctrv::set_autostart(true, executable, config_path, error)) {
            report_error(error);
        }
    }
    const auto& settings = config.serial;
    const std::string& cache_dir = config.cache_dir;
    if (settings.device.empty()) {
        print_usage();
        return 2;
    }

#if defined(__linux__)
    // Linux 桌面小工具：默认守护进程。父进程 fork 后立即返回 0，
    // 子进程脱离终端（setsid + /dev/null），关终端不再杀死它。
    // --foreground / daemon=false 时留在终端，Ctrl+C 退出。
    int single_instance_fd = -1;
    if (!foreground && config.daemon) {
        pid_t child = 0;
        if (!ctrv::daemonize(error, child)) { report_error(error); return 1; }
        // 守护子进程：继续往下走主循环；父进程只等它写好 pid 文件。
        if (::getpid() != child) {
            for (int i = 0; i < 100; ++i) {
                pid_t reported = 0;
                if (ctrv::is_daemon_running(ctrv::default_pid_file(), reported) && reported == child) {
                    std::cout << "ctrv started in background (pid " << child << ")\n"
                                 "  tray icon in the desktop panel; ctrv --quit to stop\n";
                    return 0;
                }
                if (::kill(child, 0) != 0) {
                    pid_t reported = 0;
                    if (ctrv::is_daemon_running(ctrv::default_pid_file(), reported) && reported != child) {
                        std::cout << "ctrv already running (pid " << reported << ")\n";
                        return 0;
                    }
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            report_error("daemon exited before startup (check --debug log)");
            return 1;
        }
    }
    {
        pid_t existing = 0;
        if (!ctrv::acquire_single_instance(ctrv::default_pid_file(), single_instance_fd, existing, error)) {
            if (existing > 1) {
                std::cout << "ctrv already running (pid " << existing << ")\n";
                return 0;
            }
            report_error(error);
            return 1;
        }
    }
#endif
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
#ifndef _WIN32
    std::signal(SIGHUP, handle_signal);
#endif

    ctrv::SerialPort serial;
    if (!serial.open(settings, error)) {
        report_error(error);
        if (debug_enabled) debug_log.write("WARN", "serial port not available yet: " + error +
                                           "; keeping the app running and retrying in the background");
    } else if (debug_enabled) {
        debug_log.write("INFO", "serial port opened: " + settings.device);
    }
    // 注意: TrayIcon 必须在 Clipboard 之前创建。TrayIcon::create 的 Xft ABI
    // 探测会在 fork 出的子进程里开自己的 X 连接; 若父进程已持有 Xlib 连接
    // (剪贴板), fork 后子进程的 Xlib 状态被污染, 探测会误判失败导致 CJK
    // 字体回退 (托盘中文变豆腐块)。
    ctrv::TrayIcon tray;
    if (config.tray && !tray.create("等待对端", error)) {
        report_error("tray unavailable: " + error);
    }
    ctrv::Clipboard clipboard;
    if (!clipboard.open(error)) { report_error(error); return 1; }
    if (debug_enabled) debug_log.write("INFO", "clipboard listener initialized");

    ctrv::Frame identity;
    identity.type = ctrv::MessageType::Hello;
    std::random_device random;
    for (auto& byte : identity.device_id) byte = static_cast<std::uint8_t>(random());

    ctrv::StreamDecoder decoder;
    ctrv::FileTransferSender sender;
    ctrv::FileTransferReceiver receiver;
    std::optional<ctrv::ClipboardContent> pending_local;
    std::uint64_t local_revision = 0;
    std::uint64_t next_event_id = 1;
    std::uint64_t latest_remote_event = 0;
    std::array<std::uint8_t, ctrv::kDeviceIdSize> peer_device_id{};
    bool have_peer_id = false;
    bool peer_ready = false;
    bool paused = false;
    std::uint64_t last_completed_remote_event = 0;
    std::optional<ctrv::Frame> awaiting_ack;
    auto ack_sent_at = std::chrono::steady_clock::time_point{};
    unsigned int ack_retries = 0;
    auto last_hello = std::chrono::steady_clock::time_point{};
    auto last_peer_frame_at = std::chrono::steady_clock::time_point{};
    auto last_serial_retry = std::chrono::steady_clock::time_point{};
    const auto serial_retry_interval = std::chrono::seconds(5);
    auto reset_peer_state = [&]() {
        peer_ready = false;
        have_peer_id = false;
        latest_remote_event = 0;
        last_completed_remote_event = 0;
        last_peer_frame_at = std::chrono::steady_clock::time_point{};
        awaiting_ack.reset();
        sender.cancel();
        receiver.cancel();
    };
    // 串口不可用 (未接线登录、或设备刚断开) 时关闭句柄并清空在途状态, 由主循环
    // 周期性重试打开; 进程保持驻留, 托盘继续显示 "串口已断开"。
    auto drop_serial = [&]() {
        serial.close();
        reset_peer_state();
    };

    if (serial.is_open()) {
        std::cout << "ctrv listening on " << settings.device << " at "
                  << settings.baud_rate << " baud; Ctrl+C to stop\n";
    } else {
        std::cout << "ctrv waiting for " << settings.device << " at "
                  << settings.baud_rate << " baud; retrying every 5 s\n";
    }
    if (debug_enabled) debug_log.write("INFO", "clipboard bridge loop started");

    while (running) {
        error.clear();
        const auto now = std::chrono::steady_clock::now();
        if (!paused) {
            clipboard.poll([&](const ctrv::ClipboardContent& content) {
                pending_local = content;
                ++local_revision;
                if (debug_enabled) {
                    if (content.kind == ctrv::ClipboardContent::Kind::Text) {
                        debug_log.write("INFO", "local text copied; bytes=" +
                            std::to_string(content.text.size()));
                    } else {
                        debug_log.write("INFO", "local file list copied; count=" +
                            std::to_string(content.files.size()));
                    }
                }
            });
        }

        // 串口不可用时每 5 秒重试打开, 不再退出进程, 托盘保持 "串口已断开"。
        if (!serial.is_open() &&
            (last_serial_retry.time_since_epoch().count() == 0 ||
             now - last_serial_retry >= serial_retry_interval)) {
            last_serial_retry = now;
            if (serial.open(settings, error)) {
                if (debug_enabled) debug_log.write("INFO", "serial port connected: " + settings.device);
                reset_peer_state();
            } else if (debug_enabled) {
                debug_log.write("WARN", "serial port retry failed: " + error);
            }
        }
        std::array<std::uint8_t, 8192> input{};
        const int count = serial.is_open()
                              ? serial.read(input.data(), input.size(), 10, error)
                              : 0;
        if (count < 0) {
            report_error(error);
            drop_serial();
        }
        if (count > 0) {
            const auto frames = decoder.feed(input.data(), static_cast<std::size_t>(count));
            for (const auto& frame : frames) {
                if (frame.device_id == identity.device_id) continue;
                if (frame.type != ctrv::MessageType::Hello &&
                    frame.type != ctrv::MessageType::HelloAck &&
                    (!have_peer_id || frame.device_id != peer_device_id)) continue;
                last_peer_frame_at = std::chrono::steady_clock::now();
                if (frame.type == ctrv::MessageType::Hello ||
                    frame.type == ctrv::MessageType::HelloAck) {
                    if (!have_peer_id || peer_device_id != frame.device_id) {
                        peer_device_id = frame.device_id;
                        have_peer_id = true;
                        latest_remote_event = 0;
                        last_completed_remote_event = 0;
                        receiver.cancel();
                        sender.cancel();
                        awaiting_ack.reset();
                    }
                }
                if (frame.type == ctrv::MessageType::Hello) {
                    if (debug_enabled && !peer_ready) debug_log.write("INFO", "peer hello received");
                    peer_ready = true;
                    if (!send_frame(serial, make_frame(identity, ctrv::MessageType::HelloAck), error)) {
                        report_error(error);
                        running = 0;
                        break;
                    }
                } else if (frame.type == ctrv::MessageType::HelloAck) {
                    if (debug_enabled && !peer_ready) debug_log.write("INFO", "peer handshake acknowledged");
                    peer_ready = true;
                } else if (frame.type == ctrv::MessageType::Text) {
                    if (paused) continue;
                    if (frame.event_id <= latest_remote_event) continue;
                    latest_remote_event = frame.event_id;
                    std::string text(frame.payload.begin(), frame.payload.end());
                    if (debug_enabled) debug_log.write("INFO", "remote text received; bytes=" +
                        std::to_string(text.size()));
                    if (!clipboard.set_text(text, error)) report_error(error);
                    else ++local_revision;
                } else if (frame.type == ctrv::MessageType::FileManifest) {
                    if (debug_enabled) debug_log.write("INFO", "remote file transfer started; event=" +
                        std::to_string(frame.event_id));
                    if (paused) {
                        auto cancel = make_frame(identity, ctrv::MessageType::Cancel, frame.event_id);
                        send_frame(serial, cancel, error);
                        continue;
                    }
                    if (frame.event_id == latest_remote_event &&
                        (receiver.active() || frame.event_id == last_completed_remote_event)) {
                        send_frame(serial, make_ack(identity, frame), error);
                        continue;
                    }
                    if (frame.event_id <= latest_remote_event) continue;
                    if (receiver.active()) {
                        auto cancel = make_frame(identity, ctrv::MessageType::Cancel,
                                                 receiver.event_id());
                        send_frame(serial, cancel, error);
                    }
                    latest_remote_event = frame.event_id;
                    if (!receiver.begin(frame, cache_dir, local_revision, error)) {
                        report_error(error);
                        auto cancel = make_frame(identity, ctrv::MessageType::Cancel, frame.event_id);
                        send_frame(serial, cancel, error);
                    } else send_frame(serial, make_ack(identity, frame), error);
                } else if (frame.type == ctrv::MessageType::FileChunk) {
                    if (debug_enabled) debug_log.write("DEBUG", "remote file chunk; sequence=" +
                        std::to_string(frame.sequence) + "; frame_bytes=" +
                        std::to_string(frame.payload.size()));
                    if (!receiver.append(frame, error)) {
                        report_error(error);
                        auto cancel = make_frame(identity, ctrv::MessageType::Cancel, frame.event_id);
                        send_frame(serial, cancel, error);
                        receiver.cancel();
                    } else send_frame(serial, make_ack(identity, frame), error);
                } else if (frame.type == ctrv::MessageType::TransferDone) {
                    if (frame.event_id == last_completed_remote_event) {
                        send_frame(serial, make_ack(identity, frame), error);
                        continue;
                    }
                    std::vector<std::string> received_paths;
                    bool update_clipboard = false;
                    if (!receiver.finish(frame, received_paths, update_clipboard, error)) {
                        report_error(error);
                        auto cancel = make_frame(identity, ctrv::MessageType::Cancel, frame.event_id);
                        send_frame(serial, cancel, error);
                    } else {
                        if (debug_enabled) debug_log.write("INFO", "remote file transfer completed; event=" +
                            std::to_string(frame.event_id) + "; files=" +
                            std::to_string(received_paths.size()));
                        if (update_clipboard && frame.event_id == latest_remote_event &&
                            receiver.local_revision() == local_revision) {
                            if (!clipboard.set_files(received_paths, error)) report_error(error);
                            else ++local_revision;
                        }
                        last_completed_remote_event = frame.event_id;
                        send_frame(serial, make_ack(identity, frame), error);
                    }
                } else if (frame.type == ctrv::MessageType::Cancel) {
                    if (sender.active() && sender.event_id() == frame.event_id) {
                        sender.cancel();
                        awaiting_ack.reset();
                        report_error("peer cancelled file transfer");
                    }
                    if (awaiting_ack && awaiting_ack->event_id == frame.event_id) awaiting_ack.reset();
                    if (receiver.active() && receiver.event_id() == frame.event_id) receiver.cancel();
                } else if (frame.type == ctrv::MessageType::Ack) {
                    if (awaiting_ack && frame.event_id == awaiting_ack->event_id &&
                        frame.sequence == awaiting_ack->sequence && frame.payload.size() == 1 &&
                        frame.payload[0] == static_cast<std::uint8_t>(awaiting_ack->type)) {
                        if (awaiting_ack->type == ctrv::MessageType::TransferDone)
                            std::cout << "sent clipboard file transfer " << frame.event_id << '\n';
                        if (debug_enabled) debug_log.write("DEBUG", "frame acknowledged; event=" +
                            std::to_string(frame.event_id) + "; sequence=" +
                            std::to_string(frame.sequence));
                        awaiting_ack.reset();
                        ack_retries = 0;
                    }
                }
            }
        }

        // 心跳: 每 2 秒发送 Hello, 对端会回 HelloAck; 无论是否已握手都持续发送,
        // 用于判断对端是否在线 (超过 10 秒无响应视为离线)。
        if (serial.is_open() &&
            (last_hello.time_since_epoch().count() == 0 ||
             now - last_hello >= std::chrono::seconds(2))) {
            if (!send_frame(serial, make_frame(identity, ctrv::MessageType::Hello), error)) {
                report_error(error);
                drop_serial();
            } else {
                if (debug_enabled && !peer_ready) debug_log.write("DEBUG", "peer discovery hello sent");
                last_hello = now;
            }
        }

        if (serial.is_open() && peer_ready && pending_local && !sender.active() && !awaiting_ack) {
            auto content = std::move(*pending_local);
            pending_local.reset();
            const std::uint64_t event_id = next_event_id++;
            if (content.kind == ctrv::ClipboardContent::Kind::Text) {
                if (content.text.size() > ctrv::kMaxPayloadSize) {
                    report_error("clipboard text exceeds the 64 KiB protocol limit");
                } else {
                    auto frame = make_frame(identity, ctrv::MessageType::Text, event_id);
                    frame.payload.assign(content.text.begin(), content.text.end());
                    if (!send_frame(serial, frame, error)) report_error(error);
                    else if (debug_enabled) debug_log.write("INFO", "local text sent; event=" +
                        std::to_string(event_id) + "; bytes=" +
                        std::to_string(frame.payload.size()));
                }
            } else {
                if (!sender.begin(content.files, identity, event_id, error)) report_error(error);
                else if (debug_enabled) debug_log.write("INFO", "local file transfer started; event=" +
                    std::to_string(event_id) + "; files=" + std::to_string(content.files.size()));
            }
        }

        if (serial.is_open() && awaiting_ack && now - ack_sent_at >= std::chrono::milliseconds(700)) {
            if (ack_retries >= 5) {
                report_error("file transfer acknowledgement timed out");
                auto cancel = make_frame(identity, ctrv::MessageType::Cancel, awaiting_ack->event_id);
                send_frame(serial, cancel, error);
                sender.cancel();
                awaiting_ack.reset();
            } else {
                if (!send_frame(serial, *awaiting_ack, error)) {
                    report_error(error);
                    sender.cancel();
                    awaiting_ack.reset();
                } else {
                    ++ack_retries;
                    if (debug_enabled) debug_log.write("WARN", "acknowledgement retry=" +
                        std::to_string(ack_retries) + "; event=" +
                        std::to_string(awaiting_ack->event_id) + "; sequence=" +
                        std::to_string(awaiting_ack->sequence));
                    ack_sent_at = now;
                }
            }
        }

        if (serial.is_open() && peer_ready && sender.active() && !awaiting_ack) {
            ctrv::Frame frame;
            bool finished = false;
            if (!sender.next_frame(frame, finished, error)) {
                report_error(error);
                auto cancel = make_frame(identity, ctrv::MessageType::Cancel, sender.event_id());
                send_frame(serial, cancel, error);
                sender.cancel();
            } else if (!send_frame(serial, frame, error)) {
                report_error(error);
                sender.cancel();
            } else {
                if (debug_enabled) debug_log.write("DEBUG", "local file frame sent; event=" +
                    std::to_string(frame.event_id) + "; sequence=" +
                    std::to_string(frame.sequence) + "; type=" +
                    std::to_string(static_cast<unsigned int>(frame.type)));
                (void)finished;
                awaiting_ack = frame;
                ack_sent_at = std::chrono::steady_clock::now();
                ack_retries = 0;
            }
        }

        std::string status;
        std::string detail;
        if (!serial.is_open()) {
            status = "串口已断开";
            detail = "串口: " + settings.device;
        } else {
            const bool peer_online = peer_ready &&
                last_peer_frame_at.time_since_epoch().count() != 0 &&
                now - last_peer_frame_at <= std::chrono::seconds(10);
            if (peer_ready && peer_online) {
                status = "已连接";
                const auto since = std::chrono::duration_cast<std::chrono::seconds>(
                    now - last_peer_frame_at).count();
                detail = "串口: " + settings.device + " · 对端: " +
                    (since <= 1 ? "刚刚响应" : std::to_string(since) + " 秒前响应");
            } else if (peer_ready) {
                status = "对端无响应";
                detail = "串口: " + settings.device + " · 对端: 超过 10 秒未应答心跳";
            } else {
                status = "等待对端";
                detail = "串口: " + settings.device + " · 对端: 未发现";
            }
        }
        const auto action = tray.poll(status, detail, paused, config.autostart);
        if (action == ctrv::UiAction::TogglePause) {
            paused = !paused;
            if (paused) {
                pending_local.reset();
                std::uint64_t transfer_id = sender.active() ? sender.event_id() : 0;
                if (awaiting_ack) transfer_id = awaiting_ack->event_id;
                if (transfer_id != 0) {
                    auto cancel = make_frame(identity, ctrv::MessageType::Cancel, transfer_id);
                    send_frame(serial, cancel, error);
                }
                sender.cancel();
                receiver.cancel();
                awaiting_ack.reset();
            }
            std::cout << (paused ? "clipboard sync paused\n" : "clipboard sync resumed\n");
            if (debug_enabled) debug_log.write("INFO", paused ? "clipboard sync paused" :
                                                "clipboard sync resumed");
        } else if (action == ctrv::UiAction::ToggleAutostart) {
            const bool previous = config.autostart;
            config.autostart = !previous;
            const auto executable = executable_path();
            if (executable.empty() || !ctrv::set_autostart(config.autostart, executable,
                                                            config_path, error) ||
                !ctrv::save_config(config_path, config, error)) {
                const std::string reason = error.empty() ? "cannot determine executable path" : error;
                config.autostart = previous;
                std::string ignored;
                if (!executable.empty()) ctrv::set_autostart(previous, executable, config_path, ignored);
                report_error(reason);
            }
        } else if (action == ctrv::UiAction::Quit) {
            running = 0;
        }
    }

    receiver.cancel();
    sender.cancel();
    tray.destroy();
    serial.close();
#if defined(__linux__)
    ctrv::release_single_instance(single_instance_fd);
#endif
    if (debug_enabled) debug_log.write("INFO", "process stopped");
    return 0;
}
