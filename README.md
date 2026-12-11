# CTRV

CTRV 是一个 Windows 与 Linux X11 之间的串口剪贴板桥接程序。两端通过串口交叉线连接；复制的文本或普通文件会同步到另一端的剪贴板。

## 当前状态

当前开发版包含串口读写、握手、文本同步、分块文件传输、帧确认与有限重试，以及 Windows/X11 剪贴板适配。新增用户配置文件、最小系统托盘和登录自启动。Linux 可在 X11 会话中构建运行。Windows 后端尚未在 Windows 工具链上编译验证。Wayland、目录、剪切和断线续传尚未实现。

## 构建 Linux 版本

需要 C++17 编译器、Make、X11、XFixes 开发头文件和运行库：

```sh
make
make test
```

也可以使用 CMake：

```sh
cmake -S . -B build-cmake -DBUILD_TESTING=ON
cmake --build build-cmake
ctest --test-dir build-cmake --output-on-failure
```

## 运行

首次运行会创建用户配置文件：Linux 默认在 `~/.config/ctrv/ctrv.conf`，Windows 默认在 `%APPDATA%\\CTRV\\ctrv.conf`。配置文件示例：

```ini
port = "/dev/ttyUSB0"
baud = 115200
flow = none
cache_dir = "/home/user/.cache/ctrv/received"
autostart = false
tray = true
```

在两台机器上分别设置自己的串口端口，然后启动：

```sh
./build/ctrv
```

托盘菜单可暂停/恢复剪贴板同步、切换登录自启动或退出程序。Linux 使用 XDG 桌面自启动项；Windows 写入当前用户的 Run 注册表项。也可以通过 `ctrv --install-autostart` / `ctrv --remove-autostart` 管理启动项；启用前需先在配置文件填写端口。命令行 `--port`、`--baud`、`--flow`、`--cache` 可临时覆盖配置，`--write-config` 保存当前值。`--flow hardware` 启用 RTS/CTS。Linux 账户需有对应串口设备的读写权限。程序应运行在当前桌面用户会话。

## 交叉编译与 Windows 构建

使用 Visual Studio 2022 或其他支持 C++17 的 Windows CMake 工具链：

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

两台主机的波特率、数据位、校验位、停止位和流控必须一致。若在 115200 baud 下传大文件，串口吞吐会较低。

## GitHub Actions 构建

`.github/workflows/build-release.yml` 会在 `main` 推送、Pull Request 和手动触发时分别构建 Linux x64 与 Windows x64，并把 `.tar.gz` / `.zip` 和 SHA-256 文件上传为 Actions artifacts。推送 `v` 开头的版本标签（例如 `v0.1.0`）时，工作流会在双平台构建和测试成功后创建 GitHub Release 并附上两个安装包。
