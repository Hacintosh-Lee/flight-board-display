// 机场航班牌 —— ESP32-C3 Super Mini + UsartGPU 串口屏(横屏 320x240)
//
// 两条数据来路, 谁新用谁:
//   1. USB: 电脑端 flightboard_host/host.py 联网取数后按行推过来 ($T/$B/$F/$E)
//   2. WiFi: 配过 WiFi 后自己去 AirLabs 取(电脑在线的时候不重复取)。
//      没配 WiFi(或连不上)时板子自己开一个热点, 手机连上打开 192.168.4.1 就能设置。
//
// 接线: 屏 RX <- GPIO21, 屏 TX -> GPIO20, 5V 供电。屏幕协议 UsartGPU, 38400 8N1。
// 屏幕能力(见 UsartGPU 说明书): 64 个颜色号可用 SCC 设成任意 RGB565(掉电复位),
// 一行命令缓冲 1024 字节, 内置 12/16 点阵字库, DSD 可整数倍放大, CBOF 画圆角矩形。
#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WebServer.h>
#include "lwip/dns.h"
#include <DNSServer.h>
#include <sys/time.h>
#include <time.h>

#include "fb_gbk.h"

// 屏幕有两种: 默认是 UsartGPU 串口屏; 加 -DDISPLAY_TFT 则是 SPI 直驱的 ST7789(见 tft.h)。
// 界面代码始终生成串口屏的命令行, TFT 版只是在本机把这些命令画出来。
#ifdef DISPLAY_TFT
#include "tft.h"
#else
#include "thai.h"  // 串口屏没有泰文字库: 泰文用彩屏同一份字模排好, 拆成矩形画上去
#endif

#define SCR_TX 21
#define SCR_RX 20
#define SCR_BAUD 38400
// 屏幕方向: 默认不发方向指令, 用屏幕自己存的方向。要强制就定义成 0~3 (DR0 横屏 / DR2 横屏倒立)
#ifndef SCR_DIR
#define SCR_DIR -1
#endif

#define DEFAULT_AIRPORT "CAN"  // 电脑端可用 $A 改, 存在 flash 里
#define AIRLABS_URL "https://airlabs.co/api/v9/schedules"
// 板子上用明文 HTTP: 国内直连 Cloudflare 时, 100 KB 的 HTTPS 响应常常下到一半就卡住(实测两次都断)。
// 代价是密钥在网上明文传(免费档的密钥, 只能查航班)。电脑端仍走 HTTPS。
#define AVSTACK_URL "http://api.aviationstack.com/v1/flights"
#define VF_MCP_URL "https://c-gw.variflight.com/chat_message/mcp/api"

// ---------- 调色板: 颜色号 -> RGB888, 开机用 SCC 写进屏幕 ----------
enum {
  C_BG = 0,      // 页面底色
  C_ROW_A = 1,   // 斑马纹
  C_ROW_B = 2,
  C_HDR = 3,     // 顶栏
  C_AMBER = 4,   // 航班号 / 强调色 (机场翻牌的琥珀黄)
  C_WHITE = 5,
  C_DIM = 6,     // 次要文字
  C_LINE = 7,
  C_SLATE = 8,   // "计划"胶囊
  C_GREEN = 9,
  C_RED = 10,
  C_CYAN = 11,
  C_INK = 12,    // 亮色块上的深色字
  C_SOFT = 13,   // 比白暗一档
  C_ORANGE = 14,
  C_SCAN = 15,   // 扫描刷新时的行高亮
  C_CLK1 = 16,   // 串口屏平滑时钟的两档过渡色: 白字在顶栏底色上的 1/3、2/3 混合
  C_CLK2 = 17,
  // 航司品牌色
  B_RED = 20, B_MAROON, B_BLUE, B_NAVY, B_SKY, B_GREEN, B_TEAL, B_ORANGE, B_GOLD, B_PURPLE, B_GREY, B_YELLOW,
};

struct PalEntry { uint8_t idx; uint32_t rgb; };
static const PalEntry PALETTE[] = {
    {C_BG, 0x060A12},    {C_ROW_A, 0x0C1322}, {C_ROW_B, 0x151E32}, {C_HDR, 0x0F2D5C},
    {C_AMBER, 0xFFC107}, {C_WHITE, 0xFFFFFF}, {C_DIM, 0x7C8798},   {C_LINE, 0x26324A},
    {C_SLATE, 0x24324C}, {C_GREEN, 0x22C55E}, {C_RED, 0xE5343A},   {C_CYAN, 0x38BDF8},
    {C_INK, 0x0A0F1A},   {C_SOFT, 0xC9D3E0},  {C_ORANGE, 0xFF8A1F}, {C_SCAN, 0x1F4C8F},
    {C_CLK1, 0x5F7395},  {C_CLK2, 0xAFB9CA},
    {B_RED, 0xD7141A},   {B_MAROON, 0x7A1232}, {B_BLUE, 0x0A66C2},  {B_NAVY, 0x14306E},
    {B_SKY, 0x2FA7E0},   {B_GREEN, 0x0E9F4F},  {B_TEAL, 0x0B6B66},  {B_ORANGE, 0xF26B1D},
    {B_GOLD, 0xE5B020},  {B_PURPLE, 0x5B2A86}, {B_GREY, 0x4A5568},  {B_YELLOW, 0xFFD400},
};

// ---------- 航司徽标: 品牌底色 + 尾翼色条 + 二字码 ----------
struct Airline { char code[3]; uint8_t bg, stripe, fg; };
static const Airline AIRLINES[] = {
    // 国内
    {"CZ", B_BLUE, B_RED, C_WHITE},     {"MU", B_NAVY, B_RED, C_WHITE},     {"CA", B_RED, B_GOLD, C_WHITE},
    {"HU", B_RED, B_YELLOW, C_WHITE},   {"ZH", B_RED, B_GOLD, C_WHITE},     {"3U", B_RED, C_WHITE, C_WHITE},
    {"MF", B_SKY, C_WHITE, C_WHITE},    {"SC", B_NAVY, B_ORANGE, C_WHITE},  {"FM", B_RED, C_WHITE, C_WHITE},
    {"HO", B_MAROON, B_GOLD, C_WHITE},  {"9C", B_GREEN, C_WHITE, C_WHITE},  {"AQ", B_RED, B_YELLOW, C_WHITE},
    {"GS", B_ORANGE, B_RED, C_WHITE},   {"JD", B_RED, B_GOLD, C_WHITE},     {"8L", B_ORANGE, B_GOLD, C_WHITE},
    {"PN", B_RED, B_ORANGE, C_WHITE},   {"EU", B_BLUE, B_GOLD, C_WHITE},    {"KY", B_GREEN, B_GOLD, C_WHITE},
    {"TV", B_RED, B_YELLOW, C_WHITE},   {"NS", B_BLUE, C_WHITE, C_WHITE},   {"G5", B_RED, B_GREY, C_WHITE},
    {"BK", B_BLUE, B_ORANGE, C_WHITE},  {"DZ", B_BLUE, B_SKY, C_WHITE},     {"GJ", B_SKY, B_GOLD, C_WHITE},
    {"QW", B_BLUE, B_SKY, C_WHITE},     {"DR", B_GOLD, B_RED, C_INK},       {"UQ", B_GREEN, B_YELLOW, C_WHITE},
    {"Y8", B_NAVY, B_GOLD, C_WHITE},    {"RY", B_RED, B_NAVY, C_WHITE},     {"A6", B_ORANGE, B_YELLOW, C_WHITE},
    {"GX", B_BLUE, B_GREEN, C_WHITE},   {"JR", B_RED, B_GOLD, C_WHITE},     {"KN", B_RED, B_BLUE, C_WHITE},
    {"GY", B_BLUE, B_GOLD, C_WHITE},    {"FU", B_RED, B_GOLD, C_WHITE},     {"LT", B_BLUE, B_RED, C_WHITE},
    {"OQ", B_BLUE, B_RED, C_WHITE},     {"CN", B_RED, B_GOLD, C_WHITE},     {"GT", B_BLUE, B_SKY, C_WHITE},
    // 港澳台
    {"CX", B_TEAL, C_WHITE, C_WHITE},   {"HX", B_RED, B_PURPLE, C_WHITE},   {"UO", B_PURPLE, B_ORANGE, C_WHITE},
    {"NX", B_RED, B_BLUE, C_WHITE},     {"CI", B_PURPLE, B_RED, C_WHITE},   {"BR", B_GREEN, B_ORANGE, C_WHITE},
    {"JX", B_GOLD, B_GREY, C_INK},      {"IT", B_YELLOW, B_GREY, C_INK},
    // 日韩
    {"JL", B_RED, C_WHITE, C_WHITE},    {"NH", B_NAVY, B_SKY, C_WHITE},     {"MM", B_PURPLE, B_RED, C_WHITE},
    {"KE", B_SKY, B_RED, C_WHITE},      {"OZ", B_GREY, B_RED, C_WHITE},     {"7C", B_ORANGE, C_WHITE, C_WHITE},
    {"LJ", B_GREEN, B_PURPLE, C_WHITE}, {"TW", B_RED, C_WHITE, C_WHITE},    {"BX", B_BLUE, B_SKY, C_WHITE},
    // 东南亚 / 南亚
    {"SQ", B_NAVY, B_GOLD, C_WHITE},    {"TR", B_YELLOW, B_GREY, C_INK},    {"MH", B_NAVY, B_RED, C_WHITE},
    {"AK", B_RED, C_WHITE, C_WHITE},    {"D7", B_RED, C_WHITE, C_WHITE},    {"FD", B_RED, C_WHITE, C_WHITE},
    {"TG", B_PURPLE, B_GOLD, C_WHITE},  {"SL", B_RED, B_ORANGE, C_WHITE},   {"VN", B_TEAL, B_GOLD, C_WHITE},
    {"VJ", B_RED, B_YELLOW, C_WHITE},   {"PR", B_NAVY, B_RED, C_WHITE},     {"5J", B_YELLOW, B_BLUE, C_INK},
    {"GA", B_TEAL, B_SKY, C_WHITE},     {"K6", B_NAVY, B_RED, C_WHITE},     {"AI", B_RED, B_ORANGE, C_WHITE},
    {"6E", B_NAVY, B_SKY, C_WHITE},     {"UL", B_RED, B_TEAL, C_WHITE},
    // 中东 / 非洲
    {"EK", B_RED, B_GOLD, C_WHITE},     {"QR", B_MAROON, B_GREY, C_WHITE},  {"EY", B_GOLD, B_GREY, C_INK},
    {"SV", B_GREEN, B_GOLD, C_WHITE},   {"TK", B_RED, C_WHITE, C_WHITE},    {"ET", B_GREEN, B_YELLOW, C_WHITE},
    {"MS", B_NAVY, B_GOLD, C_WHITE},    {"KQ", B_RED, B_GREY, C_WHITE},
    // 欧美澳
    {"LH", B_NAVY, B_YELLOW, C_WHITE},  {"AF", B_NAVY, B_RED, C_WHITE},     {"KL", B_SKY, C_WHITE, C_WHITE},
    {"BA", B_NAVY, B_RED, C_WHITE},     {"VS", B_RED, B_PURPLE, C_WHITE},   {"AY", B_NAVY, C_WHITE, C_WHITE},
    {"SK", B_NAVY, B_SKY, C_WHITE},     {"LX", B_RED, C_WHITE, C_WHITE},    {"OS", B_RED, C_WHITE, C_WHITE},
    {"IB", B_RED, B_YELLOW, C_WHITE},   {"AZ", B_GREEN, B_RED, C_WHITE},    {"SU", B_NAVY, B_ORANGE, C_WHITE},
    {"AA", B_GREY, B_RED, C_WHITE},     {"UA", B_BLUE, B_GOLD, C_WHITE},    {"DL", B_NAVY, B_RED, C_WHITE},
    {"AC", B_RED, B_GREY, C_WHITE},     {"QF", B_RED, C_WHITE, C_WHITE},    {"NZ", B_GREY, B_TEAL, C_WHITE},
};

static const Airline *findAirline(const char *fn) {
  for (const Airline &a : AIRLINES)
    if (fn[0] == a.code[0] && fn[1] == a.code[1]) return &a;
  return nullptr;
}

// ---------- 版式 ----------
#if defined(PORTRAIT) && defined(DISPLAY_TFT) && !defined(GATE_SIGN)
// 竖屏(240x320): 和横屏一样一行一班, 只是栏更窄 —— 航班号、状态用 12 号字, 不放航站楼; 一页 11 班
#define VERT 1
#define SW 240
#define SH 320
#define HDR_H 32
#define COL_Y 35
#define ROWS 11
#define ROW_Y0 48
#define X_BADGE 3
#define X_TIME 28
#define X_FLIGHT 71
#define X_CITY 110  // 航班号 6 位到 107 为止; 留够 64 像素, 四个字的城市(乌鲁木齐)也用大字
#define X_TERM 0   // 竖屏不放航站楼
#define PILL_X1 178
#define PILL_X2 239
#define DOT_C 140  // 页码圆点往右挪, 让开左边的"USB 已更新 18:21"
#else
#define DOT_C 160
#define SW 320
#define SH 240
#define HDR_H 32
#define COL_Y 35       // 列标题 (DS12)
#define ROWS 8
#define ROW_Y0 48
#define ROW_H 21
#define X_BADGE 4
#define X_TIME 31
#define X_FLIGHT 77
#define X_CITY 137
#define X_TERM 204
#define PILL_X1 222
#define PILL_X2 315
#endif
#define FOOT_TOP (SH - 23)
#ifdef VERT
#define ROW_Y(r) (ROW_Y0 + (r) * (FOOT_TOP - ROW_Y0) / ROWS)  // 各行铺满到底栏: 除不尽, 行高 22 和 23 交错
#else
#define ROW_Y(r) (ROW_Y0 + (r) * ROW_H)
#endif
#ifdef VERT
#define CLOCK_X (SW - 64)  // 竖屏的时钟用 24 号字(每格 12 宽)
#else
#define CLOCK_X (SW - 84)
#endif
#define PAGE_MS 8000
#define SCAN_MS 28       // 扫描光标在每行停留的时间
#define PROG_STEPS 16    // 顶栏下的翻页进度条分几段走完
#define MAX_PAGES 3  // 每个方向最多翻几页
#define MAXF 48

#define FETCH_RETRY_MS (45UL * 60 * 1000)  // 失败的请求也扣额度(一轮 3 次), 不能重试太勤
#define USB_FRESH_MS (3UL * 60 * 1000)     // 这段时间内电脑在线, WiFi 就不重复取
#define USB_DATA_FRESH_MS (150UL * 60 * 1000)  // 电脑最多 140 分钟推一次数据; 再久没推说明它取不到
#define STALE_SEC (170 * 60)               // 走 AirLabs 时 132 分钟才更新一轮, 太严会一直标过期

struct Flight {
  uint32_t sched;  // UTC epoch
  uint32_t est;    // 0 = 没有
  char fn[9];
  char iata[4];
  char term[3];
  char st;         // S计划 B登机 D起飞 A到达 L延误 C取消 U未知
  char city[21];   // 电脑端给的地名(英文, 或泰文模式下的 TIS-620 泰文), 最多 20 字节
};

struct Board {
  Flight f[MAXF];
  int n = 0;
  uint32_t dataTime = 0;  // 数据源抓取时间 (UTC epoch)
};

static Board boards[2];  // 0 出发  1 到达
static Board staging;
static int stagingKind = -1;
static bool srcWifi = false;
static bool dirty = true;
static bool mirror = false;  // 把发给屏幕的命令同时回显到 USB, 电脑端据此渲染预览图

static Preferences prefs;
static String wifiSsid, wifiPass;
static String alKey;  // AirLabs 密钥(电脑端 $J 带过来, 或在手机设置页里填)
static String avKey;  // aviationstack 密钥(电脑端 $V, 或手机设置页)
static String vfKey;  // 飞常准 MCP Key(电脑端 $Q, 或手机设置页)
static uint8_t srcSel = 0;  // 数据源: 0 AirLabs / 1 aviationstack / 2 飞常准(电脑端 $S, 或手机设置页)
static String tzName;  // aviationstack 给的机场时区名("Asia/Shanghai"), 手机设置页用它算出当前的 UTC 偏移
static String &keyOf(uint8_t s) { return s == 2 ? vfKey : s == 1 ? avKey : alKey; }
static const char *keyPref(uint8_t s) { return s == 2 ? "vfkey" : s == 1 ? "avkey" : "alkey"; }
static const String &curKey() { return keyOf(srcSel); }
static bool apOn = false;      // 设置热点开着
static char apName[24] = "FlightBoard";
static char airport[4] = DEFAULT_AIRPORT;
static char aptName[21] = "";
static uint8_t nameLang = 0;   // 屏幕语种: 0 简体中文 / 1 英文 / 2 泰文(只有 TFT 彩屏能显示) / 3 繁体中文 / 4 日文(只有彩屏固件); 电脑端 $C 设置, 存 flash
#ifdef GATE_SIGN
static uint8_t gateKind = 0;   // 登机口版放哪个方向: 0 出发 / 1 到达; 电脑端 $W 或手机设置页切换, 存 flash
static void setGateKind(uint8_t v) {
  v = v ? 1 : 0;
  if (v == gateKind) return;
  gateKind = v;
  prefs.putUChar("gk", v);
  dirty = true;  // 各块按指纹重画, 不用整屏清
}
#endif
// 界面文字按语种取: T(S_DEP) -> 出发 / Departures / ขาออก
#define LANGI (nameLang)
#define ZH_TRAD (nameLang == 3)
#define IS_ZH (nameLang == 0 || nameLang == 3)  // 简体或繁体: 地名用中文
#define IS_JA (nameLang == 4)
#ifdef DISPLAY_TFT
#define LANG_MAX 4
#define LANG_ID ",ja=1"
#else
#define LANG_MAX 3  // 串口屏不做日文
#define LANG_ID ""
#endif
#define Z(k) (IS_JA ? k##_J : ZH_TRAD ? k##_T : k)  // 登机口牌的文字: 主文是中文(简、繁)或日文, 下面配英文
#define T(k) (k##_L[LANGI])  // 机场表里没有中文名的机场: 电脑端给的英文城市名, 顶栏上用
static bool ntpStarted = false;
static uint32_t lastUsbMs = 0, nextFetchMs = 0;
static uint32_t lastUsbDataMs = 0;
static uint32_t usbSinceMs = 0;     // 这次电脑连上(开始发 $T)的时间
static bool retryOnly[2] = {false, false};  // 上一轮失败、要单独补取的方向  // 电脑上一次真的推来航班数据的时间

// ---------------- 时间 ----------------
// 屏上所有时间都按机场当地时间显示。时区由电脑端随对时一起给($T 的第二段, 东经为正的分钟数),
// 存 flash; 没给过就按北京时间。
static char tzStr[16] = "CST-8";
static int tzMin = 480;
static void applyTz(int minutes) {
  tzMin = minutes;
  int a = abs(minutes);
  // POSIX 的 TZ 字符串符号和习惯相反: 东十一区写成 -11
  // 时区名至少要 3 个字母, 否则整串无效、悄悄退回 UTC
  snprintf(tzStr, sizeof(tzStr), "LOC%c%d:%02d", minutes >= 0 ? '-' : '+', a / 60, a % 60);
  setenv("TZ", tzStr, 1);
  tzset();
}

static uint32_t nowEpoch() {
  time_t t = time(nullptr);
  return t > 1700000000 ? (uint32_t)t : 0;
}

