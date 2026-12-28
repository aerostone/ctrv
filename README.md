# CTRV

CTRV 是一个 Windows、Linux X11 与 macOS 之间的串口剪贴板桥接程序。两端通过串口交叉线连接；复制的文本或普通文件会同步到另一端的剪贴板。

## 当前状态

当前开发版包含串口读写、握手、文本同步、分块文件传输、帧确认与有限重试，以及 Windows/X11 剪贴板适配。新增用户配置文件、系统托盘（含应用图标与版本号）和登录自启动。托盘菜单实时显示连接状态与心跳详情：串口打开且对端握手成功、心跳 10 秒内有效时为“已连接”；对端未出现为“等待对端”；超过 10 秒未应答心跳为“对端无响应”；串口断开为“串口已断开”。心跳为持续机制：两端每 2 秒互发 Hello，与是否已握手无关。Windows 托盘图标与文件版本信息由嵌入资源提供；Linux 托盘菜单文字通过 Xft/fontconfig 渲染（支持中文），初始化在子进程中探测，X 服务异常时回落 core font，主进程不会因此崩溃。Linux 可在 X11 会话中构建运行。Wayland、目录、剪切和断线续传尚未实现。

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

### Linux 桌面小工具（守护进程）

Linux 端默认像 Windows 一样是桌面小工具，不是终端程序：启动后双 fork 脱离终端成为守护进程，父进程立即返回，关掉终端不会杀死它；单实例锁保证重复启动不会开两个。托盘图标在桌面面板中，菜单可暂停/恢复、切换自启动或退出。

```sh
# 配好 port 后，一键安装（装到 ~/.local/bin、启动器入口、图标、登录自启动并启动）
./install-linux.sh

# 或手动：
./build/ctrv --port /dev/ttyS0 --install-autostart  # 写自启动项 + 启动器入口
DISPLAY=:0 ./build/ctrv                            # 守护进程启动，立即返回
./build/ctrv --status                              # 查看是否在运行
./build/ctrv --quit                                # 停止守护进程
DISPLAY=:0 ./build/ctrv --foreground               # 留在终端调试，Ctrl+C 退出
```

`--install-autostart` 会写 `~/.config/autostart/ctrv.desktop`（`NoDisplay=true`、`Terminal=false`）和启动器入口 `~/.local/share/applications/ctrv.desktop`（带 `Icon=ctrv`，图标装在 `~/.local/share/icons/hicolor/scalable/apps/ctrv.svg`）。配置里 `daemon = false` 或 `--foreground` 可改为前台运行。

## 构建 macOS 版本

需要 Xcode Command Line Tools（`xcode-select --install`）。Make 与 CMake 均可：

```sh
make          # 或 cmake -S . -B build -DBUILD_TESTING=ON && cmake --build build
./build/ctrv --list-ports
```

macOS 托盘图标在菜单栏右侧；剪贴板通过 NSPasteboard 监听；登录自启动写入 `~/Library/LaunchAgents/com.aerostone.ctrv.plist`。串口设备枚举 `/dev/cu.*`（无载波等待，适合直连），`/dev/tty.*` 镜像设备自动去重。串口与 macOS 系统设置 → 隐私与安全性 → 需要用户授权（首次运行时系统会询问）。

## 运行

第一次直接启动 `ctrv` 时，程序会自动创建配置文件、读取并显示当前发现的串口，然后正常退出。Windows 会列出 COM 号和设备名称，Linux 会列出 `/dev/tty*` 或 `/dev/serial/by-id` 设备，macOS 会列出 `/dev/cu.*` 设备（如 `/dev/cu.usbmodem*`、`/dev/cu.Bluetooth-*`）。Linux 默认配置路径是 `~/.config/ctrv/ctrv.conf`，Windows 默认路径是 `%APPDATA%\\CTRV\\ctrv.conf`，macOS 默认路径是 `~/.config/ctrv/ctrv.conf`。

随时查看当前串口列表：

```sh
./ctrv --list-ports
```

可以直接用命令设置并保存端口：

```sh
# Linux 示例
./ctrv --port /dev/ttyUSB0 --write-config

# Windows PowerShell 示例
.\\ctrv.exe --port COM3 --write-config
```

也可以编辑自动生成的配置文件，填写本机端口。配置文件示例：

```ini
port = "/dev/ttyUSB0"
baud = 115200
flow = none
cache_dir = "/home/user/.cache/ctrv/received"
autostart = false
tray = true
daemon = true
```

在两台机器上分别设置自己的串口端口，然后启动程序。以下 `./ctrv` 指解压后的发布包；如果是源码构建，请使用 `./build/ctrv`：

```sh
./ctrv
```

如果还没有保存配置，也可以把 `--list-ports` 输出中的设备名传给 `./ctrv --port <设备名>` 临时指定端口；要保存端口请加 `--write-config`。Windows 直接使用程序列出的 `COM3` 等端口号。

登录时自动启动可由程序安装启动项。下面的命令会保存端口并安装启动项：

```sh
# Linux
./ctrv --port /dev/ttyUSB0 --install-autostart

# Windows PowerShell
.\\ctrv.exe --port COM3 --install-autostart
```

如果配置文件已填写端口，也可只运行 `ctrv --install-autostart`。移除启动项运行 `ctrv --remove-autostart`。Linux 使用 XDG 桌面自启动项；Windows 写入当前用户的 Run 注册表项；macOS 写入用户 LaunchAgent。托盘菜单显示连接状态与心跳详情（灰字），并可暂停/恢复剪贴板同步、切换登录自启动、查看版本号或退出程序；Windows 左键点击托盘图标等同“暂停/恢复”。`--port`、`--baud`、`--flow`、`--cache` 可临时覆盖配置；添加 `--write-config` 可保存这些值。`--flow hardware` 启用 RTS/CTS。Linux 账户需有对应串口设备的读写权限。程序应运行在当前桌面用户会话。

排查问题时可以开启调试日志：

```sh
./ctrv --debug
```

Linux 默认日志写入 `~/.local/state/ctrv/ctrv.log`（设置了 `XDG_STATE_HOME` 时使用该目录），Windows 默认写入 `%LOCALAPPDATA%\\CTRV\\logs\\ctrv.log`。程序启动时会打印实际日志路径。也可以用 `--log <文件>` 指定路径（它会同时开启调试模式），例如 `./ctrv --debug --log /tmp/ctrv.log`。日志记录串口连接、对端握手、剪贴板事件大小、文件传输进度、重试和错误，不记录剪贴板正文或文件内容；单个日志达到 1 MiB 后保留上一份为 `.1`。

## 交叉编译与 Windows 构建

使用 Visual Studio 2022 或其他支持 C++17 的 Windows CMake 工具链：

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

两台主机的波特率、数据位、校验位、停止位和流控必须一致。若在 115200 baud 下传大文件，串口吞吐会较低。

## GitHub Actions 构建

`.github/workflows/build-release.yml` 会在 `main` 推送、Pull Request 和手动触发时分别构建 Linux x64、Windows x64 与 macOS universal（x86_64 + arm64 双架构），并把 `.tar.gz` / `.zip` 和 SHA-256 文件上传为 Actions artifacts。推送 `v` 开头的版本标签（例如 `v0.1.0`）时，工作流会在三平台构建和测试成功后创建 GitHub Release 并附上三个安装包。
