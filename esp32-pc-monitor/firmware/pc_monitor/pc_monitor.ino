/* ===========================================================================
 * pc_monitor.ino  --  Waveshare ESP32-S3-Touch-LCD-4B
 * Task-manager style PC dashboard + macro pad.   [ HUD / INSTRUMENT THEME ]
 *
 * Pairs with pc_agent.py.
 *
 *   SYS page    CPU / iGPU / dGPU / MEM, each with a live history graph,
 *               plus a NETWORK / DISK / BATTERY tile strip.
 *   CTL page    volume slider with stepped fine control, mute button showing
 *               real mute state, media keys, app launchers.
 *
 * ---------------------------------------------------------------------------
 *   MODE 0  SMOKE TEST   no PC needed
 *   MODE 1  USB SERIAL   recommended -- python pc_agent.py
 *   MODE 2  WIFI         python pc_agent.py --wifi
 * ---------------------------------------------------------------------------
 *
 * BOARD SETTINGS: ESP32S3 Dev Module / USB CDC On Boot DISABLED (CH343 port)
 * / 240MHz / QIO 80MHz / 16MB / PSRAM: OPI PSRAM / Arduino Runs On Core 1
 *
 * FONTS: F_MONO/F_BIG auto-detect what lv_conf.h actually built. Right now
 * that resolves to Montserrat 14 (16px line) and Montserrat 28 (30px line) --
 * the layout below is measured against those two numbers. Montserrat digits
 * are proportional, so a value that changes width nudges the rest of its line
 * by a pixel or two each update. If that bothers you, set
 *   #define LV_FONT_UNSCII_16 1
 * in lv_conf.h for true fixed-width columns; it is a chunky bitmap face, and
 * it forces a full LVGL rebuild, so do it when you have ten minutes.
 *
 * DESIGN RULE: a value we didn't receive renders "--", never 0. You can tell
 * "idle" from "not available" -- which matters because your dGPU genuinely
 * disappears from the sensor tree when it powers down. History graphs push
 * LV_CHART_POINT_NONE for a missing sample so the trace breaks instead of
 * drawing a dip to zero that never happened.
 *
 * CLOCK: the corner clock is the PC's wall clock, not board uptime. The agent
 * sends "clk":"HH:MM:SS" and "dat":"TUE 09 SEP"; the board latches those and
 * ticks the time forward locally between packets, so it keeps running through
 * a short link drop. An agent that doesn't send "clk" shows "--:--:--".
 *
 * VOLUME: one 0-100 integer scale end to end. The board always sends an
 * ABSOLUTE value, never a delta, so a dropped packet can't leave the two ends
 * disagreeing about where the level is. The -/+ buttons exist because a 332px
 * slider over 100 units is ~3px per step, well under a fingertip.
 *
 * LAYOUT BUDGET -- every panel is sized so its lowest child fits inside
 * (height - pad_top - pad_bottom). The previous build clipped the bottom text
 * line of all four metric cards. If you change a height, re-check the child
 * that sits lowest in it; the numbers are noted at each constructor.
 *
 * ANTI-FLICKER -- do not undo:
 *   1. Widgets built ONCE; updates only write to existing objects.
 *   2. Text compared before writing (identical text still dirties an object).
 *   3. All I/O on CORE 0 in link_task(); LVGL owns CORE 1 in loop().
 *   4. Bars/sliders use LV_ANIM_OFF.
 *   5. rounder_event_cb stays -- RGB panel needs 2-pixel aligned areas.
 * =========================================================================== */

// ===========================================================================
//  >>>>>>>>>>>>>>>>>>>>  CONFIGURE ME  <<<<<<<<<<<<<<<<<<<<
// ===========================================================================

#define MODE  1                    // 0 smoke, 1 usb, 2 wifi
#define HOSTNAME "haider@pc"

#define WIFI_SSID   "your-ssid"    // MODE 2 only
#define WIFI_PASS   "your-password"
#define AGENT_HOST  "192.168.0.12"
#define AGENT_PORT  8080

static const int TEMP_WARN = 70;
static const int TEMP_HOT  = 85;
static const int VOL_STEP  = 5;    // -/+ button increment, in scale units

// ===========================================================================

#define MODE_SMOKE 0
#define MODE_USB   1
#define MODE_WIFI  2

#include <Wire.h>
#include <Arduino.h>
#include <stdarg.h>
#include "pin_config.h"
#include <lvgl.h>
#include "TouchDrvGT911.hpp"
#include "Arduino_GFX_Library.h"
#include "lv_conf.h"
#include <ArduinoJson.h>

#if MODE == MODE_WIFI
  #include <WiFi.h>
  #include <HTTPClient.h>
#endif

static const uint32_t STALE_MS = 5000;
static const uint32_t POLL_MS  = 1000;
static const size_t   RX_MAX   = 1024;   // bigger payload now
static const uint16_t HIST_PTS = 46;     // history graph width in samples

// ===========================================================================
// Hardware -- from Waveshare demo 06
// ===========================================================================

TouchDrvGT911 GT911;
int16_t tpx[5], tpy[5];

uint32_t screenWidth, screenHeight, bufSize;
lv_display_t *disp;
lv_color_t *disp_draw_buf;

#define DIRECT_RENDER_MODE

Arduino_XCA9554SWSPI *expander = new Arduino_XCA9554SWSPI(7, 0, 2, 1, &Wire, 0x20);

Arduino_ESP32RGBPanel *rgbpanel = new Arduino_ESP32RGBPanel(
  17, 3, 46, 9,
  10, 11, 12, 13, 14,
  21, 8, 18, 45, 38, 39,
  40, 41, 42, 2, 1,
  1, 10, 8, 50,
  1, 10, 8, 20);

Arduino_RGB_Display *gfx = new Arduino_RGB_Display(
  480, 480, rgbpanel, 0, true, expander, GFX_NOT_DEFINED,
  st7701_type1_init_operations, sizeof(st7701_type1_init_operations));

// ===========================================================================
// Shared state
// ===========================================================================

struct Stats {
  float cpu_t = NAN, cpu_l = NAN, cpu_c = NAN;
  float g0_t = NAN, g0_l = NAN, g0_v = NAN;
  float g1_t = NAN, g1_l = NAN, g1_v = NAN;
  char  g0_n[18] = "", g1_n[18] = "";
  float ram_u = NAN, ram_t = NAN, ram_l = NAN;
  float net_u = NAN, net_d = NAN;
  float bat_p = NAN, bat_w = NAN;
  bool  bat_chg = false;
  float dsk_t = NAN, dsk_l = NAN;
  float vol_p = NAN;
  bool  vol_m = false;
  int32_t  clk_s = -1;          // host wall clock, seconds since midnight
  uint32_t clk_ms = 0;          // millis() when clk_s was latched
  char  dat[16] = "";           // host date, already formatted by the agent
  uint32_t updated_ms = 0;
  bool ever_linked = false;
  bool net_up = false;
};