static void hhmm(uint32_t epoch, char *out) {
  time_t t = epoch;
  struct tm tmv;
  localtime_r(&t, &tmv);
  snprintf(out, 6, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
}

// ---------------- USB 收数缓冲 ----------------
// 画一页要阻塞一秒左右, 这期间电脑推来的数据会把 USB 驱动的小缓冲冲掉。
// 所以等屏幕应答的空档里也不停把 USB 字节搬进这个环形缓冲, 解析留到主循环。
static uint8_t usbRing[6144];
static volatile uint16_t usbHead = 0, usbTail = 0;

static void usbPump() {
  while (Serial.available()) {
    uint16_t next = (uint16_t)((usbHead + 1) % sizeof(usbRing));
    if (next == usbTail) break;  // 满了就先不读, 让 USB 那头等着
    usbRing[usbHead] = (uint8_t)Serial.read();
    usbHead = next;
  }
}

// ---------------- 屏幕 ----------------
// 发一行命令并等 "OK"。屏幕处理不过来时不等会丢命令。一行不能超过屏幕的 1024 字节缓冲。
// 屏幕除了 "OK" 还会主动上报触摸: 抬笔时发 [TP:x,y]。所有从屏幕读到的字节都过这里。
static volatile bool tpPending = false;
static int tpX = 0, tpY = 0;
static void scrRx(char c) {
  static char b[20];
  static uint8_t n = 0;
  if (c == '[') { n = 0; b[n++] = c; return; }
  if (!n) return;
  if (c == ']') {
    b[n] = 0;
    int x, y;
    if (sscanf(b, "[TP:%d,%d", &x, &y) == 2) { tpX = x; tpY = y; tpPending = true; }
    n = 0;
    return;
  }
  if (n < sizeof(b) - 1) b[n++] = c; else n = 0;
}

static bool scr(const String &line, uint32_t timeoutMs = 700) {
#ifndef DISPLAY_TFT
  // 串口屏一行命令最多 1024 字节: 长内容(航司标志)在里面用换行分段, 这里拆开一段段发、各等一次 OK
  int nl = line.indexOf('\n');
  if (nl >= 0) {
    bool ok = true;
    int from = 0;
    while (from <= (int)line.length()) {
      int to = line.indexOf('\n', from);
      if (to < 0) to = line.length();
      if (to > from) ok = scr(line.substring(from, to), timeoutMs) && ok;
      from = to + 1;
    }
    return ok;
  }
#endif
  if (mirror) {
    Serial.print("$S,");
    Serial.write((const uint8_t *)line.c_str(), line.length());
    Serial.print("\n");
  }
#ifdef DISPLAY_TFT
  (void)timeoutMs;
  tft::run(line.c_str());
  usbPump();
  return true;
#endif
  while (Serial1.available()) scrRx((char)Serial1.read());
  Serial1.print(line);
  Serial1.print("\r\n");
  uint32_t t0 = millis();
  char prev = 0;
  while (millis() - t0 < timeoutMs) {
    if (Serial1.available()) {
      char c = (char)Serial1.read();
      scrRx(c);
      if (prev == 'O' && c == 'K') return true;
      prev = c;
    } else {
      usbPump();
      delay(1);
    }
  }
  return false;
}

// 单引号是屏幕命令的字符串定界符, 文字里不能有
static void clean(char *s) {
  for (; *s; s++)
    if (*s == '\'' || *s == ';' || (uint8_t)*s < 0x20) *s = ' ';
}

// 正在生成的命令里文字按什么解释: 泰文模式下航班牌上的非 ASCII 字节是 TIS-620 泰文,
// 设置菜单里的仍是 GBK 中文。跟着命令流里的 LANG(n) 走, 用 langCmd() 切换。
static bool scrTh = false;

static String langCmd(int n) {
  scrTh = n == 2;
  char b[12];
  snprintf(b, sizeof(b), "LANG(%d);", n);
  return String(b);
}

#ifndef DISPLAY_TFT
static bool hasThai(const char *t) {
  for (; *t; t++)
    if ((uint8_t)*t >= 0xA1 && (uint8_t)*t <= 0xFB) return true;
  return false;
}

// 泰文: 排进 thLine 后按灰度取阈值, 每行的连续笔画段和上一行完全一样就往下接, 拼成矩形。
// 只画笔画不画底, 底色由调用方先铺好(行底、顶栏都是先 BOXF 再写字)。每 20 个矩形断一次行,
// scr() 按 '\n' 分开发, 不会超过屏幕 1024 字节的命令缓冲。
static String thaiCmd(int size, int x, int y, const char *text, int color) {
  int w = thaiCompose(size, text, strlen(text));
  if (w > 320 - x) w = 320 - x;
  struct Run { int16_t x1, x2, y1; bool live; };
  static Run act[80];
  int nAct = 0, nOut = 0;
  const uint8_t on = size == 12 ? 4 : 6;  // 灰度阈值: 小字笔画细, 阈值低一点才不断笔
  String s = "\n";  // 和前面的命令分开, 免得拼成一行太长
  char b[40];
  auto emit = [&](const Run &r, int yEnd) {
    snprintf(b, sizeof(b), "BOXF(%d,%d,%d,%d,%d);", x + r.x1, y - 3 + r.y1, x + r.x2, y - 3 + yEnd, color);
    s += b;
    if (++nOut % 20 == 0) s += '\n';
  };
  for (int r = 0; r <= size + 4; r++) {
    for (int i = 0; i < nAct; i++) act[i].live = false;
    int c = 0;
    while (r < size + 4 && c < w) {
      if (thLine[r][c] < on) { c++; continue; }
      int c0 = c;
      while (c < w && thLine[r][c] >= on) c++;
      int i = 0;
      while (i < nAct && !(act[i].x1 == c0 && act[i].x2 == c - 1 && !act[i].live)) i++;
      if (i < nAct) act[i].live = true;
      else if (nAct < 80) act[nAct++] = {(int16_t)c0, (int16_t)(c - 1), (int16_t)r, true};
    }
    for (int i = 0; i < nAct;) {  // 这一行没接上的就收尾
      if (act[i].live) { i++; continue; }
      emit(act[i], r - 1);
      act[i] = act[--nAct];
    }
  }
  return s;
}
#endif

static String txt(int size, int x, int y, const char *text, int color) {
#ifndef DISPLAY_TFT
  if (scrTh && hasThai(text)) return thaiCmd(size, x, y, text, color);
#endif
  String s = size == 12 ? "DS12(" : "DS16(";
  s += x; s += ','; s += y; s += ",'"; s += text; s += "',"; s += color; s += ");";
  return s;
}

static String cmd(const char *fmt, ...) {
  char b[96];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(b, sizeof(b), fmt, ap);
  va_end(ap);
  return String(b);
}

// GBK 文字的像素宽度: 每字节半个字宽
// 文字宽度: 半角半格, GBK 汉字两个字节一整格; 泰文按字宽算
static int textW(int size, const char *s) {
#ifdef DISPLAY_TFT
  return tft::textWidth(size, s);
#else
  if (scrTh && hasThai(s)) return thaiWidth(size, s);
  return (int)strlen(s) * size / 2;
#endif
}

static void sendPalette() {
  String s;
  for (const PalEntry &p : PALETTE) {
    unsigned r = (p.rgb >> 16) & 0xFF, g = (p.rgb >> 8) & 0xFF, b = p.rgb & 0xFF;
    s += cmd("SCC(%d,%u);", p.idx, ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    if (s.length() > 800) {
      scr(s);
      s = "";
    }
  }
  if (s.length()) scr(s);
}

static char shownClk[6] = "";  // 串口屏上时钟现在画着的字; 清屏后置空, 下次整块重画
static int scrDir = SCR_DIR;  // 串口屏方向: -1 用屏幕自己存的; 0 横屏; 2 横屏倒立($O 设置, 存 flash)

static void screenInit() {
  for (int i = 0; i < 5; i++) {
    String s = scrDir >= 0 ? cmd("DR%d;", scrDir) : String();
    s += "CLS(0);";
    shownClk[0] = 0;
    if (scr(s, 1000)) break;
    delay(400);
  }
  sendPalette();
}

// ---------------- 数据 ----------------
static void sortBoard(Board &b) {
  for (int i = 1; i < b.n; i++) {
    Flight key = b.f[i];
    int j = i - 1;
    while (j >= 0 && b.f[j].sched > key.sched) {
      b.f[j + 1] = b.f[j];
      j--;
    }
    b.f[j + 1] = key;
  }
}

static void commit(int kind, bool fromWifi) {
  sortBoard(staging);
  boards[kind] = staging;
  srcWifi = fromWifi;
  dirty = true;
}

// 哪些航班值得显示: 还没过点的。全都过点了说明数据是旧的, 那就显示最后一页并标"过期"。
static int visIdx[2][MAXF];
static int visN[2];
static bool visStale[2];

static void computeVis(int k) {
  Board &b = boards[k];
  uint32_t now = nowEpoch();
  visN[k] = 0;
  visStale[k] = false;
  for (int i = 0; i < b.n; i++) {
    const Flight &f = b.f[i];
    uint32_t ref = f.est ? f.est : f.sched;
    bool show = !now || ref + 600 >= now;
    // 延误的航班过了原定时间也还没走, 得留在榜上; 刚取消的留一小时让人看见
    if (f.st == 'L' && f.sched + 4 * 3600 >= now) show = true;
    if (f.st == 'C' && f.sched + 3600 >= now) show = true;
    // 数据源的到达表里会混进出发航班(同一航班号同一时刻两边都有): 以出发表为准
    if (k == 1 && show) {
      for (int j = 0; j < boards[0].n; j++)
        if (boards[0].f[j].sched == f.sched && !strcmp(boards[0].f[j].fn, f.fn)) {
          show = false;
          break;
        }
    }
    if (show) visIdx[k][visN[k]++] = i;
  }
  if (visN[k] == 0 && b.n > 0) {
    for (int i = max(0, b.n - ROWS); i < b.n; i++) visIdx[k][visN[k]++] = i;
    visStale[k] = true;
  }
  if (now && b.dataTime && now > b.dataTime + STALE_SEC) visStale[k] = true;
}

static int pagesOf(int k) {
  int p = (visN[k] + ROWS - 1) / ROWS;
  return min(p, MAX_PAGES);
}

// ---------------- 画面 ----------------
static int shownKind = -1;
static bool needCls = true;
static int shownMin = -2;        // 屏上时钟显示的分钟, 变了才重画
static int progStep = 0;         // 进度条已经走了几段
static uint32_t rowSig[ROWS];    // 每行当前显示内容的指纹: 没变的行不重画
static uint32_t footSig = 0;

// 出发用琥珀黄, 到达用青色: 一眼分清当前是哪块牌
static int accentOf(int kind) { return kind == 0 ? C_AMBER : C_CYAN; }

static int curMinute() {
  uint32_t now = nowEpoch();
  return now ? (int)(now / 60 % 1440) : -1;
}

static uint32_t fnv(const String &s) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < s.length(); i++) {
    h ^= (uint8_t)s[i];
    h *= 16777619u;
  }
  return h;
}

#ifdef DISPLAY_TFT
static String clockCmd(bool full = false) {
  char clk[6] = "--:--";
  uint32_t now = nowEpoch();
  if (now) hhmm(now, clk);
  // 16 点阵放大 2x2 = 32px 高, 正好撑满顶栏(TFT 版把这条换成 32px 平滑字)
  String s = cmd("BOXF(%d,0,%d,%d,%d);SBC(%d);", CLOCK_X - 4, SW - 1, HDR_H - 1, C_HDR, C_HDR);
#ifdef VERT
  s += cmd("CLK24(%d,4,'%s',%d);", CLOCK_X, clk, C_WHITE);
#else
  s += cmd("DSD(16,%d,0,'%s',2,2,%d);", CLOCK_X, clk, C_WHITE);
#endif
  return s;
}
#else
// 串口屏的时钟不用屏幕自带的放大点阵字, 而是把 TFT 版的 32px 平滑字(FB_ASC32, 16 级灰度)
// 量化成 3 档(过渡色 1、过渡色 2、白), 每档的横向连续段上下合并成矩形, 用 BOXF 画出来。
// 一个数字约 45 个矩形、1KB; 每分钟通常只变一位, 只重画变了的那一格。
static String clockCmd(bool full = false) {
  char clk[6] = "--:--";
  uint32_t now = nowEpoch();
  if (now) hhmm(now, clk);
  if (full) shownClk[0] = 0;
  String s = "\n";
  if (!shownClk[0]) s += cmd("BOXF(%d,0,319,%d,%d);", CLOCK_X - 4, HDR_H - 1, C_HDR);
  static const uint8_t LV[3] = {C_CLK1, C_CLK2, C_WHITE};
  int nOut = 0;
  char b[40];
  for (int i = 0; i < 5; i++) {
    if (shownClk[0] && clk[i] == shownClk[i]) continue;
    int x = CLOCK_X + i * 16;
    if (shownClk[0]) s += cmd("BOXF(%d,0,%d,%d,%d);", x, x + 15, HDR_H - 1, C_HDR);
    const uint8_t *g = FB_ASC32 + (clk[i] - 0x20) * 8 * 32;
    struct Run { int8_t x1, x2, lv, y1; bool live; };
    Run act[16];
    int nAct = 0;
    for (int r = 0; r <= 32; r++) {
      for (int k = 0; k < nAct; k++) act[k].live = false;
      int c = 0, prev = 0, c0 = 0;
      while (r < 32 && c <= 16) {
        int v = 0;
        if (c < 16) {
          uint8_t p = pgm_read_byte(g + r * 8 + c / 2);
          v = (c & 1) ? (p & 15) : (p >> 4);
          v = v < 3 ? 0 : v < 8 ? 1 : v < 13 ? 2 : 3;
        }
        if (v != prev) {
          if (prev) {  // 收一段 [c0, c-1], 档位 prev
            int k = 0;
            while (k < nAct && !(act[k].x1 == c0 && act[k].x2 == c - 1 && act[k].lv == prev && !act[k].live)) k++;
            if (k < nAct) act[k].live = true;
            else if (nAct < 16) act[nAct++] = {(int8_t)c0, (int8_t)(c - 1), (int8_t)prev, (int8_t)r, true};
          }
          c0 = c;
          prev = v;
        }
        c++;
      }
      for (int k = 0; k < nAct;) {  // 这一行没接上的就收尾
        if (act[k].live) { k++; continue; }
        snprintf(b, sizeof(b), "BOXF(%d,%d,%d,%d,%d);", x + act[k].x1, act[k].y1, x + act[k].x2, r - 1, LV[act[k].lv - 1]);
        s += b;
        if (++nOut % 20 == 0) s += '\n';
        act[k] = act[--nAct];
      }
    }
  }
  memcpy(shownClk, clk, 6);
  return s;
}
#endif

// ---------- 滚动地名(彩屏) ----------
// 和机场大屏一样: 地名在自己那一栏放不下时不缩小字, 而是先停 2 秒, 再往左滚, 首尾相接循环。
// 只在本机画(不经串口镜像), 每 40 毫秒挪 1 像素; 翻页、清屏时全部停掉。
#ifdef DISPLAY_TFT
#define MQ_GAP 24        // 首尾之间空多少像素
#define MQ_STEP_MS 40
#define MQ_HOLD_MS 2000
struct Marquee {
  bool on, prev;  // prev: 重算这一行之前它是不是在滚
  bool big;       // 32 号大字(登机口版的目的地)
  int16_t x1, x2, y, tw, off;
  uint8_t color, band;
  uint32_t holdUntil, lastMs;
  char text[44];
};
static Marquee mq[ROWS + 1];  // 每行一个, 最后一个给顶栏的机场名
static void mqStopAll() {
  for (auto &m : mq) m.on = m.prev = false;
}
#ifdef DUAL
// 双屏: 左屏到达、右屏出发。两块屏共用一套绘制代码, 切屏时把"屏上现在画着什么"这些状态整体换进换出
#ifdef DUAL_GATE  // 左屏换成登机口画面(出发表里最近的一班), 右屏照旧是出发
#define DUAL_KIND(sc) 0
#else
#define DUAL_KIND(sc) ((sc) == 0 ? 1 : 0)
#endif
struct ScrState {
  int shownKind = -1, shownMin = -2, progStep = 0;
  bool needCls = true;
  uint32_t rowSig[ROWS] = {0}, footSig = 0;
  Marquee mq[ROWS + 1] = {};
};
static ScrState scrSt[2];
static int curScr = 0;
static void useScreen(int n) {
  if (n == curScr) return;
  ScrState &o = scrSt[curScr], &i = scrSt[n];
  o.shownKind = shownKind; o.shownMin = shownMin; o.progStep = progStep; o.needCls = needCls;
  memcpy(o.rowSig, rowSig, sizeof(rowSig)); o.footSig = footSig; memcpy(o.mq, mq, sizeof(mq));
  shownKind = i.shownKind; shownMin = i.shownMin; progStep = i.progStep; needCls = i.needCls;
  memcpy(rowSig, i.rowSig, sizeof(rowSig)); footSig = i.footSig; memcpy(mq, i.mq, sizeof(mq));
  curScr = n;
  scr(cmd("SEL(%d);", n));
}
// 亮度比对画面: calScreen 分 8 条, 从上到下 100% 到 30%, 另一块全白
static int calScreen = 0;
static uint32_t calUntil = 0;
static void drawCal() {
  int was = curScr;
  uint8_t keep[2] = {tft::dimPct[0], tft::dimPct[1]};
  tft::setDim(0, 100);
  tft::setDim(1, 100);
  useScreen(1 - calScreen);
  tft::fillRect(0, 0, TFT_W, TFT_H, 0xFFFF);
  useScreen(calScreen);
  for (int i = 0; i < 8; i++) {
    int pct = 100 - i * 10;
    char t[8];
    snprintf(t, sizeof(t), "%d", pct);
    tft::setDim(calScreen, pct);
    tft::fillRect(0, i * 40, TFT_W, 40, 0xFFFF);
    tft::bgColor = 0xFFFF;
    tft::text(16, 6, i * 40 + 12, t, strlen(t), 0, 1, 1);
  }
  tft::bgColor = 0;
  tft::setDim(0, keep[0]);
  tft::setDim(1, keep[1]);
  useScreen(was);
}
#endif
#define ROW_MQ(r) mq[r].on
#else
#define ROW_MQ(r) false
#endif
#ifdef DISPLAY_TFT
// 画第一帧(从头开始), 同时登记这一行的滚动
static String mqStart(int row, int x1, int x2, int y, const char *text, int color, int band, bool big = false) {
  Marquee &m = mq[row];
  // 同一行内容没变(数据刷新但这班还在): 接着滚, 不跳回开头
  bool same = m.prev && m.y == y && m.x1 == x1 && !strcmp(m.text, text) && m.color == color;
  String first = cmd("CLIP(%d,%d);", x1, x2);
  if (big) { first += cmd("DSD(16,%d,%d,'", x1, y); first += text; first += cmd("',2,2,%d);", color); }
  else first += txt(16, x1, y, text, color);
  first += cmd("CLIP(0,%d);", SW - 1);
  m.on = true;
  if (same) return first;  // 命令和上次一样, 这一行不会重画, 屏上的滚动接着走
  m.x1 = x1; m.x2 = x2; m.y = y;
  m.big = big;
#ifdef FB_WANT_HZ32
  m.tw = big ? tft::bigWidth(text) : textW(16, text);
#else
  m.tw = textW(16, text);
#endif
  m.off = 0;
  m.color = color; m.band = band;
  m.holdUntil = millis() + MQ_HOLD_MS;
  m.lastMs = millis();
  strlcpy(m.text, text, sizeof(m.text));
  return first;
}
static void mqTick() {
  uint32_t now = millis();
  for (int r = 0; r <= ROWS; r++) {
    Marquee &m = mq[r];
    if (!m.on || (int32_t)(now - m.holdUntil) < 0 || now - m.lastMs < MQ_STEP_MS) continue;
    m.lastMs = now;
    if (++m.off >= m.tw + MQ_GAP) {  // 第二份正好走到开头, 和第一份重合: 回到起点再停一会儿
      m.off = 0;
      m.holdUntil = now + MQ_HOLD_MS;
    }
    int a = m.x1 - m.off;          // 第一份的起点
    int g1 = a + m.tw, g2 = g1 + MQ_GAP - 1;  // 两份之间的空隙
    tft::bgColor = tft::pal[m.band];
    tft::clipX1 = m.x1; tft::clipX2 = m.x2;
    int n = strlen(m.text);
    const int z = m.big ? 2 : 1;
    tft::text(16, a, m.y, m.text, n, tft::pal[m.color], z, z);
    int c1 = max<int>(g1, m.x1), c2 = min<int>(g2, m.x2);
    if (c1 <= c2) tft::fillRect(c1, m.big ? m.y - 6 : m.y - 3, c2 - c1 + 1, m.big ? 40 : 22, tft::pal[m.band]);
    if (g2 + 1 <= m.x2) tft::text(16, g2 + 1, m.y, m.text, n, tft::pal[m.color], z, z);
    tft::clipX1 = 0; tft::clipX2 = SW - 1;
  }
}
#endif

// 当前语种自己的地名(中文、日文); 英文、泰文模式和表里没有的返回 nullptr, 由调用方查 fbPlace
static const char *localCity(const char *iata) {
#ifdef DISPLAY_TFT
  if (IS_JA) return fbCityJa(iata);
#endif
  return IS_ZH ? fbCityGbk(iata, ZH_TRAD) : nullptr;
}

static void drawHeader(int kind) {
  // [出发] 广州 CAN  DEPARTURES                 18:21
  // [Departures] Tokyo Haneda HND              18:21
  int acc = accentOf(kind);
  const char *label = kind == 0 ? T(S_DEP) : T(S_ARR);
  // 出发/到达: 从顶到底的一整块强调色, 不用圆角胶囊
#ifdef VERT
  const int pad = LANGI == 1 ? 6 : 10;  // 竖屏的英文标题长, 色块两边收窄, 多留点地方给机场名
#else
  const int pad = 10;
#endif
  int bw = textW(16, label) + pad * 2;
  String s = cmd("BOXF(0,0,%d,%d,%d);", CLOCK_X - 5, HDR_H - 1, C_HDR);
  s += cmd("BOXF(0,0,%d,%d,%d);SBC(%d);", bw - 1, HDR_H - 1, acc, acc);
  s += txt(16, pad, 8, label, C_INK);
  s += cmd("SBC(%d);", C_HDR);
  int x = bw + 8;
  const char *city = localCity(airport);
  char nm[28];
  if (city && IS_JA && strlen(city) > 4 && !strcmp(city + strlen(city) - 3, airport)) {  // "ロンドン LGW": 后面本来就跟着三字码
    strlcpy(nm, city, sizeof(nm));
    nm[strlen(nm) - 4] = 0;
    city = nm;
  }
  if (!city) {
    const char *pl = fbPlace(airport, LANGI ? LANGI : 1);
    if (pl) {
      // 去掉为区分同城机场加的三字码("Tokyo HND" -> "Tokyo"), 后面本来就跟着三字码
      strlcpy(nm, pl, sizeof(nm));
      size_t n = strlen(nm);
      if (n > 4 && nm[n - 4] == ' ' && !strcmp(nm + n - 3, airport)) nm[n - 4] = 0;
      city = nm;
    }
  }
  if (!city && aptName[0]) city = aptName;
#ifdef VERT
  // 竖屏顶栏窄: 间距收紧几个像素, 四个字的机场名(北京大兴)正好放得下大字
  x -= 2;
  int room = CLOCK_X - 4 - x - 24 - 4;
#define HDR_GAP 4
#else
  int room = CLOCK_X - 6 - x - 24 - 6;  // 留给地名的宽度(右边还有三字码)
#define HDR_GAP 6
#endif
#ifdef DISPLAY_TFT
  mq[ROWS].prev = mq[ROWS].on;
  mq[ROWS].on = false;
  if (city && textW(16, city) > room) {  // 彩屏: 放不下也用大字, 在这块地方里滚动
    s += mqStart(ROWS, x, x + room - 1, 8, city, C_WHITE, C_HDR);
    x += room + HDR_GAP;
    city = nullptr;
  }
#endif
  if (city) {
    int csz = textW(16, city) <= room ? 16 : textW(12, city) <= room ? 12 : 0;
    if (csz) {
      s += txt(csz, x, csz == 16 ? 8 : 12, city, C_WHITE);
      x += textW(csz, city) + HDR_GAP;
    }
  }
  s += txt(16, x, 8, airport, acc);
  x += 24 + 8;
  // 中文、日文模式下再配一行英文小字, 和真机场的双语大屏一样; 英文模式不重复, 泰文模式不要英文
  const char *en = kind == 0 ? "DEPARTURES" : "ARRIVALS";
  if (LANGI != 1 && LANGI != 2 && x + (int)strlen(en) * 6 <= CLOCK_X - 6) {  // 全大写, 按等宽字算
    s += langCmd(1);  // 这几个字母按英文画
    s += txt(12, x, 12, en, C_SOFT);
    s += langCmd(nameLang);
  }
  s += clockCmd();  // 时钟在顶栏底块右边, 换页不碰它; 只有清过屏才整块重画
  scr(s);
  shownMin = curMinute();
}

// 顶栏下那条线是翻页进度条: 每页从暗线开始, 用强调色从左往右走满就翻页
static void progressReset() {
  scr(cmd("BOXF(0,%d,%d,%d,%d);", HDR_H, SW - 1, HDR_H + 1, C_LINE));
  progStep = 0;
}

static void progressTick(int kind, uint32_t elapsedMs) {
  int step = (int)min<uint32_t>(PROG_STEPS, elapsedMs * PROG_STEPS / PAGE_MS);
  if (step <= progStep) return;
  int seg = SW / PROG_STEPS;
  scr(cmd("BOXF(%d,%d,%d,%d,%d);", progStep * seg, HDR_H, step * seg - 1, HDR_H + 1, accentOf(kind)));
  progStep = step;
}

