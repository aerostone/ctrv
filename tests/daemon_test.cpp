#include "ctrv/daemon.hpp"

#include "test_check.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <signal.h>
#include <sys/wait.h>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

bool wait_dead(pid_t pid, int seconds) {
    int status = 0;
    for (int i = 0; i < seconds * 50; ++i) {
        if (::waitpid(pid, &status, WNOHANG) == pid) return true;
        if (::kill(pid, 0) != 0) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      std::filesystem::u8path("ctrv daemon-test");
    std::filesystem::create_directories(root);
    CHECK(setenv("XDG_STATE_HOME", root.c_str(), 1) == 0);
    CHECK(ctrv::default_pid_file() == (root / "ctrv" / "ctrv.pid").string());

    const std::string pid_file = (root / "ctrv.pid").string();
    std::string error;
    int fd = -1;
    pid_t existing = 0;
    CHECK(ctrv::acquire_single_instance(pid_file, fd, existing, error));
    CHECK(fd >= 0);
    int fd2 = -1;
    CHECK(!ctrv::acquire_single_instance(pid_file, fd2, existing, error));
    CHECK(existing == ::getpid());
    CHECK(fd2 == -1);
    ctrv::release_single_instance(fd);
    CHECK(ctrv::acquire_single_instance(pid_file, fd, existing, error));
    ctrv::release_single_instance(fd);

    // stop_daemon：对一个 sleep 子进程发 SIGTERM 并等它死。
    const pid_t sleeper = ::fork();
    CHECK(sleeper >= 0);
    if (sleeper == 0) { ::pause(); _exit(0); }
    {
        std::ofstream out(std::filesystem::u8path(pid_file));
        out << sleeper << "\n";
    }
    CHECK(ctrv::is_daemon_running(pid_file, existing));
    CHECK(existing == sleeper);
    CHECK(ctrv::stop_daemon(pid_file, error));
    CHECK(wait_dead(sleeper, 3));
    int status = 0;
    while (::waitpid(sleeper, &status, WNOHANG) == 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));

    // daemonize：父进程拿到子进程 pid，子进程是新会话首领且活着。
    pid_t child = 0;
    CHECK(ctrv::daemonize(error, child));
    CHECK(child > 1);
    CHECK(child != ::getpid());  // 父进程拿到的是子进程 pid
    CHECK(::kill(child, 0) == 0);
    // 中间进程 setsid 后再 fork：子进程继承已无控制终端的会话，
    // 不属于测试进程的会话，关终端的 SIGHUP 到不了它。
    CHECK(::getsid(child) != ::getsid(0));
    CHECK(::kill(child, SIGTERM) == 0);
    CHECK(wait_dead(child, 3));

    std::filesystem::remove_all(root);
    return 0;
}
