#!/usr/bin/env python3
"""给电脑端的机场表、国家表补上繁体中文名(make_airports.py 最后会调用, 也可以单独跑)。

airports.json 每项第 10 个字段 a[9] 是繁体名(没有中文名就是空串);
countries.json 里每个 {zh, en, th} 加一个 zht。繁体用台湾用字和用词, 台北、台中写"台"。
"""
import json
import os

import opencc

from make_fb_gbk import trad_place

_tw = opencc.OpenCC("s2twp")
HERE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "flightboard_host")


def trad(s):
    return _tw.convert(s or "").replace("臺", "台")


def main():
    p = os.path.join(HERE, "airports.json")
    rows = json.load(open(p, encoding="utf-8"))
    for a in rows:
        while len(a) < 9:
            a.append("")
        del a[9:]
        a.append(trad_place(a[5], trad))
    json.dump(rows, open(p, "w", encoding="utf-8"), ensure_ascii=False, separators=(",", ":"))

    p = os.path.join(HERE, "countries.json")
    groups = json.load(open(p, encoding="utf-8"))
    for title, lst in groups:
        title["zht"] = trad(title["zh"])
        for _, n in lst:
            n["zht"] = trad(n["zh"])
    json.dump(groups, open(p, "w", encoding="utf-8"), ensure_ascii=False, separators=(",", ":"))
    print("繁体名: %d 个机场, %d 组国家" % (sum(1 for a in rows if a[9]), len(groups)))


if __name__ == "__main__":
    main()