static void drawColumns(int kind) {
  String s = cmd("BOXF(0,%d,%d,%d,%d);SBC(%d);", HDR_H + 2, SW - 1, ROW_Y0 - 1, C_BG, C_BG);
  s += txt(12, X_TIME, COL_Y, T(S_C_TIME), C_DIM);
  s += txt(12, X_FLIGHT, COL_Y, T(S_C_FLIGHT), C_DIM);
  s += txt(12, X_CITY, COL_Y, kind == 0 ? T(S_C_DEST) : T(S_C_ORIG), C_DIM);
    s += txt(12, (PILL_X1 + SW - textW(12, T(S_C_STATUS))) / 2, COL_Y, T(S_C_STATUS), C_DIM);
  scr(s);
}

// 状态 -> 胶囊底色/字色/文字
// 状态分级: 晚 30 分钟以上(或数据源直接标了延误、没给预计时间)才用橙色整块"延误 21:20";
// 晚 15~29 分钟只用橙色字写"预计 21:20", 不加色块; 15 分钟以内算准点, 照常"计划"。
#define LATE_MINOR_MIN 15
#define LATE_MAJOR_MIN 30
static void statusStyle(const Flight *f, int &bg, int &fg, char *text, size_t n) {
  int late = f->est ? (int)((int32_t)(f->est - f->sched) / 60) : -1;
  char st = f->st;
  bool open = st == 'S' || st == 'U' || st == 'L';  // 还没起飞/落地的
  char e[6] = "";
  if (f->est) hhmm(f->est, e);
  if (open && (late >= LATE_MAJOR_MIN || (st == 'L' && late < 0))) {
    bg = C_ORANGE; fg = C_INK;
#ifdef VERT
    const char *w = LANGI == 1 ? "Late" : T(S_ST_DELAY);       // 竖屏这一格只有 62 像素, "Delayed 21:20" 有 82, 会凸出色块
#else
    const char *w = T(S_ST_DELAY);
#endif
    if (e[0]) snprintf(text, n, "%s %s", w, e);               // 延误 21:20 / Delayed 21:20 / ล่าช้า 21:20
    else strlcpy(text, T(S_ST_DELAY), n);
  } else if (open && late >= LATE_MINOR_MIN) {
    bg = -1; fg = C_ORANGE;
    snprintf(text, n, "%s %s", T(S_ST_EST), e);                // 预计 21:20 / Est 21:20 / คาดว่า 21:20
  } else if (st == 'C') {
    bg = C_RED; fg = C_WHITE; strlcpy(text, T(S_ST_CANCEL), n);
  } else if (st == 'B') {
    bg = C_GREEN; fg = C_INK; strlcpy(text, T(S_ST_BOARD), n);
  } else if (st == 'D') {
    bg = -1; fg = C_CYAN; strlcpy(text, T(S_ST_DEPARTED), n);
  } else if (st == 'A') {
    bg = -1; fg = C_GREEN; strlcpy(text, T(S_ST_ARRIVED), n);
  } else if (st == 'S' || st == 'L') {  // 标了延误、但预计时间其实只晚一点: 按准点
    bg = -1; fg = C_SOFT; strlcpy(text, T(S_ST_SCHED), n);  // 最常见的状态不加底色, 把视线留给异常
  } else {
    bg = -1; fg = C_DIM; strlcpy(text, T(S_ST_UNKNOWN), n);
  }
}

// ---------- 串口屏的航司标志(tools/make_scr_logos.py 生成, 本地有才编进去) ----------
#if !defined(DISPLAY_TFT) && __has_include("fb_scr_logos.h")
#include "fb_scr_logos.h"
#define HAVE_SCR_LOGOS 1
static int scrLogoFind(const char *code) {
  for (int i = 0; i < FB_SL_N; i++)
    if (pgm_read_byte(&FB_SL_CODE[i * 2]) == code[0] && pgm_read_byte(&FB_SL_CODE[i * 2 + 1]) == code[1]) return i;
  return -1;
}
// 第 row 行的标志: 这行专用 4 个调色板号(32 + 4*row 起), 先设颜色, 再铺圆角底, 再一层层盖矩形。
// 前后和每 30 个矩形插一个换行, scr() 按换行拆成多条命令发(每条不超过屏幕的 1024 字节)
static String scrLogoCmd(int row, int x, int y, int idx) {
  int base = 32 + 4 * row;
  String s = "\n";
  for (int k = 0; k < 4; k++) s += cmd("SCC(%d,%u);", base + k, (unsigned)pgm_read_word(&FB_SL_PAL[idx * 4 + k]));
  s += cmd("CBOF(%d,%d,%d,%d,3,%d);", x, y, x + 21, y + 16, base);
  uint16_t start = pgm_read_word(&FB_SL_IDX[idx * 2]), n = pgm_read_word(&FB_SL_IDX[idx * 2 + 1]);
  for (int i = 0; i < n; i++) {
    const uint8_t *p = FB_SL_RECT + (size_t)(start + i) * 3;
    uint32_t v = pgm_read_byte(p) | (pgm_read_byte(p + 1) << 8) | ((uint32_t)pgm_read_byte(p + 2) << 16);
    int rx = v & 31, ry = (v >> 5) & 31, w = ((v >> 10) & 31) + 1, h = ((v >> 15) & 31) + 1, c = (v >> 20) & 3;
    if (i && i % 30 == 0) s += "\n";
    s += cmd("BOXF(%d,%d,%d,%d,%d);", x + rx, y + ry, x + rx + w - 1, y + ry + h - 1, base + c);
  }
  return s + "\n";
}
#endif

static String rowCmd(int row, int kind, const Flight *f) {
  int y = ROW_Y(row), rh = ROW_Y(row + 1) - y;
  int band = row % 2 ? C_ROW_B : C_ROW_A;
#ifdef DISPLAY_TFT
  mq[row].prev = mq[row].on;
  mq[row].on = false;
#endif
  String s = cmd("BOXF(0,%d,%d,%d,%d);", y, SW - 1, y + rh - 1, f ? band : C_BG);
  if (f) {
    // 已起飞/已到达的行整体压暗, 视线留给还没走的
    bool gone = f->st == 'D' || f->st == 'A' || f->st == 'C';
    int ty = y + 3;
    int ly = y + 2;

    // 航司徽标: 圆角色块 + 尾翼色条 + 二字码
    const Airline *al = findAirline(f->fn);
    int bbg = al ? al->bg : B_GREY, bst = al ? al->stripe : C_DIM, bfg = al ? al->fg : C_WHITE;
    char code[3] = {f->fn[0], f->fn[1], 0};
    int lg = -1;
#ifdef DISPLAY_TFT
    lg = tft::findLogo(code);  // 彩屏有真图标就用图标, 没有的航司还是彩色徽章
#endif
#ifdef HAVE_SCR_LOGOS
    lg = scrLogoFind(code);
#endif
    if (lg >= 0) {
#ifdef HAVE_SCR_LOGOS
      s += scrLogoCmd(row, X_BADGE, ly, lg);
#else
      s += cmd("LOGO(%d,%d,%d);", X_BADGE, ly, lg);
#endif
    } else {
      s += cmd("CBOF(%d,%d,%d,%d,3,%d);", X_BADGE, ly, X_BADGE + 21, ly + 16, bbg);
      s += cmd("BOXF(%d,%d,%d,%d,%d);SBC(%d);", X_BADGE + 3, ly + 13, X_BADGE + 18, ly + 14, bst, bbg);
      s += txt(12, X_BADGE + 5, ly + 1, code, bfg);
    }

    s += cmd("SBC(%d);", band);
    char t[6];
    hhmm(f->sched, t);
#ifdef VERT
    {
      // 一行: 时间(16) 航班号(12) 地名(16, 放不下换 12) 状态(12, 异常的铺满这一格)
      const char *city = localCity(f->iata);
      char en[21];
      if (!city) {
        const char *pl = fbPlace(f->iata, LANGI ? LANGI : 1);
        strlcpy(en, pl ? pl : f->city[0] ? f->city : f->iata, sizeof(en));
        city = en;
      }
      s += txt(16, X_TIME, ty, t, gone ? C_DIM : C_WHITE);
      s += txt(12, X_FLIGHT, y + 5, f->fn, gone ? C_DIM : C_AMBER);
      if (textW(16, city) <= PILL_X1 - X_CITY - 2) s += txt(16, X_CITY, ty, city, gone ? C_DIM : C_WHITE);
      else s += mqStart(row, X_CITY, PILL_X1 - 3, ty, city, gone ? C_DIM : C_WHITE, band);
      int bg, fg;
      char st[20];
      statusStyle(f, bg, fg, st, sizeof(st));
      if (bg >= 0) s += cmd("BOXF(%d,%d,%d,%d,%d);SBC(%d);", PILL_X1, y, SW - 1, y + rh - 2, bg, bg);
      // 带时间的状态("延误 21:20" / "Late 21:20"): 这一格只有 62 像素, 词和时间分开画, 中间只空 3 像素, 时间用等宽数字
      char *tm = strrchr(st, ' ');
      if (tm && strlen(tm + 1) == 5 && tm[3] == ':') {
        *tm++ = 0;
        int w1 = textW(12, st), x0 = PILL_X1 + (SW - PILL_X1 - w1 - 3 - 30) / 2;
        s += txt(12, x0, y + 5, st, fg);
        s += txt(12, x0 + w1 + 3, y + 5, tm, fg);
      } else {
        s += txt(12, PILL_X1 + (SW - PILL_X1 - textW(12, st)) / 2, y + 5, st, fg);
      }
      return s;
    }
#endif
    s += txt(16, X_TIME, ty, t, gone ? C_DIM : C_WHITE);
    s += txt(16, X_FLIGHT, ty, f->fn, gone ? C_DIM : C_AMBER);

    const char *city = localCity(f->iata);
    char en[21];
    if (!city) {
      // 英文/泰文地名查板子自己的表(脱离电脑也有), 表里没有才用数据源给的
      const char *pl = fbPlace(f->iata, LANGI ? LANGI : 1);
      strlcpy(en, pl ? pl : f->city[0] ? f->city : f->iata, sizeof(en));
      city = en;
    }
    // 这一栏宽 85 像素: 16 号字放 10 个字母; 更长的英文名(比如 "Tokyo Haneda")彩屏上滚动, 串口屏换 12 号字
    int csz = textW(16, city) <= PILL_X1 - X_CITY - 2 ? 16 : 12;
#ifdef DISPLAY_TFT
    if (csz == 12) s += mqStart(row, X_CITY, PILL_X1 - 3, ty, city, gone ? C_DIM : C_WHITE, band);  // 彩屏放不下就滚动
    else
#endif
    s += txt(csz, X_CITY, csz == 16 ? ty : y + 5, city, gone ? C_DIM : C_WHITE);
    if (f->term[0] && !ROW_MQ(row) && textW(csz, city) <= X_TERM - X_CITY - 4) {
      char tm[4];
      snprintf(tm, sizeof(tm), "T%s", f->term);
      s += txt(12, X_TERM, y + 5, tm, C_DIM);
    }

    int bg, fg;
    char st[20];
    statusStyle(f, bg, fg, st, sizeof(st));
    int w = textW(16, st);
    // 状态: 异常的(延误、取消、登机)整列铺满这一行的高度, 一直到屏幕右边; 底下留 1 像素, 连着几行也分得开
    if (bg >= 0) {
      s += cmd("BOXF(%d,%d,319,%d,%d);SBC(%d);", PILL_X1, y, y + rh - 2, bg, bg);
    }
    s += txt(16, PILL_X1 + (320 - PILL_X1 - w) / 2, ty, st, fg);
  }
  return s;
}

// 扫描光标: 整行提亮 + 左侧一条强调色
static String scanCmd(int row, int kind) {
  int y = ROW_Y(row), rh = ROW_Y(row + 1) - y;
  return cmd("BOXF(0,%d,%d,%d,%d);BOXF(0,%d,2,%d,%d);", y, SW - 1, y + rh - 1, C_SCAN, y, y + rh - 1,
             accentOf(kind));
}

// 逐行扫描刷新: 只动内容变了的行。光标比内容领先一行 —— 每条命令里先落下这一行的新内容,
// 再点亮下一行, 所以看到的是一条亮带从上往下扫过去, 身后留下新内容, 而不是整页一闪。
static void drawRows(int kind, int page) {
  String content[ROWS];
  int todo[ROWS], m = 0;
  for (int r = 0; r < ROWS; r++) {
    int i = page * ROWS + r;
    content[r] = rowCmd(r, kind, i < visN[kind] ? &boards[kind].f[visIdx[kind][i]] : nullptr);
    uint32_t h = fnv(content[r]);
    // 清屏后的空行本来就是底色, 不用再扫一遍
    bool blankOnBlank = rowSig[r] == 0 && i >= visN[kind];
    if (h != rowSig[r] && !blankOnBlank) todo[m++] = r;
    rowSig[r] = h;
  }
  if (!m) return;
  scr(scanCmd(todo[0], kind));
  for (int j = 0; j < m; j++) {
    delay(SCAN_MS);
    String s = content[todo[j]];
    if (j + 1 < m) s += scanCmd(todo[j + 1], kind);
    scr(s);
  }
}

static void drawFooter(int kind, int page, int pages) {
  String s = cmd("BOXF(0,%d,%d,%d,%d);PL(0,%d,%d,%d,%d);SBC(%d);", FOOT_TOP, SW - 1, SH - 1, C_BG, FOOT_TOP, SW - 1, FOOT_TOP, C_LINE, C_BG);
  bool stale = visStale[kind];
  s += cmd("CIRF(9,%d,3,%d);", SH - 11, stale ? C_RED : C_GREEN);
  char buf[40];
  if (boards[kind].dataTime) {
    char t[6];
    hhmm(boards[kind].dataTime, t);
    snprintf(buf, sizeof(buf), "%s %s %s", srcWifi ? "WiFi" : "USB", stale ? T(S_STALE) : T(S_UPDATED), t);
  } else {
    strlcpy(buf, srcWifi ? "WiFi" : "USB", sizeof(buf));
  }
  char day[24] = "";
  uint32_t now = nowEpoch();
  if (now) {
    const char *const WK[] = {T(S_WK0), T(S_WK1), T(S_WK2), T(S_WK3), T(S_WK4), T(S_WK5), T(S_WK6)};
    time_t t = now;
    struct tm tmv;
    localtime_r(&t, &tmv);
    snprintf(day, sizeof(day), "%02d-%02d %s", tmv.tm_mon + 1, tmv.tm_mday, WK[tmv.tm_wday]);
  }

  // 页码圆点
  int dotC = DOT_C;
  const char *left = buf;
#ifdef VERT
  // 竖屏窄: 左边的字长了("USB Updated 23:54")就把圆点往右让; 右边也没地方了就不写 USB/WiFi
  int half = (MAX_PAGES - 1) * 6 + 3 + 6;  // 圆点占的一半宽, 两边各空 6 像素; 按最多页数算, 出发到达切换时不跳
  int dayX = SW - 4 - textW(12, day);
  if (18 + textW(12, left) + 2 * half > dayX && boards[kind].dataTime) left = strchr(left, ' ') + 1;
  dotC = max(dotC, 18 + textW(12, left) + half);
#endif
  s += txt(12, 18, SH - 17, left, stale ? C_RED : C_DIM);
  for (int i = 0; i < pages; i++)
    s += cmd("CIRF(%d,%d,3,%d);", dotC - (pages - 1) * 6 + i * 12, SH - 11, i == page ? C_AMBER : C_LINE);

  if (day[0]) s += txt(12, SW - 4 - textW(12, day), SH - 17, day, C_DIM);
  uint32_t h = fnv(s);
  if (h != footSig) scr(s);
  footSig = h;
}

static void drawPage(int kind, int page) {
  scrTh = nameLang == 2;
  // 每次翻页都重发调色板: 颜色号只存在屏幕内存里, 屏幕掉电或某条 SCC 传坏了
  // 颜色就会一直错下去。不清屏以后没有别的机会纠正, 所以在这里顺手发一遍(约 0.1 秒)。
  sendPalette();
  scr("TPN(1);");  // 触摸: 返回坐标模式 (CLS 会把触摸关掉, 所以每页都开一次)
  if (needCls) {
#ifdef DISPLAY_TFT
    mqStopAll();
#endif
    scr(langCmd(nameLang) + "CLS(0);");
    shownClk[0] = 0;
    needCls = false;
    shownKind = -1;
    footSig = 0;
    memset(rowSig, 0, sizeof(rowSig));
  }
  if (shownKind != kind) {
    drawHeader(kind);
    drawColumns(kind);
    shownKind = kind;
  }
  progressReset();
  drawRows(kind, page);
  drawFooter(kind, page, pagesOf(kind));
}

#if defined(GATE_SIGN) || defined(DUAL_GATE)
// ---------------- 登机口指示牌版 ----------------
// 照机场登机口单航班屏的版式: 一块屏只放"这个口下一班要走的航班"。
//   顶部: 航司标志 + 航班号(32 号)            航站楼
//   中间: 目的地中文大字 + 英文            右边色块: 预计出发 / Estimated / 08:54
//   下面: 下一班  MU2157 上海虹桥 09:20
//   底栏: 某某机场欢迎您 / Welcome to ...        时钟
// 每块各算指纹, 只重画变了的那块; 不翻页。
#define G_BOX_X 180   // 右边状态色块: 直角, 上下顶满顶栏横线和"下一班"那条, 右边到屏幕边
#define G_TOP_H 50
#define G_MID_Y 52
#define G_MID_B 161
#define G_NEXT_Y 162
#define G_FOOT_Y 198
static uint32_t gateSig[4];

// 放大 2x2 的 16 号字(TFT 上换成真正的 32 号字模): 汉字 32 宽, 半角 16 宽, 英文单词和泰文按字宽
static int bigW(const char *s) { return tft::bigWidth(s); }
static String big(int x, int y, const char *s, int color) {
  String r = "DSD(16,"; r += x; r += ','; r += y; r += ",'"; r += s; r += "',2,2,"; r += color; r += ");";
  return r;
}

// 英文地名: 板子自带的表优先; 去掉同城机场后缀的三字码 ("Shanghai PVG" -> "Shanghai")
static void enPlace(const char *iata, const char *fallback, char *out, size_t n) {
  const char *pl = fbPlace(iata, 1);
  strlcpy(out, pl ? pl : (fallback && fallback[0] && nameLang != 2) ? fallback : iata, n);
  size_t k = strlen(out);
  if (k > 4 && out[k - 4] == ' ' && !strcmp(out + k - 3, iata)) out[k - 4] = 0;
}

// 登机口版的主文地名: 跟屏幕语种走(英文模式和没有当地译名的返回 nullptr, 主文就用英文); 去掉同城机场后缀的三字码
static const char *gateCity(const char *iata) {
  const char *ja = nullptr;
#ifdef GATE_SIGN
  if (nameLang == 1) return nullptr;
  if (nameLang == 2) {
    ja = fbPlace(iata, 2);
    if (ja && (uint8_t)ja[0] < 0xA1) return nullptr;  // 表里没有泰文名, 给的是英文
  } else
#endif
  if (!IS_JA) return fbCityGbk(iata, ZH_TRAD);
  else ja = fbCityJa(iata);
  static char b[28];
  if (!ja) return nullptr;
  strlcpy(b, ja, sizeof(b));
  size_t k = strlen(b);
  if (k > 4 && b[k - 4] == ' ' && !strcmp(b + k - 3, iata)) b[k - 4] = 0;
  return b;
}

static String gateLogo(int x, int y, const char *fn, int k) {
  char code[3] = {fn[0], fn[1], 0};
  int lg = tft::findLogo(code);
  if (lg >= 0) return cmd("LOGO(%d,%d,%d,%d);", x, y, lg, k);
  const Airline *al = findAirline(fn);
  int bbg = al ? al->bg : B_GREY, bfg = al ? al->fg : C_WHITE;
  int w = 22 * k, h = 17 * k;
  String s = cmd("CBOF(%d,%d,%d,%d,%d,%d);SBC(%d);", x, y, x + w - 1, y + h - 1, 3 * k, bbg, bbg);
  return s + (k > 1 ? big(x + w / 2 - 16, y + h / 2 - 16, code, bfg) : txt(12, x + 5, y + 3, code, bfg));
}

static void gateSend(int i, const String &s) {
  uint32_t h = fnv(s);
  if (h == gateSig[i]) return;
  gateSig[i] = h;
  scr(s);
}

#ifdef GATE_SIGN
// 五种语种都是: 主文用屏幕语种, 下面配英文小字; 英文模式没有第二行
#define GL(k) (k##_L[LANGI])
#define IS_EN (nameLang == 1)

static void gateReset() {
  if (!needCls) return;
  sendPalette();
  scr(langCmd(nameLang == 2 ? 2 : 0) + "CLS(0);");
  mqStopAll();
  memset(gateSig, 0, sizeof(gateSig));
  needCls = false;
}

// 底栏: 欢迎语 + 时钟。航班画面和连接画面共用
static void gateFooter(const char *airport, const char *aptName) {
  char en[24], clk[6] = "--:--";
  String s = cmd("BOXF(0,%d,319,239,%d);SBC(%d);", G_FOOT_Y, C_HDR, C_HDR);
  const char *zh = gateCity(airport);
  enPlace(airport, aptName, en, sizeof(en));
  String e = String("Welcome to ") + en;
  const int fw = 310 - 80 - 14;  // 右边是时钟
  if (IS_EN) {
    s += txt(textW(16, e.c_str()) <= fw ? 16 : 12, 10, G_FOOT_Y + 13, e.c_str(), C_WHITE);
  } else {
    String w;
    if (nameLang == 2) w = String(GL(S_G_WELCOME)) + (zh ? zh : "");
    else w = zh ? String(zh) + Z(S_JICHANG) + Z(S_G_WELCOME) : String(Z(S_G_WELCOME));
    if (IS_JA && !zh) w = "\244\350\244\246\244\263\244\275";  // 没有日文名: 只写 ようこそ
    if (IS_JA && zh && textW(12, w.c_str()) > fw) w = String(zh) + Z(S_JICHANG);
    if (nameLang == 2 && textW(12, w.c_str()) > fw) w = zh;
    s += txt(textW(16, w.c_str()) <= fw ? 16 : 12, 10, G_FOOT_Y + 5, w.c_str(), C_WHITE);
    s += txt(12, 10, G_FOOT_Y + 24, e.c_str(), C_SOFT);
  }
  uint32_t now = nowEpoch();
  if (now) hhmm(now, clk);
  s += big(310 - 80, G_FOOT_Y + 5, clk, C_AMBER);
  gateSend(3, s);
}

