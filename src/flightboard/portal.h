// 手机设置页: 不用电脑也能配 WiFi、换机场、换语言、填数据源密钥。
//
// 板子一直开着一个热点 "FlightBoard-XXXX"(没有密码): 没配 WiFi 时用它配, 配好以后也不关,
// 随时用手机连上它就能改机场、语言、WiFi、数据源。手机连上后一般会自动弹出设置页; 没弹就浏览器打开 192.168.4.1。
// 在同一个 WiFi 下用板子的 IP 也能打开这个页面。
// 设置页不会把 WiFi 密码和数据源密钥发出去(只说有没有), 所以别人连上热点也看不到。
//
// 本文件由 main.cpp 在定义完全局变量之后 include, 直接用那边的变量和函数。
#pragma once

static WebServer web(80);
static DNSServer dnsSrv;
static uint32_t staLostMs = 0, staRetryMs = 0, applyWifiAt = 0;

static void apStart() {
  if (apOn) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(apName);
  // Super Mini 的陶瓷天线满功率时发不出去, 热点谁都搜不到; 和连路由器时一样降到 8.5 dBm
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  dnsSrv.start(53, "*", WiFi.softAPIP());  // 所有域名都指向自己, 手机才会弹出设置页
  // 热点开着时, 后台自动重连会不停换信道扫描, 手机那边会掉线; 改成没人连热点时才定时试一次
  WiFi.setAutoReconnect(false);
  apOn = true;
  dirty = true;
}

// 泰文 TIS-620 -> UTF-8(网页要 UTF-8)
static String tisToUtf8(const char *s) {
  String o;
  for (; s && *s; s++) {
    uint8_t b = (uint8_t)*s;
    if (b < 0x80) {
      o += (char)b;
    } else if (b >= 0xA1 && b <= 0xFB) {
      uint16_t u = 0x0E00 + (b - 0xA0);
      o += (char)(0xE0 | (u >> 12));
      o += (char)(0x80 | ((u >> 6) & 0x3F));
      o += (char)(0x80 | (u & 0x3F));
    }
  }
  return o;
}