static Stats             g_stats;
static SemaphoreHandle_t g_mux;
static QueueHandle_t     g_tx_q;

struct TxLine { char s[40]; };        // a complete line to send to the PC

// RX diagnostics, written on core 0 and only read on core 1. Plain counters,
// so no lock needed -- a torn read just shows a stale number for one frame.
static volatile uint32_t rx_ok = 0;    // lines that parsed
static volatile uint32_t rx_bad = 0;   // lines that arrived but failed to parse
static volatile uint32_t rx_over = 0;  // lines longer than the buffer

// ===========================================================================
// Palette -- cool instrument HUD. Dark blue-black ground, one hue per metric,
// and warm colours reserved for warnings so they can't be missed.
// ===========================================================================

#define C_BG     lv_color_hex(0x05070B)
#define C_PANEL  lv_color_hex(0x0C121B)
#define C_HDR    lv_color_hex(0x111A26)
#define C_HDR2   lv_color_hex(0x0A0F17)
#define C_LINE   lv_color_hex(0x1D2C3C)
#define C_LINE_D lv_color_hex(0x141E29)
#define C_TRACK  lv_color_hex(0x131C27)
#define C_TXT    lv_color_hex(0xE4EDF7)
#define C_DIM    lv_color_hex(0x6B7F95)
#define C_DIM2   lv_color_hex(0x3B4A5B)
#define C_ACC    lv_color_hex(0x00D8FF)
#define C_ACC_D  lv_color_hex(0x0A5E73)
#define C_CPU    lv_color_hex(0x00D8FF)
#define C_GPU0   lv_color_hex(0x7B8CFF)
#define C_GPU1   lv_color_hex(0xC77DFF)
#define C_MEM    lv_color_hex(0x2FE3A0)
#define C_OK     lv_color_hex(0x2FE3A0)
#define C_WARN   lv_color_hex(0xFFB020)
#define C_CRIT   lv_color_hex(0xFF4D5E)
#define C_INK    lv_color_hex(0x04070A)

#if LV_FONT_UNSCII_16
  #define F_MONO &lv_font_unscii_16
#elif LV_FONT_UNSCII_8
  #define F_MONO &lv_font_unscii_8
#elif LV_FONT_MONTSERRAT_14
  #define F_MONO &lv_font_montserrat_14
#else
  #define F_MONO LV_FONT_DEFAULT
#endif

#if LV_FONT_MONTSERRAT_28
  #define F_BIG &lv_font_montserrat_28
#elif LV_FONT_MONTSERRAT_24
  #define F_BIG &lv_font_montserrat_24
#elif LV_FONT_MONTSERRAT_20
  #define F_BIG &lv_font_montserrat_20
#else
  #define F_BIG LV_FONT_DEFAULT
#endif

// ===========================================================================
// Screen geometry. 480x480 split into three fixed bands so nothing floats:
// header 0..52, page 58..426, tab bar 430..476.
// ===========================================================================

static const int HDR_H   = 52;
static const int PAGE_Y  = 58;
static const int PAGE_H  = 368;
static const int TAB_Y   = 430;
static const int TAB_H   = 46;

static const int CARD_X  = 8;      // metric card column
static const int CARD_W  = 464;
static const int CARD_H  = 76;     // interior 452 x 68 after 6/6/6/2 pads
static const int CARD_GP = 4;

// ===========================================================================
// Widgets
// ===========================================================================

struct Row {
  lv_obj_t *box, *stripe, *title, *big, *sub, *bar, *chart;
  lv_chart_series_t *ser;
  lv_color_t accent;
  int8_t present;        // -1 = never set, so the first call always paints
};

struct Tile { lv_obj_t *box, *title, *val; };

static Row  row_cpu, row_g0, row_g1, row_ram;
static Tile tile_net, tile_dsk, tile_bat;
static lv_obj_t *page_sys, *page_ctl, *tab_sys, *tab_ctl;
static lv_obj_t *lbl_clock, *lbl_date, *lbl_status, *led_link;
static lv_obj_t *sld_vol, *lbl_vol, *btn_mute, *lbl_mute;

// volume send throttling
static volatile bool     vol_dirty = false;
static volatile int32_t  vol_pending = 0;

// ===========================================================================
// LVGL plumbing
// ===========================================================================

#if LV_USE_LOG != 0
void my_print(lv_log_level_t l, const char *b) { LV_UNUSED(l); Serial.print("#"); Serial.println(b); }
#endif

uint32_t millis_cb(void) { return millis(); }

void my_disp_flush(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
#ifndef DIRECT_RENDER_MODE
  gfx->draw16bitRGBBitmap(a->x1, a->y1, (uint16_t *)px,
                          lv_area_get_width(a), lv_area_get_height(a));
#endif
  lv_disp_flush_ready(d);
}

void my_touchpad_read(lv_indev_t *i, lv_indev_data_t *d) {
  uint8_t n = GT911.getPoint(tpx, tpy, GT911.getSupportTouchPoint());
  if (n > 0) {
    int16_t px = tpx[0], py = tpy[0];
    switch (gfx->getRotation()) {
      case 1: px = tpy[0];               py = gfx->height() - tpx[0]; break;
      case 2: px = gfx->width() - tpx[0]; py = gfx->height() - tpy[0]; break;
      case 3: px = gfx->width() - tpy[0]; py = tpx[0];                 break;
      default: break;
    }
    d->state = LV_INDEV_STATE_PR; d->point.x = px; d->point.y = py;
  } else d->state = LV_INDEV_STATE_REL;
}

void rounder_event_cb(lv_event_t *e) {
  lv_area_t *a = (lv_area_t *)lv_event_get_param(e);
  a->x1 = (a->x1 >> 1) << 1;  a->y1 = (a->y1 >> 1) << 1;
  a->x2 = ((a->x2 >> 1) << 1) + 1;  a->y2 = ((a->y2 >> 1) << 1) + 1;
}

// ===========================================================================
// Helpers
// ===========================================================================

static void set_txt(lv_obj_t *l, const char *t) {
  const char *c = lv_label_get_text(l);
  if (!c || strcmp(c, t) != 0) lv_label_set_text(l, t);
}

// NOTE: the style GETTERS take lv_part_t (an enum), while the SETTERS take
// lv_style_selector_t (a uint32). C++ won't implicitly convert 0 to an enum,
// so getters need LV_PART_MAIN spelled out even though setters accept 0.
static void set_col(lv_obj_t *o, lv_color_t c) {
  if (!lv_color_eq(lv_obj_get_style_text_color(o, LV_PART_MAIN), c))
    lv_obj_set_style_text_color(o, c, 0);
}