// 还没有航班时的画面(连接 / 配网 / 取数), 和列表版的航班牌分开, 用登机口牌自己的样子:
//   顶部: 黄底箭头 + "登机口 Gate"          机场三字码
//   中间: 配网时是两步大字(连哪个 WiFi、打开哪个地址); 平时是一整条黄色, 出错变橙色
//   下面: 现在走的是 USB 还是 WiFi; 底栏: 欢迎语 + 时钟
static void drawGateWaiting(const char *l1, const char *l2, bool setup, bool bad, const char *link) {
  gateReset();
  mqStopAll();
  String s = cmd("BOXF(0,0,319,%d,%d);BOXF(0,%d,319,%d,%d);", G_TOP_H - 1, C_BG, G_TOP_H, G_TOP_H + 1, C_LINE);
  s += cmd("BOXF(10,8,53,41,%d);BOXF(18,23,36,26,%d);", C_AMBER, C_INK);
  for (int i = 0; i < 11; i++) s += cmd("BOXF(%d,%d,%d,%d,%d);", 35 + i, 14 + i, 35 + i, 35 - i, C_INK);
  s += cmd("SBC(%d);", C_BG);
  s += big(64, 9, GL(S_G_GATE), C_WHITE);
  int gx = 64 + bigW(GL(S_G_GATE)) + 10;
  if (!IS_EN && gx + textW(16, "Gate") + 8 <= 310 - bigW(airport)) s += txt(16, gx, 22, "Gate", C_DIM);
  s += big(310 - bigW(airport), 9, airport, C_DIM);
  gateSend(0, s);

  if (setup) {
    s = cmd("BOXF(0,%d,319,%d,%d);", G_MID_Y, G_MID_B, C_BG);
    const char *lab[2] = {l1, GL(S_G_OPEN)}, *val[2] = {apName, "192.168.4.1"};
    for (int i = 0; i < 2; i++) {
      int y = G_MID_Y + 4 + i * 54;
      char no[2] = {(char)('1' + i), 0};
      s += cmd("BOXF(10,%d,45,%d,%d);SBC(%d);", y + 1, y + 47, C_AMBER, C_AMBER);
      s += big(20, y + 8, no, C_INK);
      s += cmd("SBC(%d);", C_BG);
      s += txt(16, 58, y, lab[i], C_SOFT);
      s += big(58, y + 17, val[i], C_WHITE);
    }
  } else {
    int bg = bad ? C_ORANGE : C_AMBER;
    s = cmd("BOXF(0,%d,319,%d,%d);SBC(%d);", G_MID_Y, G_MID_B, bg, bg);
    auto mid = [&](int y, const char *t) {  // 居中一行: 大字放不下就换 16 号, 再放不下 12 号
      if (bigW(t) <= 306) s += big((SW - bigW(t)) / 2, y, t, C_INK);
      else { int z = textW(16, t) <= 304 ? 16 : 12; s += txt(z, (SW - textW(z, t)) / 2, y + 8, t, C_INK); }
    };
    String a = l1;
    int sp = -1;
    if (bigW(l1) > 306) {  // 大字一行放不下, 断成两行: 先找空格("数据源暂时出错 稍后重试"), 日文找助词 を に は
      sp = a.lastIndexOf(' ');
      for (const char *q = l1; IS_JA && sp < 0 && *q; q += (uint8_t)*q >= 0x81 && q[1] ? 2 : 1)
        if ((uint8_t)q[0] == 0xA4 && ((uint8_t)q[1] == 0xF2 || (uint8_t)q[1] == 0xCB || (uint8_t)q[1] == 0xCF)) sp = q - l1 + 2;
    }
    int z = textW(16, l2) <= 304 ? 16 : 12;
    if (sp > 0) {
      mid(G_MID_Y + (l2[0] ? 6 : 16), a.substring(0, sp).c_str());
      mid(G_MID_Y + (l2[0] ? 44 : 58), a.substring(a[sp] == ' ' ? sp + 1 : sp).c_str());
      s += txt(z, (SW - textW(z, l2)) / 2, G_MID_Y + 86, l2, C_INK);
    } else {
      mid(G_MID_Y + (l2[0] ? 24 : 39), l1);
      s += txt(z, (SW - textW(z, l2)) / 2, G_MID_Y + 68, l2, C_INK);
    }
  }
  gateSend(1, s);

  s = cmd("BOXF(0,%d,319,%d,%d);BOXF(0,%d,319,%d,%d);SBC(%d);", G_NEXT_Y, G_FOOT_Y - 1, C_BG, G_NEXT_Y, G_NEXT_Y + 26, C_ROW_A, C_ROW_A);
  s += txt(16, 12, G_NEXT_Y + 5, link, C_DIM);
  gateSend(2, s);
  gateFooter(airport, aptName);
}

static void drawGate() {
  // 整个机场出发表(切到"到达"时是到达表)里接下来最近的一班, 和它后面一班(不分登机口)
  const bool arr = gateKind == 1;
  const Flight *f = nullptr, *nx = nullptr;
#ifdef GATE_STATIC
  // 固定画面(不再联网取数): 浦东出发, 取自电脑端缓存的接下来几小时航班; 按时钟显示还没走的第一班和下一班
  static const Flight sf[] = {
      {1796312100, 0, "MU543", "SIN", "1", 'S', ""},
      {1796312100, 0, "QR871", "DOH", "2", 'S', ""},
      {1796312700, 0, "W576", "IKA", "2", 'S', ""},
      {1796313300, 0, "MS952", "CAI", "2", 'S', ""},
      {1796313300, 0, "MU6023", "SGN", "1", 'S', ""},
      {1796314200, 0, "FM863", "KUL", "1", 'S', ""},
      {1796314200, 0, "LH727", "MUC", "2", 'S', ""},
      {1796314200, 0, "MU735", "SYD", "1", 'S', ""},
      {1796314200, 0, "MU779", "AKL", "1", 'S', ""},
      {1796314200, 0, "SQ825", "SIN", "2", 'S', ""},
      {1796314500, 0, "MU553", "CDG", "1", 'S', ""},
      {1796314500, 0, "MU739", "MEL", "1", 'S', ""},
      {1796315100, 0, "FM847", "BKK", "1", 'S', ""},
      {1796316300, 0, "MU219", "FRA", "1", 'S', ""},
      {1796316600, 0, "MU217", "GVA", "1", 'S', ""},
      {1796316900, 0, "MU703", "IST", "1", 'S', ""},
      {1796317200, 0, "MU709", "MAD", "1", 'S', ""},
      {1796317500, 0, "5J5323", "CEB", "2", 'S', ""},
      {1796317800, 0, "MM876", "HND", "2", 'S', ""},
      {1796317800, 0, "MU231", "DUB", "1", 'S', ""},
      {1796318100, 0, "VZ3525", "BKK", "2", 'S', ""},
      {1796318400, 0, "MU243", "MXP", "1", 'S', ""},
      {1796318400, 0, "MU249", "BCN", "1", 'S', ""},
      {1796319000, 0, "CA967", "MXP", "2", 'S', ""},
      {1796319000, 0, "OZ368", "ICN", "1", 'S', ""},
      {1796319300, 0, "5J679", "MNL", "2", 'S', ""},
      {1796319300, 0, "D7331", "KUL", "2", 'S', ""},
      {1796319300, 0, "HO1659", "BRU", "2", 'S', ""},
  };
  const int sn = sizeof(sf) / sizeof(sf[0]);
  uint32_t now0 = nowEpoch();
  int k = 0;
  while (now0 && k < sn - 2 && (sf[k].est ? sf[k].est : sf[k].sched) <= now0) k++;
  int k2 = k + 1;
  while (k2 < sn && sf[k2].sched == sf[k].sched) k2++;  // 同一时刻的只显示一班
  f = &sf[k], nx = k2 < sn ? &sf[k2] : nullptr;
  const char *airport = "PVG", *aptName = "";
#else
  // 按实际(预计)时间挑, 不按计划时间: 晚点几小时的航班不会一直占着屏; 已起飞/已到达、已取消、过点的都跳过
  const Board &gb = boards[gateKind];
  const uint32_t gnow = nowEpoch();
  auto goAt = [](const Flight *c) { return c->est ? c->est : c->sched; };
  // 同一分钟的只显示排在最前的一班, 其余隐藏; "下一班"是这个时间之后的第一班
  for (int pass = 0; pass < 2; pass++)
    for (int i = 0; i < gb.n; i++) {
      const Flight *c = &gb.f[i];
      if (c->st == 'D' || c->st == 'A' || c->st == 'C') continue;
      if (gnow && goAt(c) + 60 <= gnow) continue;  // 起飞(落地)那一分钟还留着
      if (pass && (!f || goAt(c) / 60 <= goAt(f) / 60)) continue;
      const Flight *&b = pass ? nx : f;
      if (!b || goAt(c) / 60 < goAt(b) / 60) b = c;
    }
#endif
  gateReset();
  char t[6], en[24];

  // 顶部: 标志 + 航班号 + 航站楼
  String s = cmd("BOXF(0,0,319,%d,%d);SBC(%d);", G_TOP_H - 1, C_BG, C_BG);
  s += cmd("BOXF(0,%d,319,%d,%d);", G_TOP_H, G_TOP_H + 1, C_LINE);
  if (f) {
    s += gateLogo(10, 8, f->fn, 2);
    s += cmd("SBC(%d);", C_BG);
    s += big(64, 9, f->fn, C_WHITE);
    if (f->term[0]) {
      char tm[4];
      snprintf(tm, sizeof(tm), "T%s", f->term);
      s += big(310 - bigW(tm), 9, tm, C_DIM);
    }
  }
  gateSend(0, s);

  // 中间: 目的地 + 状态色块
  s = cmd("BOXF(0,%d,319,%d,%d);SBC(%d);", G_MID_Y, G_MID_B, C_BG, C_BG);
  if (!f) {
    mq[0].on = mq[1].on = false;
    s += big(12, IS_EN ? 91 : 76, GL(S_NOFLIGHT), C_SOFT);
    if (!IS_EN) s += txt(16, 12, 118, "No flights", C_DIM);
  } else {
    const char *zh = gateCity(f->iata);
    enPlace(f->iata, f->city, en, sizeof(en));
    const int room = G_BOX_X - 12 - 8, xr = 12 + room - 1;
    for (int i = 0; i < 2; i++) { mq[i].prev = mq[i].on; mq[i].on = false; }
    const char *main = zh ? zh : en;  // 主文大字; 放不下就滚动, 不缩小
    const char *sub = zh ? en : strcmp(en, f->iata) ? f->iata : "";  // 主文已经是英文: 第二行放三字码
    String from;
    if (arr && sub[0]) {  // 到达: 大字是从哪儿来的, 第二行写明 From
      from = String("From ") + sub;
      sub = from.c_str();
    }
    int y = sub[0] ? 76 : 91;
    s += bigW(main) <= room ? big(12, y, main, C_WHITE) : mqStart(0, 12, xr, y, main, C_WHITE, C_BG, true);
    if (sub[0]) s += textW(16, sub) <= room ? txt(16, 12, 118, sub, C_SOFT) : mqStart(1, 12, xr, 118, sub, C_SOFT, C_BG);

    // 状态色块: 平时黄色"预计出发"; 晚 30 分钟以上橙色"航班延误"; 登机绿色; 取消红色
    int late = f->est ? (int)((int32_t)(f->est - f->sched) / 60) : 0;
    int bg = C_AMBER;
    const char *zl = arr ? GL(S_G_EST_A) : GL(S_G_EST), *el = "Estimated";
    uint32_t tm = f->est ? f->est : f->sched;
    if (f->st == 'C') { bg = C_RED; zl = GL(S_G_CANCEL); el = "Cancelled"; tm = 0; }
    else if (f->st == 'B') { bg = C_GREEN; zl = GL(S_G_BOARD); el = "Boarding"; }
    else if (late >= LATE_MAJOR_MIN || f->st == 'L') { bg = C_ORANGE; zl = GL(S_G_DELAY); el = "Delayed"; }
    else if (!f->est) { zl = arr ? GL(S_G_SCHED_A) : GL(S_G_SCHED); el = "Scheduled"; }
    int cx = (G_BOX_X + SW) / 2;
    s += cmd("BOXF(%d,%d,%d,%d,%d);SBC(%d);", G_BOX_X, G_MID_Y, SW - 1, G_MID_B, bg, bg);
    int ty = G_MID_Y + (tm ? 7 : 28) + (IS_EN ? 6 : 0);
    if (bigW(zl) <= SW - G_BOX_X - 8) s += big(cx - bigW(zl) / 2, ty, zl, C_INK);
    else s += txt(16, cx - textW(16, zl) / 2, ty + 10, zl, C_INK);
    if (!IS_EN) s += txt(16, cx - textW(16, el) / 2, ty + 35, el, C_INK);
    if (tm) {
      hhmm(tm, t);
      s += cmd("TIME(%d,%d,'%s',%d);", cx - 63, ty + (IS_EN ? 48 : 60), t, C_INK);
    }
  }
  gateSend(1, s);

  // 下一班
  s = cmd("BOXF(0,%d,319,%d,%d);", G_NEXT_Y, G_FOOT_Y - 1, C_BG);
  mq[2].prev = mq[2].on;
  mq[2].on = false;
  if (nx) {
    int y = G_NEXT_Y;
    s += cmd("BOXF(0,%d,319,%d,%d);SBC(%d);", y, y + 26, C_ROW_A, C_ROW_A);
    if (IS_EN) {
      s += txt(16, 12, y + 5, "Next", C_DIM);
    } else {
      s += txt(12, 12, y + (nameLang == 2 ? 3 : 2), GL(S_G_NEXT), C_DIM);
      s += txt(12, 12, y + 14, "Next", C_DIM);
    }
    s += gateLogo(56, y + 5, nx->fn, 1);
    s += cmd("SBC(%d);", C_ROW_A);
    s += txt(16, 84, y + 5, nx->fn, C_AMBER);
    const char *zh = gateCity(nx->iata);
    if (!zh) { enPlace(nx->iata, nx->city, en, sizeof(en)); zh = en; }
    const int xr = 308 - 40 - 8;  // 右边是时间
    s += 158 + textW(16, zh) <= xr ? txt(16, 158, y + 5, zh, C_WHITE) : mqStart(2, 158, xr - 1, y + 5, zh, C_WHITE, C_ROW_A);
    hhmm(nx->est ? nx->est : nx->sched, t);
    s += txt(16, 308 - textW(16, t), y + 5, t, C_WHITE);
  }
  gateSend(2, s);

  gateFooter(airport, aptName);
  shownMin = curMinute();
}
#endif  // GATE_SIGN

#ifdef DUAL_GATE
// 双屏的左屏: 同样的内容重排成竖屏(240x320), 从上到下: 航班号 / 目的地 / 状态色块 / 下一班 / 欢迎语和时钟
#define V_BOX_Y 132
#define V_BOX_B 220
#define V_NEXT_Y 229
#define V_FOOT_Y 280
static void drawGateV() {
  const Flight *f = nullptr, *nx = nullptr;
  for (int i = 0; i < visN[0]; i++) {
    const Flight *c = &boards[0].f[visIdx[0][i]];
    if (c->st == 'D' || c->st == 'A') continue;
    if (!f) f = c;
    else { nx = c; break; }
  }
  scr(langCmd(0));  // 这块屏的主文只用中文 / 日文; 画完换回来, 右屏可能是泰文
  if (needCls) {
    sendPalette();
    scr("CLS(0);");
    memset(gateSig, 0, sizeof(gateSig));
    needCls = false;
  }
  char t[6], en[24];

  // 顶部: 标志 + 航班号 + 航站楼
  String s = cmd("BOXF(0,0,239,49,%d);BOXF(0,50,239,51,%d);SBC(%d);", C_BG, C_LINE, C_BG);
  if (f) {
    s += gateLogo(10, 8, f->fn, 2);
    s += cmd("SBC(%d);", C_BG);
    s += big(62, 9, f->fn, C_WHITE);
    if (f->term[0]) {
      char tm[4];
      snprintf(tm, sizeof(tm), "T%s", f->term);
      if (62 + bigW(f->fn) + 8 + bigW(tm) <= 230) s += big(230 - bigW(tm), 9, tm, C_DIM);
    }
  }
  gateSend(0, s);

  // 目的地 + 状态色块
  s = cmd("BOXF(0,52,239,%d,%d);SBC(%d);", V_NEXT_Y - 1, C_BG, C_BG);
  if (!f) {
    s += txt(16, (SW - textW(16, Z(S_NOFLIGHT))) / 2, 124, Z(S_NOFLIGHT), C_SOFT);
    s += txt(16, (SW - textW(16, "No flights")) / 2, 146, "No flights", C_DIM);
  } else {
    const int room = SW - 24;
    const char *zh = gateCity(f->iata);
    enPlace(f->iata, f->city, en, sizeof(en));
    if (!zh) {
      s += txt(textW(16, en) <= room ? 16 : 12, 12, 84, en, C_WHITE);
    } else {
      if (bigW(zh) <= room) s += big(12, 63, zh, C_WHITE);
      else s += txt(textW(16, zh) <= room ? 16 : 12, 12, 76, zh, C_WHITE);
      s += txt(textW(16, en) <= room ? 16 : 12, 12, 103, en, C_SOFT);
    }
    // 颜色规则和横屏的登机口版一样
    int late = f->est ? (int)((int32_t)(f->est - f->sched) / 60) : 0;
    int bg = C_AMBER;
    const char *zl = Z(S_G_EST), *el = "Estimated";
    uint32_t tm = f->est ? f->est : f->sched;
    if (f->st == 'C') { bg = C_RED; zl = Z(S_G_CANCEL); el = "Cancelled"; tm = 0; }
    else if (f->st == 'B') { bg = C_GREEN; zl = Z(S_G_BOARD); el = "Boarding"; }
    else if (late >= LATE_MAJOR_MIN || f->st == 'L') { bg = C_ORANGE; zl = Z(S_G_DELAY); el = "Delayed"; }
    else if (!f->est) { zl = Z(S_G_SCHED); el = "Scheduled"; }
    s += cmd("CBOF(10,%d,229,%d,4,%d);SBC(%d);", V_BOX_Y, V_BOX_B, bg, bg);
    int ty = tm ? V_BOX_Y + 9 : V_BOX_Y + 28;
    s += txt(16, (SW - textW(16, zl)) / 2, ty, zl, C_INK);
    s += txt(12, (SW - textW(12, el)) / 2, ty + 19, el, C_INK);
    if (tm) {
      hhmm(tm, t);
      s += big(SW / 2 - 40, ty + 37, t, C_INK);
    }
  }
  gateSend(1, s);

  // 下一班: 一行小标题, 下面一行航班
  s = cmd("BOXF(0,%d,239,%d,%d);", V_NEXT_Y, V_FOOT_Y - 1, C_BG);
  if (nx) {
    int y = V_NEXT_Y;
    s += cmd("BOXF(0,%d,239,%d,%d);SBC(%d);", y, y + 43, C_ROW_A, C_ROW_A);
    s += txt(12, 10, y + 4, Z(S_G_NEXT), C_DIM);
    s += txt(12, 10 + textW(12, Z(S_G_NEXT)) + 6, y + 4, "Next", C_DIM);
    s += gateLogo(10, y + 21, nx->fn, 1);
    s += cmd("SBC(%d);", C_ROW_A);
    s += txt(16, 38, y + 21, nx->fn, C_AMBER);
    hhmm(nx->est ? nx->est : nx->sched, t);
    int cx = 38 + textW(16, nx->fn) + 10, cr = 230 - 40 - 6;
    const char *zh = gateCity(nx->iata);
    if (!zh) { enPlace(nx->iata, nx->city, en, sizeof(en)); zh = en; }
    s += cmd("CLIP(%d,%d);", cx, cr);  // 太长的外文地名截在时间左边, 不压到时间
    if (textW(16, zh) <= cr - cx) s += txt(16, cx, y + 21, zh, C_WHITE);
    else s += txt(12, cx, y + 24, zh, C_WHITE);
    s += cmd("CLIP(0,%d);", SW - 1);
    s += txt(16, 230 - 40, y + 21, t, C_WHITE);
  }
  gateSend(2, s);

  // 底栏: 欢迎语 + 时钟
  s = cmd("BOXF(0,%d,239,319,%d);SBC(%d);", V_FOOT_Y, C_HDR, C_HDR);
  {
    const char *zh = gateCity(airport);
    String w = zh ? String(zh) + Z(S_JICHANG) + Z(S_G_WELCOME) : String(Z(S_G_WELCOME));
    if (IS_JA && !zh) w = "\244\350\244\246\244\263\244\275";  // ようこそ
    const int fw = 144;  // 右边是时钟
    if (textW(12, w.c_str()) > fw && zh) w = String(zh) + Z(S_JICHANG);
    s += txt(textW(16, w.c_str()) <= fw ? 16 : 12, 8, V_FOOT_Y + 5, w.c_str(), C_WHITE);
    enPlace(airport, aptName, en, sizeof(en));
    String e = String("Welcome to ") + en;
    s += txt(12, 8, V_FOOT_Y + 23, textW(12, e.c_str()) <= fw ? e.c_str() : en, C_SOFT);
    char clk[6] = "--:--";
    uint32_t now = nowEpoch();
    if (now) hhmm(now, clk);
    s += big(236 - 80, V_FOOT_Y + 4, clk, C_AMBER);
  }
  gateSend(3, s);
  scr(langCmd(nameLang));
  shownMin = curMinute();
}
#endif
#endif

