// TFT 直驱后端: 把航班牌原本发给 UsartGPU 串口屏的命令行, 在本机解释并画到 ST7789 上。
// 这样版面代码(main.cpp)一行不用改, 串口屏版和 TFT 版共用同一套界面。
//
// 屏: 从蓝牙终端上拆下来的 2.4 寸 ST7789V, 240x320, 横放当 320x240 用。
// 接线: SCL=GPIO2 SDA=GPIO3 DC=GPIO4 RES=GPIO5 CS=GPIO7, 3.3V。
// 3.3 寸 ST7789 模块(同样 320x240)接法相同, 背光 BLK 接 GPIO6; 2.4 寸那块背光常亮, 不接这根。
// 这块屏的脾气: 要开反色(0x21); 硬复位之后不能再发软复位(0x01), 否则后面的命令全不认。
#pragma once
#include <Arduino.h>
#include <SPI.h>

#include "fb_font.h"  // tools/make_font.py 用开源字体生成, 随仓库分发
#include "thai.h"
// 航司标志是各航司的商标, 不进仓库; 想要的话运行 tools/make_logos.py 自己生成。
// 没有的时候固件照样能编译, 航班行里用彩色徽章(航司两字码)代替标志。
#if defined(FB_WANT_HZ32) && __has_include("fb_logos_hd.h")
#include "fb_logos_hd.h"  // 登机口版: 左上角的大标志用 44x34 的高清图, 小标志由它缩一半
#elif __has_include("fb_logos.h")
#include "fb_logos.h"
#else
#define FB_LOGO_N 0
#define FB_LOGO_W 22
#define FB_LOGO_H 17
static const char FB_LOGO_CODE[] PROGMEM = "";
static const uint16_t FB_LOGO_PX[1] PROGMEM = {0};
#endif

#define TFT_SCK 2
#define TFT_SDA 3
#define TFT_DC 4
#define TFT_RST 5
#define TFT_CS 7
#define TFT_BL 6
#ifdef DUAL  // 两块屏共用 SCL/SDA/DC/RES/BLK, 各自一根片选: 0 号 GPIO7(左), 1 号 GPIO10(右)
#define TFT_CS2 10
#endif
#ifndef TFT_HZ
#define TFT_HZ 26000000
#endif
#ifdef PORTRAIT  // 竖放: 240 宽 320 高
#define TFT_W 240
#define TFT_H 320
#else
#define TFT_W 320
#define TFT_H 240
#endif

namespace tft {

static uint16_t pal[64] = {0x0000, 0xF800, 0x07E0, 0x001F, 0xFFE0, 0x07FF, 0xF81F, 0xCE79,
                           0x4208, 0xC208, 0x4608, 0x4218, 0xCE68, 0x4679, 0xCA39, 0xFFFF};
static uint16_t bgColor = 0;  // SBC 设的文字底色
static uint8_t rotation = 0;  // 0 / 1 = 同一种摆法的两个方向(转 180 度)
static bool thaiMode = false; // 泰文模式: 文字里 0xA1..0xFB 的字节按 TIS-620 泰文解释(否则按 GBK 汉字)
static uint16_t buf[TFT_W];   // 一行像素, 已换成大端
// 文字的横向裁剪范围: 滚动的地名只在自己那一栏里画, 出了栏的部分不画。CLIP(x1,x2); 设, 平时是整屏
static int clipX1 = 0, clipX2 = TFT_W - 1;

#ifdef DUAL
static uint8_t curScreen = 0;
// 两块屏的背光并在一根线上, 亮度不一样时没法单独调背光, 就把亮的那块画面按比例压暗。
// 所有像素都经过 be(), 在这里按当前屏查表。100 = 原样
static uint8_t dimPct[2] = {100, 100};
static uint8_t dim5[2][32], dim6[2][64];
static void setDim(int n, int pct) {  // pct 是看上去的亮度百分比, 换成像素值要开 2.2 次方
  dimPct[n] = pct;
  float k = powf(pct / 100.0f, 1 / 2.2f);
  for (int i = 0; i < 32; i++) dim5[n][i] = (uint8_t)(i * k + 0.5f);
  for (int i = 0; i < 64; i++) dim6[n][i] = (uint8_t)(i * k + 0.5f);
}
static inline uint16_t be(uint16_t c) {
  if (dimPct[curScreen] != 100)
    c = dim5[curScreen][c >> 11] << 11 | dim6[curScreen][(c >> 5) & 63] << 5 | dim5[curScreen][c & 31];
  return (uint16_t)((c >> 8) | (c << 8));
}
#else
static inline uint16_t be(uint16_t c) { return (uint16_t)((c >> 8) | (c << 8)); }
#endif
static inline void wcmd(uint8_t c) {
  digitalWrite(TFT_DC, LOW);
  SPI.transfer(c);
  digitalWrite(TFT_DC, HIGH);
}

static void window(int x, int y, int w, int h) {
  int x1 = x + w - 1, y1 = y + h - 1;
  uint8_t a[4] = {(uint8_t)(x >> 8), (uint8_t)x, (uint8_t)(x1 >> 8), (uint8_t)x1};
  uint8_t b[4] = {(uint8_t)(y >> 8), (uint8_t)y, (uint8_t)(y1 >> 8), (uint8_t)y1};
  wcmd(0x2A); SPI.writeBytes(a, 4);
  wcmd(0x2B); SPI.writeBytes(b, 4);
  wcmd(0x2C);
}

static void fillRect(int x, int y, int w, int h, uint16_t c) {
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > TFT_W) w = TFT_W - x;
  if (y + h > TFT_H) h = TFT_H - y;
  if (w <= 0 || h <= 0) return;
  uint16_t s = be(c);
  for (int i = 0; i < w; i++) buf[i] = s;
  window(x, y, w, h);
  for (int r = 0; r < h; r++) SPI.writeBytes((const uint8_t *)buf, w * 2);
}

