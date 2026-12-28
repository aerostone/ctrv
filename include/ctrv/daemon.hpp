#pragma once

#include <string>
#include <sys/types.h>

namespace ctrv {

// Linux 桌面小工具生命周期：与 Windows GUI 子系统等价的脱离终端运行。
// 守护进程由双 fork + setsid 成为新会话首领，父进程立即退出，
// 关掉启动它的终端（SIGHUP）不会杀死它。

std::string default_pid_file();

// 占用 pid 文件并持 flock 单实例锁；fd 须由调用方持有到进程结束。
// 已有实例运行时返回 false，existing_pid 为其 pid。
bool acquire_single_instance(const std::string& pid_file, int& fd,
                             pid_t& existing_pid, std::string& error);
void release_single_instance(int fd) noexcept;

// 双 fork 脱离终端：父进程返回 true 并给出守护子进程 pid 后应立即退出；
// 子进程（新会话首领）返回 true 继续运行，标准流重定向到 /dev/null。
bool daemonize(std::string& error, pid_t& child_pid);

bool is_daemon_running(const std::string& pid_file, pid_t& pid);
bool stop_daemon(const std::string& pid_file, std::string& error);

} // namespace ctrv