static int waitState = -1;  // 取数状态(F_*), 由 WiFi 取数那边更新
static void drawWaiting(int kind = 0) {
#ifdef DISPLAY_TFT
  mqStopAll();
#endif
#ifndef GATE_SIGN  // 登机口版有自己的连接画面(drawGateWaiting)
  sendPalette();
  scr(langCmd(nameLang) + "CLS(0);TPN(1);");
  shownClk[0] = 0;
  drawHeader(kind);
#endif
  String s = cmd("BOXF(0,%d,%d,%d,%d);SBC(%d);", HDR_H, SW - 1, HDR_H + 1, C_AMBER, C_BG);
  const int dy = (SH - 240) / 2;  // 竖屏时文字整体往下挪到中间
  // 脱机使用时全靠这两行字知道它卡在哪一步
  const char *l1 = T(S_W_FETCH), *l2 = T(S_W_TAP);
  // 插着电脑: 数据由电脑经 USB 推过来, 这里只说"正在获取", 底栏写 USB, 不再显示 WiFi 状态
  bool usbOn = lastUsbMs && millis() - lastUsbMs < USB_FRESH_MS;
  bool apHint = !usbOn && apOn && WiFi.status() != WL_CONNECTED;
  if (usbOn) l2 = "";
  else if (apHint) l1 = T(S_W_AP), l2 = T(S_W_AP2);
  else if (!wifiSsid.length()) l1 = T(S_W_NOWIFI);
  else if (WiFi.status() != WL_CONNECTED) l1 = T(S_W_CONN);
  else if (waitState == 5) l1 = T(S_W_NOKEY), l2 = T(S_W_NOKEY2);  // 数值同下面的 FR_* (FR_NOKEY = 5)
  else if (waitState == 3) l1 = T(S_W_QUOTA), l2 = T(S_W_QUOTA2);
  else if (waitState == 1) l1 = T(S_W_NET);
  else if (waitState == 2) l1 = T(S_W_HTTP), l2 = T(S_W_HTTP2);  // 出错多半是额度用完, 直接告诉用户去哪看
  else if (waitState == 4) l1 = T(S_W_NOFL), l2 = T(S_W_TAP_APT);  // FR_EMPTY
#ifdef DISPLAY_TFT
  if (l2 == T(S_W_TAP) || l2 == T(S_W_TAP_APT)) l2 = "";  // 彩屏没有触摸, 不提示"点一下"
#endif
#ifdef GATE_SIGN
  String lk = usbOn ? String("USB") : !wifiSsid.length() ? String("WiFi  -") : WiFi.status() == WL_CONNECTED
                  ? String("WiFi  ") + WiFi.localIP().toString() : String("WiFi  ...");
  drawGateWaiting(l1, l2, apHint, !usbOn && !apHint && wifiSsid.length() && WiFi.status() == WL_CONNECTED && waitState >= 1, lk.c_str());
  shownKind = -1;
  return;
#endif
  if (apHint) {
    // 用手机连接这个 WiFi / FlightBoard-XXXX / 然后打开 192.168.4.1
    s += txt(16, (SW - textW(16, l1)) / 2, 76 + dy, l1, C_AMBER);
    s += langCmd(1);
    s += txt(16, (SW - textW(16, apName)) / 2, 108 + dy, apName, C_WHITE);
    s += langCmd(nameLang);
    s += txt(16, (SW - textW(16, l2)) / 2, 140 + dy, l2, C_SOFT);
  } else {
    s += txt(16, (SW - textW(16, l1)) / 2, 96 + dy, l1, waitState >= 1 && waitState <= 4 ? C_ORANGE : C_AMBER);
    s += txt(12, (SW - textW(12, l2)) / 2, 132 + dy, l2, C_SOFT);
  }
  String st = "WiFi ";
  if (usbOn) st = "USB";
  else if (!wifiSsid.length()) st += "-";
  else if (WiFi.status() == WL_CONNECTED) st += WiFi.localIP().toString();
  else st += "...";
  s += cmd("PL(0,%d,%d,%d,%d);", FOOT_TOP, SW - 1, FOOT_TOP, C_LINE);
  s += txt(12, 8, SH - 17, st.c_str(), C_DIM);
  scr(s);
  needCls = true;
  shownKind = -1;
}

// ---------------- WiFi 取数 ----------------
// 最近一次 WiFi 取数的结果, 在 $? 里带出去, 脱机用时出问题好查
static char fetchDiag[2][96] = {"-", "-"};
#define DIAG(...) snprintf(fetchDiag[kind], sizeof(fetchDiag[kind]), __VA_ARGS__)

// 取数结果。FR_NET 是请求根本没到服务器(不扣额度), 可以很快重试; 其余都扣了额度, 不能急。
enum { FR_OK, FR_NET, FR_HTTP, FR_QUOTA, FR_EMPTY, FR_NOKEY, FR_CUT };  // FR_CUT 下载到一半断了
static int fetchState = -1;  // 最近一轮的结果, -1 = 还没取过
static int netFails = 0;

// 一次响应有一百多 KB, 经 TLS 分很多段到, 段与段之间会停顿。
// 默认的流读取停 1 秒就当结束, JSON 会读到一半断掉; 这里只要连接还在就多等一会儿。
struct SlowReader {
  // 带 1 KB 缓冲: JSON 解析器是一个字一个字要的, 直接逐字节读 TLS 连接, 每个字节都要过一遍解密层,
  // 一次 100 KB 的响应要几十秒。整块读进缓冲再一个个给, 快一个数量级。
  WiFiClient &c;
  uint32_t bytes = 0;  // 读到多少字节, 出错时带进诊断
  char why = '-';      // 为什么停: c 对方关了连接 / t 等太久
  uint32_t patience = 15000;  // 两段数据之间最多等多久(aviationstack 服务器慢, 给它更长)
  uint8_t buf[1024];
  int pos = 0, len = 0;
  explicit SlowReader(WiFiClient &cl) : c(cl) {}
  bool wait() {
    uint32_t t0 = millis();
    while (!c.available()) {
      if (!c.connected()) return why = 'c', c.available() > 0;
      if (millis() - t0 > patience) return why = 't', false;
      usbPump();
      delay(2);
    }
    return true;
  }
  bool fill() {
    // TLS 偶尔报"有数据"却读出 -1(记录还没解完): 再等等, 不能当成结束
    for (int i = 0; i < 50; i++) {
      if (!wait()) return false;
      int r = c.read(buf, sizeof(buf));
      if (r > 0) {
        pos = 0, len = r, bytes += (uint32_t)r;
        return true;
      }
      delay(5);
    }
    return false;
  }
  int read() {
    if (pos >= len && !fill()) return -1;
    return buf[pos++];
  }
  size_t readBytes(char *b, size_t n) {
    // 要多少给多少: 少给了 JSON 解析器会以为数据到头了(IncompleteInput)
    size_t got = 0;
    while (got < n) {
      if (pos >= len && !fill()) break;
      size_t k = min(n - got, (size_t)(len - pos));
      memcpy(b + got, buf + pos, k);
      pos += k, got += k;
    }
    return got;
  }
};


// ---- AirLabs(全球机场) ----
// 和电脑端 host.py 的 fetch_airlabs 同一套规则。免费档一次最多 100 行、不能翻页, 所以按状态分开要:
// 出发只要还没走的(scheduled); 到达要还没起飞的 + 已经在天上的(active)。一轮 3 次请求。
#define AIRLABS_EVERY_MS (140UL * 60 * 1000)  // 免费档 1000 次/月: 140 分钟一轮 ≈ 940 次/月, 留点给出错重试

static uint32_t epochOf(int y, int mo, int d, int h, int mi) {
  y -= mo <= 2;
  int era = y / 400;
  unsigned yoe = (unsigned)(y - era * 400);
  unsigned doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  long days = (long)era * 146097 + (long)doe - 719468;
  return (uint32_t)(days * 86400L + h * 3600 + mi * 60);
}

// "2026-11-17 01:20" -> 按 UTC 算的秒数(只用来求当地时间和 UTC 的差)
static uint32_t parseYmdHm(const char *s) {
  int y, mo, d, h, mi;
  if (!s || sscanf(s, "%d-%d-%d %d:%d", &y, &mo, &d, &h, &mi) != 5) return 0;
  return epochOf(y, mo, d, h, mi);
}

static int flightNo(const char *fn) {
  const char *p = fn + strlen(fn);
  while (p > fn && isdigit((unsigned char)p[-1])) p--;
  return atoi(p);
}

// 放进 staging; 满了就挤掉最晚的一条, 最后留下的是最早的 48 条
static void stageKeep(const Flight &f) {
  if (staging.n < MAXF) {
    staging.f[staging.n++] = f;
    return;
  }
  int worst = 0;
  for (int i = 1; i < MAXF; i++)
    if (staging.f[i].sched > staging.f[worst].sched) worst = i;
  if (f.sched < staging.f[worst].sched) staging.f[worst] = f;
}

// airlabs.co 走 Cloudflare, 有三个地址。国内网络时常只有其中某一个连不上(其他网站都正常),
// 域名每次解析又总给同一个, 于是一直"网络不通"。连不上就换另外几个地址再试(TLS 里照样带域名)。
struct AirlabsClient : WiFiClientSecure {
  int connect(const char *host, uint16_t port, int32_t timeout) override {
    if (WiFiClientSecure::connect(host, port, timeout)) return 1;
    IPAddress first;
    WiFi.hostByName(host, first);
    for (const char *a : {"104.26.11.212", "172.67.68.213", "104.26.10.212"}) {
      IPAddress ip;
      ip.fromString(a);
      if (ip == first) continue;
      if (WiFiClientSecure::connect(ip, port, host, nullptr, nullptr, nullptr)) return 1;
    }
    return 0;
  }
};

static int airlabsPart(int kind, const char *status, uint32_t now, int &total) {
  const String me = kind == 0 ? "dep" : "arr", other = kind == 0 ? "arr" : "dep";
  AirlabsClient cli;
  cli.setInsecure();
  HTTPClient http;
  http.useHTTP10(true);
  http.setUserAgent("flightboard-esp32/1.0");
  http.setTimeout(20000);
  // 这家的密钥只能放在网址参数里
  // _fields: 只要用得到的九个字段, 响应从 100 多 KB 降到 20 KB, WiFi 下载快很多。
  // 注意加了 _fields 后 AirLabs 不再给 *_ts 时间戳, 时间从 UTC 时间字符串算
  String url = String(AIRLABS_URL) + "?" + me + "_iata=" + airport + "&status=" + status +
               "&_fields=flight_iata,cs_flight_iata,status," + other + "_iata," + me + "_delayed," + me +
               "_terminal," + me + "_time," + me + "_time_utc," + me + "_estimated_utc" + "&api_key=" + alKey;
  if (!http.begin(cli, url)) {
    DIAG("begin");
    return FR_NET;
  }
  int code = http.GET();
  if (code != 200) {
    if (code < 0) {
      // 连不上: 查一下是域名、TCP 还是 TLS 那一步, 再拿国内站点对照, 分清是不是整个外网都不通
      IPAddress ip;
      bool dnsOk = WiFi.hostByName("airlabs.co", ip);
      WiFiClient t;
      bool tcpOk = dnsOk && t.connect(ip, 443, 6000);
      t.stop();
      WiFiClient b;
      bool ctl = b.connect("www.baidu.com", 443, 6000);
      b.stop();
      DIAG("airlabs http %d dns %s tcp %d ctl %d", code, dnsOk ? ip.toString().c_str() : "x", tcpOk, ctl);
    } else
      DIAG("airlabs http %d", code);
    http.end();
    return code < 0 ? FR_NET : code == 429 ? FR_QUOTA : FR_HTTP;
  }
  JsonDocument filter;
  filter["error"] = true;
  JsonObject ff = filter["response"][0].to<JsonObject>();
  for (const char *k : {"flight_iata", "cs_flight_iata", "status"}) ff[k] = true;
  ff[other + "_iata"] = true;
  for (const char *k : {"_delayed", "_terminal", "_time", "_time_utc", "_estimated_utc"}) ff[me + k] = true;

  JsonDocument doc;
  SlowReader rd{http.getStream()};
  DeserializationError err = deserializeJson(doc, rd, DeserializationOption::Filter(filter));
  http.end();
  if (err) {
    DIAG("airlabs json %s at %u %c heap %u", err.c_str(), (unsigned)rd.bytes, rd.why, (unsigned)ESP.getFreeHeap());
    return err == DeserializationError::IncompleteInput ? FR_CUT : FR_HTTP;
  }
  if (!doc["error"].isNull()) {
    const char *msg = doc["error"]["message"] | (const char *)nullptr;
    const char *ec = doc["error"]["code"] | "";
    DIAG("airlabs %s", msg ? msg : ec);
    String e = String(msg ? msg : "") + ec;
    e.toLowerCase();
    return e.indexOf("limit") >= 0 ? FR_QUOTA : e.indexOf("key") >= 0 ? FR_NOKEY : FR_HTTP;
  }
  bool tzDone = false;
  for (JsonObject o : doc["response"].as<JsonArray>()) {
    total++;
    // 时区: 每条航班同时给了当地时间和 UTC 时间, 一减就是(夏令时也自动对)
    if (!tzDone) {
      uint32_t loc = parseYmdHm(o[me + "_time"] | (const char *)nullptr);
      uint32_t utc = parseYmdHm(o[me + "_time_utc"] | (const char *)nullptr);
      if (loc && utc) {
        tzDone = true;
        int m = (int)((int32_t)(loc - utc) / 60);
        if (m != tzMin && m >= -720 && m <= 840) {
          applyTz(m);
          prefs.putShort("tz", (int16_t)m);
          needCls = true;
        }
      }
    }
    const char *cs = o["cs_flight_iata"] | "";
    if (cs[0]) continue;  // 代码共享的重复行: 只留实际承运的那条
    Flight f;
    memset(&f, 0, sizeof(f));
    f.sched = parseYmdHm(o[me + "_time_utc"] | (const char *)nullptr);
    uint32_t est = parseYmdHm(o[me + "_estimated_utc"] | (const char *)nullptr);
    f.est = est != f.sched ? est : 0;
    strlcpy(f.fn, o["flight_iata"] | "", sizeof(f.fn));
    strlcpy(f.iata, o[other + "_iata"] | "", sizeof(f.iata));
    if (!f.sched || !f.fn[0] || !f.iata[0]) continue;
    strlcpy(f.term, o[me + "_terminal"] | "", sizeof(f.term));
    int late = o[me + "_delayed"] | 0;
    String raw = o["status"] | "";
    raw.toLowerCase();
    if (raw == "cancelled") f.st = 'C';
    else if (raw == "landed") f.st = kind ? 'A' : 'D';
    else if (raw == "active") f.st = kind == 0 ? 'D' : late >= 15 ? 'L' : 'S';  // 已经在天上
    else f.st = late >= 15 ? 'L' : 'S';
    uint32_t t = f.est ? f.est : f.sched;
    bool keep = t + 600 >= now;
    if (f.st == 'L') keep = f.sched + 4 * 3600 >= now;
    if (f.st == 'C') keep = f.sched + 3600 >= now;
    if (!keep) continue;
    clean(f.fn);
    clean(f.term);
    stageKeep(f);
  }
  return FR_OK;
}

static int fetchAirlabs(int kind) {
  uint32_t fetchT0 = millis();
  uint32_t now = nowEpoch();
  staging.n = 0;
  staging.dataTime = now;
  int total = 0;
  const char *parts[] = {"scheduled", "active"};
  for (int i = 0; i < (kind == 0 ? 1 : 2); i++) {
    int t0 = total, n0 = staging.n;
    int r = airlabsPart(kind, parts[i], now, total);
    if (r == FR_CUT) {
      // 下到一半断了: 马上再要一次(多扣 1 次额度), 比等 20 分钟强
      total = t0;
      staging.n = n0;
      delay(1500);
      r = airlabsPart(kind, parts[i], now, total);
    }
    if (r != FR_OK) return r == FR_CUT ? FR_HTTP : r;
  }
  // 离现在远的航班不标代码共享, 同一班飞机会以好几家的航班号各出现一次(挂名的一般是四位数):
  // 同一时刻、同一对端机场里只要有三位以内的号, 就把四位数的去掉
  int w = 0;
  for (int i = 0; i < staging.n; i++) {
    const Flight &a = staging.f[i];
    bool drop = false;
    if (flightNo(a.fn) >= 1000)
      for (int j = 0; j < staging.n && !drop; j++)
        drop = j != i && staging.f[j].sched == a.sched && !strcmp(staging.f[j].iata, a.iata) &&
               flightNo(staging.f[j].fn) < 1000;
    if (!drop) staging.f[w++] = a;
  }
  staging.n = w;
  if (staging.n == 0) {
    DIAG("airlabs empty of %d", total);
    return FR_EMPTY;
  }
  DIAG("airlabs ok %d of %d in %ums heap %u", staging.n, total, (unsigned)(millis() - fetchT0), (unsigned)ESP.getFreeHeap());
  commit(kind, true);
  return FR_OK;
}

// ---- aviationstack ----
// 免费档每月 100 次, 一次最多 100 行、不能排序: 给的是这个机场当天的一部分航班(多是几个小时之后的)。
// 一轮两次请求(出发、到达各一), 16 小时一轮 ≈ 90 次/月。
// 时间是机场当地时间却标着 +00:00, 按 tzMin 换成 UTC; 时区名记下来, 手机设置页据此算偏移(含夏令时)。
#define AVSTACK_EVERY_MS (16UL * 3600 * 1000)
#define AVSTACK_RETRY_MS (60UL * 60 * 1000)

// "2026-12-06T18:00:00+00:00"(实为当地时间) -> UTC epoch
static uint32_t parseLocalIso(const char *s) {
  int y, mo, d, h, mi;
  if (!s || sscanf(s, "%d-%d-%dT%d:%d", &y, &mo, &d, &h, &mi) != 5) return 0;
  return epochOf(y, mo, d, h, mi) - tzMin * 60;
}

static int fetchAvstack(int kind) {
  uint32_t fetchT0 = millis();
  uint32_t now = nowEpoch();
  const char *me = kind == 0 ? "departure" : "arrival", *other = kind == 0 ? "arrival" : "departure";
  WiFiClient cli;
  HTTPClient http;
  http.useHTTP10(true);
  http.setUserAgent("flightboard-esp32/1.0");
  http.setTimeout(20000);
  String url = String(AVSTACK_URL) + "?access_key=" + avKey + "&" + (kind == 0 ? "dep" : "arr") + "_iata=" + airport +
               "&limit=100";
  if (!http.begin(cli, url)) {
    DIAG("begin");
    return FR_NET;
  }
  int code = http.GET();
  if (code < 0) {
    DIAG("avs http %d", code);
    http.end();
    return FR_NET;
  }
  if (code != 200) {
    // 密钥不对、额度用完时是 4xx, 原因在正文里: {"error":{"code":"usage_limit_reached",...}}
    String body = http.getString();
    http.end();
    body.toLowerCase();
    DIAG("avs http %d %.40s", code, body.c_str());
    return body.indexOf("limit") >= 0 ? FR_QUOTA : body.indexOf("access_key") >= 0 ? FR_NOKEY : FR_HTTP;
  }
  JsonDocument filter;
  filter["error"] = true;
  JsonObject ff = filter["data"][0].to<JsonObject>();
  ff["flight_status"] = true;
  ff["flight"]["iata"] = true;
  ff["flight"]["codeshared"] = true;
  for (const char *k : {"timezone", "terminal", "scheduled", "estimated", "delay"}) ff[me][k] = true;
  ff[other]["iata"] = true;

  JsonDocument doc;
  SlowReader rd{http.getStream()};
  rd.patience = 40000;  // 实测出发那次整页 16 秒, 到达那次中途停了 15 秒以上
  DeserializationError err = deserializeJson(doc, rd, DeserializationOption::Filter(filter));
  http.end();
  if (err) {
    // 下到一半断了也按"出错"算: 另一边成功时, 一小时后单独补这一边(不马上重试, 额度太少)
    DIAG("avs json %s at %u %c heap %u", err.c_str(), (unsigned)rd.bytes, rd.why, (unsigned)ESP.getFreeHeap());
    return FR_HTTP;
  }
  if (!doc["error"].isNull()) {
    String e = String(doc["error"]["code"] | "") + (doc["error"]["message"] | "");
    e.toLowerCase();
    DIAG("avs %.60s", e.c_str());
    return e.indexOf("limit") >= 0 ? FR_QUOTA : e.indexOf("access_key") >= 0 ? FR_NOKEY : FR_HTTP;
  }
  staging.n = 0;
  staging.dataTime = now;
  int total = 0;
  for (JsonObject o : doc["data"].as<JsonArray>()) {
    total++;
    JsonObject a = o[me];
    const char *tzn = a["timezone"] | "";
    if (tzn[0] && tzName != tzn && strlen(tzn) < 40) {
      tzName = tzn;
      prefs.putString("tzn", tzName);
    }
    if (!o["flight"]["codeshared"].isNull()) continue;  // 挂名的航班号, 实际承运的那条另有一行
    Flight f;
    memset(&f, 0, sizeof(f));
    f.sched = parseLocalIso(a["scheduled"] | (const char *)nullptr);
    uint32_t est = parseLocalIso(a["estimated"] | (const char *)nullptr);
    int late = a["delay"] | 0;
    if (late && est <= f.sched) est = f.sched + late * 60;  // 只给了延误分钟数
    f.est = est != f.sched ? est : 0;
    strlcpy(f.fn, o["flight"]["iata"] | "", sizeof(f.fn));
    strlcpy(f.iata, o[other]["iata"] | "", sizeof(f.iata));
    if (!f.sched || !f.fn[0] || !f.iata[0]) continue;
    strlcpy(f.term, a["terminal"] | "", sizeof(f.term));
    String raw = o["flight_status"] | "";
    raw.toLowerCase();
    if (raw == "cancelled" || raw == "diverted") f.st = 'C';
    else if (raw == "landed") f.st = kind ? 'A' : 'D';
    else if (raw == "active") f.st = kind == 0 ? 'D' : late >= 15 ? 'L' : 'S';
    else f.st = late >= 15 ? 'L' : 'S';
    uint32_t t = f.est ? f.est : f.sched;
    bool keep = t + 600 >= now;
    if (f.st == 'L') keep = f.sched + 4 * 3600 >= now;
    if (f.st == 'C') keep = f.sched + 3600 >= now;
    if (!keep) continue;
    clean(f.fn);
    clean(f.term);
    stageKeep(f);
  }
  if (staging.n == 0) {
    DIAG("avs empty of %d", total);
    return FR_EMPTY;
  }
  DIAG("avs ok %d of %d in %ums heap %u", staging.n, total, (unsigned)(millis() - fetchT0), (unsigned)ESP.getFreeHeap());
  commit(kind, true);
  return FR_OK;
}

// ---- 飞常准 VariFlight(MCP 的"机场实时大屏") ----
// 国内服务, 国内直连很快。给的是当前前后两三个小时的 100 个航班, 已去掉代码共享,
// 有登机/延误/预计/实际时间; 时间是机场当地时间, 时区另用"机场信息"查一次(一周一次, 管夏令时)。
// 走 MCP 协议: 先 initialize 拿会话号(响应头 Mcp-Session-Id), 再 tools/call; 结果是 SSE, JSON 在 "data:" 后面。
#define VF_EVERY_MS (30UL * 60 * 1000)
#define VF_RETRY_MS (10UL * 60 * 1000)