#ifdef DUAL
static void sel(int n) {  // 之后的命令发给哪块屏
  curScreen = n & 1;
  digitalWrite(TFT_CS, curScreen ? HIGH : LOW);
  digitalWrite(TFT_CS2, curScreen ? LOW : HIGH);
}
#endif

static void setRotation1(uint8_t r) {
  rotation = r & 1;
  wcmd(0x36);
#ifdef PORTRAIT
  SPI.transfer(rotation ? 0xC0 : 0x00);  // 竖屏: 原样 / MX+MY 转 180 度
#else
  SPI.transfer(rotation ? 0xA0 : 0x60);  // MV+MY / MV+MX: 横屏的两个朝向
#endif
}

static void setRotation(uint8_t r) {
#ifdef DUAL  // 两块屏一起转
  uint8_t was = curScreen;
  for (int n = 0; n < 2; n++) { sel(n); setRotation1(r); }
  sel(was);
#else
  setRotation1(r);
#endif
}

// 补发一遍点亮命令: 开机那次初始化屏没收到(供电慢、接触抖了一下)时, 不用重新插电也能亮。
// 已经亮着的屏收到这些没有变化, 不闪
static void rewake1() {
  wcmd(0x11); delay(6);
  wcmd(0x3A); SPI.transfer(0x55);
  setRotation1(rotation);
  wcmd(0x21);
  wcmd(0x13);
  wcmd(0x29);
}
static void rewake() {
#ifdef DUAL
  uint8_t was = curScreen;
  for (int n = 0; n < 2; n++) { sel(n); rewake1(); }
  sel(was);
#else
  rewake1();
#endif
}