static void set_bg(lv_obj_t *o, lv_color_t c) {
  if (!lv_color_eq(lv_obj_get_style_bg_color(o, LV_PART_MAIN), c))
    lv_obj_set_style_bg_color(o, c, 0);
}

static void set_bar(lv_obj_t *b, int32_t v) {
  if (lv_bar_get_value(b) != v) lv_bar_set_value(b, v, LV_ANIM_OFF);
}

static lv_color_t temp_col(float c) {
  if (isnan(c))       return C_DIM2;
  if (c >= TEMP_HOT)  return C_CRIT;
  if (c >= TEMP_WARN) return C_WARN;
  return C_TXT;
}

// The on-screen log is gone: three lines of scrollback cost a whole panel and
// told you less than the link LED does. Diagnostics go out over serial, where
// pc_agent.py already prints unknown board lines as "[board] ...".
static void dbg(const char *fmt, ...) {
  char msg[64];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  Serial.printf("#%s\n", msg);
}

static void tx(const char *fmt, ...) {
  TxLine l;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(l.s, sizeof(l.s), fmt, ap);
  va_end(ap);
  xQueueSend(g_tx_q, &l, 0);
}

// "HH:MM:SS" (or "HH:MM") -> seconds since midnight, or -1 if unusable.
// Hand-rolled rather than sscanf: this runs on every received packet.
static int32_t parse_clock(const char *s) {
  if (!s) return -1;
  int f[3] = {0, 0, 0}, n = 0;
  for (const char *p = s; *p && n < 3; ) {
    if (*p < '0' || *p > '9') { p++; continue; }
    int v = 0;
    while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
    f[n++] = v;
  }
  if (n < 2) return -1;
  if (f[0] > 23 || f[1] > 59 || f[2] > 59) return -1;
  return f[0] * 3600L + f[1] * 60L + f[2];
}

// Network rates arrive in KB/s. Keep a decimal at low rates so an idle link
// reads "0.4K" instead of collapsing to a meaningless "0K".
static void fmt_rate(char *out, size_t n, float kbps) {
  if (isnan(kbps))       snprintf(out, n, "--");
  else if (kbps >= 1024) snprintf(out, n, "%.1fM", kbps / 1024.0f);
  else if (kbps >= 100)  snprintf(out, n, "%.0fK", kbps);
  else                   snprintf(out, n, "%.1fK", kbps);
}

// ===========================================================================
// UI construction
// ===========================================================================

static lv_obj_t *panel(lv_obj_t *p, int x, int y, int w, int h, bool framed) {
  lv_obj_t *c = lv_obj_create(p);
  lv_obj_set_size(c, w, h);
  lv_obj_set_pos(c, x, y);
  lv_obj_set_style_radius(c, framed ? 4 : 0, 0);
  lv_obj_set_style_bg_color(c, framed ? C_PANEL : C_BG, 0);
  lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(c, framed ? 1 : 0, 0);
  lv_obj_set_style_border_color(c, C_LINE, 0);
  lv_obj_set_style_pad_all(c, framed ? 6 : 0, 0);
  if (framed) lv_obj_set_style_pad_bottom(c, 2, 0);   // see LAYOUT BUDGET
  lv_obj_set_scrollbar_mode(c, LV_SCROLLBAR_MODE_OFF);
  lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
  return c;
}

static lv_obj_t *lab(lv_obj_t *p, int x, int y, const char *t,
                     const lv_font_t *f, lv_color_t c) {
  lv_obj_t *l = lv_label_create(p);
  lv_label_set_text(l, t);
  lv_obj_set_pos(l, x, y);
  lv_obj_set_style_text_font(l, f, 0);
  lv_obj_set_style_text_color(l, c, 0);
  return l;
}

// Section captions: letter-spaced dim caps. Cheap, and it is most of what
// makes the screen read as an instrument rather than a terminal dump.
static lv_obj_t *caption(lv_obj_t *p, int x, int y, const char *t, lv_color_t c) {
  lv_obj_t *l = lab(p, x, y, t, F_MONO, c);
  lv_obj_set_style_text_letter_space(l, 2, 0);
  return l;
}

static lv_obj_t *rule(lv_obj_t *p, int x, int y, int w, int h, lv_color_t c) {
  lv_obj_t *r = lv_obj_create(p);
  lv_obj_set_size(r, w, h);
  lv_obj_set_pos(r, x, y);
  lv_obj_set_style_radius(r, 0, 0);
  lv_obj_set_style_bg_color(r, c, 0);
  lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(r, 0, 0);
  lv_obj_set_style_pad_all(r, 0, 0);
  lv_obj_set_scrollbar_mode(r, LV_SCROLLBAR_MODE_OFF);
  lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
  return r;
}