static int vfCode = 0;  // 最近一次 HTTP 状态码(负数是连接那一步的错), 带进诊断
static char vfConn[24] = "";  // 连接那一步怎么走的, 带进诊断

// 域名查不到或连不上时, 换飞常准网关的两个已知地址直接连(TLS 里照样带域名)
struct VfClient : WiFiClientSecure {
  int connect(const char *host, uint16_t port, int32_t timeout) override {
    _timeout = timeout;
    IPAddress ip;
    bool dns = WiFi.hostByName(host, ip);
    if (dns && WiFiClientSecure::connect(ip, port, host, nullptr, nullptr, nullptr)) {
      snprintf(vfConn, sizeof(vfConn), "dns");
      return 1;
    }
    for (const char *a : {"183.162.196.148", "103.14.135.195"}) {
      IPAddress x;
      x.fromString(a);
      if (dns && x == ip) continue;
      if (WiFiClientSecure::connect(x, port, host, nullptr, nullptr, nullptr)) {
        snprintf(vfConn, sizeof(vfConn), "%s %s", dns ? "ip" : "nodns", a);
        return 1;
      }
    }
    snprintf(vfConn, sizeof(vfConn), "%s fail %d", dns ? "dns" : "nodns", lastError(nullptr, 0));
    return 0;
  }
};

// 发一个 MCP 请求。sid 空 = initialize(顺带把会话号写进 sid)。成功时 http 停在响应体开头, 由调用方读。
static int vfPost(HTTPClient &http, VfClient &cli, String &sid, const String &body) {
  http.useHTTP10(true);  // 不要分块传输, 流里直接是正文
  http.setUserAgent("flightboard-esp32/1.0");
  http.setTimeout(20000);
  if (!http.begin(cli, VF_MCP_URL)) return vfCode = -100, FR_NET;
  http.addHeader("Authorization", "Bearer " + vfKey);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Accept", "application/json, text/event-stream");
  if (sid.length()) http.addHeader("Mcp-Session-Id", sid);
  const char *hk[] = {"Mcp-Session-Id"};
  http.collectHeaders(hk, 1);
  int code = vfCode = http.POST(body);
  if (code < 0) return FR_NET;
  if (code == 401 || code == 403) return FR_NOKEY;
  if (code == 429) return FR_QUOTA;
  if (code != 200) return FR_HTTP;
  if (!sid.length()) sid = http.header("Mcp-Session-Id");
  return FR_OK;
}

// SSE: 跳过 "id:..."、"event:..." 几行, 停在 "data:" 后面
static bool skipToData(SlowReader &rd) {
  const char *pat = "data:";
  int m = 0;
  for (int i = 0; i < 4096; i++) {
    int c = rd.read();
    if (c < 0) return false;
    m = c == pat[m] ? m + 1 : (c == 'd' ? 1 : 0);
    if (m == 5) return true;
  }
  return false;
}

// 调一个工具, 结果按 filter 解析进 doc。返回 FR_*
static int vfCall(int kind, const char *tool, const String &args, JsonDocument &filter, JsonDocument &doc) {
  VfClient cli;
  cli.setInsecure();
  String sid;
  {
    HTTPClient http;
    int r = vfPost(http, cli, sid, F("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":"
                                     "\"2025-06-18\",\"capabilities\":{},\"clientInfo\":{\"name\":\"flightboard\",\"version\":\"1\"}}}"));
    http.end();
    if (r != FR_OK || !sid.length()) {
      DIAG("vf init %d http %d conn %s heap %u", r, vfCode, vfConn, (unsigned)ESP.getFreeHeap());
      return r != FR_OK ? r : FR_HTTP;
    }
  }
  HTTPClient http;
  int r = vfPost(http, cli, sid, String("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"") + tool +
                                     "\",\"arguments\":" + args + "}}");
  if (r != FR_OK) {
    DIAG("vf %s %d http %d", tool, r, vfCode);
    http.end();
    return r;
  }
  SlowReader rd{http.getStream()};
  // 实测回的总是 SSE; 万一是纯 JSON, skipToData 找不到 "data:" 就当出错
  filter["error"] = true;
  filter["result"]["isError"] = true;
  DeserializationError err = skipToData(rd) ? deserializeJson(doc, rd, DeserializationOption::Filter(filter))
                                            : DeserializationError::InvalidInput;
  http.end();
  if (err) {
    DIAG("vf json %s at %u %c heap %u", err.c_str(), (unsigned)rd.bytes, rd.why, (unsigned)ESP.getFreeHeap());
    return FR_HTTP;
  }
  if (!doc["error"].isNull() || (doc["result"]["isError"] | false)) {
    String e = doc["error"]["message"] | "isError";
    DIAG("vf %s err %.50s", tool, e.c_str());
    e.toLowerCase();
    return e.indexOf("limit") >= 0 || e.indexOf("quota") >= 0 ? FR_QUOTA : FR_HTTP;
  }
  return FR_OK;
}

// 机场时区: 换了机场或一周没查过就查一次(不成功就沿用旧的)
static void vfEnsureTz(int kind) {
  uint32_t now = nowEpoch();
  if (prefs.getString("vftzapt", "") == airport && now - prefs.getULong("vftzt", 0) < 7UL * 86400) return;
  JsonDocument filter, doc;
  filter["result"]["structuredContent"]["item"]["baseInfo"]["offsetTime"] = true;
  if (vfCall(kind, "getAirportInfoByCode", String("{\"code\":\"") + airport + "\"}", filter, doc) != FR_OK) return;
  JsonVariant off = doc["result"]["structuredContent"]["item"]["baseInfo"]["offsetTime"];
  if (off.isNull()) return;
  int m = off.as<int>() / 60;
  if (m >= -720 && m <= 840) {
    if (m != tzMin) {
      applyTz(m);
      prefs.putShort("tz", (int16_t)m);
      needCls = true;
    }
    prefs.putString("vftzapt", airport);
    prefs.putULong("vftzt", now);
  }
}

// "2026-12-06" + "15:20"(当地) -> UTC epoch
static uint32_t vfTime(const char *day, const char *hm) {
  int y, mo, d, h, mi;
  if (!day || !hm || sscanf(day, "%d-%d-%d", &y, &mo, &d) != 3 || sscanf(hm, "%d:%d", &h, &mi) != 2) return 0;
  return epochOf(y, mo, d, h, mi) - tzMin * 60;
}

static int fetchVariflight(int kind) {
  uint32_t fetchT0 = millis();
  uint32_t now = nowEpoch();
  vfEnsureTz(kind);
  const char *me = kind == 0 ? "dep" : "arr", *other = kind == 0 ? "arrivalCode" : "departureCode";
  String k = me;
  JsonDocument filter, doc;
  JsonObject ff = filter["result"]["structuredContent"]["items"][0].to<JsonObject>();
  for (const char *x : {"flightNumber", "flightStatus", "depDate"}) ff[x] = true;
  ff[other] = true;
  for (const char *x : {"Date", "PlanHour", "EstHour", "ActHour", "Terminal"}) ff[k + x] = true;
  int r = vfCall(kind, "getAirportFlightBoard", String("{\"local\":\"") + airport + "\",\"out\":\"" + (kind ? "1" : "0") + "\"}",
                 filter, doc);
  if (r != FR_OK) return r;
  staging.n = 0;
  staging.dataTime = now;
  int total = 0;
  for (JsonObject o : doc["result"]["structuredContent"]["items"].as<JsonArray>()) {
    total++;
    const char *day = o[k + "Date"] | (const char *)nullptr;
    if (!day || !*day) day = o["depDate"] | (const char *)nullptr;
    Flight f;
    memset(&f, 0, sizeof(f));
    f.sched = vfTime(day, o[k + "PlanHour"] | (const char *)nullptr);
    const char *act = o[k + "ActHour"] | "";
    uint32_t est = vfTime(day, act[0] ? act : (o[k + "EstHour"] | (const char *)nullptr));
    if (est && est + 12 * 3600 < f.sched) est += 86400;  // 过了午夜
    else if (est > f.sched + 12 * 3600) est -= 86400;
    f.est = est && est != f.sched ? est : 0;
    strlcpy(f.fn, o["flightNumber"] | "", sizeof(f.fn));
    strlcpy(f.iata, o[other] | "", sizeof(f.iata));
    if (!f.sched || !f.fn[0] || !f.iata[0]) continue;
    const char *term = o[k + "Terminal"] | "";
    if (term[0] == 'T' && isdigit((unsigned char)term[1])) term++;  // "T2" -> "2": 屏幕自己会加 T
    if (strlen(term) <= 2) strlcpy(f.term, term, sizeof(f.term));  // 曼谷的 "MAIN" 之类放不下, 不显示
    String raw = o["flightStatus"] | "";
    bool late = f.est && f.est >= f.sched + 15 * 60;
    if (raw == "取消" || raw == "提前取消" || raw == "备降" || raw == "返航") f.st = 'C';
    else if (raw == "正在登机" || raw == "催促登机" || raw == "登机结束") f.st = 'B';
    else if (raw == "延误" || raw == "延误预警") f.st = 'L';
    else if (raw == "到达") f.st = kind ? 'A' : 'D';
    else if (raw == "起飞" && kind == 0) f.st = 'D';
    else f.st = late ? 'L' : 'S';  // 计划 / 到达页上已起飞(还在天上)
    uint32_t t = f.est ? f.est : f.sched;
    bool keep = t + 600 >= now;
    if (f.st == 'L') keep = f.sched + 4 * 3600 >= now;
    if (f.st == 'C') keep = f.sched + 3600 >= now;
    if (!keep) continue;
    clean(f.fn);
    clean(f.term);
    stageKeep(f);
  }
  if (staging.n == 0) {
    DIAG("vf empty of %d", total);
    return FR_EMPTY;
  }
  DIAG("vf ok %d of %d in %ums heap %u", staging.n, total, (unsigned)(millis() - fetchT0), (unsigned)ESP.getFreeHeap());
  commit(kind, true);
  return FR_OK;
}

static void wifiStart() {
  if (!wifiSsid.length()) return;
  WiFi.mode(apOn ? WIFI_AP_STA : WIFI_STA);  // 设置热点开着时不能关掉它
  WiFi.setAutoReconnect(!apOn);
  WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  // Super Mini 的陶瓷天线匹配很差, 满功率反而连不上, 降功率是通用解法
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  ntpStarted = false;
  WiFi.setSleep(false);  // 省电模式下有的路由器会丢发给它的包
  nextFetchMs = millis() + 20000;  // 连上后稍等: 电脑在线的话它几秒内就会来对时, 由它取数, 不白扣额度
}

// 路由器自带的 DNS 时灵时不灵(电脑那边也遇到过解析失败), 域名查不到就整轮取数失败。
// 所以优先用公共 DNS(阿里 / 腾讯), 路由器的退到最后; lwIP 一个服务器超时会自动换下一个。
// DHCP 续租会把它改回去, 所以每次取数前都重新设一遍。
static void ensureDns() {
  IPAddress router = WiFi.gatewayIP();
  ip_addr_t a;
  IP_ADDR4(&a, 223, 5, 5, 5);
  dns_setserver(0, &a);
  IP_ADDR4(&a, 119, 29, 29, 29);
  dns_setserver(1, &a);
#if DNS_MAX_SERVERS > 2
  if (router) {
    IP_ADDR4(&a, router[0], router[1], router[2], router[3]);
    dns_setserver(2, &a);
  }
#endif
}

// 实测: 板子断电/刷机后第一次连上 WiFi, 能连到路由器却出不了外网(DNS 和 TCP 都不通),
// 断开重连一次就好(软重启也好)。所以出不了外网时就重连一次, 不扣额度。
static void wifiKick() {
  WiFi.disconnect();
  delay(200);
  WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
}

static void wifiTask() {
  static uint32_t upSince = 0;  // 这次连上 WiFi 的时间
  if (!wifiSsid.length() || WiFi.status() != WL_CONNECTED) {
    upSince = 0;
    return;
  }
  if (!upSince) upSince = millis() ? millis() : 1;
  static bool dnsSet = false;
  if (!dnsSet) {
    ensureDns();  // 连上后先设好, NTP 也要查域名
    dnsSet = true;
  }
  if (!ntpStarted) {
    configTzTime(tzStr, "ntp.aliyun.com", "pool.ntp.org");
    ntpStarted = true;
  }
  // 电脑在线、而且它最近真推过数据: 取数归它管。电脑插着但自己断网取不到时, 板子照样自己取
  // 插着电脑就走 USB: 电脑在线时一律不自己取, 哪怕它还没推来数据(刚连上、刚换机场, 它正在取)。
  // 只有电脑连着却 150 分钟都没推来新数据(它自己断网了), 板子才接手。
  if (lastUsbMs && millis() - lastUsbMs < USB_FRESH_MS) {
    uint32_t since = lastUsbDataMs && lastUsbDataMs - usbSinceMs < 0x80000000UL ? lastUsbDataMs : usbSinceMs;
    if (millis() - since < USB_DATA_FRESH_MS) return;
  }
  if ((int32_t)(millis() - nextFetchMs) < 0) return;
  if (!nowEpoch()) {
    // 还没对上时, 分不出哪些航班已经走了; 等 NTP, 不扣额度。连上一分钟还没对上, 就是出不了外网: 重连
    if (millis() - upSince > 60000) {
      upSince = 0;
      ensureDns();
      wifiKick();
    }
    return;
  }
  ensureDns();
  bool partial = false;
  int r;
  if (!curKey().length()) {
    r = FR_NOKEY;  // 没密钥: 不取, 等手机设置页或电脑把密钥给过来
  } else {
    int (*fetch)(int) = srcSel == 2 ? fetchVariflight : srcSel == 1 ? fetchAvstack : fetchAirlabs;
    // 上一轮只成功了一边: 这次只补失败的那边, 不白扣另一边的额度
    bool doD = !retryOnly[0] && !retryOnly[1] ? true : retryOnly[0];
    bool doA = !retryOnly[0] && !retryOnly[1] ? true : retryOnly[1];
    int r0 = doD ? fetch(0) : FR_OK;
    r = r0;
    int r1 = FR_OK;
    if (doA && r0 != FR_NET && r0 != FR_QUOTA && r0 != FR_NOKEY) {
      r1 = fetch(1);
      if (r1 == FR_OK) r = FR_OK;  // 有一边成功就算成功(深夜常有一边没航班)
    }
    retryOnly[0] = retryOnly[1] = false;
    // 一边成功、另一边是半路出错(不是没航班): 20 分钟后单独补那一边
    bool bad0 = doD && (r0 == FR_HTTP || r0 == FR_NET), bad1 = doA && (r1 == FR_HTTP || r1 == FR_NET);
    if (r == FR_OK && (bad0 || bad1)) {
      retryOnly[0] = bad0;
      retryOnly[1] = bad1;
      partial = true;
    }
  }
  netFails = r == FR_NET ? netFails + 1 : 0;
  // aviationstack 每月只有 100 次: 连着出错时 1、2、4、8、16 小时退避, 网络不好也不会几天就把额度耗光
  static uint8_t avFails = 0;
  // (一边成功、另一边出错的 partial 也算: 不然只补那一边时会每小时一次一直补下去)
  bool avBad = partial || (r != FR_OK && r != FR_EMPTY && r != FR_NET && r != FR_NOKEY);
  avFails = srcSel == 1 && avBad ? min(avFails + 1, 5) : 0;
  uint32_t avRetry = min(AVSTACK_RETRY_MS << (avFails ? avFails - 1 : 0), AVSTACK_EVERY_MS);
  if (netFails && netFails % 2 == 0) wifiKick();  // 连着两次(约 1 分钟)出不了外网
  uint32_t wait = partial ? (srcSel == 1 ? avRetry : srcSel == 2 ? VF_RETRY_MS : 20UL * 60 * 1000)
                  : r == FR_NOKEY ? (curKey().length() ? FETCH_RETRY_MS : 30000UL)
                  : r == FR_OK || r == FR_EMPTY ? (srcSel == 2 ? VF_EVERY_MS : srcSel == 1 ? AVSTACK_EVERY_MS : AIRLABS_EVERY_MS)
                  : r == FR_NET ? (netFails < 10 ? 30000UL : 180000UL)  // 没到服务器, 不扣额度
                  : r == FR_QUOTA ? 60UL * 60 * 1000
                  : srcSel == 1 ? avRetry : srcSel == 2 ? VF_RETRY_MS : FETCH_RETRY_MS;
  nextFetchMs = millis() + wait;
  if (r != fetchState) dirty = true;
  fetchState = r;
  waitState = r;
}

// ---------------- 触摸界面 ----------------
// 屏幕是电阻触摸, 工作在"返回坐标"模式(TPN(1)): 抬笔时上报 [TP:x,y], 热区由这里自己判断。
// 航班牌上点任意位置进设置菜单: 换机场 / 连 WiFi(屏幕键盘输密码) / 触摸校准。
enum UiMode { UI_BOARD, UI_MENU, UI_APT, UI_WIFI, UI_KEYB };
static UiMode ui = UI_BOARD;
static uint32_t uiTouchMs = 0;
static bool waitingShown = false;
static bool wifiNeedRestart = false;
#define UI_IDLE_MS 90000UL

enum {
  Z_BACK = 300, Z_APT, Z_WIFI, Z_CAL, Z_PREV, Z_NEXT, Z_RESCAN,
  Z_SHIFT, Z_DEL, Z_LAYER, Z_SPACE, Z_OK,
  Z_ITEM = 400,
};
struct Zone { int16_t x1, y1, x2, y2, id; };
static Zone zones[56];
static int nZones = 0;

static void zone(int x1, int y1, int x2, int y2, int id) {
  if (nZones < (int)(sizeof(zones) / sizeof(zones[0])))
    zones[nZones++] = {(int16_t)x1, (int16_t)y1, (int16_t)x2, (int16_t)y2, (int16_t)id};
}

static const Zone *zoneAt(int x, int y) {
  for (int i = 0; i < nZones; i++)
    if (x >= zones[i].x1 && x <= zones[i].x2 && y >= zones[i].y1 && y <= zones[i].y2) return &zones[i];
  return nullptr;
}

// 屏幕命令里 ' ; , 是语法字符, 不能放进字符串, 这三个用画线的办法画出来 (8x16 的格子)
static String glyph(int x, int y, char c, int color) {
  if (c == '\'') return cmd("BOXF(%d,%d,%d,%d,%d);", x + 3, y + 2, x + 4, y + 6, color);
  if (c == ',')
    return cmd("BOXF(%d,%d,%d,%d,%d);PL(%d,%d,%d,%d,%d);", x + 3, y + 11, x + 4, y + 12, color,
               x + 4, y + 13, x + 2, y + 15, color);
  return cmd("BOXF(%d,%d,%d,%d,%d);BOXF(%d,%d,%d,%d,%d);", x + 3, y + 5, x + 4, y + 6, color,
             x + 3, y + 11, x + 4, y + 12, color) +
         cmd("PL(%d,%d,%d,%d,%d);", x + 4, y + 13, x + 2, y + 15, color);
}

// 任意 ASCII 文字 (16 点阵): 普通字符成段用 DS16, 语法字符逐个画
static String asciiCmd(int x, int y, const char *t, int color) {
  String s, run;
  int runX = x;
  for (; *t; t++, x += 8) {
    char c = *t;
    if (c == '\'' || c == ';' || c == ',') {
      if (run.length()) s += txt(16, runX, y, run.c_str(), color);
      run = "";
      s += glyph(x, y, c, color);
      runX = x + 8;
    } else {
      run += (c < 0x20 || c > 0x7E) ? '?' : c;
    }
  }
  if (run.length()) s += txt(16, runX, y, run.c_str(), color);
  return s;
}

// WiFi 名称可能有中文(UTF-8), 屏幕字库是 GBK, 显示时非 ASCII 的换成 ?
static String dispName(const String &v, int maxLen) {
  String o;
  for (size_t i = 0; i < v.length() && (int)o.length() < maxLen; i++) {
    uint8_t c = (uint8_t)v[i];
    if (c >= 0x80) {
      if ((c & 0xC0) != 0x80) o += '?';  // 一个多字节字符只出一个 ?
    } else {
      o += (c < 0x20 || c == 0x7F) ? '?' : (char)c;
    }
  }
  return o;
}

static String btn(int x1, int y1, int x2, int y2, int bg, int fg, const char *label, int size, int id) {
  zone(x1, y1, x2, y2, id);
  String s = cmd("CBOF(%d,%d,%d,%d,4,%d);SBC(%d);", x1, y1, x2, y2, bg, bg);
  s += txt(size, x1 + (x2 - x1 + 1 - textW(size, label)) / 2, y1 + (y2 - y1 + 1 - size) / 2, label, fg);
  return s;
}

// 清屏 + 顶栏(标题, 右上角"返回")。CLS 会关掉触摸, 所以紧跟着重新打开。
static void uiFrame(const char *title, bool ascii = false) {
  nZones = 0;
  scrTh = false;  // 设置菜单永远是中文
  sendPalette();
  shownClk[0] = 0;
  String s = "CLS(0);TPN(1);";
  s += cmd("BOXF(0,0,319,%d,%d);BOXF(0,%d,319,%d,%d);SBC(%d);", HDR_H - 1, C_HDR, HDR_H, HDR_H + 1,
           C_AMBER, C_HDR);
  s += ascii ? asciiCmd(10, 8, title, C_WHITE) : txt(16, 10, 8, title, C_WHITE);
  s += btn(262, 4, 315, 27, C_SLATE, C_WHITE, S_BACK, 12, Z_BACK);
  s += cmd("SBC(%d);", C_BG);
  scr(s, 1000);
  needCls = true;
  shownKind = -1;
}

static void uiClose() {
  ui = UI_BOARD;
  if (wifiNeedRestart) {
    wifiNeedRestart = false;
    wifiStart();
  }
  needCls = true;
  dirty = true;
  waitingShown = false;
  tpPending = false;
}

static void setAirport(const char *code) {
  // 换机场: 旧机场的航班作废, WiFi 立刻重新取
  if (strlen(code) != 3 || strcmp(code, airport) == 0) return;
  strlcpy(airport, code, sizeof(airport));
  prefs.putString("apt", airport);
  aptName[0] = 0;  // 旧机场的名字作废, 等电脑端再给
  prefs.remove("aname");
  boards[0].n = boards[1].n = 0;
  stagingKind = -1;
  nextFetchMs = millis();
  retryOnly[0] = retryOnly[1] = false;
  fetchState = -1;
  waitState = -1;
  netFails = 0;
  dirty = true;
}

// ---- 菜单 ----
static String menuCard(int y, const char *title, const String &sub, bool subAscii, int id) {
  zone(8, y, 311, y + 51, id);
  String s = cmd("CBOF(8,%d,311,%d,6,%d);BOXF(8,%d,11,%d,%d);SBC(%d);", y, y + 51, C_ROW_B, y + 6,
                 y + 45, C_AMBER, C_ROW_B);
  s += txt(16, 22, y + 8, title, C_WHITE);
  s += subAscii ? txt(12, 22, y + 31, sub.c_str(), C_SOFT) : txt(12, 22, y + 31, sub.c_str(), C_SOFT);
  s += txt(16, 292, y + 18, ">", C_AMBER);
  return s;
}

static void uiMenu() {
  ui = UI_MENU;
  uiFrame(S_SETTINGS);
  String apt;
  const char *city = fbCityGbk(airport);
  if (city) { apt += city; apt += ' '; }
  apt += airport;
  String wf;
  if (!wifiSsid.length()) {
    wf = S_NOTCONN;
  } else {
    wf = dispName(wifiSsid, 24);
    wf.replace('\'', ' ');
    wf.replace(';', ' ');
    wf.replace(',', ' ');
    wf += "  ";
    wf += WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String(S_NOTCONN);
  }
  scr(menuCard(40, S_M_APT, apt, false, Z_APT) + menuCard(98, S_M_WIFI, wf, false, Z_WIFI));
  String s = menuCard(156, S_M_CAL, String(S_M_CAL_SUB), false, Z_CAL);
  s += cmd("SBC(%d);", C_BG);
  s += txt(12, (320 - textW(12, S_IDLE_HINT)) / 2, 220, S_IDLE_HINT, C_DIM);
  scr(s);
}

// ---- 机场 ----
// 三层: 洲(加"常用"和"输入三字码") -> 国家 -> 机场。全球机场表在 fb_gbk.h(FB_REGION / FB_COUNTRY / FB_APT_ORDER)。
static const char APTS[][4] = {
    "CAN", "PEK", "PKX", "SHA", "PVG", "SZX", "CTU", "TFU", "CKG", "KMG", "XIY", "HGH", "NKG", "WUH", "CSX", "XMN",
    "TAO", "HAK", "SYX", "URC", "TSN", "CGO", "DLC", "SHE", "HRB", "TNA", "FOC", "NNG", "KWE", "LHW", "HKG", "TPE",
};
#define APT_N ((int)(sizeof(APTS) / sizeof(APTS[0])))
#define APT_PER 16
#define CTRY_PER 10
enum { AL_REGION, AL_COUNTRY, AL_AIRPORT };
static int aptLevel = AL_REGION, aptRegion = 0, aptCountry = -1, aptPage = 0;  // aptCountry -1: 常用

static String pager(int page, int pages, bool rescan) {
  String s = btn(4, 215, 83, 238, C_SLATE, C_WHITE, S_PREV, 12, Z_PREV);
  s += btn(236, 215, 315, 238, C_SLATE, C_WHITE, S_NEXT, 12, Z_NEXT);
  if (rescan) {
    s += btn(120, 215, 199, 238, C_SLATE, C_WHITE, S_RESCAN, 12, Z_RESCAN);
  } else {
    char b[12];
    snprintf(b, sizeof(b), "%d/%d", page + 1, pages);
    s += cmd("SBC(%d);", C_BG);
    s += txt(16, (320 - textW(16, b)) / 2, 219, b, C_SOFT);
  }
  return s;
}

static int ctryOf(int region, int k) {  // 这个洲的第 k 个国家在 FB_COUNTRY 里的序号
  for (int i = 0; i < FB_COUNTRY_N; i++)
    if (FB_COUNTRY[i].region == region && k-- == 0) return i;
  return -1;
}

static int ctryCount(int region) {
  int n = 0;
  for (int i = 0; i < FB_COUNTRY_N; i++) n += FB_COUNTRY[i].region == region;
  return n;
}

static int aptCount() { return aptCountry < 0 ? APT_N : FB_COUNTRY[aptCountry].n; }
static const char *aptAt(int i) { return aptCountry < 0 ? APTS[i] : FB_APT_ORDER[FB_COUNTRY[aptCountry].first + i]; }

static int aptPages() {
  if (aptLevel == AL_COUNTRY) return max(1, (ctryCount(aptRegion) + CTRY_PER - 1) / CTRY_PER);
  return max(1, (aptCount() + APT_PER - 1) / APT_PER);
}

// 选机场第一层: 常用 + 各大洲 + 输入三字码
static void uiRegions() {
  ui = UI_APT;
  aptLevel = AL_REGION;
  uiFrame(S_PICK_APT);
  String s;
  for (int i = 0; i < FB_REGION_N + 2; i++) {
    int x = 4 + (i % 3) * 105, y = 40 + (i / 3) * 58;
    const char *name = i == 0 ? S_APT_COMMON : i <= FB_REGION_N ? FB_REGION[i - 1] : S_APT_CODE;
    int bg = i == FB_REGION_N + 1 ? C_SLATE : C_ROW_B;
    zone(x, y, x + 100, y + 51, Z_ITEM + i);
    s += cmd("CBOF(%d,%d,%d,%d,5,%d);SBC(%d);", x, y, x + 100, y + 51, bg, bg);
    s += txt(16, x + (101 - textW(16, name)) / 2, y + 18, name, C_WHITE);
    if (s.length() > 700) {
      scr(s);
      s = "";
    }
  }
  scr(s);
}

static void uiCountries() {
  ui = UI_APT;
  aptLevel = AL_COUNTRY;
  uiFrame(FB_REGION[aptRegion]);
  String s;
  for (int i = 0; i < CTRY_PER; i++) {
    int c = ctryOf(aptRegion, aptPage * CTRY_PER + i);
    if (c < 0) break;
    int x = 4 + (i % 2) * 157, y = 38 + (i / 2) * 35;
    zone(x, y, x + 152, y + 31, Z_ITEM + i);
    s += cmd("CBOF(%d,%d,%d,%d,4,%d);SBC(%d);", x, y, x + 152, y + 31, C_ROW_B, C_ROW_B);
    const char *name = FB_COUNTRY[c].name;
    s += txt(16, x + 5, y + 8, name, C_WHITE);
    char n[8];
    snprintf(n, sizeof(n), "%u", FB_COUNTRY[c].n);
    if (textW(16, name) + 10 + textW(12, n) < 150) s += txt(12, x + 148 - textW(12, n), y + 11, n, C_DIM);
    if (s.length() > 700) {
      scr(s);
      s = "";
    }
  }
  s += pager(aptPage, aptPages(), false);
  scr(s);
}

// 没有中文名的机场显示英文名: 去掉屏幕命令的语法字符, 太长截掉
static void aptLabel(const char *code, char *out, size_t n) {
  const char *zh = fbCityGbk(code);
  if (zh) {
    strlcpy(out, zh, n);
    return;
  }
  const char *en = fbPlace(code, 1);
  size_t k = 0;
  for (; en && *en && k < 12 && k + 1 < n; en++) {
    char c = *en;
    out[k++] = (c == '\'' || c == ';' || c == ',' || c < 0x20 || c > 0x7E) ? ' ' : c;
  }
  while (k && out[k - 1] == ' ') k--;
  out[k] = 0;
}

static void uiAirports() {
  ui = UI_APT;
  aptLevel = AL_AIRPORT;
  uiFrame(aptCountry < 0 ? S_APT_COMMON : FB_COUNTRY[aptCountry].name);
  String s;
  for (int i = 0; i < APT_PER; i++) {
    int idx = aptPage * APT_PER + i;
    if (idx >= aptCount()) break;
    const char *code = aptAt(idx);
    int x = 4 + (i % 4) * 79, y = 38 + (i / 4) * 44;
    bool cur = strcmp(code, airport) == 0;
    int bg = cur ? C_AMBER : C_ROW_B;
    zone(x, y, x + 75, y + 39, Z_ITEM + i);
    s += cmd("CBOF(%d,%d,%d,%d,4,%d);SBC(%d);", x, y, x + 75, y + 39, bg, bg);
    char name[40];
    aptLabel(code, name, sizeof(name));
    if (name[0]) {
      int sz = textW(16, name) <= 72 ? 16 : 12;
      int lim = 74 / (sz / 2), k = 0;  // 按字节宽截, 不切开汉字
      while (name[k] && k + ((uint8_t)name[k] >= 0x80 ? 2 : 1) <= lim) k += (uint8_t)name[k] >= 0x80 ? 2 : 1;
      name[k] = 0;
      s += txt(sz, x + (76 - textW(sz, name)) / 2, y + (sz == 16 ? 4 : 6), name, cur ? C_INK : C_WHITE);
    }
    s += txt(12, x + (76 - 18) / 2, y + 24, code, cur ? C_INK : C_AMBER);
    if (s.length() > 700) {
      scr(s);
      s = "";
    }
  }
  s += pager(aptPage, aptPages(), false);
  scr(s);
}

// ---- WiFi 列表 ----
#define MAXNET 15
#define NET_PER 5
static String netSsid[MAXNET];
static int8_t netRssi[MAXNET];
static bool netOpen[MAXNET];
static int netN = 0, netPage = 0, netSel = -1;

static void uiWifiList() {
  ui = UI_WIFI;
  uiFrame(S_PICK_WIFI);
  String s;
  if (!netN) s += txt(16, (320 - textW(16, S_NONET)) / 2, 110, S_NONET, C_SOFT);
  for (int i = 0; i < NET_PER; i++) {
    int idx = netPage * NET_PER + i;
    if (idx >= netN) break;
    int y = 38 + i * 35;
    bool cur = WiFi.status() == WL_CONNECTED && netSsid[idx] == wifiSsid;
    int bg = cur ? C_SCAN : C_ROW_B;
    zone(4, y, 315, y + 31, Z_ITEM + idx);
    s += cmd("CBOF(4,%d,315,%d,4,%d);SBC(%d);", y, y + 31, bg, bg);
    s += asciiCmd(12, y + 8, dispName(netSsid[idx], 28).c_str(), C_WHITE);
    if (netOpen[idx]) s += txt(12, 252, y + 10, S_OPEN, C_SOFT);
    int bars = netRssi[idx] > -55 ? 4 : netRssi[idx] > -67 ? 3 : netRssi[idx] > -78 ? 2 : 1;
    for (int b = 0; b < 4; b++)
      s += cmd("BOXF(%d,%d,%d,%d,%d);", 286 + b * 6, y + 20 - b * 4, 289 + b * 6, y + 24,
               b < bars ? C_GREEN : C_SLATE);
    if (s.length() > 700) {
      scr(s);
      s = "";
    }
  }
  s += pager(netPage, 1, true);
  scr(s);
}

static void uiWifiScan() {
  ui = UI_WIFI;
  uiFrame(S_PICK_WIFI);
  scr(txt(16, (320 - textW(16, S_SCANNING)) / 2, 110, S_SCANNING, C_AMBER));
  WiFi.mode(WIFI_STA);
  int n = WiFi.scanNetworks();
  if (n < 0) {
    // 正在不停重连别的网络时扫不了, 先停下来再扫; 离开设置时会恢复重连
    WiFi.disconnect();
    wifiNeedRestart = true;
    delay(200);
    n = WiFi.scanNetworks();
  }
  netN = 0;
  for (int i = 0; i < n && netN < MAXNET; i++) {
    String ss = WiFi.SSID(i);
    if (!ss.length()) continue;
    bool dup = false;
    for (int j = 0; j < netN; j++) dup = dup || netSsid[j] == ss;
    if (dup) continue;
    netSsid[netN] = ss;
    netRssi[netN] = (int8_t)constrain(WiFi.RSSI(i), -127, 0);
    netOpen[netN] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    netN++;
  }
  WiFi.scanDelete();
  netPage = 0;
  tpPending = false;  // 搜索期间乱点的不算
  uiWifiList();
}

// ---- 键盘 ----
static String kbPass;
static int kbLayer = 0;  // 0 小写 1 大写 2 数字 3 符号
static bool kbApt = false;  // 键盘用来输机场三字码(只有大写字母, 最多 3 个)
static const char *const KB_R1[4] = {"qwertyuiop", "QWERTYUIOP", "1234567890", "[]{}#%^*+="};
static const char *const KB_R2[4] = {"asdfghjkl", "ASDFGHJKL", "-/:;()$&@", "_\\|~<>`&@"};
static const char *const KB_R3[4] = {"zxcvbnm", "ZXCVBNM", ".,?!'\"_", ".,?!'\"-"};
#define KB_Y0 68
#define KB_DY 43
#define KB_H 40

static String keyCmd(const Zone &z, bool hot) {
  int id = z.id;
  bool special = id >= 256;
  int bg = hot ? C_AMBER : id == Z_OK ? C_GREEN : (id == Z_SHIFT && kbLayer == 1) ? C_CYAN : special ? C_SLATE : C_ROW_B;
  int fg = (hot || id == Z_OK || (id == Z_SHIFT && kbLayer == 1)) ? C_INK : C_WHITE;
  int x1 = z.x1 + 1, x2 = z.x2 - 1, y1 = z.y1 + 1, y2 = z.y1 + KB_H;
  String s = cmd("CBOF(%d,%d,%d,%d,3,%d);SBC(%d);", x1, y1, x2, y2, bg, bg);
  int cx = (x1 + x2 + 1) / 2, ty = y1 + (KB_H - 16) / 2;
  if (!special) {
    char t[2] = {(char)id, 0};
    s += asciiCmd(cx - 4, ty, t, fg);
  } else if (id == Z_SPACE) {
    s += txt(12, cx - textW(12, S_SPACE) / 2, ty + 2, S_SPACE, C_SOFT);
  } else if (id == Z_OK) {
    const char *t = kbApt ? S_OK : S_CONNECT;
    s += txt(16, cx - textW(16, t) / 2, ty, t, fg);
  } else {
    const char *t = id == Z_DEL ? "<-" : id == Z_LAYER ? (kbLayer < 2 ? "123" : "abc")
                  : kbLayer < 2 ? "Aa" : kbLayer == 2 ? "#+=" : "123";
    s += txt(16, cx - textW(16, t) / 2, ty, t, fg);
  }
  return s;
}

static void kbField(const char *err = nullptr) {
  String s = cmd("BOXF(4,37,315,62,%d);BOX(4,37,315,62,%d);SBC(%d);", C_INK, C_LINE, C_INK);
  int n = kbPass.length();
  if (err) s += txt(12, 300 - textW(12, err), 44, err, C_RED);
  if (!n) {
    s += txt(12, 12, 44, kbApt ? S_CODE_HINT : S_PWD_HINT, C_DIM);
  } else {
    const char *t = kbPass.c_str() + (n > 36 ? n - 36 : 0);  // 太长只显示末尾
    s += asciiCmd(10, 42, t, C_WHITE);
  }
  int cx = 10 + (n > 36 ? 36 : n) * 8;
  s += cmd("BOXF(%d,57,%d,58,%d);", cx, cx + 6, C_AMBER);
  scr(s);
}

static void kbKeys() {
  nZones = 1;  // 保留"返回"
  for (int r = 0; r < 3; r++) {
    const char *row = (r == 0 ? KB_R1 : r == 1 ? KB_R2 : KB_R3)[kbLayer];
    int x0 = r == 0 ? 0 : r == 1 ? 16 : 48, y = KB_Y0 + r * KB_DY - 1;
    for (int i = 0; row[i]; i++) zone(x0 + i * 32, y, x0 + i * 32 + 31, y + KB_DY - 1, (uint8_t)row[i]);
  }
  int y3 = KB_Y0 + 2 * KB_DY - 1, y4 = KB_Y0 + 3 * KB_DY - 1;
  if (!kbApt) zone(0, y3, 47, y3 + KB_DY - 1, Z_SHIFT);
  zone(272, y3, 319, y3 + KB_DY - 1, Z_DEL);
  if (!kbApt) {
    zone(0, y4, 63, y4 + KB_DY - 1, Z_LAYER);
    zone(64, y4, 207, y4 + KB_DY - 1, Z_SPACE);
  }
  zone(208, y4, 319, y4 + KB_DY - 1, Z_OK);
  String s;
  for (int i = 1; i < nZones; i++) {
    s += keyCmd(zones[i], false);
    if (s.length() > 700) {
      scr(s);
      s = "";
    }
  }
  if (s.length()) scr(s);
}

static void uiKeyboard() {
  ui = UI_KEYB;
  kbApt = false;
  uiFrame(dispName(netSsid[netSel], 28).c_str(), true);
  kbField();
  kbKeys();
}

static void uiCodeEntry() {
  ui = UI_KEYB;
  kbApt = true;
  kbPass = "";
  kbLayer = 1;
  uiFrame(S_APT_CODE);
  kbField();
  kbKeys();
}

static void pumpWait(uint32_t ms) {
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    usbPump();
    delay(10);
  }
}