static void begin(uint8_t rot) {
  pinMode(TFT_CS, OUTPUT); digitalWrite(TFT_CS, HIGH);
#ifdef DUAL
  pinMode(TFT_CS2, OUTPUT); digitalWrite(TFT_CS2, HIGH);
#endif
  pinMode(TFT_DC, OUTPUT); digitalWrite(TFT_DC, HIGH);
  pinMode(TFT_RST, OUTPUT);
  // 冷上电时屏的电源比 ESP 起得慢, 复位发早了它收不到, 之后整屏不亮; 先等电源稳住
  digitalWrite(TFT_RST, HIGH); delay(600);
  digitalWrite(TFT_RST, LOW); delay(60);
  digitalWrite(TFT_RST, HIGH); delay(200);
  SPI.begin(TFT_SCK, -1, TFT_SDA, -1);
  SPI.beginTransaction(SPISettings(TFT_HZ, MSBFIRST, SPI_MODE0));  // 这条总线只有屏, 一直占着
#ifdef DUAL
  for (int n = 1; n >= 0; n--) { sel(n);  // 两块屏各初始化一遍, 最后停在 0 号
#else
  { digitalWrite(TFT_CS, LOW);
#endif
  wcmd(0x11); delay(150);          // 退出睡眠
  wcmd(0x3A); SPI.transfer(0x55);  // 16 位色
  setRotation1(rot);
  wcmd(0x21);                      // 反色开
  wcmd(0x13);
  fillRect(0, 0, TFT_W, TFT_H, 0);
  wcmd(0x29);                      // 开显示
  }
  pinMode(TFT_BL, OUTPUT); digitalWrite(TFT_BL, HIGH);  // 清完屏再开背光, 不闪花屏
}

// ---------- 图形 ----------
static void line(int x0, int y0, int x1, int y1, uint16_t c) {
  if (y0 == y1) { fillRect(min(x0, x1), y0, abs(x1 - x0) + 1, 1, c); return; }
  if (x0 == x1) { fillRect(x0, min(y0, y1), 1, abs(y1 - y0) + 1, c); return; }
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, e = dx + dy;
  for (;;) {
    fillRect(x0, y0, 1, 1, c);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * e;
    if (e2 >= dy) { e += dy; x0 += sx; }
    if (e2 <= dx) { e += dx; y0 += sy; }
  }
}

// 圆角矩形: 四角按圆弧每行往里缩
static void roundFill(int x1, int y1, int x2, int y2, int r, uint16_t c) {
  int w = x2 - x1 + 1, h = y2 - y1 + 1;
  if (r * 2 > w) r = w / 2;
  if (r * 2 > h) r = h / 2;
  for (int i = 0; i < r; i++) {
    float d = r - i - 0.5f;
    int inset = r - (int)(sqrtf(r * r - d * d) + 0.5f);
    fillRect(x1 + inset, y1 + i, w - 2 * inset, 1, c);
    fillRect(x1 + inset, y2 - i, w - 2 * inset, 1, c);
  }
  fillRect(x1, y1 + r, w, h - 2 * r, c);
}

static void circle(int cx, int cy, int r, uint16_t c, bool fill) {
  for (int dy = -r; dy <= r; dy++) {
    int dx = (int)(sqrtf((float)(r * r - dy * dy)) + 0.5f);
    if (fill) {
      fillRect(cx - dx, cy + dy, 2 * dx + 1, 1, c);
    } else {
      int prev = abs(dy) == r ? 0 : (int)(sqrtf((float)(r * r - (abs(dy) + 1) * (abs(dy) + 1))) + 0.5f);
      int span = max(1, dx - prev);
      fillRect(cx - dx, cy + dy, span, 1, c);
      fillRect(cx + dx - span + 1, cy + dy, span, 1, c);
    }
  }
}

// ---------- 文字 ----------
// 16 级灰度在底色和字色之间插值, 得到平滑的字边
static void makeLut(uint16_t fg, uint16_t bg, uint16_t *lut) {
  int fr = fg >> 11, fgn = (fg >> 5) & 63, fb = fg & 31;
  int br = bg >> 11, bgn = (bg >> 5) & 63, bb = bg & 31;
  for (int a = 0; a < 16; a++) {
    int r = br + (fr - br) * a / 15, g = bgn + (fgn - bgn) * a / 15, b = bb + (fb - bb) * a / 15;
    lut[a] = be((uint16_t)((r << 11) | (g << 5) | b));
  }
}

// 画一个字模: w x h 的格子, sx/sy 整数倍放大
static void glyph(int x, int y, const uint8_t *g, int w, int h, const uint16_t *lut, int sx, int sy) {
  if (y < 0 || y + h * sy > TFT_H) return;
  int X0 = max(x, clipX1), X1 = min(x + w * sx - 1, clipX2);  // 只画裁剪范围里的那几列
  if (X1 < X0) return;
  int stride = (w + 1) / 2;
  window(X0, y, X1 - X0 + 1, h * sy);
  for (int r = 0; r < h; r++) {
    const uint8_t *row = g + r * stride;
    int n = 0;
    for (int c = 0; c < w; c++) {
      uint8_t v = pgm_read_byte(row + c / 2);
      uint16_t px = lut[(c & 1) ? (v & 15) : (v >> 4)];
      for (int k = 0; k < sx; k++) buf[n++] = px;
    }
    for (int k = 0; k < sy; k++) SPI.writeBytes((const uint8_t *)(buf + (X0 - x)), (X1 - X0 + 1) * 2);
  }
}

static const uint8_t *hanzi(int size, uint16_t code) {
  int lo = 0, hi = FB_HZ_N - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    uint16_t v = pgm_read_word(&FB_HZ_CODE[mid]);
    if (v == code) return (size == 12 ? FB_HZ12 : FB_HZ16) + (size_t)mid * (size == 12 ? 72 : 128);
    if (v < code) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
}

// ---------- 泰文 ----------
// 排版在 thai.h(和串口屏共用)。泰文比汉字高, 往上多占 3 行, 多出来的行没有笔画就不画(不会盖掉上面的东西)。
static void thaiText(int size, int x, int y, const char *s, int n, uint16_t fg) {
  int h = thRows(size), up = thUp(size);
  int pen = min(thaiCompose(size, s, n), TH_W);
  int X0 = max(x, clipX1), X1 = min(x + pen - 1, clipX2);
  if (X1 < X0) return;
  uint16_t lut[16];
  makeLut(fg, bgColor, lut);
  for (int r = 0; r < h; r++) {
    int Y = y - up + r;
    bool any = false;
    for (int c = 0; c < pen && !any; c++) any = thLine[r][c] != 0;
    // 字号以内的行照常画(带底色, 和汉字一致); 多出来的上下几行只画有笔画的
    if ((r < up || r >= up + size) && !any) continue;
    if (Y < 0 || Y >= TFT_H) continue;
    for (int c = X0; c <= X1; c++) buf[c - X0] = lut[thLine[r][c - x]];
    window(X0, Y, X1 - X0 + 1, 1);
    SPI.writeBytes((const uint8_t *)buf, (X1 - X0 + 1) * 2);
  }
}

// ---------- 英文单词 ----------
// 纯英文、而且有小写字母的(地名、状态、表头), 用窄体按字宽排; 时间、航班号、代码这类仍用等宽字。
static bool wordy(const char *s, int n) {
  bool lower = false;
  for (int i = 0; i < n; i++) {
    uint8_t b = (uint8_t)s[i];
    if (b >= 0x80) return false;
    if (b >= 'a' && b <= 'z') lower = true;
  }
  return lower;
}

static int latinWidth(int size, const char *s, int n) {
  const uint8_t *adv = TH_PICK(size, FB_LAT, _ADV);
  int w = 0;
  for (int i = 0; i < n; i++) {
    uint8_t c = (uint8_t)s[i];
    w += pgm_read_byte(&adv[(c < 0x20 || c > 0x7E ? '?' : c) - 0x20]);
  }
  return w;
}

static void latinText(int size, int x, int y, const char *s, int n, const uint16_t *lut) {
  int gw = TH_PICK(size, FB_LAT_GW, ), stride = (gw + 1) / 2;
  const uint8_t *font = TH_PICK(size, FB_LAT, ), *adv = TH_PICK(size, FB_LAT, _ADV);
  int w = min(latinWidth(size, s, n), 480);
  int X0 = max(x, clipX1), X1 = min(x + w - 1, clipX2);
  if (X1 < X0 || y < 0 || y + size > TFT_H) return;
  // 一行一行合成: 字模比字宽宽一点, 相邻字母的笔画取最大值叠起来
  static uint8_t row[480];
  const int pad = size == 12 ? 1 : 0, h = size + 2 * pad;  // 12 号字的字模上、下各多一行, 放 S D 的顶边和 g y p 的尾巴
  for (int r = 0; r < h; r++) {
    memset(row, 0, w);
    int pen = 0;
    for (int i = 0; i < n && pen < w; i++) {
      uint8_t c = (uint8_t)s[i];
      int idx = (c < 0x20 || c > 0x7E ? '?' : c) - 0x20;
      const uint8_t *g = font + (size_t)idx * stride * h + r * stride;
      for (int k = 0; k < gw && pen + k < w; k++) {
        uint8_t v = pgm_read_byte(g + k / 2);
        uint8_t a = (k & 1) ? (v & 15) : (v >> 4);
        if (a > row[pen + k]) row[pen + k] = a;
      }
      pen += pgm_read_byte(&adv[idx]);
    }
    if (r < pad || r >= pad + size) {  // 多出来的行空着就不画, 免得盖住旁边的东西
      int k = 0, yy = y - pad + r;
      while (k < w && !row[k]) k++;
      if (k == w || yy < 0 || yy >= TFT_H) continue;
      window(X0, yy, X1 - X0 + 1, 1);
    } else if (r == pad) {
      window(X0, y, X1 - X0 + 1, size);
    }
    for (int k = X0; k <= X1; k++) buf[k - X0] = lut[row[k - x]];
    SPI.writeBytes((const uint8_t *)buf, (X1 - X0 + 1) * 2);
  }
}

// 这段文字要不要按泰文排。登机口版在泰文画面里夹着英文小字, 纯英文仍用英文字体; 列表版整屏都走泰文排版
static bool asThai(const char *s, int n) {
  if (!thaiMode) return false;
#ifdef GATE_SIGN
  for (int i = 0; i < n; i++)
    if ((uint8_t)s[i] >= 0xA1) return true;
  return false;
#else
  return true;
#endif
}

#ifdef FB_WANT_HZ32
// 32 号大字的宽度: 泰文、带小写的英文按字宽排, 其余每字节 16
static int bigWidth(const char *s) {
  int n = strlen(s);
  if (asThai(s, n)) return min(thaiWidth(32, s), TH_W);
  return wordy(s, n) ? latinWidth(32, s, n) : 16 * n;
}
#endif

// 屏幕上一段文字的宽度(和 text() 的画法一致)
static int textWidth(int size, const char *s) {
  int n = strlen(s);
  if (asThai(s, n)) return thaiWidth(size, s);
  if (wordy(s, n)) return latinWidth(size, s, n);
  int w = 0;
  for (int i = 0; i < n; i++) {
    if ((uint8_t)s[i] >= 0x81 && i + 1 < n) { w += size; i++; } else w += size / 2;
  }
  return w;
}

// 竖屏顶栏的时钟 "14:32": 每格 12x24
static void clock24(int x, int y, const char *s, int n, uint16_t fg) {
  uint16_t lut[16];
  makeLut(fg, bgColor, lut);
  for (int i = 0; i < n; i++, x += 12)
    if (s[i] >= '-' && s[i] <= ':') glyph(x, y, FB_CLK24 + (s[i] - '-') * 6 * 24, 12, 24, lut, 1, 1);
}

// GBK 文字。size 12 或 16; 放大 2x2 的 16 号 ASCII 改用真正的 32 号字模, 不出锯齿。
static void text(int size, int x, int y, const char *s, int n, uint16_t fg, int sx, int sy) {
#ifdef GATE_SIGN
  if (asThai(s, n)) {
    thaiText(sx == 2 ? 32 : size, x, y, s, n, fg);
    return;
  }
#else
  if (thaiMode && !(size == 16 && sx == 2)) {  // 顶栏的大时钟永远是数字, 不走泰文
    thaiText(size, x, y, s, n, fg);
    return;
  }
#endif
  uint16_t lut[16];
  makeLut(fg, bgColor, lut);
  if (sx == 1 && sy == 1 && wordy(s, n)) {
    latinText(size, x, y, s, n, lut);
    return;
  }
  bool big = size == 16 && sx == 2 && sy == 2;
#ifdef FB_WANT_HZ32
  if (big && wordy(s, n)) {
    latinText(32, x, y, s, n, lut);
    return;
  }
#endif
  for (int i = 0; i < n; i++) {
    uint8_t c = (uint8_t)s[i];
    if (c >= 0x81 && i + 1 < n) {
      const uint8_t *g = hanzi(size, (uint16_t)((c << 8) | (uint8_t)s[i + 1]));
#ifdef FB_WANT_HZ32
      if (g && big) {  // 登机口版带了 32 号汉字字模: 大字目的地不用像素放大
        g = FB_HZ32 + (size_t)(g - FB_HZ16) / 128 * 512;
        glyph(x, y, g, 32, 32, lut, 1, 1);
      } else
#endif
      if (g) glyph(x, y, g, size, size, lut, sx, sy);
      else fillRect(x + 2, y + 2, size * sx - 4, size * sy - 4, fg);  // 字库里没有的字画个方块
      x += size * sx;
      i++;
    } else {
      if (c < 0x20 || c > 0x7E) c = '?';
      if (big) {
        glyph(x, y, FB_ASC32 + (c - 0x20) * 8 * 32, 16, 32, lut, 1, 1);
      } else {
        const uint8_t *g = size == 12 ? FB_ASC12 + (c - 0x20) * 3 * 12 : FB_ASC16 + (c - 0x20) * 4 * 16;
        glyph(x, y, g, size / 2, size, lut, sx, sy);
      }
      x += size / 2 * sx;
    }
  }
}

#ifdef FB_WANT_HZ32
// 登机口版的大时间 "08:54": 数字 28x36, 冒号只占 14 宽, 一共 126 宽
static void bigTime(int x, int y, const char *s, int n, uint16_t fg) {
  uint16_t lut[16];
  makeLut(fg, bgColor, lut);
  int l = clipX1, r = clipX2;
  for (int i = 0; i < n; i++) {
    if (s[i] == ':') {
      clipX1 = max(l, x); clipX2 = min(r, x + 13);
      glyph(x - 7, y, FB_DIG36 + 10 * 14 * 36, 28, 36, lut, 1, 1);
      clipX1 = l; clipX2 = r;
      x += 14;
    } else if (s[i] >= '0' && s[i] <= '9') {
      glyph(x, y, FB_DIG36 + (s[i] - '0') * 14 * 36, 28, 36, lut, 1, 1);
      x += 28;
    }
  }
}
#endif

// ---------- 航司图标 ----------
// 按两字码找图标, 没有返回 -1
static int findLogo(const char *code) {
  for (int i = 0; i < FB_LOGO_N; i++)
    if (pgm_read_byte(&FB_LOGO_CODE[i * 2]) == code[0] && pgm_read_byte(&FB_LOGO_CODE[i * 2 + 1]) == code[1])
      return i;
  return -1;
}

#ifdef FB_LOGO_HD
// 高清标志: k=2 原样画 44x34(四角圆一点), k=1 每 2x2 个像素取平均缩成 22x17
static void logo(int x, int y, int idx, int k = 1) {
  if (idx < 0 || idx >= FB_LOGO_N) return;
  uint32_t o = pgm_read_dword(&FB_LOGO_OFF[idx]);
  const uint8_t *pal8 = FB_LOGO_DATA + (o >> 1);
  const bool rich = o & 1;
  const uint8_t *px = pal8 + (rich ? 128 : 32);
  auto at = [&](int c, int r) -> uint16_t {
    int i = r * 44 + c;
    uint8_t v = rich ? pgm_read_byte(px + i) : pgm_read_byte(px + i / 2);
    if (!rich) v = (i & 1) ? (v & 15) : (v >> 4);
    return (uint16_t)(pgm_read_byte(pal8 + v * 2) << 8 | pgm_read_byte(pal8 + v * 2 + 1));
  };
  const int s = k >= 2 ? 1 : 2, W = 44 / s, H = 34 / s;
  for (int r = 0; r < H; r++) {
    int e = min(r, H - 1 - r), inset = s == 2 ? (e == 0) : e == 0 ? 3 : e == 1 ? 2 : e == 2 ? 1 : 0;
    int m = 0;
    for (int c = inset; c < W - inset; c++) {
      if (s == 1) { buf[m++] = be(at(c, r)); continue; }
      int R = 0, G = 0, B = 0;
      for (int j = 0; j < 4; j++) {
        uint16_t v = at(c * 2 + (j & 1), r * 2 + (j >> 1));
        R += v >> 11; G += (v >> 5) & 63; B += v & 31;
      }
      buf[m++] = be((uint16_t)(((R + 2) / 4) << 11 | ((G + 2) / 4) << 5 | (B + 2) / 4));
    }
    window(x + inset, y + r, m, 1);
    SPI.writeBytes((const uint8_t *)buf, m * 2);
  }
}
#else
// 白底小牌。第一行和最后一行两端各少画 1 像素(放大时少画 k 像素), 四角就是圆的。k = 放大倍数(1 或 2)
static void logo(int x, int y, int idx, int k = 1) {
  if (idx < 0 || idx >= FB_LOGO_N) return;
  if (k < 1 || k > 4) k = 1;
  const uint16_t *px = FB_LOGO_PX + (size_t)idx * FB_LOGO_W * FB_LOGO_H;
  for (int r = 0; r < FB_LOGO_H; r++) {
    int inset = (r == 0 || r == FB_LOGO_H - 1) ? 1 : 0, n = FB_LOGO_W - 2 * inset;
    int m = 0;
    for (int c = 0; c < n; c++) {
      uint16_t v = be(pgm_read_word(px + r * FB_LOGO_W + inset + c));
      for (int j = 0; j < k; j++) buf[m++] = v;
    }
    window(x + inset * k, y + r * k, m, k);
    for (int j = 0; j < k; j++) SPI.writeBytes((const uint8_t *)buf, m * 2);
  }
}

#endif

// ---------- 命令解释 ----------
// 语法: NAME(arg,arg,'文字',...);  文字用单引号, GBK 的第二个字节不会撞上 ' , ; 这些符号
static void run(const char *p) {
  while (*p) {
    char name[8];
    int nl = 0;
    while (*p && *p != '(' && *p != ';') {
      if (nl < 7 && *p > ' ') name[nl++] = *p;
      p++;
    }
    name[nl] = 0;
    long a[8] = {0};
    const char *str = nullptr;
    int strLen = 0, na = 0;
    if (*p == '(') {
      p++;
      while (*p && *p != ')') {
        if (*p == '\'') {
          str = ++p;
          while (*p && *p != '\'') p++;
          strLen = (int)(p - str);
          if (*p) p++;
          if (na < 8) a[na++] = 0;  // 文字占一个参数位
        } else if (*p == ',' || *p == ' ') {
          p++;
        } else {
          char *e;
          long v = strtol(p, &e, 10);
          if (e == p) { p++; continue; }
          if (na < 8) a[na++] = v;
          p = e;
        }
      }
      if (*p == ')') p++;
    }
    if (*p == ';') p++;
    if (!nl) continue;
#define COL(i) pal[a[i] & 63]
    if (!strcmp(name, "SCC")) pal[a[0] & 63] = (uint16_t)a[1];
    else if (!strcmp(name, "SBC")) bgColor = COL(0);
    else if (!strcmp(name, "CLS")) fillRect(0, 0, TFT_W, TFT_H, COL(0));
#ifdef DUAL
    else if (!strcmp(name, "SEL")) sel(a[0]);
#endif
    else if (!strcmp(name, "CLIP")) { clipX1 = max(0L, a[0]); clipX2 = min((long)TFT_W - 1, a[1]); }
    else if (!strcmp(name, "BOXF")) fillRect(a[0], a[1], a[2] - a[0] + 1, a[3] - a[1] + 1, COL(4));
    else if (!strcmp(name, "BOX")) {
      fillRect(a[0], a[1], a[2] - a[0] + 1, 1, COL(4));
      fillRect(a[0], a[3], a[2] - a[0] + 1, 1, COL(4));
      fillRect(a[0], a[1], 1, a[3] - a[1] + 1, COL(4));
      fillRect(a[2], a[1], 1, a[3] - a[1] + 1, COL(4));
    } else if (!strcmp(name, "CBOF")) roundFill(a[0], a[1], a[2], a[3], a[4], COL(5));
    else if (!strcmp(name, "PL")) line(a[0], a[1], a[2], a[3], COL(4));
    else if (!strcmp(name, "PS")) fillRect(a[0], a[1], 1, 1, COL(2));
    else if (!strcmp(name, "CIR")) circle(a[0], a[1], a[2], COL(3), false);
    else if (!strcmp(name, "CIRF")) circle(a[0], a[1], a[2], COL(3), true);
    else if (!strcmp(name, "DS12") && str) text(12, a[0], a[1], str, strLen, COL(3), 1, 1);
    else if (!strcmp(name, "DS16") && str) text(16, a[0], a[1], str, strLen, COL(3), 1, 1);
    else if (!strcmp(name, "CLK24") && str) clock24(a[0], a[1], str, strLen, COL(3));  // TFT 版自己加的命令
    else if (!strcmp(name, "DSD") && str) text(a[0] == 12 ? 12 : 16, a[1], a[2], str, strLen, COL(6), a[4], a[5]);
#ifdef FB_WANT_HZ32
    else if (!strcmp(name, "TIME") && str) bigTime(a[0], a[1], str, strLen, COL(3));  // 登机口版自己加的命令
#endif
    else if (!strcmp(name, "LOGO")) logo(a[0], a[1], a[2], na > 3 ? (int)a[3] : 1);  // 第 4 个参数: 放大倍数
    else if (!strcmp(name, "LANG")) thaiMode = a[0] == 2;   // TFT 版自己加的命令: 0 中 1 英 2 泰  // TFT 版自己加的命令, 串口屏没有
    // 其余(TPN 等串口屏专用命令)忽略
#undef COL
  }
}

}  // namespace tft
