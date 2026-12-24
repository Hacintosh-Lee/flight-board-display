#!/bin/bash
# 打包 Linux 电脑端 -> FlightBoard-linux.tar.gz(纯 Python, x86 / ARM 通用, 自带 pyserial)
# 只放运行需要的文件; 密钥、缓存、日志不会打进去。在 GitHub Actions 上跑, 见 .github/workflows/linux.yml
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
TMP="$(mktemp -d)"
PKG="$TMP/FlightBoard-linux"
mkdir -p "$PKG/lib"
cp "$ROOT"/flightboard_host/{host.py,ui.html,airports.json,countries.json} "$PKG/"
cp "$ROOT"/tools/linux/{install.sh,uninstall.sh,70-flightboard.rules,说明.txt} "$PKG/"
cp "$ROOT/tools/linux/flightboard.png" "$PKG/"
python3 -m pip install -q --no-compile --no-deps --target "$PKG/lib" pyserial==3.5
rm -rf "$PKG/lib/bin"
cp "$ROOT/licenses/pyserial-LICENSE.txt" "$PKG/lib/"
chmod +x "$PKG"/*.sh
OUT="${1:-$ROOT/FlightBoard-linux.tar.gz}"
tar -C "$TMP" -czf "$OUT" FlightBoard-linux
rm -rf "$TMP"
echo "已打包: $OUT"