static void uiConnect() {
  String oldS = wifiSsid, oldP = wifiPass;
  bool open = netOpen[netSel];
  uiFrame(S_CONNECTING);
  String s = asciiCmd((320 - 8 * (int)dispName(netSsid[netSel], 36).length()) / 2, 92,
                      dispName(netSsid[netSel], 36).c_str(), C_WHITE);
  s += cmd("BOXF(60,130,259,133,%d);", C_LINE);
  scr(s);
  wifiSsid = netSsid[netSel];
  wifiPass = open ? String() : kbPass;
  WiFi.disconnect();
  delay(150);
  wifiStart();
  wifiNeedRestart = false;
  uint32_t t0 = millis();
  int step = 0;
  while (millis() - t0 < 15000 && WiFi.status() != WL_CONNECTED) {
    pumpWait(500);
    if (++step <= 30) scr(cmd("BOXF(60,130,%d,133,%d);", 60 + step * 199 / 30, C_AMBER));
  }
  if (WiFi.status() == WL_CONNECTED) {
    prefs.putString("ssid", wifiSsid);
    prefs.putString("pass", wifiPass);
    String ip = WiFi.localIP().toString();
    s = cmd("BOXF(60,130,259,133,%d);", C_GREEN);
    s += txt(16, (320 - textW(16, S_CONN_OK)) / 2, 150, S_CONN_OK, C_GREEN);
    s += txt(16, (320 - 8 * (int)ip.length()) / 2, 176, ip.c_str(), C_SOFT);
    scr(s);
    pumpWait(2200);
    uiClose();
  } else {
    wifiSsid = oldS;
    wifiPass = oldP;
    WiFi.disconnect();
    delay(150);
    wifiStart();
    s = cmd("BOXF(60,130,259,133,%d);", C_RED);
    s += txt(16, (320 - textW(16, S_CONN_FAIL)) / 2, 150, S_CONN_FAIL, C_RED);
    scr(s);
    pumpWait(2500);
    tpPending = false;
    if (open) uiWifiList(); else uiKeyboard();
  }
  uiTouchMs = millis();
}

// 触摸校准: 屏幕自己画四个十字, 点完后从串口回 TPSET
static void uiCalibrate() {
  uiFrame(S_M_CAL);
  scr(txt(16, (320 - textW(16, S_CAL_WAIT)) / 2, 110, S_CAL_WAIT, C_AMBER));
  pumpWait(1200);
  while (Serial1.available()) Serial1.read();
  Serial1.print("TPST(320,240);\r\n");
  String r;
  uint32_t t0 = millis();
  while (millis() - t0 < 60000 && r.indexOf("TPSET") < 0) {
    while (Serial1.available()) {
      r += (char)Serial1.read();
      if (r.length() > 64) r.remove(0, 32);
    }
    usbPump();
    delay(5);
  }
  pumpWait(300);
  tpPending = false;
  uiTouchMs = millis();
  uiMenu();
}

static void kbPress(const Zone &z) {
  int id = z.id;
  scr(keyCmd(z, true));
  int layer = kbLayer;
  if (kbApt) {
    if (id < 256 && kbPass.length() < 3) kbPass += (char)id;
    else if (id == Z_DEL && kbPass.length()) kbPass.remove(kbPass.length() - 1);
    kbField();
    delay(30);
    scr(keyCmd(z, false));
    return;
  }
  if (id < 256) {
    if (kbPass.length() < 63) kbPass += (char)id;
    if (kbLayer == 1) kbLayer = 0;  // 大写只管一个字母
  } else if (id == Z_SPACE) {
    if (kbPass.length() < 63) kbPass += ' ';
  } else if (id == Z_DEL) {
    if (kbPass.length()) kbPass.remove(kbPass.length() - 1);
  } else if (id == Z_SHIFT) {
    kbLayer = kbLayer == 0 ? 1 : kbLayer == 1 ? 0 : kbLayer == 2 ? 3 : 2;
  } else if (id == Z_LAYER) {
    kbLayer = kbLayer < 2 ? 2 : 0;
  }
  if (id != Z_SHIFT && id != Z_LAYER) kbField();
  if (kbLayer != layer) {
    kbKeys();
  } else {
    delay(30);
    scr(keyCmd(z, false));
  }
}