static const char PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Flight Board</title><style>
:root{--bg:#f7f5f2;--fg:#1d1b19;--mute:#8a847c;--line:#e4dfd8;--card:#fff;--acc:#e0892a}
@media(prefers-color-scheme:dark){:root{--bg:#161514;--fg:#efebe6;--mute:#8d877f;--line:#2e2b28;--card:#1f1e1c}}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--fg);font:16px -apple-system,system-ui,sans-serif}
main{max-width:420px;margin:0 auto;padding:32px 16px 48px}
h1{font-size:28px;margin:0 0 6px;letter-spacing:-.02em}
.st{color:var(--mute);font-size:14px;display:flex;align-items:center;gap:8px;margin-bottom:12px}
.dot{width:8px;height:8px;border-radius:50%;background:#c9c2b8}.ok .dot{background:#3aa55d}
label{display:block;font-size:13px;color:var(--mute);margin:20px 0 6px}
input,select{width:100%;font:inherit;padding:12px;border:1px solid var(--line);border-radius:10px;background:var(--card);color:var(--fg);-webkit-appearance:none}
.seg{display:flex;border:1px solid var(--line);border-radius:10px;overflow:hidden;background:var(--card)}
.seg button{flex:1;border:0;background:none;padding:12px;font:inherit;color:var(--fg)}
.seg button.on{background:var(--fg);color:var(--bg)}
.nm{font-size:13px;color:var(--mute);margin-top:6px;min-height:1.2em}
details{margin-top:20px}summary{color:var(--mute);font-size:13px;cursor:pointer}
.go{margin-top:28px;width:100%;padding:14px;border:0;border-radius:12px;background:var(--acc);color:#fff;font:600 16px -apple-system,system-ui,sans-serif}
.go:disabled{opacity:.5}.msg{text-align:center;color:var(--mute);font-size:14px;margin-top:14px;min-height:1.2em}
body.gate{--bg:#0b0d12;--fg:#fff;--mute:#8a93a3;--line:#262c3a;--card:#141925;--acc:#ffc107}
.gate .go{color:#111}.gate h1{display:flex;align-items:center;gap:12px}.gate h1:before{content:'\2192';background:#ffc107;color:#111;padding:0 12px 4px}
</style></head><body><main>
<h1 id=t></h1><div class=st id=st><span class=dot></span><span id=sx></span></div>
<div id=gkd hidden><label id=lgk></label><div class=seg id=gk><button data-v=0></button><button data-v=1></button></div></div>
<label id=lw></label><select id=ssid></select>
<label id=lp></label><input id=pass type=password autocomplete=off>
<label id=la></label><input id=apt maxlength=3 autocapitalize=characters autocomplete=off><div class=nm id=nm></div>
<label id=ll></label><div class=seg id=lang><button data-v=0>中文</button><button data-v=1>EN</button><button data-v=2>ไทย</button><button data-v=3>繁體</button><button data-v=4 id=ja hidden>日本語</button></div>
<details id=kd><summary id=lk></summary><div class=seg id=src style="margin-top:12px"><button data-v=0>AirLabs</button><button data-v=1>aviationstack</button><button data-v=2 id=vfb>飞常准</button></div>
<label id=lkn></label><input id=key type=password autocomplete=off><div class=nm id=kq></div></details>
<button class=go id=go></button><div class=msg id=msg></div>
</main><script>
const TX=[
{t:'航班牌',w:'WiFi',p:'密码',a:'机场三字码',l:'屏幕语言',k:'数据源',go:'保存',ok:'已连接 ',no:'未连接 WiFi',sc:'正在扫描…',bad:'找不到这个机场',sv:'已保存，正在连接…',done:'已连接，屏幕马上会更新',fail:'没连上，检查一下密码',kh:'已填写，留空不改',kn:'到 %s 免费申请',q:['免费档每月 1000 次，约 2 小时更新一次','免费档每月 100 次，约 16 小时更新一次','填 MCP Key，约 30 分钟更新一次']},
{t:'Flight Board',w:'WiFi',p:'Password',a:'Airport code',l:'Screen language',k:'Data source',go:'Save',ok:'Connected ',no:'WiFi not connected',sc:'Scanning…',bad:'Unknown airport',sv:'Saved, connecting…',done:'Connected, the screen will update shortly',fail:'Could not connect, check the password',kh:'Set, leave blank to keep',kn:'Free at %s',q:['Free plan: 1000 calls/month, updates about every 2 hours','Free plan: 100 calls/month, updates about every 16 hours','Use the MCP Key, updates about every 30 minutes']},
{t:'ป้ายเที่ยวบิน',w:'WiFi',p:'รหัสผ่าน',a:'รหัสสนามบิน',l:'ภาษาหน้าจอ',k:'แหล่งข้อมูล',go:'บันทึก',ok:'เชื่อมต่อแล้ว ',no:'ยังไม่ได้เชื่อมต่อ WiFi',sc:'กำลังสแกน…',bad:'ไม่พบสนามบินนี้',sv:'บันทึกแล้ว กำลังเชื่อมต่อ…',done:'เชื่อมต่อแล้ว หน้าจอจะอัปเดตเร็วๆ นี้',fail:'เชื่อมต่อไม่ได้ ตรวจสอบรหัสผ่าน',kh:'ตั้งไว้แล้ว เว้นว่างเพื่อใช้ค่าเดิม',kn:'สมัครฟรีที่ %s',q:['แพ็กฟรี 1000 ครั้ง/เดือน อัปเดตประมาณทุก 2 ชั่วโมง','แพ็กฟรี 100 ครั้ง/เดือน อัปเดตประมาณทุก 16 ชั่วโมง','ใช้ MCP Key อัปเดตประมาณทุก 30 นาที']},
{t:'航班牌',w:'WiFi',p:'密碼',a:'機場三字碼',l:'螢幕語言',k:'資料來源',go:'儲存',ok:'已連線 ',no:'未連線 WiFi',sc:'正在掃描…',bad:'找不到這個機場',sv:'已儲存，正在連線…',done:'已連線，螢幕馬上會更新',fail:'沒連上，檢查一下密碼',kh:'已填寫，留空不改',kn:'到 %s 免費申請',q:['免費檔每月 1000 次，約 2 小時更新一次','免費檔每月 100 次，約 16 小時更新一次','填 MCP Key，約 30 分鐘更新一次']},
{t:'フライトボード',w:'WiFi',p:'パスワード',a:'空港コード（3文字）',l:'画面の言語',k:'データソース',go:'保存',ok:'接続済み ',no:'WiFi 未接続',sc:'スキャン中…',bad:'空港が見つかりません',sv:'保存しました。接続中…',done:'接続しました。まもなく画面が更新されます',fail:'接続できません。パスワードを確認してください',kh:'設定済み（空欄なら変更なし）',kn:'%s で無料登録',q:['無料プラン：月1000回、約2時間ごとに更新','無料プラン：月100回、約16時間ごとに更新','MCP Key を入力、約30分ごとに更新']}
];
const GT=['登机口屏','Gate Sign','ป้ายประตูขึ้นเครื่อง','登機口螢幕','搭乗口サイン'];
const GK=[['显示','出发','到达'],['Show','Departures','Arrivals'],['แสดง','ขาออก','ขาเข้า'],['顯示','出發','抵達'],['表示','出発','到着']];
const SRC=['airlabs.co','aviationstack.com','cmcp.variflight.com'];
const $=i=>document.getElementById(i);let S={},L=0,X=TX[0],P=0;
// 机场时区现在比 UTC 快多少分钟(含夏令时): 板子从 aviationstack 记下时区名, 手机这边算; 没有就用手机自己的
function tzo(){const d=new Date();d.setSeconds(0,0);if(S.tzn)try{const p=new Intl.DateTimeFormat('en-US',{timeZone:S.tzn,hourCycle:'h23',year:'numeric',month:'2-digit',day:'2-digit',hour:'2-digit',minute:'2-digit'}).formatToParts(d),g=t=>+p.find(x=>x.type==t).value;
return Math.round((Date.UTC(g('year'),g('month')-1,g('day'),g('hour'),g('minute'))-d.getTime())/60000)}catch(e){}return -d.getTimezoneOffset()}
async function j(u,o){return (await fetch(u,o)).json()}
function paint(){X=TX[L];$('t').textContent=S.gate?GT[L]:X.t;$('lw').textContent=X.w;$('lp').textContent=X.p;$('la').textContent=X.a;
if('gk' in S){const g=GK[L],b=document.querySelectorAll('#gk button');$('gkd').hidden=false;$('lgk').textContent=g[0];b.forEach((e,i)=>{e.textContent=g[i+1];e.classList.toggle('on',i==S.gk)})}
$('ll').textContent=X.l;$('lk').textContent=X.k;$('go').textContent=X.go;
$('lkn').textContent=['AirLabs API key','aviationstack API key','飞常准 MCP Key'][P];$('vfb').textContent=L==1||L==2||L==4?'VariFlight':L==3?'飛常準':'飞常准';$('key').placeholder=(S.keys||[])[P]?X.kh:X.kn.replace('%s',SRC[P]);$('kq').textContent=X.q[P];
document.querySelectorAll('#lang button').forEach(b=>b.classList.toggle('on',+b.dataset.v==L));
document.querySelectorAll('#src button').forEach(b=>b.classList.toggle('on',+b.dataset.v==P));status();name()}
function status(){$('st').className='st'+(S.conn?' ok':'');$('sx').textContent=S.conn?X.ok+S.ssid+'  '+S.ip:X.no}
async function name(){const c=$('apt').value.toUpperCase();if(c.length<3){$('nm').textContent='';return}
const r=await j('/api/name?c='+c+'&l='+L);$('nm').textContent=r.name||X.bad}
async function scan(){const s=$('ssid');s.innerHTML='<option>'+X.sc+'</option>';const r=await j('/api/scan');s.innerHTML='';
const list=r.nets.slice();if(S.ssid&&!list.includes(S.ssid))list.unshift(S.ssid);
list.forEach(n=>{const o=document.createElement('option');o.textContent=n;o.selected=n==S.ssid;s.appendChild(o)})}
document.querySelectorAll('#lang button').forEach(b=>b.onclick=()=>{L=+b.dataset.v;paint()});
// 出发/到达: 点一下屏幕马上换, 不用按保存; 没送到就退回原来的
document.querySelectorAll('#gk button').forEach(b=>b.onclick=async()=>{const o=S.gk,v=+b.dataset.v;if(v==o)return;S.gk=v;paint();
try{const r=await fetch('/api/gate',{method:'POST',headers:{'X-Flightboard':'1'},body:new URLSearchParams({k:v})});if(!r.ok)throw 0}catch(e){S.gk=o;paint()}});
document.querySelectorAll('#src button').forEach(b=>b.onclick=()=>{P=+b.dataset.v;$('key').value='';paint()});
$('apt').oninput=()=>{$('apt').value=$('apt').value.toUpperCase();name()};
$('go').onclick=async()=>{$('go').disabled=true;$('msg').textContent=X.sv;
const f=new URLSearchParams({ssid:$('ssid').value,pass:$('pass').value,apt:$('apt').value.toUpperCase(),lang:L,src:P,key:$('key').value,tzo:tzo()});
const chg=$('ssid').value!=S.ssid||$('pass').value;
try{await fetch('/api/save',{method:'POST',headers:{'X-Flightboard':'1'},body:f})}catch(e){}
$('pass').value='';$('key').value='';
for(let i=0;i<20;i++){await new Promise(r=>setTimeout(r,1500));try{S=await j('/api/state')}catch(e){continue}
status();if(!chg||S.conn&&S.ssid==$('ssid').value){$('msg').textContent=X.done;break}if(i==19)$('msg').textContent=X.fail}
$('go').disabled=false};
(async()=>{S=await j('/api/state');if(S.gate){document.body.className='gate';document.title='Gate Sign'}L=S.lang;P=S.src;$('ja').hidden=!S.ja;$('apt').value=S.apt;$('kd').open=!S.keys[P];paint();scan()})();
</script></body></html>)HTML";

static void sendJson(JsonDocument &d) {
  String out;
  serializeJson(d, out);
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", out);
}

static void webState() {
  JsonDocument d;
  bool conn = WiFi.status() == WL_CONNECTED;
  d["conn"] = conn;
  d["ssid"] = wifiSsid;
  d["ip"] = conn ? WiFi.localIP().toString() : String();
  d["apt"] = airport;
  d["lang"] = nameLang;
  d["ja"] = LANG_MAX >= 4;  // 这个版本有没有日文
  d["src"] = srcSel;
#ifdef GATE_SIGN
  d["gate"] = true;  // 设置页换成登机口的标题和黑黄配色
#ifndef GATE_STATIC
  d["gk"] = gateKind;  // 现在放的是出发 0 / 到达 1
#endif
#endif
  d["keys"][0] = alKey.length() > 0;  // 只说有没有, 不把密钥本身发出去
  d["keys"][1] = avKey.length() > 0;
  d["keys"][2] = vfKey.length() > 0;
  d["tzn"] = tzName;
  d["dep"] = boards[0].n;
  d["arr"] = boards[1].n;
  sendJson(d);
}

static void webScan() {
  int n = WiFi.scanNetworks();
  JsonDocument d;
  JsonArray a = d["nets"].to<JsonArray>();
  // 按信号强弱排好(scanNetworks 已经排过), 去掉重名和隐藏的
  for (int i = 0; i < n && a.size() < 20; i++) {
    String s = WiFi.SSID(i);
    if (!s.length()) continue;
    bool dup = false;
    for (JsonVariant v : a) dup = dup || s == v.as<const char *>();
    if (!dup) a.add(s);
  }
  WiFi.scanDelete();
  sendJson(d);
}

static void webName() {
  String c = web.arg("c");
  c.toUpperCase();
  int l = web.arg("l").toInt();
  JsonDocument d;
  const char *p = c.length() == 3 ? fbPlace(c.c_str(), l == 2 ? 2 : 1) : nullptr;
  if (p) d["name"] = l == 2 ? tisToUtf8(p) : String(p);
  sendJson(d);
}

static String pendSsid, pendPass;

static void webSave() {
  // 要求自定义请求头: 别的网页没法跨站偷偷提交(浏览器会先预检, 这里不答应)
  if (web.header("X-Flightboard") != "1") {
    web.send(403, "text/plain", "forbidden");
    return;
  }
  String lang = web.arg("lang");
  if (lang.length()) {
    uint8_t v = (uint8_t)constrain(lang.toInt(), 0, LANG_MAX);
    if (v != nameLang) {
      nameLang = v;
      prefs.putUChar("lang", v);
      needCls = true;
      dirty = true;
    }
  }
  String apt = web.arg("apt");
  apt.trim();
  apt.toUpperCase();
  if (apt.length() == 3 && apt != airport) {
    setAirport(apt.c_str());
    Serial.printf("$AP,%s\n", airport);  // 插着电脑的话, 让电脑跟着换, 由它马上取新机场的数据
  }
  String src = web.arg("src");
  if (src.length()) {
    uint8_t v = (uint8_t)constrain(src.toInt(), 0, 2);
    if (v != srcSel) {
      srcSel = v;
      prefs.putUChar("src", v);
      nextFetchMs = millis();  // 换了数据源: 马上按新的取一次
      fetchState = waitState = -1;
      dirty = true;
    }
  }
  // aviationstack 只给当地时间: 时区由手机算好带过来(AirLabs 自己能算, 不用)
  String tzo = web.arg("tzo");
  if (srcSel == 1 && tzo.length()) {
    int m = tzo.toInt();
    if (m != tzMin && m >= -720 && m <= 840) {
      applyTz(m);
      prefs.putShort("tz", (int16_t)m);
      needCls = true;
      dirty = true;
    }
  }
  String key = web.arg("key");
  key.trim();
  String &dst = keyOf(srcSel);  // 填的是当前选中那家的密钥
  if (key.length() && key != dst) {
    dst = key;
    prefs.putString(keyPref(srcSel), dst);
    nextFetchMs = millis();
    fetchState = waitState = -1;
    dirty = true;
  }
  String ssid = web.arg("ssid"), pass = web.arg("pass");
  if (ssid.length() && (ssid != wifiSsid || pass.length() || WiFi.status() != WL_CONNECTED)) {
    pendSsid = ssid;
    pendPass = pass.length() || ssid != wifiSsid ? pass : wifiPass;  // 同一个 WiFi 不填密码 = 沿用
    applyWifiAt = millis() + 400;  // 先把回应发出去再换 WiFi
  }
  web.send(200, "application/json", "{\"ok\":true}");
}

#ifdef GATE_SIGN
// 出发 / 到达: 单独一个接口, 点了马上换, 不碰 WiFi 那些设置
static void webGate() {
  if (web.header("X-Flightboard") != "1") {
    web.send(403, "text/plain", "forbidden");
    return;
  }
  String k = web.arg("k");
  if (k != "0" && k != "1") {
    web.send(400, "text/plain", "k: 0 / 1");
    return;
  }
  setGateKind(k == "1");
  Serial.printf("$GK,%d\n", gateKind);  // 插着电脑的话, 控制页的按钮跟着换
  web.send(200, "application/json", "{\"ok\":true}");
}
#endif

static void webOther() {
  if (apOn) {
    // 手机连上热点后会探测外网(captive.apple.com 之类), 一律引到设置页, 手机就会自动弹出来
    web.sendHeader("Location", "http://192.168.4.1/");
    web.send(302, "text/plain", "");
  } else {
    web.send(404, "text/plain", "not found");
  }
}

static void portalBegin() {
  uint64_t mac = ESP.getEfuseMac();
#ifdef GATE_SIGN  // 登机口屏的热点和设置页跟航班牌分开, 两块都开着时不会连错
  const char *fmt = "GateSign-%02X%02X";
#else
  const char *fmt = "FlightBoard-%02X%02X";
#endif
  snprintf(apName, sizeof(apName), fmt, (unsigned)((mac >> 32) & 0xFF),
           (unsigned)((mac >> 40) & 0xFF));
  web.on("/", HTTP_GET, [] { web.send_P(200, "text/html; charset=utf-8", PAGE); });
  web.on("/api/state", HTTP_GET, webState);
  web.on("/api/scan", HTTP_GET, webScan);
  web.on("/api/name", HTTP_GET, webName);
  web.on("/api/save", HTTP_POST, webSave);
#ifdef GATE_SIGN
  web.on("/api/gate", HTTP_POST, webGate);
#endif
  web.onNotFound(webOther);
  const char *hdrs[] = {"X-Flightboard"};
  web.collectHeaders(hdrs, 1);
  apStart();  // 热点一直开着, 随时能用手机改设置
  web.begin();
}

static void portalTask() {
  web.handleClient();
  if (apOn) dnsSrv.processNextRequest();

  // 射频每次重新启动(开热点、扫描、重连)都会被系统恢复成满功率, 每秒看一眼, 高了就压回 8.5 dBm
  static uint32_t pwrMs = 0;
  if (millis() - pwrMs > 1000) {
    pwrMs = millis();
    if (WiFi.getMode() != WIFI_OFF && WiFi.getTxPower() > WIFI_POWER_8_5dBm) WiFi.setTxPower(WIFI_POWER_8_5dBm);
  }

  if (applyWifiAt && (int32_t)(millis() - applyWifiAt) >= 0) {
    applyWifiAt = 0;
    wifiSsid = pendSsid;
    wifiPass = pendPass;
    prefs.putString("ssid", wifiSsid);
    prefs.putString("pass", wifiPass);
    WiFi.disconnect();
    wifiStart();
    staLostMs = millis() ? millis() : 1;
    staRetryMs = millis();
    dirty = true;
  }

  if (WiFi.status() == WL_CONNECTED) {
    staLostMs = 0;
    return;
  }
  // 注意不能写 millis() | 1: 偶数时会比 millis() 大 1, 一减就下溢成很大的数, 开机立刻开热点
  if (!staLostMs) staLostMs = millis() ? millis() : 1;
  if (!apOn && (!wifiSsid.length() || (int32_t)(millis() - staLostMs) > 45000)) apStart();
  // 热点开着、又没人连的时候, 每 2 分钟再试一次家里的 WiFi(路由器可能只是比板子晚开机)
  if (apOn && wifiSsid.length() && WiFi.softAPgetStationNum() == 0 && millis() - staRetryMs > 120000UL) {
    staRetryMs = millis();
    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  }
}
