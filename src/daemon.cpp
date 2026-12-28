#include "ctrv/daemon.hpp"

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <signal.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace ctrv {
namespace {

bool read_pid(const std::string& pid_file, pid_t& pid) {
    std::ifstream input(std::filesystem::u8path(pid_file));
    if (!input) return false;
    long value = 0;
    if (!(input >> value) || value <= 1) return false;
    pid = static_cast<pid_t>(value);
    return true;
}

bool process_dead(pid_t pid) {
    if (::kill(pid, 0) != 0) return true;
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (std::getline(stat, line)) {
        const auto close_paren = line.rfind(')');
        if (close_paren != std::string::npos && close_paren + 2 < line.size() &&
            line[close_paren + 2] == 'Z') return true;  // 僵尸：已死，只差父进程回收
    }
    return false;
}

void write_pid(int fd, pid_t pid) {
    const std::string text = std::to_string(pid) + "\n";
    ::ftruncate(fd, 0);
    ::lseek(fd, 0, SEEK_SET);
    const ssize_t written = ::write(fd, text.data(), text.size());
    (void)written;
}

} // namespace

std::string default_pid_file() {
    const char* base = std::getenv("XDG_STATE_HOME");
    if (base && *base) return std::string(base) + "/ctrv/ctrv.pid";
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/.local/state/ctrv/ctrv.pid";
}

bool acquire_single_instance(const std::string& pid_file, int& fd,
                             pid_t& existing_pid, std::string& error) {
    existing_pid = 0;
    fd = -1;
    std::error_code ec;
    const auto file = std::filesystem::u8path(pid_file);
    if (!file.parent_path().empty())
        std::filesystem::create_directories(file.parent_path(), ec);
    if (ec) { error = "Cannot create pid directory: " + ec.message(); return false; }
    fd = ::open(pid_file.c_str(), O_CREAT | O_RDWR, 0644);
    if (fd < 0) { error = "Cannot open pid file " + pid_file + ": " + std::strerror(errno); return false; }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EWOULDBLOCK) {
            read_pid(pid_file, existing_pid);
            ::close(fd);
            fd = -1;
            return false;
        }
        error = "Cannot lock pid file: " + std::string(std::strerror(errno));
        ::close(fd);
        fd = -1;
        return false;
    }
    write_pid(fd, ::getpid());
    return true;
}

void release_single_instance(int fd) noexcept {
    if (fd >= 0) ::close(fd);
}

bool daemonize(std::string& error, pid_t& child_pid) {
    child_pid = 0;
    int pipefd[2];
    if (::pipe(pipefd) != 0) { error = std::string("pipe: ") + std::strerror(errno); return false; }
    const pid_t first = ::fork();
    if (first < 0) { error = std::string("fork: ") + std::strerror(errno); return false; }
    if (first > 0) {
        // 父进程：等中间进程退出（保证第二级 fork 已完成），读回子进程 pid。
        ::close(pipefd[1]);
        int status = 0;
        while (::waitpid(first, &status, 0) < 0 && errno == EINTR) {}
        int reported = 0;
        const ssize_t n = ::read(pipefd[0], &reported, sizeof(reported));
        ::close(pipefd[0]);
        if (n == static_cast<ssize_t>(sizeof(reported)) && reported > 1) {
            child_pid = static_cast<pid_t>(reported);
            return true;
        }
        error = "daemon child did not report its pid";
        return false;
    }
    // 中间进程：脱离原会话，再 fork 一次使子进程不再是会话首领，
    // 这样它不会再成为控制终端的拥有者，父进程退出后不会收到 SIGHUP。
    ::close(pipefd[0]);
    if (::setsid() < 0) { error = std::string("setsid: ") + std::strerror(errno); _exit(1); }
    const pid_t second = ::fork();
    if (second < 0) _exit(1);
    if (second > 0) _exit(0);
    ::umask(0022);
    ::signal(SIGHUP, SIG_IGN);
    ::signal(SIGINT, SIG_DFL);
    ::signal(SIGTERM, SIG_DFL);
    const int devnull = ::open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        ::dup2(devnull, STDIN_FILENO);
        ::dup2(devnull, STDOUT_FILENO);
        ::dup2(devnull, STDERR_FILENO);
        if (devnull > STDERR_FILENO) ::close(devnull);
    }
    const int reported = static_cast<int>(::getpid());
    const ssize_t n = ::write(pipefd[1], &reported, sizeof(reported));
    (void)n;
    ::close(pipefd[1]);
    child_pid = ::getpid();  // 子进程也要知道自己是子进程
    return true;
}

bool is_daemon_running(const std::string& pid_file, pid_t& pid) {
    if (!read_pid(pid_file, pid)) return false;
    return ::kill(pid, 0) == 0 && pid != ::getpid();
}

bool stop_daemon(const std::string& pid_file, std::string& error) {
    pid_t pid = 0;
    if (!read_pid(pid_file, pid)) { error = "no pid file: " + pid_file; return false; }
    if (::kill(pid, SIGTERM) != 0) { error = "kill " + std::to_string(pid) + ": " + std::strerror(errno); return false; }
    for (int i = 0; i < 150; ++i) {
        if (process_dead(pid)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ::kill(pid, SIGKILL);
    for (int i = 0; i < 50; ++i) {
        if (process_dead(pid)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    error = "daemon did not exit";
    return false;
}

} // namespace ctrv