static void uiTouch(int x, int y) {
  uiTouchMs = millis();
  if (ui == UI_BOARD) {
    uiMenu();
    return;
  }
  const Zone *zp = zoneAt(x, y);
  if (!zp) return;
  Zone z = *zp;  // 下面会重建热区表, 先拷一份
  int id = z.id;
  switch (ui) {
    case UI_MENU:
      if (id == Z_BACK) uiClose();
      else if (id == Z_APT) uiRegions(); else if (id == Z_WIFI) uiWifiScan();
      else if (id == Z_CAL) uiCalibrate();
      break;
    case UI_APT: {
      int pages = aptPages(), k = id - Z_ITEM;
      if (aptLevel == AL_REGION) {
        if (id == Z_BACK) uiMenu();
        else if (k == 0) { aptCountry = -1; aptPage = 0; uiAirports(); }
        else if (k >= 1 && k <= FB_REGION_N) { aptRegion = k - 1; aptPage = 0; uiCountries(); }
        else if (k == FB_REGION_N + 1) uiCodeEntry();
      } else if (aptLevel == AL_COUNTRY) {
        if (id == Z_BACK) uiRegions();
        else if (id == Z_PREV) { aptPage = (aptPage + pages - 1) % pages; uiCountries(); }
        else if (id == Z_NEXT) { aptPage = (aptPage + 1) % pages; uiCountries(); }
        else if (k >= 0 && k < CTRY_PER) {
          int c = ctryOf(aptRegion, aptPage * CTRY_PER + k);
          if (c >= 0) { aptCountry = c; aptPage = 0; uiAirports(); }
        }
      } else {
        if (id == Z_BACK) {
          if (aptCountry < 0) { uiRegions(); break; }
          aptPage = 0;  // 回到这个国家所在的那一页
          for (int i = 0, n = ctryCount(aptRegion); i < n; i++)
            if (ctryOf(aptRegion, i) == aptCountry) aptPage = i / CTRY_PER;
          uiCountries();
        }
        else if (id == Z_PREV) { aptPage = (aptPage + pages - 1) % pages; uiAirports(); }
        else if (id == Z_NEXT) { aptPage = (aptPage + 1) % pages; uiAirports(); }
        else if (k >= 0 && k < APT_PER && aptPage * APT_PER + k < aptCount()) {
          setAirport(aptAt(aptPage * APT_PER + k));
          Serial.printf("$AP,%s\n", airport);  // 告诉电脑端跟着换
          uiClose();
        }
      }
      break;
    }
    case UI_WIFI: {
      int pages = max(1, (netN + NET_PER - 1) / NET_PER);
      if (id == Z_BACK) uiMenu();
      else if (id == Z_RESCAN) uiWifiScan();
      else if (id == Z_PREV) { netPage = (netPage + pages - 1) % pages; uiWifiList(); }
      else if (id == Z_NEXT) { netPage = (netPage + 1) % pages; uiWifiList(); }
      else if (id >= Z_ITEM && id < Z_ITEM + netN) {
        netSel = id - Z_ITEM;
        kbPass = "";
        kbLayer = 0;
        if (netOpen[netSel]) uiConnect(); else uiKeyboard();
      }
      break;
    }
    case UI_KEYB:
      if (kbApt) {
        if (id == Z_BACK) uiRegions();
        else if (id == Z_OK) {
          if (kbPass.length() == 3 && fbPlace(kbPass.c_str(), 1)) {
            setAirport(kbPass.c_str());
            Serial.printf("$AP,%s\n", airport);
            uiClose();
          } else {
            kbField(S_CODE_BAD);
          }
        } else kbPress(z);
        break;
      }
      if (id == Z_BACK) uiWifiList();
      else if (id == Z_OK) { scr(keyCmd(z, true)); uiConnect(); }
      else kbPress(z);
      break;
    default:
      break;
  }
}

// ---------------- USB 协议 ----------------
// 逗号分隔取下一段; 最后一段(城市名)原样保留
static char *nextField(char **p) {
  if (!*p) return (char *)"";
  char *s = *p;
  char *c = strchr(s, ',');
  if (c) {
    *c = 0;
    *p = c + 1;
  } else {
    *p = nullptr;
  }
  return s;
}

static void handleLine(char *line) {
  if (line[0] != '$') return;
  char c = line[1];
  char *p = line[2] == ',' ? line + 3 : nullptr;

  if (c == '?') {
#ifdef GATE_SIGN  // 登机口版: 告诉电脑现在放的是出发还是到达(有这一项, 控制页才出切换按钮)
#define GATE_ID ",gk=%d"
#define GATE_ARG , gateKind
#else
#define GATE_ID ""
#define GATE_ARG
#endif
#ifdef DISPLAY_TFT
    const int tftScreen = 1;
#else
    const int tftScreen = 0;
#endif
    Serial.printf("$ID,flightboard,2,wifi=%d,ip=%s,dep=%d,arr=%d,key=%d,apt=%s,tft=%d,al=%d,ap=%d,th=1,zht=1" LANG_ID ",src=%d,av=%d,vf=%d" GATE_ID "\n",
                  wifiSsid.length() ? (WiFi.status() == WL_CONNECTED ? 2 : 1) : 0,
                  WiFi.localIP().toString().c_str(), boards[0].n, boards[1].n,
                  curKey().length() ? 1 : 0, airport, tftScreen, alKey.length() ? 1 : 0, apOn ? 1 : 0, srcSel,
                  avKey.length() ? 1 : 0, vfKey.length() ? 1 : 0 GATE_ARG);
    Serial.printf("$FD,D=%s,A=%s,next=%ld,now=%u\n", fetchDiag[0], fetchDiag[1],
                  (long)((int32_t)(nextFetchMs - millis()) / 1000), (unsigned)nowEpoch());
  } else if (c == 'T') {
    struct timeval tv = {(time_t)strtoul(nextField(&p), nullptr, 10), 0};
    if (tv.tv_sec > 1700000000) settimeofday(&tv, nullptr);
    if (p && *p) {
      int m = atoi(p);
      if (m != tzMin && m >= -720 && m <= 840) {
        applyTz(m);
        prefs.putShort("tz", (int16_t)m);
        needCls = true;  // 所有时间都变了, 整屏重画
        dirty = true;
      }
    }
    if (!lastUsbMs || millis() - lastUsbMs >= USB_FRESH_MS) usbSinceMs = millis() | 1;  // 电脑刚连上
    lastUsbMs = millis() | 1;  // 电脑在线: 取数归它管, 屏幕不再自己走 WiFi 取(省额度)
  } else if (c == 'B') {
    stagingKind = *nextField(&p) == 'A' ? 1 : 0;
    staging.n = 0;
    staging.dataTime = strtoul(nextField(&p), nullptr, 10);
  } else if (c == 'F') {
    int kind = *nextField(&p) == 'A' ? 1 : 0;
    if (kind != stagingKind || staging.n >= MAXF) return;
    Flight &f = staging.f[staging.n];
    memset(&f, 0, sizeof(f));
    f.sched = strtoul(nextField(&p), nullptr, 10);
    f.est = strtoul(nextField(&p), nullptr, 10);
    strlcpy(f.fn, nextField(&p), sizeof(f.fn));
    strlcpy(f.iata, nextField(&p), sizeof(f.iata));
    strlcpy(f.term, nextField(&p), sizeof(f.term));
    f.st = *nextField(&p);
    strlcpy(f.city, p ? p : "", sizeof(f.city));
    clean(f.fn);
    clean(f.city);
    clean(f.term);
    if (f.sched) staging.n++;
  } else if (c == 'E') {
    int kind = *nextField(&p) == 'A' ? 1 : 0;
    if (kind == stagingKind) {
      commit(kind, false);
      lastUsbMs = lastUsbDataMs = millis() | 1;
      Serial.printf("$OK,%c,%d\n", kind ? 'A' : 'D', boards[kind].n);
    }
    stagingKind = -1;
  } else if (c == 'A') {
    if (p) setAirport(p);
  } else if (c == 'C') {
    uint8_t v = (uint8_t)constrain(atoi(p ? p : "0"), 0, LANG_MAX);
    if (v != nameLang) {
      nameLang = v;
      prefs.putUChar("lang", v);
      needCls = true;  // 地名全变了, 整屏重画
      dirty = true;
    }
#ifdef GATE_SIGN
  } else if (c == 'W') {
    // 登机口版放哪个方向: $W,0 出发 / $W,1 到达
    setGateKind(p && *p == '1');
    Serial.printf("$GK,%d\n", gateKind);
#endif
  } else if (c == 'L') {
    // 机场的英文城市名(电脑端每次推送都带), 变了才存
    char nm[sizeof(aptName)];
    strlcpy(nm, p ? p : "", sizeof(nm));
    clean(nm);
    if (strcmp(nm, aptName) != 0) {
      strlcpy(aptName, nm, sizeof(aptName));
      prefs.putString("aname", aptName);
      shownKind = -1;  // 顶栏重画
      dirty = true;
    }
  } else if (c == 'N') {
    // 网络诊断: 解析主机名, 再试 443 端口的 TCP 和 TLS 握手
    const char *h = p ? p : "airlabs.co";
    ensureDns();
    IPAddress ip;
    uint32_t t0 = millis();
    int dns = WiFi.hostByName(h, ip);
    uint32_t tDns = millis() - t0;
    WiFiClient tcp;
    t0 = millis();
    int tc = dns == 1 ? tcp.connect(ip, 443, 6000) : -9;
    uint32_t tTcp = millis() - t0;
    tcp.stop();
    WiFiClientSecure tls;
    tls.setInsecure();
    t0 = millis();
    int tl = dns == 1 ? tls.connect(h, 443) : -9;
    uint32_t tTls = millis() - t0;
    char eb[40] = "";
    int le = tls.lastError(eb, sizeof(eb));
    tls.stop();
    Serial.printf("$N,%s,dnsip=%s,dns=%d(%ums),ip=%s,tcp=%d(%ums),tls=%d(%ums),err=%d %s,rssi=%d\n", h,
                  WiFi.dnsIP().toString().c_str(), dns, (unsigned)tDns, ip.toString().c_str(), tc,
                  (unsigned)tTcp, tl, (unsigned)tTls, le, eb, WiFi.RSSI());
  } else if (c == 'X') {
    // 射频试验: $X,p,<功率 0.25dBm> / $X,s,<省电 0|1> / $X,r 重连
    char w = *nextField(&p);
    int v = atoi(nextField(&p));
    if (w == 'p') WiFi.setTxPower((wifi_power_t)v);
    else if (w == 's') WiFi.setSleep(v != 0);
    else if (w == 'r') WiFi.reconnect();
    Serial.printf("$X,%c,%d,pw=%d\n", w, v, (int)WiFi.getTxPower());
  } else if (c == 'Z') {
    ESP.restart();
#ifdef DUAL
  } else if (c == 'Y') {
    // 双屏亮度对齐: $Y,屏(0左1右),百分比(20~100) 存 flash; $Y,C,屏 那块屏显示分级色条、另一块全白, 用来比对; $Y,X 退出比对
    const char *w = nextField(&p);
    if (*w == 'C') {
      calScreen = atoi(nextField(&p)) & 1;
      calUntil = (millis() + 30 * 60000UL) | 1;
      drawCal();
      Serial.printf("$OK,Y,C,%d\n", calScreen);
    } else {
      if (*w == '0' || *w == '1') {
        int n = *w - '0', v = atoi(nextField(&p));
        v = constrain(v, 20, 100);  // constrain 是宏, 参数会算好几遍, 不能把 nextField 直接写进去
        tft::setDim(n, v);
        prefs.putUChar(n ? "dim1" : "dim0", v);
      }
      calUntil = 0;
      needCls = dirty = true;
      Serial.printf("$OK,Y,%d,%d\n", tft::dimPct[0], tft::dimPct[1]);
    }
#endif
  } else if (c == 'O') {
    // 屏幕倒着装的话转 180 度: $O,0 / $O,1, 存 flash
    uint8_t r = (uint8_t)(atoi(nextField(&p)) & 1);
    prefs.putUChar("rot", r);
#ifdef DISPLAY_TFT
    tft::setRotation(r);
#else
    scrDir = r ? 2 : 0;
    screenInit();
#endif
    needCls = true;
    dirty = true;
    Serial.printf("$OK,O,%d\n", r);
  } else if (c == 'K') {
    // 测网(不扣额度): 解析 airlabs.co, 再逐个 TCP 连它的几个地址和一个国内站点
    IPAddress ip;
    bool d = WiFi.hostByName("airlabs.co", ip);
    String o = "$NT,dns=" + (d ? ip.toString() : String("x"));
    for (const char *a : {"172.67.68.213", "104.26.11.212", "104.26.10.212"}) {
      IPAddress x; x.fromString(a); WiFiClient t; uint32_t t0 = millis();
      bool ok = t.connect(x, 443, 4000); t.stop();
      o += String(",") + a + "=" + (ok ? String(millis() - t0) : String("x"));
    }
    WiFiClient b; o += String(",baidu=") + (b.connect("www.baidu.com", 443, 4000) ? "1" : "x"); b.stop();
    Serial.println(o);
  } else if (c == 'G') {
    // 立刻走一轮 WiFi 取数(测试用, 扣 2 次额度)
    lastUsbMs = 0;
    nextFetchMs = millis();
  } else if (c == 'P') {
    // 模拟一次触摸(电脑端预览/测试用)
    tpX = atoi(nextField(&p));
    tpY = atoi(nextField(&p));
    tpPending = true;
  } else if (c == 'J') {
    // AirLabs 密钥(电脑每次推送都会带), 板子脱离电脑后自己取数用; 变了才写 flash
    if (p && *p && alKey != p) {
      alKey = p;
      prefs.putString("alkey", alKey);
    }
  } else if (c == 'V') {
    // aviationstack 密钥, 同 $J
    if (p && *p && avKey != p) {
      avKey = p;
      prefs.putString("avkey", avKey);
    }
  } else if (c == 'Q') {
    // 飞常准 MCP Key, 同 $J
    if (p && *p && vfKey != p) {
      vfKey = p;
      prefs.putString("vfkey", vfKey);
    }
  } else if (c == 'S') {
    // 数据源: 0 AirLabs / 1 aviationstack / 2 飞常准。电脑每次推送都会带; 变了才写 flash
    uint8_t v = p && (*p == '1' || *p == '2') ? *p - '0' : 0;
    if (v != srcSel) {
      srcSel = v;
      prefs.putUChar("src", v);
      fetchState = waitState = -1;
      dirty = true;
    }
  } else if (c == 'M') {
    // 镜像开关: 开的同时整屏重画一遍, 电脑端才能拿到完整画面
    mirror = p && *p == '1';
    needCls = true;
    dirty = true;
    Serial.printf("$OK,M,%d\n", mirror ? 1 : 0);
  } else if (c == 'R') {
    // 透传一行原始屏幕命令, 把屏幕的回应原样带回(调试用)
    if (p) {
      while (Serial1.available()) Serial1.read();
      Serial1.print(p);
      Serial1.print("\r\n");
      String r;
      uint32_t t0 = millis();
      while (millis() - t0 < 800) {
        while (Serial1.available()) r += (char)Serial1.read();
        delay(2);
      }
      Serial.print("$R,");
      Serial.print(r);
      Serial.print("\n");
    }
  } else if (c == 'W') {
    if (line[2] == '-') {
      prefs.remove("ssid");
      prefs.remove("pass");
      wifiSsid = wifiPass = "";
      WiFi.disconnect(true);
      Serial.println("$OK,W,cleared");
    } else if (p) {
      char *tab = strchr(p, '\t');
      if (tab) *tab = 0;
      wifiSsid = p;
      wifiPass = tab ? tab + 1 : "";
      prefs.putString("ssid", wifiSsid);
      prefs.putString("pass", wifiPass);
      WiFi.disconnect();
      wifiStart();
      Serial.println("$OK,W,saved");
    }
  }
}

static void pollUsb() {
  static char buf[160];
  static int len = 0;
  usbPump();
  while (usbTail != usbHead) {
    char c = (char)usbRing[usbTail];
    usbTail = (uint16_t)((usbTail + 1) % sizeof(usbRing));
    if (c == '\n' || c == '\r') {
      if (len) {
        buf[len] = 0;
        handleLine(buf);
        len = 0;
      }
    } else if (len < (int)sizeof(buf) - 1) {
      buf[len++] = c;
    }
  }
}

#include "portal.h"

// ---------------- 主循环 ----------------
void setup() {
  Serial.setRxBufferSize(8192);
  Serial.begin(115200);
  applyTz(480);

  prefs.begin("fb", false);
  applyTz(prefs.getShort("tz", 480));
#ifdef DISPLAY_TFT
#ifdef DUAL
  tft::setDim(0, constrain((int)prefs.getUChar("dim0", 100), 20, 100));
  tft::setDim(1, constrain((int)prefs.getUChar("dim1", 100), 20, 100));
#endif
  tft::begin(prefs.getUChar("rot", 0));
#else
  Serial1.begin(SCR_BAUD, SERIAL_8N1, SCR_RX, SCR_TX);
  if (prefs.isKey("rot")) scrDir = prefs.getUChar("rot", 0) ? 2 : 0;
  delay(1200);  // 屏幕上电比 ESP 慢
#endif
  screenInit();

  wifiSsid = prefs.getString("ssid", "");
  wifiPass = prefs.getString("pass", "");
  alKey = prefs.getString("alkey", "");
  avKey = prefs.getString("avkey", "");
  vfKey = prefs.getString("vfkey", "");
  srcSel = min((int)prefs.getUChar("src", 0), 2);
  tzName = prefs.getString("tzn", "");
  strlcpy(airport, prefs.getString("apt", DEFAULT_AIRPORT).c_str(), sizeof(airport));
  strlcpy(aptName, prefs.getString("aname", "").c_str(), sizeof(aptName));
  nameLang = prefs.getUChar("lang", 0);
  if (nameLang > LANG_MAX) nameLang = 1;  // 别的版本存的语种, 这个版本没有: 用英文
#if defined(GATE_SIGN) && !defined(GATE_STATIC)
  gateKind = prefs.getUChar("gk", 0) ? 1 : 0;
#endif
#ifdef GATE_STATIC
  applyTz(480);
  nameLang = 0;
  wifiStart();  // 固定画面版只用 WiFi 对时, 不取航班
#else
  wifiStart();
  portalBegin();
#endif
}

void loop() {
  static int kind = 0, page = 0;
  static uint32_t lastDraw = 0;

  pollUsb();
#ifdef GATE_STATIC
  // 固定画面: 航班不变, 只有时钟每分钟走; USB 命令照常应答, 推来的数据不用
  {
    static uint32_t upSince = 0;
    if (WiFi.status() == WL_CONNECTED) {
      if (!upSince) {
        upSince = millis() | 1;
        ensureDns();
        configTzTime(tzStr, "ntp.aliyun.com", "ntp.tencent.com", "pool.ntp.org");
      } else if (!nowEpoch() && millis() - upSince > 60000) {
        upSince = 0;  // 连上一分钟还对不上时: 重连再对
        wifiKick();
      }
    } else upSince = 0;
  }
  if (needCls || !lastDraw || curMinute() != shownMin) {
    needCls = true;
    drawGate();
    lastDraw = millis() | 1;
  }
  return;
#endif
  portalTask();
  wifiTask();
  while (Serial1.available()) scrRx((char)Serial1.read());
  if (tpPending) {
    tpPending = false;
    uiTouch(tpX, tpY);
  }
  if (ui != UI_BOARD) {
    // 设置界面开着: 航班牌暂停刷新(数据照收), 太久不操作自动回去
    if (millis() - uiTouchMs > UI_IDLE_MS) uiClose();
    return;
  }

  bool have = boards[0].n || boards[1].n;

#ifdef DISPLAY_TFT
  {
    static uint32_t lastWake = 0;
    static bool firstWake = true;
    if (millis() - lastWake > 10000) {
      lastWake = millis();
      tft::rewake();
      // 开机后第一次补发时整屏重画一遍: 屏要是这时才醒, 里面是花的
      if (firstWake) needCls = dirty = true;
      firstWake = false;
    }
  }
#endif

#ifdef DUAL
  if (calUntil) {  // 正在比对亮度: 先不画航班
    if ((int32_t)(millis() - calUntil) < 0) return;
    calUntil = 0;
    needCls = dirty = true;
  }
  if (needCls) scrSt[1 - curScr].needCls = true;  // 命令要求整屏重画: 两块都要
  if (!have) {
    if (!waitingShown || dirty || millis() - lastDraw > 10000) {
      for (int sc = 0; sc < 2; sc++) {
        useScreen(sc);
        drawWaiting(DUAL_KIND(sc));
      }
      waitingShown = true;
      dirty = false;
      lastDraw = millis();
    }
    return;
  }
  {
    static int dPage[2] = {0, 0};
    static uint32_t dLast[2] = {0, 0};
    bool wasWait = waitingShown, d = dirty;
    if (wasWait || d) {
      computeVis(0);
      computeVis(1);
    }
    for (int sc = 0; sc < 2; sc++) {
      int k = DUAL_KIND(sc);
      useScreen(sc);
#ifdef DUAL_GATE
      if (sc == 0) {  // 登机口画面不翻页: 数据变了、分钟变了, 或者每 20 秒(起飞后要换下一班)重算一次
        if (wasWait || d || needCls || curMinute() != shownMin || millis() - dLast[0] > 20000) {
          if (wasWait) needCls = true;
          computeVis(0);
          drawGateV();
          dLast[0] = millis() | 1;
        }
        continue;
      }
#endif
      bool turn = !dLast[sc] || millis() - dLast[sc] >= PAGE_MS;
      if (wasWait || d || turn) {
        if (wasWait) {
          needCls = true;
          dPage[sc] = 0;
        } else if (turn && ++dPage[sc] >= pagesOf(k)) dPage[sc] = 0;
        if (dPage[sc] >= pagesOf(k)) dPage[sc] = 0;
        if (d && !turn && !wasWait && !needCls && shownKind == k) {
          drawRows(k, dPage[sc]);
          drawFooter(k, dPage[sc], pagesOf(k));
        } else {
          drawPage(k, dPage[sc]);
          dLast[sc] = millis() | 1;
        }
      } else {
        progressTick(k, millis() - dLast[sc]);
        mqTick();
      }
      if (curMinute() != shownMin) {
        scr(clockCmd());
        shownMin = curMinute();
      }
    }
    waitingShown = false;
    dirty = false;
    return;
  }
#endif
  if (!have) {
    // 没数据: 等待画面, 每 10 秒刷一次(时钟/WiFi 状态会变)
    if (!waitingShown || dirty || millis() - lastDraw > 10000) {
      drawWaiting();
      waitingShown = true;
      dirty = false;
      lastDraw = millis();
    }
    return;
  }

#ifdef GATE_SIGN
  // 登机口版: 不翻页。数据变了、分钟变了, 或者每 20 秒(航班起飞、落地后要换下一班)重算一次
  if (waitingShown || dirty || curMinute() != shownMin || millis() - lastDraw > 20000) {
    if (waitingShown) needCls = true;
    waitingShown = false;
    dirty = false;
    computeVis(0);
    drawGate();
    lastDraw = millis();
  }
  mqTick();
  return;
#endif
  bool turn = millis() - lastDraw >= PAGE_MS;
  bool dataOnly = dirty && !turn && !waitingShown;  // 同一页上数据变了: 只扫变化的行, 不重置翻页计时
  if (waitingShown || dirty || turn) {
    computeVis(0);
    computeVis(1);
    if (waitingShown) {
      waitingShown = false;
      needCls = true;
      kind = boards[0].n ? 0 : 1;
      page = 0;
    } else if (turn) {
      // 翻页: 本方向翻完换另一个方向
      if (++page >= pagesOf(kind)) {
        page = 0;
        if (boards[1 - kind].n) kind = 1 - kind;
      }
    }
    if (page >= pagesOf(kind)) page = 0;
    dirty = false;
    if (dataOnly && !needCls && shownKind == kind) {
      drawRows(kind, page);
      drawFooter(kind, page, pagesOf(kind));
    } else {
      drawPage(kind, page);
      lastDraw = millis();
    }
  } else {
    progressTick(kind, millis() - lastDraw);
#ifdef DISPLAY_TFT
    if (!waitingShown) mqTick();
#endif
  }
  if (curMinute() != shownMin) {
    scr(clockCmd());  // 只刷时钟
    shownMin = curMinute();
  }
}
