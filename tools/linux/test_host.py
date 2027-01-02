"""不用真屏幕也能跑的电脑端测试(Linux / Mac): 用伪终端装成一块航班牌, 用本机假服务器装成 AirLabs,
并故意让"出发"的前几次连接断掉, 看: 能认出屏幕、推送航班、断线后只补取缺的那一半、控制页面能换机场。

    python3 tools/linux/test_host.py [host.py 所在文件夹]
"""
import json
import os
import pty
import shutil
import sys
import tempfile
import threading
import time
import tty
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

SRC = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else
                      os.path.join(os.path.dirname(__file__), "..", "..", "flightboard_host"))
tmp = tempfile.mkdtemp()  # 拷出来跑: 不碰真的设置、密钥和缓存
for f in ("host.py", "ui.html", "airports.json", "countries.json"):
    shutil.copy(os.path.join(SRC, f), tmp)
if os.path.isdir(os.path.join(SRC, "lib")):
    shutil.copytree(os.path.join(SRC, "lib"), os.path.join(tmp, "lib"))

calls = []          # 每次请求是哪个方向
DROP = [4]          # 前几次"出发"直接断线(一轮里试 3 次, 补取时再断 1 次)


class Api(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        q = parse_qs(urlparse(self.path).query)
        dep = "dep_iata" in q
        calls.append("D" if dep else "A")
        if dep and DROP[0]:
            DROP[0] -= 1
            self.close_connection = True
            return
        me, other = ("dep", "arr") if dep else ("arr", "dep")
        t = time.time() + 3600
        fl = [{"flight_iata": "CZ%d" % (100 + i), "status": "scheduled", other + "_iata": "PEK",
               me + "_time": time.strftime("%Y-%m-%d %H:%M", time.gmtime(t + 60 * i + 8 * 3600)),
               me + "_time_utc": time.strftime("%Y-%m-%d %H:%M", time.gmtime(t + 60 * i))} for i in range(5)]
        body = json.dumps({"response": fl}).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


api = ThreadingHTTPServer(("127.0.0.1", 0), Api)
threading.Thread(target=api.serve_forever, daemon=True).start()

master, slave = pty.openpty()
tty.setraw(slave)
got = []
GK = [0]            # 装成登机口版: 现在放的是出发 0 / 到达 1


def board():
    buf = b""
    while True:
        try:
            buf += os.read(master, 4096)
        except OSError:
            return
        while b"\n" in buf:
            ln, buf = buf.split(b"\n", 1)
            got.append(ln)
            if ln == b"$?":
                os.write(master, b"$ID,flightboard,2,wifi=0,ip=0.0.0.0,dep=0,arr=0,key=0,apt=CAN,tft=1,zht=1,ja=1,gk=%d\n" % GK[0])
            elif ln.startswith(b"$W,"):
                GK[0] = int(ln[3:4])
                os.write(master, b"$GK,%d\n" % GK[0])
            elif ln.startswith(b"$E,"):
                os.write(master, b"$OK," + ln[3:4] + b"\n")


threading.Thread(target=board, daemon=True).start()

for k in ("http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY"):
    os.environ.pop(k, None)
os.environ.update(FLIGHTBOARD_PORT=os.ttyname(slave), AIRLABS_KEY="test", FLIGHTBOARD_AIRPORT="CAN", no_proxy="*")
sys.stdout.reconfigure(line_buffering=True)  # 结尾用 os._exit, 不会替我们把输出刷出去
sys.path.insert(0, tmp)
import host  # noqa: E402

host.AIRLABS_API = "http://127.0.0.1:%d/" % api.server_port
host.PUSH_EVERY = 1
host.UI_PORT = 18377
host.retry_after = lambda: 2
threading.Thread(target=host.run, daemon=True).start()


def wait(what, cond, secs=30):
    end = time.time() + secs
    while time.time() < end:
        if cond():
            print("通过:", what)
            return
        time.sleep(0.1)
    print("没通过:", what, "| 请求", "".join(calls), "| 屏幕收到", got[-5:])
    os._exit(1)


def ui(path, data=None):
    req = urllib.request.Request("http://127.0.0.1:18377" + path, data=data,
                                 headers={"X-Flightboard": "1", "Content-Type": "application/json"})
    return json.load(urllib.request.urlopen(req, timeout=5))


wait("认出屏幕, 推送到达", lambda: any(x.startswith(b"$F,A,") for x in got))
assert not any(x.startswith(b"$F,D,") for x in got), "出发应该还没取到"
wait("断线后自动补上出发", lambda: any(x.startswith(b"$F,D,") for x in got))
assert calls.count("A") == 2, "补取时不该重取到达: " + "".join(calls)
s = ui("/api/state")
assert s["connected"] and s["zh"], s
ui("/api/airport", b'{"code": "PEK"}')
wait("页面上换机场, 屏幕跟着换", lambda: b"$A,PEK" in got)
assert ui("/api/state")["gate"] == 0
ui("/api/gate", b'{"gate": 1}')
wait("登机口屏切到到达", lambda: b"$W,1" in got and ui("/api/state")["gate"] == 1)
GK[0] = 0
os.write(master, b"$GK,0\n")
wait("手机上切回出发, 控制页跟着换", lambda: ui("/api/state")["gate"] == 0)
print("全部通过, 请求顺序", "".join(calls))
shutil.rmtree(tmp, ignore_errors=True)
os._exit(0)
