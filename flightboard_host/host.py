#!/usr/bin/env python3
"""航班牌电脑端: 联网取机场航班, 经 USB 推给屏幕。

机场: 以电脑上选的为准(记在 airport.txt): 板子插上时, 它里面存的机场会被改成电脑上的。
在串口屏上触摸换机场时, 电脑跟着换。

    host.py            常驻: 每 140 分钟取数, 每分钟推一次(顺带对时)
    host.py once       取一次、推一次就退出
    host.py status     问屏幕当前状态
    host.py wifi       给屏幕配 WiFi(密码只在本机输入, 直接写进屏幕)
    host.py wifi-clear 清掉屏幕里存的 WiFi

数据源三选一(控制页面上选, 记在 settings.json 的 provider):
  AirLabs        https://airlabs.co               免费档每月 1000 次, 140 分钟更新一轮
  aviationstack  https://aviationstack.com        免费档每月 100 次, 16 小时更新一轮
  飞常准 VariFlight https://cmcp.variflight.com/#access  MCP Key, 30 分钟更新一轮(机场实时大屏)
密钥各放在同目录 airlabs_key.txt / aviationstack_key.txt / variflight_key.txt 里一行,
或环境变量 AIRLABS_KEY / AVIATIONSTACK_KEY / VARIFLIGHT_KEY。

端口自动找: 向每个没被别的程序占用的 USB 串口(Mac 的 usbmodem / Windows 和 Linux 上乐鑫芯片的口)
发 "$?", 回 "$ID,flightboard" 的就是。也可以用环境变量 FLIGHTBOARD_PORT 指定。

Linux: 用 FlightBoard-linux.tar.gz 里的 install.sh 装成用户级 systemd 服务, 见 tools/linux/。
Windows: 打包成 FlightBoard.exe(tools/build_windows.py), 双击就装成开机自启, 见 win_install()。
"""
import getpass
import http.client
import json
import queue
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import re
import os
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
from datetime import datetime, timedelta, timezone
try:
    from zoneinfo import ZoneInfo
except ImportError:  # Python 3.8 及以前
    ZoneInfo = None

# Linux 安装包自带一份 pyserial(放在 lib/), 不用另外装; 系统里已经有的优先
sys.path.append(os.path.join(os.path.dirname(os.path.abspath(__file__)), "lib"))
import serial

WINDOWS = sys.platform == "win32"
# 程序文件和数据(密钥、设置、缓存)都放在程序所在的文件夹。打包成 exe 时是 exe 所在的文件夹。
_HERE = os.path.dirname(os.path.abspath(sys.executable if getattr(sys, "frozen", False) else __file__))
_RES = getattr(sys, "_MEIPASS", _HERE)  # 页面、机场表: exe 里自带的, 不用另外放
if sys.stdout is None:  # Windows 上无窗口运行(开机自启)时没有控制台: 日志写进程序文件夹
    try:
        sys.stdout = sys.stderr = open(os.path.join(_HERE, "FlightBoard.log"), "a", encoding="utf-8", buffering=1)
    except OSError:
        sys.stdout = sys.stderr = open(os.devnull, "w")
elif WINDOWS:  # 输出被重定向、系统编码又不是中文时, 打印中文不至于报错退出
    for _f in (sys.stdout, sys.stderr):
        try:
            _f.reconfigure(errors="replace")
        except Exception:
            pass

# 系统设了代理(比如 VPN 软件)时: Python 在 macOS 上每次请求前要判断"这个地址要不要绕过代理",
# 判断时会先查一次 DNS; 这台 Mac 直连的 DNS 不通, 每个请求都白等 30 秒才走代理。
# 把系统代理放进环境变量, 判断就改成只看 no_proxy 列表, 不再查 DNS。
if not any(k.lower() in ("http_proxy", "https_proxy") for k in os.environ):
    for _k, _v in urllib.request.getproxies().items():
        if _k in ("http", "https"):
            os.environ[_k + "_proxy"] = _v
    os.environ.setdefault("no_proxy", "localhost,127.0.0.1,::1")
import serial.tools.list_ports

def _airport():
    """机场三字码: 环境变量 FLIGHTBOARD_AIRPORT > 同目录 airport.txt > 默认广州 CAN"""
    v = os.environ.get("FLIGHTBOARD_AIRPORT", "").strip()
    f = os.path.join(_HERE, "airport.txt")
    if not v and os.path.exists(f):
        v = open(f, encoding="utf-8").read().strip()
    v = (v or "CAN").upper()
    return v if len(v) == 3 and v.isalpha() else "CAN"


AIRPORT = _airport()
UA = "flightboard-host/1.0"
PUSH_EVERY = 60
MAX_FLIGHTS = 48


AIRLABS_API = "https://airlabs.co/api/v9/schedules"
AVIATIONSTACK_API = "https://api.aviationstack.com/v1/flights"
VARIFLIGHT_MCP = "https://c-gw.variflight.com/chat_message/mcp/api"
PROVIDERS = ("airlabs", "aviationstack", "variflight")
SOURCES_FILE = os.path.join(_HERE, "sources.json")   # 各机场的时区("tz:MEL": 660), 从航班数据里算出来的
CACHE_FILE = os.path.join(_HERE, "cache.json")       # 上次取到的数据, 重启后不用重新取(省额度)


def _key(name):
    """密钥: 同目录 <name>_key.txt(不进 git) 或环境变量 <NAME>_KEY。没有就是空串。"""
    k = os.environ.get(name.upper() + "_KEY", "").strip()
    f = os.path.join(_HERE, name + "_key.txt")
    if not k and not os.path.exists(f) and os.path.exists(f + ".txt"):
        f += ".txt"  # Windows 默认不显示扩展名, 新建文本文件再改名常会变成 xxx_key.txt.txt
    if not k and os.path.exists(f):
        k = open(f, encoding="utf-8-sig").read().strip()  # Windows 记事本存的可能带 BOM
    return k


def airlabs_key():
    return _key("airlabs")


def aviationstack_key():
    return _key("aviationstack")


def variflight_key():
    return _key("variflight")


def hide_keys(s):
    for k in (airlabs_key(), aviationstack_key(), variflight_key()):
        if k:
            s = s.replace(k, "***")
    return s


def load_json(path, default):
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def save_json(path, obj):
    try:
        with open(path, "w", encoding="utf-8") as f:
            json.dump(obj, f)
    except OSError:
        pass


SOURCES = load_json(SOURCES_FILE, {})


