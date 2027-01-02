# 航班牌 · ESP32-C3 机场航班信息屏

把真实机场的出发/到达航班显示在一块小屏上，像缩小版的机场航显。全球四千多个机场可选，界面支持简体中文、繁体中文、英文、泰文，彩屏版还支持日文。

- **屏幕**：2.4 寸 ST7789（240×320，横放）彩屏；也支持 UsartGPU 串口屏
- **主控**：ESP32-C3（Super Mini 之类的小板都行）
- **数据**：三选一：[飞常准 VariFlight](https://cmcp.variflight.com/#access)、[AirLabs](https://airlabs.co)、[aviationstack](https://aviationstack.com)（全球机场）
- **两种用法**：插着电脑（Mac / Windows / Linux）由电脑取数推送；或者配好 WiFi 后板子自己联网取数，完全不用电脑

显示内容：航班时间、航班号、航司标志、目的地/出发地、航站楼、状态（计划 / 预计 / 延误 / 登机 / 取消……）。延误分级显示：晚 15 分钟以内按计划，15–29 分钟标「预计」，30 分钟以上整格标橙色「延误」。时间按机场当地时间显示，时区自动从航班数据（飞常准是机场信息）里算。

---

## 数据源密钥

航班数据有三家可选，选一家自己申请密钥即可，没有密钥取不到数据：

| 数据源 | 申请地址 | 更新频率 | 说明 |
|---|---|---|---|
| 飞常准 VariFlight | <https://cmcp.variflight.com/#access>（申请 MCP Key） | 约 30 分钟一轮（出发 + 到达各 1 次） | 机场实时大屏：当前前后两三个小时的航班，有登机、延误、预计/实际时间；国内直连快 |
| AirLabs | <https://airlabs.co> | 约 140 分钟一轮（3 次） | 免费档每月 1000 次 |
| aviationstack | <https://aviationstack.com> | 约 16 小时一轮（2 次） | 免费档每月 100 次，只给当天一部分航班 |

**同一个密钥不要同时给多块板子或多台电脑用**，额度会不够。

在电脑上：密钥写进 `flightboard_host/` 下的 `variflight_key.txt` / `airlabs_key.txt` / `aviationstack_key.txt`（一行），或者设环境变量 `VARIFLIGHT_KEY` / `AIRLABS_KEY` / `AVIATIONSTACK_KEY`；控制页面 `127.0.0.1:8377` 最下面一行选用哪家。板子脱离电脑使用时，密钥和选择由电脑推送存进板子（`$Q` / `$J` / `$V` 和 `$S`），也可以在板子的手机设置页里选数据源、填密钥。

---

## 硬件与接线

### 2.4 寸 ST7789 彩屏（推荐）

| 屏幕 | ESP32-C3 |
|---|---|
| VCC | 3V3（不要接 5V） |
| GND | GND |
| SCL | GPIO2 |
| SDA | GPIO3 |
| DC | GPIO4 |
| RES | GPIO5 |
| CS | GPIO7 |
| BLK（背光） | 3V3 或常亮 |

这类拆机屏的小坑（已在固件里处理）：要开反色（0x21）；硬件复位之后**不要**再发软件复位（0x01），否则屏幕不响应；SPI 26 MHz 稳定。

### UsartGPU 串口屏（可选）

屏 RX ← GPIO21，屏 TX → GPIO20，5V 供电，38400 8N1。这一版支持触摸：点屏幕可以连 WiFi、换机场（全球机场按洲和国家选，也可以直接输三字码），不接电脑也能单独用。

### 外壳

`case/` 里是一个站牌造型的 3D 打印外壳（OpenSCAD 源文件 + 导出的 STL）：正面开口留一圈黑边，顶上两根 T 形挂柱可以粘在显示器下沿，ESP32 贴在后盖内侧，USB-C 从侧面开孔接出。

- **卡扣版**（推荐）：`shell_snap.stl` + `lid_snap.stl`。后盖内侧 7 个悬臂卡扣扣进前壳内壁的暗槽，不用胶水，外面看不到卡扣；两件都不用加支撑。扣上后不容易拆开。
- **胶水版**：`shell.stl` + `lid.stl`，前壳和后盖靠胶水固定。

屏幕尺寸、卡扣松紧（`barb_h`，太松调大、太紧调小）等参数都在 `flightboard_case.scad` 开头，改完重新导出即可（`snap = false` 导出的是胶水版）：

```bash
openscad -D 'part="shell"' -o shell_snap.stl case/flightboard_case.scad
openscad -D 'part="lid"'   -o lid_snap.stl   case/flightboard_case.scad
```

---

## 编译和烧录

需要 [PlatformIO](https://platformio.org)，Mac / Windows / Linux 都可以。

```bash
python3 -m venv .venv
.venv/bin/pip install platformio pyserial pillow
```

### 字库

彩屏没有内置字库，固件里的中文（简体、繁体）/日文/英文/泰文点阵（`include/fb_font.h`）是用开源字体渲染好、随仓库附带的，直接编译即可：

| 用途 | 字体 |
|---|---|
| 中文 | [Noto Sans SC](https://fonts.google.com/noto/specimen/Noto+Sans+SC) |
| 时间、航班号 | [Noto Sans Mono](https://fonts.google.com/noto/specimen/Noto+Sans+Mono) |
| 英文地名 | [Barlow Condensed](https://fonts.google.com/specimen/Barlow+Condensed) |
| 泰文 | [Noto Sans Thai Looped](https://fonts.google.com/noto/specimen/Noto+Sans+Thai+Looped) |

都是 SIL Open Font License，许可证全文在 `licenses/fonts/`。改了界面文字或想换字体时重新生成：

```bash
bash tools/fetch_fonts.sh                 # 下载字体到 assets/fonts/
.venv/bin/python tools/make_font.py       # 生成 include/fb_font.h
.venv/bin/python tools/font_specimen.py include/fb_font.h specimen.png   # 不接屏幕也能看效果图
```

### 航司标志（可选）

航司标志是各航司的商标，不随仓库分发。没有标志时固件照样能编译，航班行里用彩色徽章（航司两字码）代替。想要标志的话：

```bash
git clone --depth 1 https://github.com/spydogenesis/airlines-logo.git assets/airlines-logo
git clone --depth 1 https://github.com/Jxck-S/airline-logos.git assets/jxck
.venv/bin/python tools/make_logos.py      # 生成 include/fb_logos.h
```

### 烧录

不想自己编译的话，到 [Releases](../../releases) 下载编译好的固件，用 [ESP 网页烧录工具](https://espressif.github.io/esptool-js/) 或 esptool 写到地址 `0x0`：

```bash
esptool.py --chip esp32c3 write_flash 0x0 flightboard_tft-merged.bin
```

自己编译：

```bash
.venv/bin/pio run -e flightboard_tft -t upload    # 2.4 寸彩屏版
.venv/bin/pio run -e flightboard_tft_portrait -t upload    # 彩屏竖着放
.venv/bin/pio run -e flightboard -t upload        # 串口屏版
.venv/bin/pio run -e flightboard_gate -t upload   # 登机口指示牌版
```

---

## 用法一：插着电脑（Mac / Windows / Linux）

电脑端的推送程序负责取数、算时区、按所选语言准备地名，再通过 USB 推给屏幕。

```bash
.venv/bin/pip install pyserial
python3 flightboard_host/host.py               # 前台运行, 自动找到航班牌
bash tools/install_autostart.sh                # 或者装成开机自启(LaunchAgent)
```

运行后打开 <http://127.0.0.1:8377> 选机场、切换语言；接的是登机口指示牌版时，还能切换显示出发或到达。也可以编译一个独立的 Mac App：

```bash
bash tools/build_app.sh                        # 生成 ~/Applications/航班牌.app
```

### 插着 Windows 电脑

到 [Releases](../../releases) 下载 `FlightBoard-windows.zip`，解压到一个固定的位置（比如「文档」），把数据源密钥文件（`variflight_key.txt` 等，一行密钥）放进同一个文件夹，双击 `FlightBoard.exe`：

- 它会登记成开机自启（当前用户，不用管理员），在后台运行，并打开控制页面 <http://127.0.0.1:8377>。
- 没有窗口；日志在同文件夹的 `FlightBoard.log`。已经在运行时再双击，只会打开控制页面。
- 不想用了：双击同文件夹的 `卸载.bat`，停止程序并取消开机自启。

exe 由 GitHub Actions 在 Windows 上用 PyInstaller 打包（`.github/workflows/windows.yml`），也可以装好 Python 后直接 `python flightboard_host/host.py`。

### 插着 Linux 电脑

到 [Releases](../../releases) 下载 `FlightBoard-linux.tar.gz`。需要 Python 3.7 以上和 systemd，x86 和 ARM（树莓派）通用：

```bash
tar xzf FlightBoard-linux.tar.gz
cd FlightBoard-linux          # 把数据源密钥文件(variflight_key.txt 等, 一行密钥)放进这里
./install.sh                  # 不要加 sudo
```

- 装到 `~/.local/share/flightboard`，设成开机自启的后台服务（用户级 systemd），控制页面 <http://127.0.0.1:8377>。
- 中间会问一次管理员密码：写一条 udev 规则，让普通用户能读写航班牌的 USB 口，也让 ModemManager 不去碰它。
- 日志：`journalctl --user -u flightboard -f`。升级：解压新版再跑一次 `install.sh`，密钥和设置会保留。
- 卸载：`~/.local/share/flightboard/uninstall.sh`（加 `--purge` 连密钥和设置一起删）。

压缩包由 GitHub Actions 打包，并在 Ubuntu 上实际安装测试（`.github/workflows/linux.yml`）。

## 用法二：只用 WiFi，不接电脑

1. 板子通电后会开一个热点 **FlightBoard-XXXX**（没有密码），屏幕上有提示。这个热点一直开着，配好以后也能随时连上来改设置。
2. 手机连上这个热点，一般会自动弹出设置页；没弹的话浏览器打开 `192.168.4.1`。
3. 选 WiFi、输入密码，填机场三字码、屏幕语言；展开「数据源」选一家并填它的密钥，保存。

登机口指示牌版的热点叫 **GateSign-XXXX**，设置页最上面可以切换显示出发或到达，点了马上生效。

之后板子通电就自己联网取数。插着电脑时由电脑负责取数，板子不重复取（省额度）；电脑超过 150 分钟没推来新数据，板子会自己接手。改机场、语言、WiFi、数据源：手机连上 FlightBoard 热点就行，或者在同一 WiFi 下用浏览器打开板子的 IP。设置页不会把已保存的 WiFi 密码和密钥发出去。

---

## 目录

```
src/flightboard/      固件: main.cpp(航班牌逻辑), tft.h(ST7789 驱动和绘图), portal.h(手机设置页)
src/uartbridge/       调试用: USB <-> 串口透传
include/fb_gbk.h      生成的: 界面文字(三种语言)和机场名表
flightboard_host/     电脑端推送程序(host.py)和控制页面(ui.html), 机场列表 airports.json
tools/                生成数据/字库/标志的脚本, 预览模拟器 preview.py, Mac App 源码
case/                 3D 打印外壳
```

改了界面文字或机场名之后，依次重新生成：

```bash
.venv/bin/pip install opencc-python-reimplemented
python3 tools/make_airports.py   # 需要 assets/ 里的原始数据, 见脚本开头说明
python3 tools/make_fb_gbk.py
python3 tools/make_font.py
```

---

## 数据来源与致谢

- 航班数据：[飞常准 VariFlight](https://cmcp.variflight.com/#access)、[AirLabs](https://airlabs.co)、[aviationstack](https://aviationstack.com)（各自的服务条款适用，请自行申请密钥）
- 机场列表：[OurAirports](https://ourairports.com/data/)（公有领域）
- 机场多语言名称：[Wikidata](https://www.wikidata.org)（CC0）
- 航司标志（可选，自行生成）：[spydogenesis/airlines-logo](https://github.com/spydogenesis/airlines-logo)、[Jxck-S/airline-logos](https://github.com/Jxck-S/airline-logos)、Wikimedia Commons。标志是各航司的商标，仅用于辨认航司。

## 许可证

代码以 [MIT](LICENSE) 许可证开源。字库由 SIL Open Font License 字体生成（见 `licenses/fonts/`）。航司标志和第三方数据不在此许可证范围内，以各自的条款为准。
