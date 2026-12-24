"""测试找屏幕时不去打扰别的板子(比如监控屏)。串口和时钟都是假的, 不碰真设备。

    python3 tools/linux/test_ports.py [host.py 所在文件夹]
"""
import os
import shutil
import sys
import tempfile
import types

SRC = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else
                      os.path.join(os.path.dirname(__file__), "..", "..", "flightboard_host"))
tmp = tempfile.mkdtemp()
for f in ("host.py", "ui.html", "airports.json", "countries.json"):
    shutil.copy(os.path.join(SRC, f), tmp)
if os.path.isdir(os.path.join(SRC, "lib")):
    shutil.copytree(os.path.join(SRC, "lib"), os.path.join(tmp, "lib"))
os.environ.pop("FLIGHTBOARD_PORT", None)
sys.path.insert(0, tmp)
import host  # noqa: E402

clock = [1e9]
host.time = types.SimpleNamespace(time=lambda: clock[0], strftime=lambda f: "",
                                  sleep=lambda s: clock.__setitem__(0, clock[0] + s))
host.is_usb_board = lambda p: True
plugged, busy, hang, boards, opened = [], set(), set(), set(), []


class Ser:
    def __init__(self, dev):
        self.dev = dev

    def close(self):
        pass


def open_serial(dev):
    opened.append(dev)
    return Ser(dev)


def ask(ser, *a):
    if ser.dev in hang:
        raise host.serial.SerialTimeoutException("Write timeout")
    return "$ID,flightboard" if ser.dev in boards else None


host.open_serial, host.ask, host.port_busy = open_serial, ask, lambda d: d in busy
host.serial.tools.list_ports.comports = lambda: [types.SimpleNamespace(device=d, serial_number="SN" + d) for d in plugged]


def scan(secs):
    """每 5 秒找一次, 找 secs 秒; 返回找到的口和期间打开过哪些口"""
    opened.clear()
    found, end = None, clock[0] + secs
    while clock[0] < end and not found:
        found = host.open_board()[1]
        clock[0] += 5
    return found, list(opened)


def check(what, got, want):
    print("通过" if got == want else "没通过", what, "" if got == want else "%r 应为 %r" % (got, want), flush=True)
    if got != want:
        os._exit(1)


plugged[:] = ["mon"]
busy.add("mon")
hang.add("mon")
check("监控程序占着口: 不碰", scan(60), (None, []))
busy.clear()
check("它断开重连的空档: 不抢", scan(30), (None, []))
busy.add("mon")
scan(10)
plugged.clear()
scan(10)
plugged[:] = ["mon"]
busy.clear()
check("它自己重启、口消失十秒: 也不抢", scan(30), (None, []))
check("没人用又写不进去: 一小时最多试 3 次", scan(3600), (None, ["mon"] * 3))
plugged[:] = ["mon", "fb"]
boards.add("fb")
check("旁边插上航班牌: 直接认出来", scan(60), ("fb", ["fb"]))
plugged[:] = ["fb"]
hang.add("fb")
host.open_board()
hang.discard("fb")
check("认出过的航班牌一时没应答: 下一轮就能连上", scan(6), ("fb", ["fb"]))
plugged.clear()
scan(60)
plugged[:] = ["mon2", "fb2"]
hang.add("mon2")
boards.add("fb2")
check("前面那块写不进去, 不耽误找到后面的航班牌", scan(20), ("fb2", ["mon2", "fb2"]))
plugged[:] = ["mon"]
hang.clear()
boards.add("mon")
clock[0] += 60
check("拔掉再插、刷成了航班牌: 能重新认出来", scan(60), ("mon", ["mon"]))
shutil.rmtree(tmp, ignore_errors=True)
print("全部通过", flush=True)
os._exit(0)
