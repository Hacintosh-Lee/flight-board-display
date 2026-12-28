#!/bin/bash
# 把电脑端程序打包成给买家的 manual/航班牌电脑端-Mac.zip。
# 只放运行需要的文件; 密钥、缓存、日志这些自己的文件不打进去。
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d)"
PKG="$TMP/航班牌电脑端"
mkdir -p "$PKG/flightboard_host" "$PKG/tools"
cp "$ROOT"/flightboard_host/{host.py,ui.html,airports.json,countries.json} "$PKG/flightboard_host/"
cp "$ROOT/tools/install_autostart.sh" "$PKG/tools/"
chmod +x "$PKG/tools/install_autostart.sh"
OUT="$ROOT/manual/航班牌电脑端-Mac.zip"
rm -f "$OUT"
# 用 Python 打包: 文件名标成 UTF-8, Windows 和各种解压工具里中文文件夹名不乱码
(cd "$TMP" && python3 - "$OUT" <<'PY'
import os, sys, zipfile
with zipfile.ZipFile(sys.argv[1], "w", zipfile.ZIP_DEFLATED) as z:
    for root, ds, fs in os.walk("航班牌电脑端"):
        ds.sort()
        z.write(root)
        for f in sorted(fs):
            if not f.startswith("."):
                z.write(os.path.join(root, f))
PY
)
rm -rf "$TMP"
echo "已打包: $OUT"
unzip -l "$OUT"
