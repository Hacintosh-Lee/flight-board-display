#!/usr/bin/env python3
"""从维基数据(Wikidata, CC0)批量取机场和服务城市的日文名, 存到 assets/wikidata/ja_names.json:
    {三字码: {"ap": 机场日文名, "cities": [{"en": 英文城市名, "ja": 日文城市名}, ...]}}
只在生成时用; make_fb_gbk.ja_names() 读取。中断了再跑会接着取没取过的。"""
import json
import os
import sys
import time
import urllib.parse
import urllib.request

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
OUT = os.path.join(ROOT, "assets", "wikidata", "ja_names.json")
Q = """SELECT ?iata ?apja ?en ?ja WHERE {
  VALUES ?iata { %s }
  ?ap wdt:P238 ?iata .
  OPTIONAL { ?ap rdfs:label ?apja . FILTER(LANG(?apja) = "ja") }
  OPTIONAL { ?ap wdt:P931 ?c . ?c rdfs:label ?en . FILTER(LANG(?en) = "en")
             ?c rdfs:label ?ja . FILTER(LANG(?ja) = "ja") }
}"""
BATCH = 400


def run(codes):
    q = Q % " ".join('"%s"' % c for c in codes)
    url = "https://query.wikidata.org/sparql?" + urllib.parse.urlencode({"query": q, "format": "json"})
    req = urllib.request.Request(url, headers={"User-Agent": "flightboard-names/1.0 (personal airport display)"})
    with urllib.request.urlopen(req, timeout=90) as r:
        return json.load(r)["results"]["bindings"]


def main():
    airports = json.load(open(os.path.join(ROOT, "flightboard_host", "airports.json"), encoding="utf-8"))
    have = json.load(open(OUT, encoding="utf-8")) if os.path.exists(OUT) else {}
    todo = [a[0] for a in airports if a[0] not in have]
    for i in range(0, len(todo), BATCH):
        batch = todo[i:i + BATCH]
        for _ in range(5):
            try:
                rows = run(batch)
                break
            except Exception as e:  # 查询接口限流时等一会儿再来
                print("retry", i, e, file=sys.stderr, flush=True)
                time.sleep(65)
        else:
            continue
        for c in batch:
            have[c] = {"ap": "", "cities": []}
        for r in rows:
            e = have[r["iata"]["value"]]
            e["ap"] = e["ap"] or r.get("apja", {}).get("value", "")
            if "ja" in r:
                c = {"en": r["en"]["value"], "ja": r["ja"]["value"]}
                if c not in e["cities"]:
                    e["cities"].append(c)
        json.dump(have, open(OUT, "w", encoding="utf-8"), ensure_ascii=False)
        print("%d/%d" % (min(i + BATCH, len(todo)), len(todo)), flush=True)
        if i + BATCH < len(todo):
            time.sleep(15)
    print("done: %d 个机场, 有机场日文名 %d, 有城市日文名 %d" % (
        len(have), sum(1 for v in have.values() if v["ap"]), sum(1 for v in have.values() if v["cities"])))


if __name__ == "__main__":
    main()
