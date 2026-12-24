#!/bin/bash
# 卸载航班牌电脑端。密钥和设置默认留着; 一起删: uninstall.sh --purge
DST="$HOME/.local/share/flightboard"
RULE=/etc/udev/rules.d/70-flightboard.rules
if [ "$(id -u)" = 0 ]; then echo "请用安装时的那个用户运行, 不要加 sudo。"; exit 1; fi
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
systemctl --user disable --now flightboard.service 2>/dev/null
rm -f "$HOME/.config/systemd/user/flightboard.service" "$HOME/.local/share/applications/flightboard.desktop"
systemctl --user daemon-reload 2>/dev/null
if [ -f "$RULE" ]; then
  echo "删除 USB 口规则(需要管理员密码)"
  sudo rm -f "$RULE" && sudo udevadm control --reload-rules
fi
# 写全路径: 变量万一是空的也不会删到系统的 /lib
rm -rf "$HOME/.local/share/flightboard/lib" "$HOME/.local/share/flightboard/__pycache__"
rm -f "$DST"/{host.py,ui.html,airports.json,countries.json,flightboard.png,uninstall.sh}
if [ "$1" = "--purge" ]; then
  rm -f "$DST"/{airlabs_key.txt,aviationstack_key.txt,variflight_key.txt,airport.txt,boards.json,cache.json,settings.json,sources.json,proxy.env}
fi
rmdir "$DST" 2>/dev/null && echo "已卸载。" || echo "已卸载。密钥和设置还留在 $DST"