# ---------------- 控制页面用的共享状态 ----------------
UI_PORT = 8377                      # 只听本机: http://127.0.0.1:8377
CMDQ = queue.Queue()                # 页面发来的操作, 主循环醒来就处理
SETTINGS_FILE = os.path.join(_HERE, "settings.json")
# lang: 屏幕和页面的语种 zh / en / th / zht(繁体) / ja(日文); provider: 数据源 airlabs / aviationstack
SETTINGS = dict({"lang": "zh", "provider": "airlabs"}, **load_json(SETTINGS_FILE, {}))
LANGS = ("zh", "en", "th", "zht", "ja")  # 顺序就是发给屏幕的语种号($C)
BOARD = {"tft": False, "th": False, "zht": False, "ja": False}  # 连着的屏幕: 是不是 TFT 彩屏 / 能不能显示泰文 / 繁体 / 日文
# status: offline 屏幕没连 / loading 正在取数 / ok 有数据 / error 取数失败(error 里是原因)
STATE = {"connected": False, "status": "offline", "error": "", "dep": 0, "arr": 0, "updated": 0,
         "gate": None}  # gate: 接的是登机口版时, 0 出发 / 1 到达


def _airport_db():
    """世界机场清单(tools/make_airports.py 生成): 三字码 -> [码, 城市, 机场名, 国家码, 国家, 中文名, 规模]"""
    return {a[0]: a for a in load_json(os.path.join(_RES, "airports.json"), [])}


AIRPORT_DB = _airport_db()


def city_en(code, n=14):
    """屏幕上的英文地名(tools/make_airports.py 算好的, 同城多机场已区分: Tokyo Narita / Tokyo Haneda)"""
    a = AIRPORT_DB.get(code)
    return clean(a[7] if a and len(a) > 7 else (a[1] if a else ""), n)


def screen_lang():
    """屏幕实际用的语种: 串口屏没有泰文字库, 泰文退回英文; 旧固件不认繁体, 退回简体; 不认日文, 退回英文"""
    lang = SETTINGS["lang"]
    if lang == "zht" and not BOARD["zht"]:
        return "zh"
    if lang == "ja" and not BOARD["ja"]:
        return "en"
    return "en" if lang == "th" and not BOARD["th"] else lang


def place(code):
    """发给屏幕的地名。中文模式下屏幕用自己存的中文名, 这里给英文兜底; 泰文模式给泰文名, 没有就英文。"""
    a = AIRPORT_DB.get(code)
    if screen_lang() == "th" and a and len(a) > 8 and a[8]:
        return "".join(ch for ch in a[8] if ch not in ",;'")
    return city_en(code)


def log(*a):
    line = hide_keys(" ".join(str(x) for x in a))
    print(time.strftime("[%m-%d %H:%M:%S]"), line, flush=True)


# ---------------- 取数 ----------------
def clean(s, n):
    s = "".join(ch for ch in str(s or "") if 32 <= ord(ch) < 127 and ch not in ",';")
    return s[:n]


def pick(rows):
    """rows: [(计划时间, 状态码, 记录行)]。屏幕只存 48 条: 优先留还没过点的。"""
    rows.sort()
    now = time.time()
    # 延误的过了原定时间也还没走, 刚取消的留一小时 (和固件的显示规则一致)
    def live(r):
        return (r[0] >= now - 600 or (r[1] == "L" and r[0] >= now - 4 * 3600)
                or (r[1] == "C" and r[0] >= now - 3600))
    upcoming = [r for r in rows if live(r)]
    keep = upcoming[:MAX_FLIGHTS] if upcoming else rows[-MAX_FLIGHTS:]
    return [r[2] for r in keep]


def utc_epoch(s):
    """'2026-11-17 08:05'(UTC) -> 秒数; 没有就 0"""
    try:
        return int(datetime.strptime(s, "%Y-%m-%d %H:%M").replace(tzinfo=timezone.utc).timestamp())
    except (TypeError, ValueError):
        return 0


