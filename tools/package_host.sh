#!/bin/bash
# 把电脑端程序打包成给买家的 manual/航班牌电脑端.zip。
# 只放运行需要的文件; 密钥、缓存、日志这些自己的文件不打进去。
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d)"
PKG="$TMP/航班牌电脑端"
mkdir -p "$PKG/flightboard_host" "$PKG/tools"
cp "$ROOT"/flightboard_host/{host.py,ui.html,airports.json,countries.json} "$PKG/flightboard_host/"
cp "$ROOT/tools/install_autostart.sh" "$PKG/tools/"
chmod +x "$PKG/tools/install_autostart.sh"
OUT="$ROOT/manual/航班牌电脑端.zip"
rm -f "$OUT"
(cd "$TMP" && zip -qrX "$OUT" "航班牌电脑端" -x '.*')
rm -rf "$TMP"
echo "已打包: $OUT"
unzip -l "$OUT"
