#!/bin/bash
# 航班牌电脑端 Linux 安装: 装到 ~/.local/share/flightboard, 设成开机自启的后台服务。
# 重新跑一遍 = 升级, 密钥和设置会保留。卸载: ~/.local/share/flightboard/uninstall.sh
set -e
SRC="$(cd "$(dirname "$0")" && pwd)"
DST="$HOME/.local/share/flightboard"
UNIT="$HOME/.config/systemd/user/flightboard.service"
RULE=/etc/udev/rules.d/70-flightboard.rules
URL=http://127.0.0.1:8377

if [ "$(id -u)" = 0 ]; then
  echo "请用平时登录的用户运行, 不要加 sudo; 需要管理员权限的那一步会单独问你。"
  exit 1
fi
PY="$(command -v python3 || true)"
if [ -z "$PY" ] || ! "$PY" -c 'import sys; sys.exit(sys.version_info < (3, 7))'; then
  echo "需要 Python 3.7 或更新的版本。Debian / Ubuntu: sudo apt install python3"
  exit 1
fi

echo "1/3 拷贝程序到 $DST"
mkdir -p "$DST"
cp "$SRC"/{host.py,ui.html,airports.json,countries.json,flightboard.png,uninstall.sh} "$DST/"
rm -rf "$HOME/.local/share/flightboard/lib"   # 写全路径: 变量万一是空的也不会删到 /lib
cp -R "$SRC/lib" "$DST/lib"
chmod +x "$DST/uninstall.sh"
for k in airlabs_key.txt aviationstack_key.txt variflight_key.txt; do
  if [ -f "$SRC/$k" ]; then install -m 600 "$SRC/$k" "$DST/$k"; fi
done
# 终端里设了代理的话记下来: 后台服务看不到终端的环境变量
P="${https_proxy:-${HTTPS_PROXY:-}}"
if [ -n "$P" ]; then
  (umask 077; printf 'https_proxy=%s\nhttp_proxy=%s\nno_proxy=localhost,127.0.0.1,::1\n' "$P" "$P" > "$DST/proxy.env")
  echo "    已记下当前终端的代理设置 (proxy.env)"
fi

echo "2/3 允许普通用户读写航班牌的 USB 口(需要管理员密码)"
if cmp -s "$SRC/70-flightboard.rules" "$RULE"; then
  echo "    已经设过了"
elif command -v sudo >/dev/null && sudo install -m 644 "$SRC/70-flightboard.rules" "$RULE"; then
  sudo udevadm control --reload-rules && sudo udevadm trigger --subsystem-match=tty || \
    echo "    规则已写入, 重新插一下航班牌才生效"
else
  echo "    没有设成。之后请用管理员执行: install -m 644 \"$SRC/70-flightboard.rules\" $RULE, 再重新插一下航班牌"
fi

echo "3/3 设成开机自启"
mkdir -p "$HOME/.local/share/applications"
cat > "$HOME/.local/share/applications/flightboard.desktop" <<D
[Desktop Entry]
Type=Application
Name=航班牌
Comment=打开航班牌控制页面
Exec=xdg-open $URL
Icon=$DST/flightboard.png
Categories=Utility;
D
# ssh 登录时有的系统不带这个变量, systemctl --user 就连不上
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
if ! systemctl --user show-environment >/dev/null 2>&1; then
  echo "    这个系统没有可用的 systemd 用户服务, 不能自动开机启动。手动运行:"
  echo "    python3 \"$DST/host.py\""
  exit 0
fi
mkdir -p "$(dirname "$UNIT")"
cat > "$UNIT" <<U
[Unit]
Description=Flight board host
StartLimitIntervalSec=0

[Service]
ExecStart="$PY" "%h/.local/share/flightboard/host.py" run
Environment=PYTHONUTF8=1 PYTHONUNBUFFERED=1
EnvironmentFile=-%h/.local/share/flightboard/proxy.env
Restart=always
RestartSec=10

[Install]
WantedBy=default.target
U
systemctl --user daemon-reload
systemctl --user enable flightboard.service
systemctl --user restart flightboard.service
# 不登录桌面也能开机就运行(树莓派、小主机); 没设成也不要紧, 登录后照样会启动
loginctl enable-linger "$(id -un)" 2>/dev/null || sudo loginctl enable-linger "$(id -un)" 2>/dev/null || \
  echo "    没能设成\"不登录也运行\", 登录系统后会自动启动"

"$PY" - "$URL" <<'T' || { echo "后台服务没起来, 看日志: journalctl --user -u flightboard -n 30"; exit 1; }
import sys, time, urllib.request
o = urllib.request.build_opener(urllib.request.ProxyHandler({}))
for _ in range(20):
    try:
        o.open(sys.argv[1] + "/api/state", timeout=2)
        sys.exit(0)
    except OSError:
        time.sleep(0.5)
sys.exit(1)
T
echo
echo "装好了。控制页面: $URL"
echo "数据源密钥放进 $DST/ (variflight_key.txt、airlabs_key.txt 或 aviationstack_key.txt, 里面一行密钥)"
echo "日志: journalctl --user -u flightboard -f"
if [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ] && command -v xdg-open >/dev/null; then
  xdg-open "$URL" >/dev/null 2>&1 &
fi