def fetch_airlabs(kind):
    """AirLabs: 全球机场都有, 但免费档每月只有 1000 次, 所以更新得慢(见 fetch_every)。"""
    if not airlabs_key():
        raise RuntimeError("没有 AirLabs 密钥: 到 https://airlabs.co 免费申请, 放进 airlabs_key.txt")
    me, other = ("dep", "arr") if kind == "D" else ("arr", "dep")
    # 这家的密钥只能放在网址参数里
    # 免费档一次最多 100 行、不能翻页, 而且不加条件时是从两小时前排起, 还没到的航班排不进来。
    # 所以按状态要: 出发只要还没走的(scheduled); 到达要还没起飞的 + 已经在天上的(active)。
    flights = []
    for status in (("scheduled",) if kind == "D" else ("scheduled", "active")):
        # _fields: 只要用得到的字段, 响应小好几倍(加了它就不再给 *_ts 时间戳, 时间从 UTC 字符串算)
        fields = ",".join(["flight_iata", "cs_flight_iata", "status", other + "_iata"] +
                          [me + k for k in ("_delayed", "_terminal", "_time", "_time_utc", "_estimated_utc")])
        url = "%s?%s_iata=%s&status=%s&_fields=%s&api_key=%s" % (AIRLABS_API, me, AIRPORT, status, fields, airlabs_key())
        req = urllib.request.Request(url, headers={"User-Agent": UA, "Accept": "application/json"})
        with urllib.request.urlopen(req, timeout=30) as r:
            data = json.load(r)
        if data.get("error"):
            raise RuntimeError("AirLabs: %s" % (data["error"].get("message") or data["error"]))
        flights += data.get("response") or []
    # 顺手记下机场的时区: 每条航班同时给了当地时间和 UTC 时间, 一减就是(夏令时也自动对)
    for f in flights:
        try:
            loc = datetime.strptime(f[me + "_time"], "%Y-%m-%d %H:%M")
            utc = datetime.strptime(f[me + "_time_utc"], "%Y-%m-%d %H:%M")
        except (KeyError, TypeError, ValueError):
            continue
        tz = int((loc - utc).total_seconds() // 60)
        if SOURCES.get("tz:" + AIRPORT) != tz:
            SOURCES["tz:" + AIRPORT] = tz
            save_json(SOURCES_FILE, SOURCES)
        break
    rows = []
    for f in flights:
        if f.get("cs_flight_iata"):
            continue  # 代码共享的重复行: 同一架飞机挂了别家的航班号, 只留实际承运的那条
        sched = utc_epoch(f.get(me + "_time_utc"))
        if not sched or not f.get(other + "_iata") or not f.get("flight_iata"):
            continue
        est = utc_epoch(f.get(me + "_estimated_utc"))
        late = int(f.get(me + "_delayed") or 0)
        raw = (f.get("status") or "").lower()
        if raw == "cancelled":
            st = "C"
        elif raw == "landed":
            st = "A" if kind == "A" else "D"
        elif raw == "active":           # 已经在天上
            st = "D" if kind == "D" else ("L" if late >= 15 else "S")
        else:
            st = "L" if late >= 15 else "S"
        rows.append((sched, st, "$F,%s,%d,%d,%s,%s,%s,%s,%s" % (
            kind, sched, est if est != sched else 0,
            clean(f.get("flight_iata"), 8), clean(f.get(other + "_iata"), 3),
            clean(f.get(me + "_terminal"), 2), st, city_en(f.get(other + "_iata")))))
    # 离现在远的航班, AirLabs 不标代码共享, 同一班飞机会以好几家的航班号各出现一次
    # (比如澳航飞布里斯班的一班, 还会以阿联酋 EK5073、斐济 FJ5403 的名义再列一遍)。
    # 挂名的航班号一般是四位数: 同一时刻、同一目的地里只要有三位以内的号, 就把四位数的去掉。
    def num(line):
        m = re.search(r"(\d+)$", line.split(",")[4])
        return int(m.group(1)) if m else 0
    groups = {}
    for r in rows:
        f = r[2].split(",")
        groups.setdefault((r[0], f[5]), []).append(r)
    rows = []
    for g in groups.values():
        real = [r for r in g if num(r[2]) < 1000]
        rows += real or g
    if not rows:
        raise RuntimeError("AirLabs 返回 0 条")
    return int(time.time()), pick(rows)


def _local_epoch(s, tz):
    """aviationstack 的时间是机场当地时间, 却标着 +00:00: 去掉假时区, 按机场时区换算成 epoch"""
    try:
        t = datetime.strptime(s[:16], "%Y-%m-%dT%H:%M")
    except (TypeError, ValueError):
        return 0
    return int(t.replace(tzinfo=tz).timestamp())


def fetch_aviationstack(kind):
    """aviationstack: 免费档每月只有 100 次, 一次最多 100 行、不能按时间排序,
    给的是这个机场当天的一部分航班(多是几个小时之后的), 所以屏幕上的航班会比 AirLabs 少、也更旧。"""
    key = aviationstack_key()
    if not key:
        raise RuntimeError("没有 aviationstack 密钥: 到 https://aviationstack.com 免费申请, 放进 aviationstack_key.txt")
    me, other = ("departure", "arrival") if kind == "D" else ("arrival", "departure")
    url = "%s?access_key=%s&%s_iata=%s&limit=100" % (AVIATIONSTACK_API, key, me[:3], AIRPORT)
    req = urllib.request.Request(url, headers={"User-Agent": UA, "Accept": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=40) as r:
            data = json.load(r)
    except urllib.error.HTTPError as e:  # 密钥不对、额度用完时是 4xx, 原因在正文里
        try:
            data = json.load(e)
        except ValueError:
            raise RuntimeError("aviationstack: HTTP %d" % e.code)
    if data.get("error"):
        er = data["error"]
        raise RuntimeError("aviationstack: %s" % (er.get("message") or er.get("code") or er))
    flights = data.get("data") or []
    tzname = next((f[me].get("timezone") for f in flights if (f.get(me) or {}).get("timezone")), None)
    tz = None
    if tzname and ZoneInfo:
        try:
            tz = ZoneInfo(tzname)
        except Exception:
            tz = None
    if tz is None:  # 认不出时区: 用上次记下的(没有就北京时间)
        tz = timezone(timedelta(minutes=SOURCES.get("tz:" + AIRPORT, 480)))
    off = int(datetime.now(tz).utcoffset().total_seconds() // 60)
    if SOURCES.get("tz:" + AIRPORT) != off:
        SOURCES["tz:" + AIRPORT] = off
        save_json(SOURCES_FILE, SOURCES)
    rows = []
    for f in flights:
        fl = f.get("flight") or {}
        if fl.get("codeshared"):
            continue  # 代码共享: 这一行是挂名的航班号, 实际承运的那条另有一行
        a, b = f.get(me) or {}, f.get(other) or {}
        sched = _local_epoch(a.get("scheduled"), tz)
        if not sched or not b.get("iata") or not fl.get("iata"):
            continue
        est = _local_epoch(a.get("estimated"), tz)
        late = int(a.get("delay") or 0)
        if late and est <= sched:
            est = sched + late * 60  # 只给了延误分钟数
        raw = (f.get("flight_status") or "").lower()
        if raw in ("cancelled", "diverted"):
            st = "C"
        elif raw == "landed":
            st = "A" if kind == "A" else "D"
        elif raw == "active":           # 已经在天上
            st = "D" if kind == "D" else ("L" if late >= 15 else "S")
        else:
            st = "L" if late >= 15 else "S"
        rows.append((sched, st, "$F,%s,%d,%d,%s,%s,%s,%s,%s" % (
            kind, sched, est if est and est != sched else 0,
            clean(fl.get("iata"), 8), clean(b.get("iata"), 3),
            clean(a.get("terminal"), 2), st, city_en(b.get("iata")))))
    if not rows:
        raise RuntimeError("aviationstack 返回 0 条")
    return int(time.time()), pick(rows)


# 飞常准是国内服务: 开着 VPN 时走代理反而连不上(TLS 被断), 所以先直连, 直连不通再走系统代理
_DIRECT = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def vf_call(tool, args):
    """调飞常准 MCP 的一个工具: 先 initialize 拿会话号, 再 tools/call。返回 structuredContent。"""
    key = variflight_key()
    if not key:
        raise RuntimeError("没有飞常准 MCP Key: 到 https://cmcp.variflight.com/#access 申请, 放进 variflight_key.txt")
    hdr = {"Authorization": "Bearer " + key, "Content-Type": "application/json",
           "Accept": "application/json, text/event-stream", "User-Agent": UA}

    def post(body, sid=None):
        h = dict(hdr, **({"Mcp-Session-Id": sid} if sid else {}))
        req = urllib.request.Request(VARIFLIGHT_MCP, json.dumps(body).encode(), h)
        try:
            try:
                return _DIRECT.open(req, timeout=30)
            except urllib.error.HTTPError:
                raise
            except urllib.error.URLError:
                return urllib.request.urlopen(req, timeout=30)
        except urllib.error.HTTPError as e:
            if e.code == 401:
                raise RuntimeError("飞常准: MCP Key 不对(401)")
            raise RuntimeError("飞常准: HTTP %d %s" % (e.code, e.read()[:120].decode("utf-8", "replace")))

    r = post({"jsonrpc": "2.0", "id": 1, "method": "initialize",
              "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                         "clientInfo": {"name": "flightboard", "version": "1"}}})
    sid = r.headers.get("Mcp-Session-Id")
    r.read()
    r = post({"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": tool, "arguments": args}}, sid)
    raw = r.read().decode("utf-8", "replace")
    if "event-stream" in (r.headers.get("Content-Type") or ""):  # 回的是 SSE: 只要 data: 行
        raw = "\n".join(ln[5:] for ln in raw.splitlines() if ln.startswith("data:"))
    d = json.loads(raw)
    if d.get("error"):
        raise RuntimeError("飞常准: %s" % (d["error"].get("message") or d["error"]))
    res = d.get("result") or {}
    texts = " ".join(c.get("text", "") for c in res.get("content") or [] if c.get("type") == "text")
    if res.get("isError"):
        raise RuntimeError("飞常准: %s" % texts[:160])
    sc = res.get("structuredContent")
    if sc is None and "：" in texts:  # 老格式: JSON 只在文字里
        sc = json.loads(texts.split("：", 1)[1])
    return sc or {}


def vf_tz():
    """机场时区(东经为正的分钟数): 飞常准的大屏只给当地时间, 时区要另查机场信息; 一周查一次(夏令时)"""
    k = "tz:" + AIRPORT
    if k in SOURCES and time.time() - SOURCES.get("tzt:" + AIRPORT, 0) < 7 * 86400:
        return SOURCES[k]
    try:
        off = vf_call("getAirportInfoByCode", {"code": AIRPORT})["item"]["baseInfo"]["offsetTime"]
        SOURCES[k] = int(off) // 60
        SOURCES["tzt:" + AIRPORT] = int(time.time())
        save_json(SOURCES_FILE, SOURCES)
    except Exception as e:
        log("飞常准查时区失败, 沿用旧的:", e)
    return SOURCES.get(k, 480)


# 飞常准大屏的中文状态 -> 屏幕状态码
VF_STATUS = {"取消": "C", "提前取消": "C", "备降": "C", "返航": "C",
             "正在登机": "B", "催促登机": "B", "登机结束": "B", "延误": "L", "延误预警": "L"}


def fetch_variflight(kind):
    """飞常准 机场实时大屏(getAirportFlightBoard): 当前起前后两三个小时的 100 个航班, 已去掉代码共享,
    有登机、延误、预计/实际时间。时间是机场当地时间。"""
    tz = timezone(timedelta(minutes=vf_tz()))
    items = vf_call("getAirportFlightBoard", {"local": AIRPORT, "out": "0" if kind == "D" else "1"}).get("items") or []
    me, other = ("dep", "arrival") if kind == "D" else ("arr", "departure")

    def at(day, hm):
        try:
            return int(datetime.strptime(day + " " + hm, "%Y-%m-%d %H:%M").replace(tzinfo=tz).timestamp())
        except (TypeError, ValueError):
            return 0

    rows = []
    for f in items:
        day = f.get(me + "Date") or f.get("depDate")
        sched = at(day, f.get(me + "PlanHour"))
        fn, oth = f.get("flightNumber"), f.get(other + "Code")
        if not sched or not fn or not oth:
            continue
        est = at(day, f.get(me + "ActHour") or f.get(me + "EstHour"))
        if est and est < sched - 12 * 3600:   # 过了午夜
            est += 86400
        elif est > sched + 12 * 3600:
            est -= 86400
        raw = (f.get("flightStatus") or "").strip()
        st = VF_STATUS.get(raw)
        if raw in ("起飞", "到达"):
            st = "D" if kind == "D" else ("A" if raw == "到达" else None)
        if st is None:  # 计划 / 到达页上已起飞(还在天上) / 没见过的状态: 按晚没晚算
            st = "L" if est and est - sched >= 15 * 60 else "S"
        term = (f.get(me + "Terminal") or "").upper()
        if re.match(r"T\d", term):
            term = term[1:]   # "T2" -> "2": 屏幕自己会加 T
        if len(term) > 2:
            term = ""     # 曼谷的 "MAIN" 之类: 屏幕上只放得下 T1 这种
        rows.append((sched, st, "$F,%s,%d,%d,%s,%s,%s,%s,%s" % (
            kind, sched, est if est and est != sched else 0,
            clean(fn, 8), clean(oth, 3), clean(term, 2), st, city_en(oth))))
    if not rows:
        raise RuntimeError("飞常准返回 0 条")
    return int(time.time()), pick(rows)


def provider():
    return SETTINGS.get("provider") if SETTINGS.get("provider") in PROVIDERS else "airlabs"


def fetch_every():
    if provider() == "variflight":
        # 大屏只覆盖前后两三个小时, 要勤一点; 一轮两次(出发 + 到达), 30 分钟一轮 ≈ 2900 次/月
        return 30 * 60
    if provider() == "aviationstack":
        # 免费档 100 次/月, 一轮两次(出发 + 到达): 16 小时一轮 ≈ 90 次/月, 留点给出错重试
        return 16 * 3600
    # AirLabs 免费档 1000 次/月, 一轮三次(出发 1 + 到达 2): 140 分钟一轮 ≈ 940 次/月, 留点给出错重试
    return 140 * 60


def retry_after():
    """两边都失败后多久再试: aviationstack 额度太少, 不能两分钟一试"""
    return {"aviationstack": 30 * 60, "variflight": 5 * 60}.get(provider(), 120)


def fetch(kind):
    """kind: 'D' 出发 / 'A' 到达。返回 (抓取时间 epoch, [记录行...])"""
    return {"aviationstack": fetch_aviationstack, "variflight": fetch_variflight}.get(provider(), fetch_airlabs)(kind)


# ---------------- 串口 ----------------
def port_busy(dev):
    """别的程序(比如监控屏的采集端)正开着的口不去碰, 免得往人家协议里塞垃圾。
    Windows 不用查: 那边串口是独占的, 别人开着的口我们打不开。"""
    if WINDOWS:
        return False
    try:
        out = subprocess.run(["lsof", dev], capture_output=True, text=True, timeout=5).stdout
        return bool(out.strip())
    except FileNotFoundError:
        return proc_busy(dev)  # 精简的 Linux 上常常没装 lsof
    except Exception:
        return False


def proc_busy(dev):
    """Linux: 从 /proc 里看有没有别的进程开着这个口(只看得到自己这个用户的进程)"""
    dev, me = os.path.realpath(dev), str(os.getpid())
    try:
        pids = [p for p in os.listdir("/proc") if p.isdigit() and p != me]
    except OSError:
        return False
    for pid in pids:
        try:
            for fd in os.listdir("/proc/%s/fd" % pid):
                if os.path.realpath("/proc/%s/fd/%s" % (pid, fd)) == dev:
                    return True
        except OSError:
            continue
    return False


def ask(ser, line, prefix, timeout=2.0):
    ser.reset_input_buffer()
    ser.write((line + "\n").encode())
    end = time.time() + timeout
    buf = b""
    while time.time() < end:
        buf += ser.read(256)
        # 只认收完整的行: 一行应答可能分两次到, 半截的 $ID 里没有后面的 th/zht/ja, 会被当成不支持这些语种
        for ln in buf.split(b"\n")[:-1]:
            ln = ln.decode(errors="replace").strip()
            if ln.startswith(prefix):
                return ln
    return None


def commit(ser, kind, timeout=10.0):
    """一个方向的航班发完了, 让屏幕换上。返回 True 换好了 / False 中间丢了行, 要重发 / None 一直没应答。
    $E 后面紧跟着问一句 $?: 屏幕按顺序处理, 只答了 $? 就说明 $B 或 $E 丢了, 不用干等到超时。"""
    ser.reset_input_buffer()
    ser.write(("$E,%s\n$?\n" % kind).encode())
    end, again = time.time() + timeout, time.time() + 3
    buf, ok = b"", False
    while time.time() < end:
        buf += ser.read(256)
        *lines, buf = buf.split(b"\n")
        for ln in lines:
            if ln.startswith(b"$OK,%s" % kind.encode()):
                ok = True
                end = min(end, time.time() + 1)  # 把 $? 的应答也收掉, 免得混进下一次
            elif ln.startswith(b"$ID"):
                note_gate(ln.decode(errors="replace"))
                return ok
        if not ok and time.time() > again:
            ser.write(b"$?\n")
            again = time.time() + 3
    return True if ok else None


# 问过、确认不是航班牌的板子(按 USB 序列号即 MAC 记): 拔掉之前不再去碰。
# 这种板子每打开一次串口就可能被复位一次, 每 5 秒探一回的话它就没法正常跑了(比如电波水族箱)。
NOT_BOARDS = set()
# 认出过的航班牌(MAC)记在 boards.json: 这些板子刚上电时可能正忙着自己联网取数, 一时不回话,
# 不能因此当成"不是航班牌"拉黑, 只是下一轮再问
KNOWN_FILE = os.path.join(_HERE, "boards.json")


# 别的程序正在用的板子(比如监控屏): 它断开重连时口会空出一两秒, 不能趁机去抢。
# 见过被占用、或者写不进去的, 过一分钟再说; 三次都写不进去就当成不是航班牌。认出过的航班牌不受影响
HOLD_OFF = 60
SKIP_UNTIL = {}
WRITE_FAILS = {}
LAST_SEEN = {}


def known_boards():
    return set(load_json(KNOWN_FILE, []))


def remember_board(sn):
    if sn and sn not in known_boards():
        save_json(KNOWN_FILE, sorted(known_boards() | {sn}))


def is_usb_board(p):
    """可能是航班牌的串口: Mac 上是 usbmodem; 别的系统按 USB 厂商号认乐鑫(ESP32-C3 自带的 USB 口)"""
    return "usbmodem" in p.device if sys.platform == "darwin" else p.vid == 0x303A


def open_serial(dev):
    if not WINDOWS:
        return serial.Serial(dev, 115200, timeout=0.2, write_timeout=3)
    # Windows 打开串口时默认拉 DTR/RTS, ESP32-C3 的 USB 口会把这当成复位信号: 先放下再打开
    ser = serial.Serial(None, 115200, timeout=0.2, write_timeout=3)
    ser.port = dev
    ser.dtr = ser.rts = False
    ser.open()
    return ser


def open_board():
    forced = os.environ.get("FLIGHTBOARD_PORT")
    ports = [p for p in serial.tools.list_ports.comports() if is_usb_board(p)]
    now = time.time()
    for p in ports:
        if p.serial_number:
            LAST_SEEN[p.serial_number] = now
    # 拔掉的就忘掉, 下次插上重新认。板子自己重启时口会消失几秒, 不算拔掉
    for s in [s for s, t in LAST_SEEN.items() if now - t > 30]:
        del LAST_SEEN[s]
        NOT_BOARDS.discard(s)
        SKIP_UNTIL.pop(s, None)
        WRITE_FAILS.pop(s, None)
    sn = {p.device: p.serial_number for p in ports}
    known = known_boards()
    cands = [forced] if forced else [p.device for p in ports if p.serial_number not in NOT_BOARDS]
    for dev in cands:
        s = sn.get(dev)
        stranger = not forced and s and s not in known
        if not forced and port_busy(dev):
            if stranger:
                SKIP_UNTIL[s] = now + HOLD_OFF
            continue
        if stranger and now < SKIP_UNTIL.get(s, 0):
            continue
        try:
            ser = open_serial(dev)
        except (serial.SerialException, OSError):
            continue
        try:
            time.sleep(0.3)
            for _ in range(3):  # 刚上电时板子可能还在启动
                ident = ask(ser, "$?", "$ID,flightboard", 1.5)
                if ident:
                    remember_board(s)
                    WRITE_FAILS.pop(s, None)
                    return ser, dev, ident
        except (serial.SerialException, OSError) as e:
            # 写不进去: 只跳过这一块, 接着看别的口
            ser.close()
            if stranger:
                WRITE_FAILS[s] = WRITE_FAILS.get(s, 0) + 1
                SKIP_UNTIL[s] = time.time() + HOLD_OFF
                if WRITE_FAILS[s] >= 3:
                    NOT_BOARDS.add(s)
                    log("%s 一直写不进去(%s), 拔掉之前不再探测" % (dev, s))
            else:
                log("%s 没应答: %s" % (dev, e))
            continue
        ser.close()
        if stranger:
            NOT_BOARDS.add(s)
            log("%s 不是航班牌(%s), 拔掉之前不再探测" % (dev, s))
    return None, None, None


def set_airport(code):
    """换机场并记到 airport.txt。返回是否真的变了。"""
    global AIRPORT
    code = (code or "").strip().upper()
    if len(code) != 3 or not code.isalpha() or code == AIRPORT:
        return False
    AIRPORT = code
    with open(os.path.join(_HERE, "airport.txt"), "w", encoding="utf-8") as f:
        f.write(code + "\n")
    return True


def board_airport(ident):
    for part in (ident or "").split(","):
        if part.startswith("apt="):
            return part[4:].strip()
    return ""


def note_gate(ln):
    """登机口版固件: 记下屏幕现在放的是出发(0)还是到达(1)。方向存在板子里, 以板子为准; 别的固件没有这一项。
    认 $ID 行里的 gk= 和切换后回的 $GK,<0|1>"""
    m = re.search(r",gk=([01])", ln) if ln.startswith("$ID") else re.match(r"\$GK,([01])", ln)
    if m:
        STATE["gate"] = int(m.group(1))


def wait_events(ser, secs):
    """两次推送之间听着串口: 屏幕上触摸换了机场会发 $AP,<三字码>, 返回它; 否则到点返回 None"""
    end = time.time() + secs
    buf = b""
    while time.time() < end and CMDQ.empty():  # 控制页面有操作就马上回去处理
        buf += ser.read(256)
        while b"\n" in buf:
            ln, buf = buf.split(b"\n", 1)
            ln = ln.decode(errors="replace").strip()
            if ln.startswith("$AP,"):
                return ln[4:]
            if ln.startswith("$GK,"):  # 手机上切了出发/到达
                note_gate(ln)
    return None


# ---------------- 控制页面 (本机网页, 也是"航班牌"App 里显示的内容) ----------------
class UI(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def _send(self, code, body, ctype="application/json; charset=utf-8"):
        if not isinstance(body, bytes):
            body = json.dumps(body, ensure_ascii=False).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = self.path.split("?")[0]
        static = {"/": ("ui.html", "text/html; charset=utf-8"), "/airports.json": ("airports.json", None),
                  "/countries.json": ("countries.json", None)}
        if path in static:
            name, ctype = static[path]
            try:
                self._send(200, open(os.path.join(_RES, name), "rb").read(), ctype or "application/json; charset=utf-8")
            except OSError:
                self._send(404, {"error": name + " missing"})
        elif path == "/api/state":
            a = AIRPORT_DB.get(AIRPORT)
            self._send(200, dict(STATE, airport=AIRPORT, zh=a[5] if a else "", city=a[1] if a else "",
                                 country=a[4] if a else "", en=a[7] if a and len(a) > 7 else "",
                                 th=a[8] if a and len(a) > 8 else "", lang=SETTINGS["lang"],
                                 provider=provider(), keys={"airlabs": bool(airlabs_key()),
                                                            "aviationstack": bool(aviationstack_key()),
                                                            "variflight": bool(variflight_key())}))
        else:
            self._send(404, {"error": "not found"})

    def do_POST(self):
        # 只接受本页面发来的请求: 别的网站的脚本带不了这个自定义头
        if self.headers.get("X-Flightboard") != "1" or self.headers.get("Host", "").split(":")[0] not in ("127.0.0.1", "localhost"):
            return self._send(403, {"error": "forbidden"})
        try:
            body = json.loads(self.rfile.read(int(self.headers.get("Content-Length") or 0)) or b"{}")
        except ValueError:
            body = {}
        if self.path == "/api/airport":
            code = str(body.get("code", "")).strip().upper()
            if len(code) != 3 or not code.isalpha():
                return self._send(400, {"error": "bad code"})
            NOT_BOARDS.clear()  # 用户在操作: 可能刚把别的板子刷成了航班牌, 重新认一遍
            CMDQ.put(code)
            self._send(200, {"ok": True})
        elif self.path == "/api/lang":
            lang = body.get("lang")
            if lang not in LANGS:
                return self._send(400, {"error": "lang: zh / en / th / zht / ja"})
            SETTINGS["lang"] = lang
            save_json(SETTINGS_FILE, SETTINGS)
            CMDQ.put(None)  # 只是叫醒主循环, 马上推一次
            self._send(200, {"ok": True})
        elif self.path == "/api/gate":
            k = body.get("gate")
            if k not in (0, 1) or isinstance(k, bool):
                return self._send(400, {"error": "gate: 0 出发 / 1 到达"})
            if STATE["gate"] is None:
                return self._send(409, {"error": "no gate sign"})
            CMDQ.put("!gate%d" % k)
            self._send(200, {"ok": True})
        elif self.path == "/api/provider":
            p = body.get("provider")
            if p not in PROVIDERS:
                return self._send(400, {"error": "provider: airlabs / aviationstack / variflight"})
            if p != provider():
                SETTINGS["provider"] = p
                save_json(SETTINGS_FILE, SETTINGS)
                CMDQ.put("!refetch")  # 换了数据源: 马上按新的取一次
            self._send(200, {"ok": True})
        else:
            self._send(404, {"error": "not found"})


def start_ui():
    try:
        srv = ThreadingHTTPServer(("127.0.0.1", UI_PORT), UI)
    except OSError as e:
        log("控制页面起不来(端口 %d 被占?): %s" % (UI_PORT, e))
        return
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    log("控制页面: http://127.0.0.1:%d" % UI_PORT)


def encode(line):
    """泰文按 TIS-620 单字节发(屏幕的泰文字库按它查); 其余都是 ASCII"""
    return line.encode("tis-620" if screen_lang() == "th" else "ascii", errors="replace")


def push(ser, cache):
    # 对时, 顺带告诉屏幕机场的时区(东经为正的分钟数), 屏上的时间都按机场当地时间显示。
    # 时区是从 AirLabs 的数据里算出来的; 还没取到过数据的机场先按北京时间。
    ser.write(("$T,%d,%d\n" % (int(time.time()), SOURCES.get("tz:" + AIRPORT, 480))).encode())
    ser.write(("$C,%d\n" % LANGS.index(screen_lang())).encode())  # 语种: 0 简体 1 英 2 泰 3 繁体 4 日文
    # 顶栏的地名后面本来就跟着三字码, 去掉名字里为区分同城机场加的三字码("东京 HND" -> "东京")
    ser.write(encode("$L,%s\n" % re.sub(r"\s+%s$" % AIRPORT, "", place(AIRPORT))))  # 没有中文名的机场, 顶栏显示这个英文城市名
    # 拔掉电脑后板子自己走 WiFi 取数用: 两家的密钥都带上, 再告诉它用哪家
    if airlabs_key():
        ser.write(("$J,%s\n" % airlabs_key()).encode())
    if aviationstack_key():
        ser.write(("$V,%s\n" % aviationstack_key()).encode())
    if variflight_key():
        ser.write(("$Q,%s\n" % variflight_key()).encode())
    ser.write(("$S,%d\n" % PROVIDERS.index(provider())).encode())
    for kind, (scraped, lines) in cache.items():
        if not lines:
            continue
        for _ in range(3):
            ser.write(("$B,%s,%d\n" % (kind, scraped)).encode())
            for ln in lines:
                # 最后一段是英文地名: 按三字码现查, 改了命名规则不用重新取数就生效
                f = ln.split(",", 8)
                if len(f) == 9 and place(f[5]):
                    f[8] = place(f[5])
                    ln = ",".join(f)
                ser.write(encode(ln + "\n"))
                time.sleep(0.004)
            ack = commit(ser, kind)  # 屏幕正在画页面时要等它画完
            if ack is not False:
                break
        if not ack:
            raise serial.SerialException("屏幕没应答")
    # 语种再发一遍: 前面那句万一丢了, 不用等到下一轮推送才换过来。没丢的话屏幕不会重画
    ser.write(("$C,%d\n" % LANGS.index(screen_lang())).encode())


# 一轮里因为断线没取到的方向: kinds 哪几个, at 几点补取, n 补过几次
RETRY = {"kinds": [], "at": 0, "n": 0}


def net_error(e):
    """连接没建起来、中途断了、对方服务器临时出错: 值得很快再试。
    密钥不对、额度用完、返回 0 条这类, 马上重试也没用, 只会白扣额度。"""
    if isinstance(e, urllib.error.HTTPError):
        return e.code >= 500
    return isinstance(e, (OSError, http.client.HTTPException))


def fetch_retry(kind, tries=3):
    """取一个方向; 连不上就隔两秒再试, 一共 3 次。等到超时的不当场重试, 免得页面卡很久"""
    for i in range(tries):
        try:
            return fetch(kind)
        except Exception as e:
            slow = isinstance(e, TimeoutError) or isinstance(getattr(e, "reason", None), (TimeoutError, socket.timeout)) \
                or isinstance(e, socket.timeout)
            if i == tries - 1 or slow or isinstance(e, urllib.error.HTTPError) or not net_error(e):
                raise
            time.sleep(2)


def save_cache(cache, when):
    save_json(CACHE_FILE, {"airport": AIRPORT, "provider": provider(), "time": when, "data": cache,
                           "missing": RETRY["kinds"]})


def refresh(cache, kinds=("D", "A"), when=None):
    """取出发和到达(补取时只取 kinds 里的)。返回是否至少有一边成功。
    when: 补取时传这一轮原来的取数时间, 下一轮仍按原来的时间表。"""
    STATE.update(status="loading", error="")
    ok, err, missing = False, "", []
    for kind in kinds:
        try:
            scraped, lines = fetch_retry(kind)
            cache[kind] = (scraped, lines)
            ok = True
            log("取数 %s: %d 条" % (kind, len(lines)))
        except Exception as e:  # 网络抖动不该让常驻进程退出, 沿用旧数据
            err = hide_keys(str(e))
            log("取数 %s 失败: %s" % (kind, err))
            if net_error(e):
                missing.append(kind)
    # 只断了一边: 过几分钟单独补这一边, 越试越疏(2、4、8 … 最多 60 分钟)。两边都失败的由 run() 整轮重来
    n = RETRY["n"] + 1 if when else 0
    if when or ok:
        RETRY.update(kinds=missing, n=n, at=time.time() + min(retry_after() * 2 ** min(n, 6), 3600))
    else:
        RETRY.update(kinds=[], n=0, at=0)
    if ok or when:
        save_cache(cache, when or time.time())
    STATE["error"] = "" if ok else err
    return ok


def load_cache():
    """重启后接着用上次取的数据, 没过期就不重新取。返回 (cache, 取数时间)。"""
    RETRY.update(kinds=[], n=0, at=0)
    c = load_json(CACHE_FILE, {})
    if (c.get("airport") != AIRPORT or c.get("provider", "airlabs") != provider() or not c.get("data")
            or time.time() - c.get("time", 0) > fetch_every()):
        return {}, 0
    RETRY["kinds"] = list(c.get("missing") or [])  # 上次没取到的那一边, 启动后马上补
    return {k: (v[0], v[1]) for k, v in c.get("data", {}).items()}, c["time"]


def sync_state(ser, cache, last_fetch):
    n = {k: len(v[1]) for k, v in cache.items()}
    STATE.update(connected=ser is not None, dep=n.get("D", 0), arr=n.get("A", 0), updated=last_fetch)
    if ser is None:
        STATE["status"] = "offline"
        STATE["gate"] = None
    elif STATE["status"] != "loading":
        STATE["status"] = "ok" if n else "error"


def run(once=False):
    cache, last_fetch = ({}, 0) if once else load_cache()
    ser = None
    want = None  # 控制页面选了机场、但还没来得及告诉屏幕的
    gate = None  # 控制页面点了登机口屏的出发/到达、还没发出去的
    if not once:
        start_ui()
    while True:
        sync_state(ser, cache, last_fetch)
        while not CMDQ.empty():
            c = CMDQ.get()
            if c == "!refetch":         # 换了数据源
                cache, last_fetch = {}, 0
                log("数据源改成 %s" % provider())
                continue
            if c and c.startswith("!gate"):
                gate = int(c[-1])
                continue
            want = c or want            # None = 只是叫醒(改了设置)
        if want and ser is None and set_airport(want):
            # 屏幕没插着也先记下来, 页面马上显示新机场; want 留着, 等屏幕接上再告诉它
            log("换机场(等屏幕接上再发): %s %s" % (AIRPORT, city_en(AIRPORT, 30)))
            cache, last_fetch = load_cache()
        try:
            if ser is None:
                ser, dev, ident = open_board()
                if ser is None:
                    if once:
                        log("没找到航班牌")
                        return 1
                    for _ in range(25):  # 等 5 秒再找, 期间页面有操作就提前醒
                        if not CMDQ.empty():
                            break
                        time.sleep(0.2)
                    continue
                log("已连接 %s  %s" % (dev, ident))
                STATE["gate"], gate = None, None
                note_gate(ident)
                BOARD["tft"] = ",tft=1" in ident
                BOARD["th"] = BOARD["tft"] or ",th=1" in ident  # 能不能显示泰文(旧串口屏固件不能)
                BOARD["zht"] = ",zht=1" in ident  # 能不能显示繁体(v1.7 起的固件)
                BOARD["ja"] = ",ja=1" in ident  # 能不能显示日文(新的彩屏固件)
                # 机场以电脑为准: 板子里存的(可能是很久以前的)机场和电脑上的不一样, 就改成电脑上的。
                # 几块板子轮流插拔时, 不会因为某块板子存着旧机场把电脑的设置改掉、白扣额度
                was = board_airport(ident)
                if not want and was and was != AIRPORT:
                    want = AIRPORT
                    log("屏幕里存的是 %s, 改成电脑上的 %s" % (was, AIRPORT))
            if want:
                ser.write(("$A,%s\n" % want).encode())
                if set_airport(want):
                    log("换机场: %s %s" % (AIRPORT, city_en(AIRPORT, 30)))
                    cache, last_fetch = load_cache()
                want = None
            if gate is not None:
                ser.write(("$W,%d\n" % gate).encode())
                log("登机口屏换成%s" % ("到达" if gate else "出发"))
                gate = None
            # 连上屏幕、确认了机场之后才取数: 屏幕没插着就不白扣额度
            if time.time() - last_fetch >= fetch_every():
                sync_state(ser, cache, last_fetch)
                ok = refresh(cache)
                # 两边都失败: 过一会儿再试(AirLabs 2 分钟, aviationstack 30 分钟), 不等满一轮
                last_fetch = time.time() if ok else time.time() - fetch_every() + retry_after()
                STATE["status"] = "ok" if cache else "error"
            elif RETRY["kinds"] and time.time() >= RETRY["at"]:
                sync_state(ser, cache, last_fetch)
                refresh(cache, tuple(RETRY["kinds"]), last_fetch)
                STATE["status"] = "ok" if cache else "error"
            push(ser, cache)
            if once:
                log("已推送")
                return 0
        except (serial.SerialException, OSError) as e:
            log("串口断开: %s" % e)
            try:
                ser.close()
            except Exception:
                pass
            ser = None
            if once:
                return 1
            time.sleep(3)
            continue
        sync_state(ser, cache, last_fetch)
        try:
            apt = wait_events(ser, PUSH_EVERY)
        except (serial.SerialException, OSError):
            apt = None
        if apt and set_airport(apt):
            log("屏幕上换了机场: %s" % AIRPORT)
            cache.clear()
            last_fetch = 0


# ---------------- Windows: 双击 exe 就装成开机自启 ----------------
RUN_KEY = r"Software\Microsoft\Windows\CurrentVersion\Run"


def ui_running():
    try:
        urllib.request.build_opener(urllib.request.ProxyHandler({})).open(
            "http://127.0.0.1:%d/api/state" % UI_PORT, timeout=2)
        return True
    except Exception:
        return False


def win_install():
    """双击 FlightBoard.exe: 登记成开机自启(当前用户, 不用管理员), 在后台运行, 打开控制页面。
    已经在运行就只打开页面。程序就在它所在的文件夹里跑, 密钥文件也放这里。"""
    import webbrowser
    import winreg
    if ui_running():
        webbrowser.open("http://127.0.0.1:%d" % UI_PORT)
        return 0
    with winreg.CreateKey(winreg.HKEY_CURRENT_USER, RUN_KEY) as k:
        winreg.SetValueEx(k, "FlightBoard", 0, winreg.REG_SZ, '"%s" run' % sys.executable)
    log("已登记开机自启: %s" % sys.executable)
    threading.Timer(2, webbrowser.open, ["http://127.0.0.1:%d" % UI_PORT]).start()
    return run_forever()


def win_remove():
    import ctypes
    import winreg
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, RUN_KEY, 0, winreg.KEY_SET_VALUE) as k:
            winreg.DeleteValue(k, "FlightBoard")
    except OSError:
        pass
    subprocess.run(["taskkill", "/F", "/IM", os.path.basename(sys.executable), "/FI", "PID ne %d" % os.getpid()],
                   capture_output=True, creationflags=0x08000000)  # CREATE_NO_WINDOW
    ctypes.windll.user32.MessageBoxW(None, "已停止航班牌电脑端，并取消开机自启。", "航班牌", 0x40)
    return 0


def run_forever():
    """Windows 没有 Mac 那样挂了自动拉起的后台服务: 自己兜住意外错误, 歇一会儿重来"""
    while True:
        try:
            return run()
        except Exception as e:
            log("意外错误, 10 秒后重来: %r" % e)
            time.sleep(10)


def main():
    frozen = getattr(sys, "frozen", False)
    cmd = sys.argv[1] if len(sys.argv) > 1 else ("install" if frozen and WINDOWS else "run")
    if cmd == "install" and WINDOWS:
        return win_install()
    if cmd == "remove" and WINDOWS:
        return win_remove()
    if cmd in ("run", "once"):
        return run_forever() if cmd == "run" and frozen else run(once=cmd == "once")
    if cmd == "airport" and len(sys.argv) > 2:
        # 后台程序在跑(它占着串口)就交给它; 没在跑才自己开串口
        try:
            req = urllib.request.Request("http://127.0.0.1:%d/api/airport" % UI_PORT,
                                         data=json.dumps({"code": sys.argv[2]}).encode(),
                                         headers={"Content-Type": "application/json", "X-Flightboard": "1"})
            urllib.request.urlopen(req, timeout=3)
            print("已换成", sys.argv[2].upper())
            return 0
        except OSError:
            pass
    ser, dev, ident = open_board()
    if ser is None:
        print("没找到航班牌(没插, 或者端口被别的程序占着)")
        return 1
    if cmd == "status":
        print(dev, ident)
    elif cmd == "wifi":
        ssid = input("WiFi 名称: ").strip()
        pw = getpass.getpass("WiFi 密码(输入不回显): ")
        print(ask(ser, "$W,%s\t%s" % (ssid, pw), "$OK,W", 3) or "屏幕没应答")
        for _ in range(15):
            time.sleep(1)
            ident = ask(ser, "$?", "$ID", 1.5) or ""
            if "wifi=2" in ident:
                print("已连上:", ident)
                return 0
        print("15 秒内没连上, 检查名称/密码(只支持 2.4G):", ident)
    elif cmd == "airport":
        code = (sys.argv[2] if len(sys.argv) > 2 else "").upper()
        if len(code) != 3 or not code.isalpha():
            print("用法: host.py airport CAN")
            return 2
        ser.write(("$A,%s\n" % code).encode())
        set_airport(code)
        print("已换成", code, "(常驻的 host.py run 重新连上后会跟着换)")
    elif cmd == "wifi-clear":
        print(ask(ser, "$W-", "$OK,W", 3) or "屏幕没应答")
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