static lv_obj_t *meter(lv_obj_t *p, int x, int y, int w, lv_color_t accent) {
  lv_obj_t *b = lv_bar_create(p);
  lv_obj_set_size(b, w, 8);
  lv_obj_set_pos(b, x, y);
  lv_bar_set_range(b, 0, 100);
  lv_bar_set_value(b, 0, LV_ANIM_OFF);
  lv_obj_set_style_radius(b, 2, LV_PART_MAIN);
  lv_obj_set_style_radius(b, 2, LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(b, C_TRACK, LV_PART_MAIN);
  lv_obj_set_style_border_width(b, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(b, C_LINE_D, LV_PART_MAIN);
  lv_obj_set_style_bg_color(b, accent, LV_PART_INDICATOR);
  return b;
}

// The history graph -- this is what makes it read as a task manager.
// Each row gets its own accent so four stacked graphs don't blur together.
//
// Card interior is 452 x 68. Lowest children: the sub line at y=49 (16 tall,
// ends at 65) and the chart at y=2 (64 tall, ends at 66). Both clear 68. The
// old card was 66 high with a 6px bottom pad and put the sub line at y=48, so
// every one of them was sliced off mid-glyph -- that is the "info not fully
// shown" you were seeing, on all four rows at once.
static void make_row(Row *r, lv_obj_t *parent, int y, const char *title,
                     lv_color_t accent) {
  lv_obj_t *p = panel(parent, CARD_X, y, CARD_W, CARD_H, true);
  r->box     = p;
  r->accent  = accent;
  r->present = -1;

  // Accent spine on the card's left edge. Children are positioned from the
  // content origin, so -6 lands exactly on the border.
  r->stripe = rule(p, -6, -6, 3, CARD_H, accent);

  r->title = caption(p, 4,  0, title, accent);   // 16 tall ->  0..16
  r->big   = lab(p, 4, 17, "--", F_BIG,  C_DIM2); // 30 tall -> 17..47
  r->sub   = lab(p, 4, 49, "--", F_MONO, C_DIM);  // 16 tall -> 49..65
  r->bar   = meter(p, 122, 28, 148, accent);      // centred on the big value

  lv_obj_t *ch = lv_chart_create(p);
  lv_obj_set_size(ch, 168, 64);
  lv_obj_set_pos(ch, 282, 2);
  lv_chart_set_type(ch, LV_CHART_TYPE_LINE);
  lv_chart_set_point_count(ch, HIST_PTS);
  lv_chart_set_range(ch, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
  lv_chart_set_update_mode(ch, LV_CHART_UPDATE_MODE_SHIFT);
  lv_chart_set_div_line_count(ch, 3, 5);
  lv_obj_set_style_bg_color(ch, C_HDR2, 0);
  lv_obj_set_style_bg_opa(ch, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(ch, 1, 0);
  lv_obj_set_style_border_color(ch, C_LINE_D, 0);
  lv_obj_set_style_radius(ch, 3, 0);
  lv_obj_set_style_line_color(ch, C_LINE_D, LV_PART_MAIN);   // grid
  lv_obj_set_style_line_width(ch, 1, LV_PART_MAIN);
  lv_obj_set_style_pad_all(ch, 0, 0);
  lv_obj_set_style_line_width(ch, 2, LV_PART_ITEMS);         // trace
  lv_obj_set_style_width(ch, 0, LV_PART_INDICATOR);          // hide dots
  lv_obj_set_style_height(ch, 0, LV_PART_INDICATOR);
  r->chart = ch;
  r->ser = lv_chart_add_series(ch, accent, LV_CHART_AXIS_PRIMARY_Y);
}

// Compact tile for the secondary metrics that don't need a graph.
// Interior is (w-12) x 40; title at y=0, value at y=20 (~18 tall) clears it.
static void make_tile(Tile *t, lv_obj_t *parent, int x, int y, int w,
                      const char *title) {
  t->box   = panel(parent, x, y, w, 48, true);
  t->title = caption(t->box, 0, 0, title, C_DIM2);
  t->val   = lab(t->box, 0, 20, "--", F_MONO, C_DIM2);
}

// GPU1 is a hybrid-graphics dGPU: it genuinely leaves the sensor tree when it
// powers down. Rather than show a misleading 0%, dim the whole row so absent
// hardware is visually distinct from idle hardware.
static void row_set_present(Row *r, bool present) {
  if (r->present == (int8_t)present) return;      // rule 1: only on change
  r->present = (int8_t)present;
  lv_obj_set_style_border_color(r->box, present ? C_LINE : C_LINE_D, 0);
  set_col(r->title, present ? r->accent : C_DIM2);
  set_bg(r->stripe, present ? r->accent : C_DIM2);
  lv_obj_set_style_opa(r->chart, present ? LV_OPA_COVER : LV_OPA_40, 0);
  lv_obj_set_style_opa(r->bar,   present ? LV_OPA_COVER : LV_OPA_30, 0);
}

static void row_update(Row *r, float big_val, const char *big_unit,
                       float load, const char *sub, bool colour_by_temp) {
  char b[48];
  if (isnan(big_val)) snprintf(b, sizeof(b), "--");
  else                snprintf(b, sizeof(b), "%d%s", (int)lroundf(big_val), big_unit);
  set_txt(r->big, b);
  set_col(r->big, colour_by_temp ? temp_col(big_val)
                                 : (isnan(big_val) ? C_DIM2 : C_TXT));

  set_txt(r->sub, sub);
  set_col(r->sub, isnan(load) ? C_DIM2 : C_DIM);
  set_bar(r->bar, isnan(load) ? 0 : (int)lroundf(load));
  // POINT_NONE, not 0: a gap in the trace is the honest rendering of a gap in
  // the data. Pushing 0 draws a dip to idle that never occurred.
  lv_chart_set_next_value(r->chart, r->ser,
      isnan(load) ? LV_CHART_POINT_NONE : (int32_t)lroundf(load));
}

static void tile_update(Tile *t, const char *val, lv_color_t c) {
  set_txt(t->val, val);
  set_col(t->val, c);
}

// --- macros --------------------------------------------------------------

struct MacroDef { const char *label; const char *action; };

static const MacroDef MACROS[] = {
  { "whatsapp", "open_whatsapp" },
  { "firefox",  "open_firefox"  },
  { "files",    "open_explorer" },
  { "taskmgr",  "open_taskmgr"  },
  { "prev",     "prev_track"    },
  { "play",     "play_pause"    },
  { "next",     "next_track"    },
  { "lock",     "lock"          },
};
static const size_t MACRO_N = sizeof(MACROS) / sizeof(MACROS[0]);

static void macro_cb(lv_event_t *e) {
  const MacroDef *d = (const MacroDef *)lv_event_get_user_data(e);
  tx("ACTION:%s", d->action);
  dbg("run %s", d->label);
}

static void mute_cb(lv_event_t *e) {
  tx("ACTION:vol_mute");
  dbg("toggle mute");
}

// Programmatic lv_slider_set_value does NOT emit VALUE_CHANGED, so pushing
// the PC's level into the slider can't loop back as a new command.
static void vol_cb(lv_event_t *e) {
  vol_pending = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
  vol_dirty = true;
}

// Coalesce drag events: send at most ~6/sec instead of one per pixel.
static void vol_flush(lv_timer_t *t) {
  if (!vol_dirty) return;
  vol_dirty = false;
  tx("SETVOL:%d", (int)vol_pending);
}

// Stepped adjustment for the parts of the 0-100 scale a fingertip can't hit.
// The slider is 332px over 100 units -- about 3px per step, narrower than the
// contact patch, so dragging can land on a number but can't be aimed at one.
//
// The board does the arithmetic and sends the resulting ABSOLUTE value, never
// a delta. That matters: deltas compound, so one dropped packet would leave
// the board and Windows permanently disagreeing about the level, and every
// later step would inherit the error.
static void vol_step_cb(lv_event_t *e) {
  int delta = (int)(intptr_t)lv_event_get_user_data(e);
  int32_t v = lv_slider_get_value(sld_vol) + delta;
  if (v < 0)   v = 0;
  if (v > 100) v = 100;
  lv_slider_set_value(sld_vol, v, LV_ANIM_OFF);
  vol_pending = v;
  vol_dirty = true;                 // rides the same 160ms throttle as drags
}

static void style_tab(lv_obj_t *b, bool active) {
  lv_obj_set_style_bg_color(b, active ? C_ACC : C_PANEL, 0);
  lv_obj_set_style_border_color(b, active ? C_ACC : C_LINE, 0);
  lv_obj_set_style_border_width(b, active ? 0 : 1, 0);
  lv_obj_set_style_text_color(b, active ? C_INK : C_DIM, 0);
}

static void show_page(bool sys) {
  if (sys) { lv_obj_clear_flag(page_sys, LV_OBJ_FLAG_HIDDEN);
             lv_obj_add_flag(page_ctl, LV_OBJ_FLAG_HIDDEN); }
  else     { lv_obj_add_flag(page_sys, LV_OBJ_FLAG_HIDDEN);
             lv_obj_clear_flag(page_ctl, LV_OBJ_FLAG_HIDDEN); }
  style_tab(tab_sys, sys);
  style_tab(tab_ctl, !sys);
}

static void tab_cb(lv_event_t *e) { show_page(lv_event_get_user_data(e) != nullptr); }

static lv_obj_t *make_tab(lv_obj_t *s, int x, const char *t, void *ud) {
  lv_obj_t *b = lv_button_create(s);
  lv_obj_set_size(b, 226, TAB_H);
  lv_obj_set_pos(b, x, TAB_Y);
  lv_obj_set_style_radius(b, 4, 0);
  lv_obj_set_style_shadow_width(b, 0, 0);
  lv_obj_set_style_text_font(b, F_MONO, 0);
  lv_obj_add_event_cb(b, tab_cb, LV_EVENT_CLICKED, ud);
  lv_obj_t *l = lv_label_create(b);
  lv_label_set_text(l, t);
  lv_obj_set_style_text_letter_space(l, 2, 0);
  lv_obj_center(l);
  return b;
}

static lv_obj_t *make_btn(lv_obj_t *p, int x, int y, int w, int h,
                          const char *txt, lv_event_cb_t cb, void *ud,
                          lv_obj_t **out_label) {
  lv_obj_t *b = lv_button_create(p);
  lv_obj_set_size(b, w, h);
  lv_obj_set_pos(b, x, y);
  lv_obj_set_style_radius(b, 4, 0);
  lv_obj_set_style_shadow_width(b, 0, 0);
  lv_obj_set_style_bg_color(b, C_PANEL, 0);
  lv_obj_set_style_border_width(b, 1, 0);
  lv_obj_set_style_border_color(b, C_LINE, 0);
  lv_obj_set_style_text_font(b, F_MONO, 0);
  lv_obj_set_style_text_color(b, C_TXT, 0);
  lv_obj_set_style_bg_color(b, C_ACC, LV_STATE_PRESSED);
  lv_obj_set_style_border_color(b, C_ACC, LV_STATE_PRESSED);
  lv_obj_set_style_text_color(b, C_INK, LV_STATE_PRESSED);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
  lv_obj_t *l = lv_label_create(b);
  lv_label_set_text(l, txt);
  lv_obj_set_style_text_letter_space(l, 1, 0);
  lv_obj_center(l);
  if (out_label) *out_label = l;
  return b;
}

// Link LED: solid when online, slow pulse while waiting or after a drop.
// Replaces the blinking terminal cursor -- same "it's alive" cue, except this
// one carries information.
static volatile bool led_solid = false;

static void led_blink(lv_timer_t *t) {
  static bool on = false;
  on = led_solid ? true : !on;
  lv_opa_t want = on ? LV_OPA_COVER : LV_OPA_20;
  if (lv_obj_get_style_bg_opa(led_link, LV_PART_MAIN) != want)
    lv_obj_set_style_bg_opa(led_link, want, 0);   // rule 2: don't redirty
}

static void build_ui() {
  lv_obj_t *scr = lv_scr_act();
  lv_obj_set_style_bg_color(scr, C_BG, 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

  // =====================  HEADER  =====================
  lv_obj_t *hdr = panel(scr, 0, 0, 480, HDR_H, false);
  lv_obj_set_style_bg_color(hdr, C_HDR, 0);
  lv_obj_set_style_bg_grad_color(hdr, C_HDR2, 0);
  lv_obj_set_style_bg_grad_dir(hdr, LV_GRAD_DIR_VER, 0);

  // Two rows, and the clock owns row 1 outright: the status string grows with
  // the rx counters, so anything sharing its row would eventually collide.
  caption(hdr, 14, 6, HOSTNAME, C_TXT);          // row 1 left,   6..22
  lbl_clock = lab(hdr, 0, 0, "--:--:--", F_BIG, C_DIM2);   // row 1 right, 0..30
  lv_obj_align(lbl_clock, LV_ALIGN_TOP_RIGHT, -14, 0);

  led_link = rule(hdr, 14, 36, 8, 8, C_DIM2);    // row 2 left,  32..48
  lv_obj_set_style_radius(led_link, 4, 0);
  lbl_status = lab(hdr, 30, 32, "init", F_MONO, C_DIM);
  lbl_date = caption(hdr, 0, 32, "", C_DIM2);    // row 2 right, 32..48
  lv_obj_align(lbl_date, LV_ALIGN_TOP_RIGHT, -14, 32);

  rule(scr, 0, HDR_H, 480, 2, C_LINE);
  rule(scr, 0, HDR_H, 168, 2, C_ACC);      // accent spur, left-anchored

  // =====================  SYSTEM  =====================
  page_sys = panel(scr, 0, PAGE_Y, 480, PAGE_H, false);

  make_row(&row_cpu, page_sys, 0,                        "CPU",  C_CPU);
  make_row(&row_g0,  page_sys, CARD_H + CARD_GP,         "GPU0", C_GPU0);
  make_row(&row_g1,  page_sys, 2 * (CARD_H + CARD_GP),   "GPU1", C_GPU1);
  make_row(&row_ram, page_sys, 3 * (CARD_H + CARD_GP),   "MEM",  C_MEM);

  // Tile strip: 176 + 138 + 136 plus two 7px gaps = 464, flush with the cards.
  const int ty = 4 * (CARD_H + CARD_GP);       // 320
  make_tile(&tile_net, page_sys,   8, ty, 176, "NETWORK");
  make_tile(&tile_dsk, page_sys, 191, ty, 138, "DISK");
  make_tile(&tile_bat, page_sys, 336, ty, 136, "BATTERY");

  // =====================  CONTROL  =====================
  page_ctl = panel(scr, 0, PAGE_Y, 480, PAGE_H, false);

  // Volume panel interior is 452 x 70 after 6/6/6/2 pads. Row budget:
  // caption + readout 0..30, control row 34..66. The -/+ buttons are 32 tall
  // and sit either side of the 22-tall slider, optically centred on it.
  lv_obj_t *vp = panel(page_ctl, 8, 0, 464, 78, true);
  caption(vp, 0, 4, "VOLUME", C_DIM2);
  lbl_vol = lab(vp, 0, 0, "--", F_BIG, C_DIM2);
  lv_obj_align(lbl_vol, LV_ALIGN_TOP_RIGHT, 0, 0);

  make_btn(vp,   0, 34, 52, 32, "-", vol_step_cb,
           (void *)(intptr_t)(-VOL_STEP), nullptr);
  make_btn(vp, 400, 34, 52, 32, "+", vol_step_cb,
           (void *)(intptr_t)(VOL_STEP), nullptr);

  sld_vol = lv_slider_create(vp);
  lv_obj_set_size(sld_vol, 332, 22);
  lv_obj_set_pos(sld_vol, 60, 39);
  lv_slider_set_range(sld_vol, 0, 100);
  lv_obj_set_style_radius(sld_vol, 3, LV_PART_MAIN);
  lv_obj_set_style_radius(sld_vol, 3, LV_PART_INDICATOR);
  lv_obj_set_style_radius(sld_vol, 3, LV_PART_KNOB);
  lv_obj_set_style_bg_color(sld_vol, C_TRACK, LV_PART_MAIN);
  lv_obj_set_style_border_width(sld_vol, 1, LV_PART_MAIN);
  lv_obj_set_style_border_color(sld_vol, C_LINE, LV_PART_MAIN);
  lv_obj_set_style_bg_color(sld_vol, C_ACC_D, LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(sld_vol, C_ACC, LV_PART_KNOB);
  lv_obj_set_style_pad_all(sld_vol, 2, LV_PART_KNOB);
  lv_obj_add_event_cb(sld_vol, vol_cb, LV_EVENT_VALUE_CHANGED, nullptr);

  // mute button is wide and first -- it doubles as the mute STATUS indicator
  btn_mute = make_btn(page_ctl, 8, 86, 226, 54, "MUTE", mute_cb, nullptr, &lbl_mute);
  make_btn(page_ctl, 242, 86, 226, 54, "LOCK", macro_cb,
           (void *)&MACROS[7], nullptr);

  const int bw = 150, bh = 66, gx = 7, gy = 8;
  for (size_t i = 0; i < 7; i++) {          // first 7; lock is placed above
    int col = i % 3, row = i / 3;
    make_btn(page_ctl, 8 + col * (bw + gx), 148 + row * (bh + gy),
             bw, bh, MACROS[i].label, macro_cb, (void *)&MACROS[i], nullptr);
  }

  // =====================  TAB BAR  =====================
  // Bottom-mounted: thumbs reach it without covering the readouts.
  tab_sys = make_tab(scr,  12, "SYSTEM",  (void *)1);
  tab_ctl = make_tab(scr, 242, "CONTROL", nullptr);

  show_page(true);
}

// ===========================================================================
// UI refresh
// ===========================================================================

static void ui_tick(lv_timer_t *t) {
  Stats s;
  if (xSemaphoreTake(g_mux, pdMS_TO_TICKS(5)) != pdTRUE) return;
  s = g_stats;
  xSemaphoreGive(g_mux);

  bool stale = (millis() - s.updated_ms) > STALE_MS;
  char b[64], b2[16], b3[16];

  // ---- host wall clock, ticked forward locally between packets ----
  if (s.clk_s < 0) {
    set_txt(lbl_clock, "--:--:--");
    set_col(lbl_clock, C_DIM2);
  } else {
    uint32_t sod = (uint32_t)((s.clk_s + (int32_t)((millis() - s.clk_ms) / 1000UL)) % 86400L);
    snprintf(b, sizeof(b), "%02u:%02u:%02u", (unsigned)(sod / 3600),
             (unsigned)((sod / 60) % 60), (unsigned)(sod % 60));
    set_txt(lbl_clock, b);
    set_col(lbl_clock, stale ? C_DIM : C_TXT);
  }
  set_txt(lbl_date, s.dat);

  if (stale) {   // a gap is the truth; don't draw through missing samples
    s.cpu_t = s.cpu_l = s.cpu_c = NAN;
    s.g0_t = s.g0_l = s.g1_t = s.g1_l = NAN;
    s.ram_u = s.ram_t = s.ram_l = NAN;
    s.net_u = s.net_d = s.bat_p = s.bat_w = s.vol_p = NAN;
    s.dsk_t = s.dsk_l = NAN;
  }

  // ---- CPU ----
  if (isnan(s.cpu_l)) snprintf(b, sizeof(b), "load --      -- MHz");
  else snprintf(b, sizeof(b), "load %d %%   %d MHz",
                (int)lroundf(s.cpu_l), (int)lroundf(s.cpu_c));
  row_update(&row_cpu, s.cpu_t, " C", s.cpu_l, b, true);

  // ---- GPU0 ---- (%.17s: the name field is 17 chars + NUL, and the sub line
  // has to stop before the chart at x=282)
  if (isnan(s.g0_l)) snprintf(b, sizeof(b), "%.17s", s.g0_n[0] ? s.g0_n : "no igpu");
  else snprintf(b, sizeof(b), "%.17s  %d%%  %dMB", s.g0_n,
                (int)lroundf(s.g0_l), (int)lroundf(s.g0_v));
  row_update(&row_g0, s.g0_t, " C", s.g0_l, b, true);

  // ---- GPU1: present only when the dGPU is powered up ----
  static int8_t g1_last = -1;
  bool g1_here = s.g1_n[0] != '\0' && !isnan(s.g1_l);
  if (g1_here) snprintf(b, sizeof(b), "%.17s  %d%%  %dMB", s.g1_n,
                        (int)lroundf(s.g1_l), (int)lroundf(s.g1_v));
  else         snprintf(b, sizeof(b), "dgpu powered down");
  row_update(&row_g1, s.g1_t, " C", s.g1_l, b, true);
  row_set_present(&row_g1, g1_here);
  if ((int8_t)g1_here != g1_last) {
    if (g1_last != -1) dbg(g1_here ? "dgpu woke" : "dgpu slept");
    g1_last = (int8_t)g1_here;
  }

  // ---- MEM ---- unit is " %", not " %%": it lands in row_update as a plain
  // %s argument, so a doubled sign printed literally as "73 %%" on screen.
  if (isnan(s.ram_u)) snprintf(b, sizeof(b), "-- / -- GB");
  else snprintf(b, sizeof(b), "%.1f / %.1f GB used", s.ram_u, s.ram_t);
  row_update(&row_ram, s.ram_l, " %", s.ram_l, b, false);

  // ---- NETWORK tile ----
  if (isnan(s.net_u) && isnan(s.net_d)) {
    tile_update(&tile_net, "--", C_DIM2);
  } else {
    fmt_rate(b2, sizeof(b2), s.net_u);
    fmt_rate(b3, sizeof(b3), s.net_d);
    snprintf(b, sizeof(b), "%s up  %s dn", b2, b3);
    tile_update(&tile_net, b, C_ACC);
  }

  // ---- DISK tile ---- (collected by the agent since day one, never shown)
  if (isnan(s.dsk_t) && isnan(s.dsk_l)) {
    tile_update(&tile_dsk, "--", C_DIM2);
  } else if (isnan(s.dsk_t)) {
    snprintf(b, sizeof(b), "%d %% busy", (int)lroundf(s.dsk_l));
    tile_update(&tile_dsk, b, C_TXT);
  } else if (isnan(s.dsk_l)) {
    snprintf(b, sizeof(b), "%d C", (int)lroundf(s.dsk_t));
    tile_update(&tile_dsk, b, temp_col(s.dsk_t));
  } else {
    snprintf(b, sizeof(b), "%d C   %d %%", (int)lroundf(s.dsk_t),
             (int)lroundf(s.dsk_l));
    tile_update(&tile_dsk, b, temp_col(s.dsk_t));
  }

  // ---- BATTERY tile ---- the watts need their own NaN guard: a desktop or a
  // fully-charged pack reports no rate, and "%.0f" on NaN printed "nanW".
  if (isnan(s.bat_p)) {
    tile_update(&tile_bat, "--", C_DIM2);
  } else {
    if (isnan(s.bat_w))  snprintf(b, sizeof(b), "%d %%", (int)lroundf(s.bat_p));
    else if (s.bat_chg)  snprintf(b, sizeof(b), "%d %%  +%.0f W",
                                  (int)lroundf(s.bat_p), fabsf(s.bat_w));
    else                 snprintf(b, sizeof(b), "%d %%  -%.0f W",
                                  (int)lroundf(s.bat_p), fabsf(s.bat_w));
    tile_update(&tile_bat, b, s.bat_chg ? C_OK
                            : (s.bat_p < 20 ? C_CRIT : C_TXT));
  }

  // ---- VOLUME (don't fight the user's finger) ----
  if (!isnan(s.vol_p) && !lv_obj_has_state(sld_vol, LV_STATE_PRESSED)) {
    int32_t v = (int32_t)lroundf(s.vol_p);
    if (lv_slider_get_value(sld_vol) != v) lv_slider_set_value(sld_vol, v, LV_ANIM_OFF);
  }
  if (isnan(s.vol_p)) snprintf(b, sizeof(b), "--");
  else                snprintf(b, sizeof(b), "%d %%", (int)lroundf(s.vol_p));
  set_txt(lbl_vol, b);
  set_col(lbl_vol, isnan(s.vol_p) ? C_DIM2 : C_TXT);

  set_txt(lbl_mute, s.vol_m ? "MUTED" : "MUTE");
  static int8_t mute_last = -1;
  if ((int8_t)s.vol_m != mute_last) {
    mute_last = (int8_t)s.vol_m;
    set_bg(btn_mute, s.vol_m ? C_CRIT : C_PANEL);
    set_col(btn_mute, s.vol_m ? C_INK : C_TXT);
    lv_obj_set_style_border_color(btn_mute, s.vol_m ? C_CRIT : C_LINE, 0);
  }

  // ---- status + link transitions ----
  static int8_t last_state = -1;
  int8_t state;
#if MODE == MODE_SMOKE
  state = 3;
#elif MODE == MODE_USB
  state = !s.ever_linked ? 0 : (stale ? 1 : 2);
#else
  state = !s.net_up ? 0 : (!s.ever_linked ? 0 : (stale ? 1 : 2));
#endif
  const char *msgs[] = { "waiting for host", "link lost", "online", "smoke test" };
  if (state == 2) {
    set_txt(lbl_status, "online");
  } else {
    // Counters make the difference visible: rx 0/0 means nothing is arriving
    // at all (wrong port, agent not running); rx 0/N means data IS arriving
    // but failing to parse (truncation, or a protocol mismatch).
    snprintf(b, sizeof(b), "%s  rx %u/%u", msgs[state],
             (unsigned)rx_ok, (unsigned)rx_bad);
    set_txt(lbl_status, b);
  }
  set_col(lbl_status, state == 2 ? C_DIM : C_WARN);
  set_bg(led_link, state == 2 ? C_OK : C_WARN);
  led_solid = (state == 2);
  if (state != last_state) {
    if (last_state != -1) dbg(state == 2 ? "host link up" : "host link down");
    last_state = state;
  }
}

// ===========================================================================
// Parsing
// ===========================================================================

static void copy_str(char *dst, size_t n, JsonVariantConst v) {
  const char *s = v.as<const char *>();
  if (s) { strncpy(dst, s, n - 1); dst[n - 1] = '\0'; }
  else   dst[0] = '\0';
}

static void apply_json(const char *json) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) { rx_bad++; return; }
  if (!doc["ok"].as<bool>())      { rx_bad++; return; }
  rx_ok++;

  int32_t clk = parse_clock(doc["clk"].as<const char *>());
  const char *dat = doc["dat"].as<const char *>();

  if (xSemaphoreTake(g_mux, pdMS_TO_TICKS(50)) != pdTRUE) return;
  g_stats.cpu_t = doc["cpu"]["t"] | NAN;
  g_stats.cpu_l = doc["cpu"]["l"] | NAN;
  g_stats.cpu_c = doc["cpu"]["c"] | NAN;
  g_stats.g0_t  = doc["gpu0"]["t"] | NAN;
  g_stats.g0_l  = doc["gpu0"]["l"] | NAN;
  g_stats.g0_v  = doc["gpu0"]["v"] | NAN;
  g_stats.g1_t  = doc["gpu1"]["t"] | NAN;
  g_stats.g1_l  = doc["gpu1"]["l"] | NAN;
  g_stats.g1_v  = doc["gpu1"]["v"] | NAN;
  copy_str(g_stats.g0_n, sizeof(g_stats.g0_n), doc["gpu0"]["n"]);
  copy_str(g_stats.g1_n, sizeof(g_stats.g1_n), doc["gpu1"]["n"]);
  g_stats.ram_u = doc["ram"]["u"] | NAN;
  g_stats.ram_t = doc["ram"]["t"] | NAN;
  g_stats.ram_l = doc["ram"]["l"] | NAN;
  g_stats.net_u = doc["net"]["u"] | NAN;
  g_stats.net_d = doc["net"]["d"] | NAN;
  g_stats.bat_p = doc["bat"]["p"] | NAN;
  g_stats.bat_w = doc["bat"]["w"] | NAN;
  g_stats.bat_chg = doc["bat"]["c"] | false;
  g_stats.dsk_t = doc["dsk"]["t"] | NAN;
  g_stats.dsk_l = doc["dsk"]["l"] | NAN;
  g_stats.vol_p = doc["vol"]["p"] | NAN;
  g_stats.vol_m = doc["vol"]["m"] | false;
  // An older agent sends no "clk"/"dat". Keep the last good values ticking
  // rather than dropping the clock to "--:--:--" on every packet.
  if (clk >= 0) { g_stats.clk_s = clk; g_stats.clk_ms = millis(); }
  if (dat) { strncpy(g_stats.dat, dat, sizeof(g_stats.dat) - 1);
             g_stats.dat[sizeof(g_stats.dat) - 1] = '\0'; }
  g_stats.updated_ms  = millis();
  g_stats.ever_linked = true;
  xSemaphoreGive(g_mux);
}

// ===========================================================================
// Link task -- CORE 0
// ===========================================================================

#if MODE == MODE_USB

static char rx_buf[RX_MAX];
static size_t rx_len = 0;

static void link_task(void *arg) {
  for (;;) {
    TxLine l;
    while (xQueueReceive(g_tx_q, &l, 0) == pdTRUE) Serial.println(l.s);

    while (Serial.available()) {
      char c = (char)Serial.read();
      if (c == '\n' || c == '\r') {
        if (rx_len) { rx_buf[rx_len] = '\0';
                      if (rx_buf[0] == '{') apply_json(rx_buf);
                      rx_len = 0; }
      } else if (rx_len < RX_MAX - 1) rx_buf[rx_len++] = c;
      else { rx_len = 0; rx_over++; }
    }
    vTaskDelay(pdMS_TO_TICKS(15));
  }
}

#elif MODE == MODE_WIFI

static void send_line(const char *line) {
  HTTPClient http;
  char url[96], body[80];
  bool vol = (strncmp(line, "SETVOL:", 7) == 0);
  snprintf(url, sizeof(url), "http://%s:%d/%s", AGENT_HOST, AGENT_PORT,
           vol ? "volume" : "action");
  if (vol) snprintf(body, sizeof(body), "{\"level\":%s}", line + 7);
  else     snprintf(body, sizeof(body), "{\"action\":\"%s\"}", line + 7);
  http.begin(url);
  http.setTimeout(2000);
  http.addHeader("Content-Type", "application/json");
  http.POST((uint8_t *)body, strlen(body));
  http.end();
}

static void link_task(void *arg) {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t last = 0;
  for (;;) {
    bool up = (WiFi.status() == WL_CONNECTED);
    if (xSemaphoreTake(g_mux, pdMS_TO_TICKS(20)) == pdTRUE) {
      g_stats.net_up = up; xSemaphoreGive(g_mux);
    }
    TxLine l;
    while (xQueueReceive(g_tx_q, &l, 0) == pdTRUE) if (up) send_line(l.s);

    if (up && millis() - last >= POLL_MS) {
      last = millis();
      HTTPClient http;
      char url[96];
      snprintf(url, sizeof(url), "http://%s:%d/stats", AGENT_HOST, AGENT_PORT);
      http.begin(url); http.setTimeout(2000); http.setReuse(true);
      if (http.GET() == HTTP_CODE_OK) { String p = http.getString(); apply_json(p.c_str()); }
      http.end();
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

#else

static void link_task(void *arg) {
  for (;;) {
    TxLine l;
    while (xQueueReceive(g_tx_q, &l, 0) == pdTRUE) Serial.printf("#smoke %s\n", l.s);
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

#endif

// ===========================================================================

void setup() {
#ifdef DEV_DEVICE_INIT
  DEV_DEVICE_INIT();
#endif
  // MUST come before Serial.begin(). The default UART RX buffer is 256 bytes,
  // and the stats payload is now ~470 -- a burst larger than the buffer drops
  // its tail, the JSON fails to parse, and the link silently never comes up.
  Serial.setRxBufferSize(4096);
  Serial.begin(115200);
  Serial.println("#boot pc_monitor");

  g_mux  = xSemaphoreCreateMutex();
  g_tx_q = xQueueCreate(12, sizeof(TxLine));

  // I2C + expander reset. Order is not negotiable -- get it wrong and you get
  // a backlit but blank panel, which looks like a code bug and isn't.
  Wire.begin(47, 48);
  expander->pinMode(5, OUTPUT);
  expander->pinMode(6, OUTPUT);
  expander->digitalWrite(6, LOW);  delay(200);
  expander->digitalWrite(5, LOW);  delay(200);
  expander->digitalWrite(5, HIGH); delay(200);

  if (!gfx->begin()) Serial.println("#gfx->begin() failed");
  gfx->fillScreen(RGB565_BLACK);        // the only fillScreen in this sketch

  GT911.setPins(-1, -1);
  if (!GT911.begin(Wire, GT911_SLAVE_ADDRESS_L, 47, 48)) {
    while (1) { Serial.println("#GT911 not found"); delay(1000); }
  }
  GT911.setMaxTouchPoint(1);

  lv_init();
  lv_tick_set_cb(millis_cb);
#if LV_USE_LOG != 0
  lv_log_register_print_cb(my_print);
#endif

  screenWidth = gfx->width(); screenHeight = gfx->height();
#ifdef DIRECT_RENDER_MODE
  bufSize = screenWidth * screenHeight;
#else
  bufSize = screenWidth * 50;
#endif

#if defined(DIRECT_RENDER_MODE) && (defined(CANVAS) || defined(RGB_PANEL) || defined(DSI_PANEL))
  disp_draw_buf = (lv_color_t *)gfx->getFramebuffer();
#else
  disp_draw_buf = (lv_color_t *)heap_caps_malloc(bufSize * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!disp_draw_buf) disp_draw_buf = (lv_color_t *)heap_caps_malloc(bufSize * 2, MALLOC_CAP_8BIT);
#endif
  if (!disp_draw_buf) { Serial.println("#buffer alloc failed - PSRAM set to OPI?"); return; }

  disp = lv_display_create(screenWidth, screenHeight);
  lv_display_set_flush_cb(disp, my_disp_flush);
#ifdef DIRECT_RENDER_MODE
  lv_display_set_buffers(disp, disp_draw_buf, NULL, bufSize * 2, LV_DISPLAY_RENDER_MODE_DIRECT);
#else
  lv_display_set_buffers(disp, disp_draw_buf, NULL, bufSize * 2, LV_DISPLAY_RENDER_MODE_PARTIAL);
#endif

  lv_indev_t *indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(indev, my_touchpad_read);
  lv_display_add_event_cb(disp, rounder_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);

  build_ui();
  dbg("boot ok");

  lv_timer_create(ui_tick, 500, nullptr);
  lv_timer_create(led_blink, 530, nullptr);   // offset: sync looks robotic
  lv_timer_create(vol_flush, 160, nullptr);

  xTaskCreatePinnedToCore(link_task, "link", 8192, nullptr, 1, nullptr, 0);
  Serial.println("#ready");
}

void loop() {
  lv_task_handler();
#ifdef DIRECT_RENDER_MODE
#if defined(CANVAS) || defined(RGB_PANEL) || defined(DSI_PANEL)
  gfx->flush();
#else
  gfx->draw16bitRGBBitmap(0, 0, (uint16_t *)disp_draw_buf, screenWidth, screenHeight);
#endif
#else
#ifdef CANVAS
  gfx->flush();
#endif
#endif
  delay(5);
}
