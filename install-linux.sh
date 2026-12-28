#!/bin/sh
# Linux 一键安装为桌面小工具：编译、装到 ~/.local/bin、装图标与
# 启动器入口、开启登录自启动，并以守护进程方式启动（关终端不退出）。
# 前置：先在 ~/.config/ctrv/ctrv.conf 里配好 port（或用 --port --write-config）。
set -eu
cd "$(dirname "$0")"

make -s
mkdir -p "$HOME/.local/bin" \
         "$HOME/.local/share/applications" \
         "$HOME/.local/share/icons/hicolor/scalable/apps"
cp build/ctrv "$HOME/.local/bin/ctrv"
cp resources/ctrv.svg "$HOME/.local/share/icons/hicolor/scalable/apps/ctrv.svg"
mkdir -p "$HOME/.local/share/icons/hicolor/48x48/apps" "$HOME/.local/share/icons/hicolor/32x32/apps"
rsvg-convert -w 48 -h 48 resources/ctrv.svg -o "$HOME/.local/share/icons/hicolor/48x48/apps/ctrv.png" 2>/dev/null || true
rsvg-convert -w 32 -h 32 resources/ctrv.svg -o "$HOME/.local/share/icons/hicolor/32x32/apps/ctrv.png" 2>/dev/null || true

"$HOME/.local/bin/ctrv" --install-autostart
"$HOME/.local/bin/ctrv" --quit >/dev/null 2>&1 || true
"$HOME/.local/bin/ctrv"
echo "CTRV 已启动（托盘图标在桌面面板中）。停止：ctrv --quit"
