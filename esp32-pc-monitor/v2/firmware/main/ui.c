#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "lvgl.h"
#include "src/misc/cache/instance/lv_image_cache.h"   /* lv_image_cache_drop */
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tusb.h"
#include "link.h"
#include "usb_hci.h"
#include "ble_hid.h"
#include "stream.h"
#include "ui.h"

#define C_BG      0x0B0F14
#define C_CARD    0x141A22
#define C_EDGE    0x222B36
#define C_TEXT    0xE6EDF3
#define C_DIM     0x7D8590
#define C_ACCENT  0x22D3EE
#define C_CPU     0x60A5FA
#define C_GPU0    0xF472B6
#define C_GPU1    0x34D399
#define C_MEM     0xFBBF24
#define C_CLAUDE  0xD97757
#define C_OK      0x22C55E
#define C_WARN    0xF59E0B
#define C_BAD     0xEF4444
#define C_SEL     0x0E4F5C

#define HIST 60
/* After a local slider change, ignore the PC's reports until they show the value we set
 * (the PC may still be applying older drag steps), or this long at most. */
#define HOLD_US 5000000
#define VOL_MATCH(a, b) (abs((a) - (b)) <= 1)

/* ======================================================================== state */
typedef struct {
    lv_obj_t *card, *title, *big, *sub1, *sub2, *chart;
    lv_chart_series_t *ser;
} card_t;

typedef struct { lv_obj_t *btn, *img, *lbl; } tile_t;

typedef struct {
    lv_obj_t *row, *name, *val, *slider, *mute;
    int64_t hold_until;
    int last_sent;
} mixrow_t;

#define NTABS 4
static lv_obj_t *s_tv, *s_tabbtn[NTABS], *s_dot, *s_status, *s_clock, *s_date;
static card_t s_cpu, s_gpu[2], s_mem;
static lv_obj_t *s_t_net, *s_t_dsk, *s_t_bat;
static lv_obj_t *s_cl_bar[2], *s_cl_val[2];
/* CLAUDE page */
static lv_obj_t *s_ca_arc[2], *s_ca_pct[2], *s_ca_reset[2], *s_ca_gauges, *s_ca_err, *s_ca_hint;
static lv_obj_t *s_ca_plan, *s_ca_mname, *s_ca_mbar, *s_ca_mval, *s_ca_mreset, *s_ca_upd;
static tile_t s_ca_logo;
static lv_obj_t *s_ota_box, *s_ota_bar, *s_ota_lbl;

static tile_t s_short[5];
static tile_t s_launch[DECK_MAX_BUTTONS];
static lv_obj_t *s_launch_box, *s_launch_hint;

static lv_obj_t *s_vol_slider, *s_vol_label, *s_mute_btn, *s_mute_lbl;
static lv_obj_t *s_aud_list, *s_aud_hint;
static lv_obj_t *s_mix_list, *s_mix_hint;
static mixrow_t s_mix[DECK_MAX_MIX];

static lv_image_dsc_t s_icon_dsc[DECK_ICON_SLOTS];
static lv_obj_t *s_icon_img[DECK_ICON_SLOTS];      /* image object showing each slot (or NULL) */

static deck_model_t s_m;                            /* UI-thread copy of the model */
static uint32_t s_seen_seq, s_seen_aud = (uint32_t)-1, s_seen_btn = (uint32_t)-1,
                s_seen_mix = (uint32_t)-1, s_seen_icon = (uint32_t)-1;
static int64_t s_vol_hold_until;
static int s_last_sent_vol = -1;

static void show(lv_obj_t *o, bool on);
static void select_tab(int i);
static void on_tab(lv_event_t *e);

/* ======================================================================== helpers */
static lv_obj_t *panel(lv_obj_t *parent, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_border_color(o, lv_color_hex(C_EDGE), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_radius(o, 14, 0);
    lv_obj_set_style_pad_all(o, 12, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *txt)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, txt);
    return l;
}

static void style_button(lv_obj_t *b, uint32_t color)
{
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_radius(b, 12, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_ACCENT), LV_STATE_PRESSED);
}

static lv_obj_t *button(lv_obj_t *parent, int w, int h, const char *txt, const lv_font_t *font,
                        uint32_t color, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    style_button(b, color);
    lv_obj_t *l = label(b, font, C_TEXT, txt);
    lv_obj_center(l);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    return b;
}

/* Icon tile: real app icon (when the companion has sent it) above a label. */
static tile_t tile(lv_obj_t *parent, int w, int h, const char *txt, const lv_font_t *font,
                   lv_event_cb_t cb, void *ud)
{
    tile_t t;
    t.btn = lv_button_create(parent);
    lv_obj_set_size(t.btn, w, h);
    style_button(t.btn, C_EDGE);
    lv_obj_remove_flag(t.btn, LV_OBJ_FLAG_SCROLLABLE);
    t.img = lv_image_create(t.btn);
    lv_obj_align(t.img, LV_ALIGN_TOP_MID, 0, (h - 48 - 22) / 2);
    lv_obj_add_flag(t.img, LV_OBJ_FLAG_HIDDEN);
    t.lbl = label(t.btn, font, C_TEXT, txt);
    lv_obj_center(t.lbl);
    if (cb) lv_obj_add_event_cb(t.btn, cb, LV_EVENT_CLICKED, ud);
    return t;
}

static void tile_bind_icon(tile_t *t, int slot)
{
    s_icon_img[slot] = t->img;
    const uint8_t *px = s_m.icon[slot];
    if (!px) {
        lv_obj_add_flag(t->img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_center(t->lbl);
        return;
    }
    lv_image_dsc_t *d = &s_icon_dsc[slot];
    lv_image_cache_drop(d);
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565A8;
    d->header.w = DECK_ICON_SIZE;
    d->header.h = DECK_ICON_SIZE;
    d->header.stride = DECK_ICON_SIZE * 2;
    d->data_size = DECK_ICON_BYTES;
    d->data = px;
    lv_image_set_src(t->img, NULL);
    lv_image_set_src(t->img, d);
    lv_obj_remove_flag(t->img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(t->lbl, LV_ALIGN_BOTTOM_MID, 0, -2);
}

static void fmt(char *buf, size_t n, const char *f, float v)
{
    if (isnan(v)) strlcpy(buf, "--", n);
    else snprintf(buf, n, f, v);
}

static lv_obj_t *slider(lv_obj_t *parent, int w)
{
    lv_obj_t *s = lv_slider_create(parent);
    lv_obj_set_size(s, w, 14);
    lv_slider_set_range(s, 0, 100);
    lv_obj_set_style_bg_color(s, lv_color_hex(0x2B3644), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, lv_color_hex(C_TEXT), LV_PART_KNOB);
    lv_obj_set_style_pad_all(s, 7, LV_PART_KNOB);
    lv_obj_set_ext_click_area(s, 18);
    return s;
}

/* ======================================================================== system page */
static void make_card(card_t *c, lv_obj_t *parent, const char *title, uint32_t color)
{
    c->card = panel(parent, 384, 164);
    c->title = label(c->card, &lv_font_montserrat_16, color, title);
    lv_obj_align(c->title, LV_ALIGN_TOP_LEFT, 0, 0);
    c->big = label(c->card, &lv_font_montserrat_40, C_TEXT, "--");
    lv_obj_align(c->big, LV_ALIGN_TOP_LEFT, 0, 24);
    c->sub1 = label(c->card, &lv_font_montserrat_16, C_TEXT, "");
    lv_obj_align(c->sub1, LV_ALIGN_BOTTOM_LEFT, 0, -22);
    c->sub2 = label(c->card, &lv_font_montserrat_14, C_DIM, "");
    lv_obj_align(c->sub2, LV_ALIGN_BOTTOM_LEFT, 0, 0);

    c->chart = lv_chart_create(c->card);
    lv_obj_set_size(c->chart, 190, 112);
    lv_obj_align(c->chart, LV_ALIGN_RIGHT_MID, 0, 6);
    lv_chart_set_type(c->chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(c->chart, HIST);
    lv_chart_set_axis_range(c->chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_chart_set_div_line_count(c->chart, 3, 0);
    lv_obj_set_style_bg_opa(c->chart, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(c->chart, 0, 0);
    lv_obj_set_style_pad_all(c->chart, 0, 0);
    lv_obj_set_style_line_color(c->chart, lv_color_hex(C_EDGE), LV_PART_MAIN);
    lv_obj_set_style_line_width(c->chart, 2, LV_PART_ITEMS);
    lv_obj_set_style_size(c->chart, 0, 0, LV_PART_INDICATOR);
    c->ser = lv_chart_add_series(c->chart, lv_color_hex(color), LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_all_values(c->chart, c->ser, LV_CHART_POINT_NONE);
}

static void push(card_t *c, float v)
{
    lv_chart_set_next_value(c->chart, c->ser, isnan(v) ? LV_CHART_POINT_NONE : (int32_t)v);
}

static lv_obj_t *make_tile(lv_obj_t *parent, const char *title, int w)
{
    lv_obj_t *p = panel(parent, w, 74);
    lv_obj_set_style_pad_all(p, 10, 0);
    lv_obj_t *t = label(p, &lv_font_montserrat_12, C_DIM, title);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_t *v = label(p, &lv_font_montserrat_16, C_TEXT, "--");
    lv_obj_align(v, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    return v;
}

static void make_claude(lv_obj_t *parent)
{
    lv_obj_t *p = panel(parent, 310, 74);
    lv_obj_set_style_pad_all(p, 10, 0);
    lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(p, on_tab, LV_EVENT_CLICKED, (void *)(intptr_t)3);
    lv_obj_t *t = label(p, &lv_font_montserrat_12, C_CLAUDE, "CLAUDE  " LV_SYMBOL_RIGHT);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 0, 0);
    static const char *names[2] = { "SESSION", "WEEKLY" };
    for (int i = 0; i < 2; i++) {
        int y = 18 + i * 20;
        lv_obj_t *n = label(p, &lv_font_montserrat_12, C_DIM, names[i]);
        lv_obj_align(n, LV_ALIGN_TOP_LEFT, 0, y);
        lv_obj_t *b = lv_bar_create(p);
        lv_obj_set_size(b, 96, 8);
        lv_bar_set_range(b, 0, 100);
        lv_obj_align(b, LV_ALIGN_TOP_LEFT, 64, y + 4);
        lv_obj_set_style_bg_color(b, lv_color_hex(C_EDGE), LV_PART_MAIN);
        lv_obj_set_style_bg_color(b, lv_color_hex(C_CLAUDE), LV_PART_INDICATOR);
        s_cl_bar[i] = b;
        s_cl_val[i] = label(p, &lv_font_montserrat_14, C_TEXT, "--");
        lv_obj_align(s_cl_val[i], LV_ALIGN_TOP_LEFT, 170, y - 1);
    }
}

static void build_system(lv_obj_t *tab)
{
    lv_obj_set_flex_flow(tab, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_all(tab, 8, 0);
    lv_obj_set_style_pad_gap(tab, 8, 0);
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);
    make_card(&s_cpu, tab, "CPU", C_CPU);
    make_card(&s_mem, tab, "MEMORY", C_MEM);
    make_card(&s_gpu[0], tab, "GPU 0", C_GPU0);
    make_card(&s_gpu[1], tab, "GPU 1", C_GPU1);
    s_t_net = make_tile(tab, "NETWORK", 150);
    s_t_dsk = make_tile(tab, "DISK", 150);
    s_t_bat = make_tile(tab, "BATTERY", 150);
    make_claude(tab);
}

/* ======================================================================== control page */
static void on_consumer(lv_event_t *e) { hci_consumer((uint16_t)(uintptr_t)lv_event_get_user_data(e)); }

typedef struct { uint8_t mods, key; const char *label; } combo_t;
static const combo_t k_short[5] = {
    { KEYBOARD_MODIFIER_LEFTCTRL | KEYBOARD_MODIFIER_LEFTSHIFT, HID_KEY_ESCAPE, "Task Mgr" },
    { KEYBOARD_MODIFIER_LEFTGUI, HID_KEY_E, "Explorer" },
    { KEYBOARD_MODIFIER_LEFTGUI, HID_KEY_D, "Desktop" },
    { KEYBOARD_MODIFIER_LEFTGUI | KEYBOARD_MODIFIER_LEFTSHIFT, HID_KEY_S, "Snip" },
    { KEYBOARD_MODIFIER_LEFTGUI, HID_KEY_L, "Lock" },
};
static const combo_t k_soundpick = { KEYBOARD_MODIFIER_LEFTGUI | KEYBOARD_MODIFIER_LEFTCTRL, HID_KEY_V, "" };

static void on_combo(lv_event_t *e)
{
    const combo_t *c = lv_event_get_user_data(e);
    hci_key_combo(c->mods, c->key);
}

static void on_launch(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= s_m.btn_n) return;
    char b[48];
    snprintf(b, sizeof b, "ACTION:%s", s_m.btn_id[i]);
    hci_send_line(b);
}

static void build_control(lv_obj_t *tab)
{
    lv_obj_set_style_pad_all(tab, 8, 0);
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);

    /* media keys + Windows shortcuts: keystrokes, work with no software on the PC */
    lv_obj_t *mp = panel(tab, 784, 122);
    lv_obj_align(mp, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_flex_flow(mp, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(mp, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(mp, 10, 0);
    button(mp, 86, 98, LV_SYMBOL_PREV, &lv_font_montserrat_28, C_EDGE, on_consumer,
           (void *)(uintptr_t)HID_USAGE_CONSUMER_SCAN_PREVIOUS_TRACK);
    button(mp, 86, 98, LV_SYMBOL_PLAY, &lv_font_montserrat_28, C_EDGE, on_consumer,
           (void *)(uintptr_t)HID_USAGE_CONSUMER_PLAY_PAUSE);
    button(mp, 86, 98, LV_SYMBOL_NEXT, &lv_font_montserrat_28, C_EDGE, on_consumer,
           (void *)(uintptr_t)HID_USAGE_CONSUMER_SCAN_NEXT_TRACK);
    for (int i = 0; i < 5; i++)
        s_short[i] = tile(mp, 86, 98, k_short[i].label, &lv_font_montserrat_12, on_combo, (void *)&k_short[i]);

    /* launchers: configured in the companion's config.json */
    lv_obj_t *lp = panel(tab, 784, 296);
    lv_obj_align(lp, LV_ALIGN_TOP_MID, 0, 130);
    lv_obj_t *lt = label(lp, &lv_font_montserrat_12, C_DIM, "LAUNCHERS");
    lv_obj_align(lt, LV_ALIGN_TOP_LEFT, 0, 0);
    s_launch_box = lv_obj_create(lp);
    lv_obj_remove_style_all(s_launch_box);
    lv_obj_set_size(s_launch_box, 760, 252);
    lv_obj_align(s_launch_box, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_flex_flow(s_launch_box, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(s_launch_box, 12, 0);
    lv_obj_set_style_pad_row(s_launch_box, 12, 0);
    s_launch_hint = label(lp, &lv_font_montserrat_16, C_DIM,
                          "Launchers appear here when the P4 Deck companion is running on the PC.");
    lv_obj_center(s_launch_hint);
}

static void rebuild_launchers(void)
{
    for (int i = 0; i < DECK_MAX_BUTTONS; i++) s_icon_img[i] = NULL;
    lv_obj_clean(s_launch_box);
    for (int i = 0; i < s_m.btn_n; i++) {
        s_launch[i] = tile(s_launch_box, 181, 120, s_m.btn_label[i], &lv_font_montserrat_16,
                           on_launch, (void *)(intptr_t)i);
        tile_bind_icon(&s_launch[i], i);
    }
}

/* ======================================================================== audio page */
static void send_vol(int v)
{
    if (v == s_last_sent_vol) return;
    char b[16];
    snprintf(b, sizeof b, "SETVOL:%d", v);
    hci_send_line(b);
    s_last_sent_vol = v;
}

static void on_vol(lv_event_t *e)
{
    int v = lv_slider_get_value(s_vol_slider);
    lv_label_set_text_fmt(s_vol_label, "%d%%", v);
    s_vol_hold_until = esp_timer_get_time() + HOLD_US;
    static int64_t last;
    int64_t now = esp_timer_get_time();
    if (lv_event_get_code(e) == LV_EVENT_RELEASED || now - last > 80000) { send_vol(v); last = now; }
}

static lv_obj_t *s_aud_btn[DECK_MAX_AUDIO];
static char s_aud_shown[DECK_MAX_AUDIO][48];
static int s_aud_shown_n = -1;

/* Mark one device as the output, on the buttons that are already there. */
static void mark_audio(int cur)
{
    for (int i = 0; i < s_aud_shown_n; i++) {
        lv_obj_set_style_bg_color(s_aud_btn[i], lv_color_hex(i == cur ? C_SEL : C_EDGE), 0);
        lv_label_set_text_fmt(lv_obj_get_child(s_aud_btn[i], 0), "%s  %s",
                              i == cur ? LV_SYMBOL_OK : LV_SYMBOL_AUDIO, s_aud_shown[i]);
    }
}

static void on_audio(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    char b[24];
    snprintf(b, sizeof b, "AUDIO:%d", i);
    hci_send_line(b);
    mark_audio(i);              /* show the choice now; the PC confirms it on its next update */
}

static void on_mix(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    mixrow_t *r = &s_mix[i];
    int v = lv_slider_get_value(r->slider);
    lv_label_set_text_fmt(r->val, "%d%%", v);
    r->hold_until = esp_timer_get_time() + HOLD_US;
    static int64_t last;
    int64_t now = esp_timer_get_time();
    if (v != r->last_sent && (lv_event_get_code(e) == LV_EVENT_RELEASED || now - last > 80000)) {
        char b[32];
        snprintf(b, sizeof b, "MIXVOL:%lu:%d", (unsigned long)s_m.mix_pid[i], v);
        hci_send_line(b);
        r->last_sent = v;
        last = now;
    }
}

static void on_mix_mute(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    char b[24];
    snprintf(b, sizeof b, "MIXMUTE:%lu", (unsigned long)s_m.mix_pid[i]);
    hci_send_line(b);
}

static void build_audio(lv_obj_t *tab)
{
    lv_obj_set_style_pad_all(tab, 8, 0);
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);

    /* master volume */
    lv_obj_t *vp = panel(tab, 784, 92);
    lv_obj_align(vp, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_t *t = label(vp, &lv_font_montserrat_12, C_ACCENT, "MASTER VOLUME");
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 0, -4);
    s_vol_label = label(vp, &lv_font_montserrat_20, C_TEXT, "--");
    lv_obj_align(s_vol_label, LV_ALIGN_TOP_LEFT, 0, 22);
    lv_obj_t *minus = button(vp, 56, 52, LV_SYMBOL_MINUS, &lv_font_montserrat_16, C_EDGE, on_consumer,
                             (void *)(uintptr_t)HID_USAGE_CONSUMER_VOLUME_DECREMENT);
    lv_obj_align(minus, LV_ALIGN_LEFT_MID, 70, 4);
    s_vol_slider = slider(vp, 420);
    lv_obj_align(s_vol_slider, LV_ALIGN_LEFT_MID, 150, 4);
    lv_obj_add_event_cb(s_vol_slider, on_vol, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_vol_slider, on_vol, LV_EVENT_RELEASED, NULL);
    lv_obj_t *plus = button(vp, 56, 52, LV_SYMBOL_PLUS, &lv_font_montserrat_16, C_EDGE, on_consumer,
                            (void *)(uintptr_t)HID_USAGE_CONSUMER_VOLUME_INCREMENT);
    lv_obj_align(plus, LV_ALIGN_LEFT_MID, 594, 4);
    s_mute_btn = button(vp, 100, 52, "", &lv_font_montserrat_16, C_EDGE, on_consumer,
                        (void *)(uintptr_t)HID_USAGE_CONSUMER_MUTE);
    s_mute_lbl = lv_obj_get_child(s_mute_btn, 0);
    lv_obj_align(s_mute_btn, LV_ALIGN_RIGHT_MID, 0, 4);

    /* output devices */
    lv_obj_t *op = panel(tab, 300, 328);
    lv_obj_align(op, LV_ALIGN_TOP_LEFT, 0, 100);
    lv_obj_t *ot = label(op, &lv_font_montserrat_12, C_ACCENT, "OUTPUT DEVICE");
    lv_obj_align(ot, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_t *pick = button(op, 44, 32, LV_SYMBOL_SETTINGS, &lv_font_montserrat_16, C_EDGE, on_combo,
                            (void *)&k_soundpick);
    lv_obj_align(pick, LV_ALIGN_TOP_RIGHT, 0, -8);
    s_aud_list = lv_obj_create(op);
    lv_obj_remove_style_all(s_aud_list);
    lv_obj_set_size(s_aud_list, 276, 268);
    lv_obj_align(s_aud_list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_flex_flow(s_aud_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_gap(s_aud_list, 8, 0);
    lv_obj_add_flag(s_aud_list, LV_OBJ_FLAG_SCROLLABLE);
    s_aud_hint = label(op, &lv_font_montserrat_14, C_DIM, "Needs the companion.\n" LV_SYMBOL_SETTINGS " opens the Windows picker.");
    lv_obj_center(s_aud_hint);

    /* per-app volume mixer */
    lv_obj_t *mp = panel(tab, 476, 328);
    lv_obj_align(mp, LV_ALIGN_TOP_RIGHT, 0, 100);
    lv_obj_t *mt = label(mp, &lv_font_montserrat_12, C_ACCENT, "VOLUME MIXER");
    lv_obj_align(mt, LV_ALIGN_TOP_LEFT, 0, 0);
    s_mix_list = lv_obj_create(mp);
    lv_obj_remove_style_all(s_mix_list);
    lv_obj_set_size(s_mix_list, 452, 280);
    lv_obj_align(s_mix_list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_flex_flow(s_mix_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_gap(s_mix_list, 8, 0);
    lv_obj_add_flag(s_mix_list, LV_OBJ_FLAG_SCROLLABLE);
    s_mix_hint = label(mp, &lv_font_montserrat_14, C_DIM, "Apps playing sound appear here\nwhen the companion is running.");
    lv_obj_center(s_mix_hint);
}

static void rebuild_audio(void)
{
    /* Only the selection changed: restyle in place. Deleting the buttons would drop a tap that
     * is in progress (its button vanishes between press and release). */
    bool same = s_aud_shown_n == s_m.aud_n;
    for (int i = 0; same && i < s_m.aud_n; i++) same = !strcmp(s_aud_shown[i], s_m.aud[i]);
    if (same) { mark_audio(s_m.aud_cur); return; }

    lv_obj_clean(s_aud_list);
    s_aud_shown_n = s_m.aud_n;
    for (int i = 0; i < s_m.aud_n; i++) {
        strlcpy(s_aud_shown[i], s_m.aud[i], sizeof s_aud_shown[i]);
        lv_obj_t *b = button(s_aud_list, 276, 52, "", &lv_font_montserrat_14, C_EDGE,
                             on_audio, (void *)(intptr_t)i);
        lv_obj_t *l = lv_obj_get_child(b, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_width(l, 250);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
        s_aud_btn[i] = b;
    }
    mark_audio(s_m.aud_cur);
}

static void rebuild_mixer(void)
{
    lv_obj_clean(s_mix_list);
    for (int i = 0; i < s_m.mix_n; i++) {
        mixrow_t *r = &s_mix[i];
        r->hold_until = 0;
        r->last_sent = -1;
        r->row = lv_obj_create(s_mix_list);
        lv_obj_remove_style_all(r->row);
        lv_obj_set_size(r->row, 452, 60);
        lv_obj_remove_flag(r->row, LV_OBJ_FLAG_SCROLLABLE);
        r->name = label(r->row, &lv_font_montserrat_14, C_TEXT, s_m.mix_name[i]);
        lv_label_set_long_mode(r->name, LV_LABEL_LONG_DOT);
        lv_obj_set_width(r->name, 300);
        lv_obj_align(r->name, LV_ALIGN_TOP_LEFT, 0, 0);
        r->val = label(r->row, &lv_font_montserrat_14, C_DIM, "");
        lv_obj_align(r->val, LV_ALIGN_TOP_RIGHT, -72, 0);
        r->slider = slider(r->row, 350);
        lv_obj_align(r->slider, LV_ALIGN_BOTTOM_LEFT, 8, -10);
        lv_obj_add_event_cb(r->slider, on_mix, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)i);
        lv_obj_add_event_cb(r->slider, on_mix, LV_EVENT_RELEASED, (void *)(intptr_t)i);
        r->mute = button(r->row, 60, 48, LV_SYMBOL_VOLUME_MAX, &lv_font_montserrat_16, C_EDGE,
                         on_mix_mute, (void *)(intptr_t)i);
        lv_obj_align(r->mute, LV_ALIGN_RIGHT_MID, 0, 0);
    }
}

static void update_mixer(void)
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < s_m.mix_n; i++) {
        mixrow_t *r = &s_mix[i];
        if (r->hold_until && VOL_MATCH(s_m.mix_vol[i], lv_slider_get_value(r->slider))) r->hold_until = 0;
        if (!lv_obj_has_state(r->slider, LV_STATE_PRESSED) && now > r->hold_until) {
            lv_slider_set_value(r->slider, s_m.mix_vol[i], LV_ANIM_OFF);
            lv_label_set_text_fmt(r->val, "%d%%", s_m.mix_vol[i]);
            r->last_sent = s_m.mix_vol[i];
        }
        lv_obj_set_style_bg_color(r->mute, lv_color_hex(s_m.mix_mute[i] ? C_BAD : C_EDGE), 0);
        lv_label_set_text(lv_obj_get_child(r->mute, 0), s_m.mix_mute[i] ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);
    }
}


/* ======================================================================== claude page */
static lv_obj_t *gauge(lv_obj_t *parent, int x, const char *title, int i)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, 230, 290);
    lv_obj_align(box, LV_ALIGN_TOP_LEFT, x, 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *a = lv_arc_create(box);
    lv_obj_set_size(a, 210, 210);
    lv_obj_align(a, LV_ALIGN_TOP_MID, 0, 0);
    lv_arc_set_bg_angles(a, 135, 45);
    lv_arc_set_range(a, 0, 100);
    lv_arc_set_value(a, 0);
    lv_obj_remove_style(a, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(a, 18, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, 18, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(a, lv_color_hex(C_EDGE), LV_PART_MAIN);
    lv_obj_set_style_arc_color(a, lv_color_hex(C_CLAUDE), LV_PART_INDICATOR);
    s_ca_arc[i] = a;

    s_ca_pct[i] = label(box, &lv_font_montserrat_40, C_TEXT, "--");
    lv_obj_align_to(s_ca_pct[i], a, LV_ALIGN_CENTER, 0, -6);
    lv_obj_t *u = label(box, &lv_font_montserrat_14, C_DIM, "used");
    lv_obj_align_to(u, a, LV_ALIGN_CENTER, 0, 30);

    lv_obj_t *t = label(box, &lv_font_montserrat_16, C_TEXT, title);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 214);
    s_ca_reset[i] = label(box, &lv_font_montserrat_14, C_DIM, "");
    lv_obj_align(s_ca_reset[i], LV_ALIGN_TOP_MID, 0, 240);
    return box;
}

static void build_claude(lv_obj_t *tab)
{
    lv_obj_set_style_pad_all(tab, 8, 0);
    lv_obj_remove_flag(tab, LV_OBJ_FLAG_SCROLLABLE);

    /* main card: two usage gauges */
    lv_obj_t *mc = panel(tab, 528, 420);
    lv_obj_align(mc, LV_ALIGN_TOP_LEFT, 0, 0);
    s_ca_logo.btn = mc;
    s_ca_logo.img = lv_image_create(mc);
    lv_obj_align(s_ca_logo.img, LV_ALIGN_TOP_LEFT, 0, -2);
    lv_obj_add_flag(s_ca_logo.img, LV_OBJ_FLAG_HIDDEN);
    s_ca_logo.lbl = label(mc, &lv_font_montserrat_28, C_TEXT, "Claude");
    lv_obj_align(s_ca_logo.lbl, LV_ALIGN_TOP_LEFT, 58, 6);
    s_ca_plan = label(mc, &lv_font_montserrat_14, C_CLAUDE, "");
    lv_obj_align(s_ca_plan, LV_ALIGN_TOP_RIGHT, 0, 14);

    s_ca_gauges = lv_obj_create(mc);
    lv_obj_remove_style_all(s_ca_gauges);
    lv_obj_set_size(s_ca_gauges, 504, 300);
    lv_obj_align(s_ca_gauges, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_remove_flag(s_ca_gauges, LV_OBJ_FLAG_SCROLLABLE);
    gauge(s_ca_gauges, 8, "SESSION  (5 hours)", 0);
    gauge(s_ca_gauges, 266, "WEEKLY  (7 days)", 1);

    s_ca_err = label(mc, &lv_font_montserrat_28, C_TEXT, "");
    lv_obj_align(s_ca_err, LV_ALIGN_CENTER, 0, -10);
    s_ca_hint = label(mc, &lv_font_montserrat_16, C_DIM, "");
    lv_obj_set_style_text_align(s_ca_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_ca_hint, LV_ALIGN_CENTER, 0, 44);

    /* right column: per-model weekly limit + status */
    lv_obj_t *mp = panel(tab, 248, 200);
    lv_obj_align(mp, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_t *t = label(mp, &lv_font_montserrat_12, C_CLAUDE, "CLAUDE CODE SESSION");
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 0, 0);
    s_ca_mname = label(mp, &lv_font_montserrat_20, C_TEXT, "--");
    lv_obj_align(s_ca_mname, LV_ALIGN_TOP_LEFT, 0, 30);
    s_ca_mval = label(mp, &lv_font_montserrat_40, C_TEXT, "");
    lv_obj_align(s_ca_mval, LV_ALIGN_TOP_LEFT, 0, 60);
    s_ca_mbar = lv_bar_create(mp);
    lv_obj_set_size(s_ca_mbar, 224, 10);
    lv_bar_set_range(s_ca_mbar, 0, 100);
    lv_obj_set_style_bg_color(s_ca_mbar, lv_color_hex(C_EDGE), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ca_mbar, lv_color_hex(C_CLAUDE), LV_PART_INDICATOR);
    lv_obj_align(s_ca_mbar, LV_ALIGN_TOP_LEFT, 0, 118);
    s_ca_mreset = label(mp, &lv_font_montserrat_14, C_DIM, "");
    lv_obj_align(s_ca_mreset, LV_ALIGN_TOP_LEFT, 0, 140);

    lv_obj_t *sp = panel(tab, 248, 212);
    lv_obj_align(sp, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_t *st = label(sp, &lv_font_montserrat_12, C_CLAUDE, "STATUS");
    lv_obj_align(st, LV_ALIGN_TOP_LEFT, 0, 0);
    s_ca_upd = label(sp, &lv_font_montserrat_16, C_TEXT, "--");
    lv_obj_align(s_ca_upd, LV_ALIGN_TOP_LEFT, 0, 28);
    lv_obj_t *n = label(sp, &lv_font_montserrat_14, C_DIM,
                        "Same numbers as /usage.\nChecked through Claude Code\nevery few minutes; no login.");
    lv_obj_align(n, LV_ALIGN_BOTTOM_LEFT, 0, 0);
}

static uint32_t usage_color(float v) { return v >= 90 ? C_BAD : v >= 70 ? C_WARN : C_CLAUDE; }

static const char *err_hint(const char *e)
{
    if (!strcmp(e, "no data")) return "Send a message in Claude Code.\nThe limits appear after its reply.";
    if (!strcmp(e, "no login")) return "Sign in to Claude Code on this PC\n(run  claude  once in a terminal).";
    if (!strcmp(e, "open Claude")) return "The login has expired.\nOpen Claude Code to refresh it.";
    if (!strcmp(e, "offline")) return "The PC can't reach Anthropic.\nRetrying every minute.";
    if (!strcmp(e, "HTTP 429")) return "Rate limited by the server.\nRetrying shortly.";
    if (!strcmp(e, "waiting")) return "Fetching usage...";
    return "See the P4 Deck log on the PC.";
}

static void refresh_claude_page(bool alive)
{
    bool err = !alive || s_m.cl_err[0] || (isnan(s_m.cl_s) && isnan(s_m.cl_w));
    const char *e = !alive ? "PC not linked" : s_m.cl_err[0] ? s_m.cl_err : "waiting";
    show(s_ca_gauges, !err);
    show(s_ca_err, err);
    show(s_ca_hint, err);
    if (err) {
        lv_label_set_text(s_ca_err, !strcmp(e, "no data") ? "Waiting for Claude Code" : e);
        lv_label_set_text(s_ca_hint, alive ? err_hint(e) : "Connect the board to the PC\nrunning the P4 Deck companion.");
    }
    float v[2] = { s_m.cl_s, s_m.cl_w };
    for (int i = 0; i < 2; i++) {
        bool ok = !err && !isnan(v[i]);
        lv_arc_set_value(s_ca_arc[i], ok ? (int32_t)v[i] : 0);
        lv_obj_set_style_arc_color(s_ca_arc[i], lv_color_hex(ok ? usage_color(v[i]) : C_EDGE), LV_PART_INDICATOR);
        if (ok) lv_label_set_text_fmt(s_ca_pct[i], "%.0f%%", v[i]);
        else lv_label_set_text(s_ca_pct[i], "--");
        const char *r = i ? s_m.cl_wr : s_m.cl_sr;
        if (r[0]) lv_label_set_text_fmt(s_ca_reset[i], i ? "resets %s" : "resets in %s", r);
        else lv_label_set_text(s_ca_reset[i], "");
    }
    lv_label_set_text(s_ca_plan, alive ? s_m.cl_plan : "");
    bool m = alive && !s_m.cl_err[0] && !isnan(s_m.cl_m);
    lv_label_set_text(s_ca_mname, m && s_m.cl_mn[0] ? s_m.cl_mn : "--");
    if (m) lv_label_set_text_fmt(s_ca_mval, "%.0f%%", s_m.cl_m);
    else lv_label_set_text(s_ca_mval, "");
    lv_bar_set_value(s_ca_mbar, m ? (int32_t)s_m.cl_m : 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_ca_mbar, lv_color_hex(m ? usage_color(s_m.cl_m) : C_EDGE), LV_PART_INDICATOR);
    lv_label_set_text(s_ca_mreset, m ? "of the context window used" : "No session reported yet");
    if (alive && s_m.cl_upd[0]) lv_label_set_text_fmt(s_ca_upd, LV_SYMBOL_REFRESH "  Last report %s", s_m.cl_upd);
    else lv_label_set_text(s_ca_upd, alive ? "Not updated yet" : "PC not linked");
}

/* ======================================================================== screenshots */
/* The companion sends SHOT:<page>; we switch page, let it render, snapshot the screen and send
 * "IMG" page(1) w(2) h(2) + RGB565 little-endian pixels. Used to make the documentation images. */
static int s_shot_page = -1, s_shot_wait;
static uint8_t *s_shot_buf;
static size_t s_shot_len;

static void shot_send_task(void *arg)
{
    hci_send_blob(s_shot_buf, s_shot_len);
    heap_caps_free(s_shot_buf);
    s_shot_buf = NULL;
    vTaskDelete(NULL);
}

static void shot_step(void)
{
    if (s_shot_page < 0) {
        int p = link_take_shot_request();
        if (p >= 0 && p < NTABS && !s_shot_buf) { select_tab(p); s_shot_page = p; s_shot_wait = 3; }
        else if (p >= NTABS) select_tab(0);
        return;
    }
    if (--s_shot_wait > 0) return;
    int page = s_shot_page;
    s_shot_page = -1;
    lv_draw_buf_t *db = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
    if (!db) { hci_send_line("SHOTERR"); return; }
    uint32_t w = db->header.w, h = db->header.h;
    s_shot_len = 6 + w * h * 2;
    s_shot_buf = heap_caps_malloc(s_shot_len, MALLOC_CAP_SPIRAM);
    if (s_shot_buf) {
        uint8_t *o = s_shot_buf;
        o[0] = 'I'; o[1] = 'M'; o[2] = 'G'; o[3] = (uint8_t)page;
        o[4] = w & 0xFF; o[5] = w >> 8;
        s_shot_buf[3] = page;
        /* header: IMG page wlo whi ... height follows from length */
        for (uint32_t y = 0; y < h; y++)
            memcpy(o + 6 + y * w * 2, db->data + y * db->header.stride, w * 2);
        xTaskCreatePinnedToCore(shot_send_task, "shot", 4096, NULL, 3, NULL, 0);
    }
    lv_draw_buf_destroy(db);
}

/* ======================================================================== top bar */
static void select_tab(int i)
{
    lv_tabview_set_active(s_tv, i, LV_ANIM_OFF);
    for (int k = 0; k < NTABS; k++) {
        if (k == i) lv_obj_add_state(s_tabbtn[k], LV_STATE_CHECKED);
        else lv_obj_remove_state(s_tabbtn[k], LV_STATE_CHECKED);
    }
}

static void on_tab(lv_event_t *e) { select_tab((int)(intptr_t)lv_event_get_user_data(e)); }

static void build_topbar(lv_obj_t *scr)
{
    lv_obj_t *bar = lv_obj_create(scr);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, 800, 44);
    lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);

    lv_obj_t *title = label(bar, &lv_font_montserrat_20, C_TEXT, "P4 DECK");
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 14, 0);

    static const char *names[NTABS] = { "SYSTEM", "CONTROL", "AUDIO", "CLAUDE" };
    for (int i = 0; i < NTABS; i++) {
        lv_obj_t *b = button(bar, 100, 34, names[i], &lv_font_montserrat_16, C_BG, on_tab, (void *)(intptr_t)i);
        lv_obj_set_style_bg_color(b, lv_color_hex(C_EDGE), LV_STATE_CHECKED);
        lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_hex(C_ACCENT), LV_STATE_CHECKED);
        lv_obj_align(b, LV_ALIGN_LEFT_MID, 124 + i * 104, 0);
        s_tabbtn[i] = b;
    }
    lv_obj_add_state(s_tabbtn[0], LV_STATE_CHECKED);

    s_dot = lv_obj_create(bar);
    lv_obj_remove_style_all(s_dot);
    lv_obj_set_size(s_dot, 10, 10);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(C_BAD), 0);
    lv_obj_align(s_dot, LV_ALIGN_LEFT_MID, 552, 0);
    s_status = label(bar, &lv_font_montserrat_12, C_DIM, "NO USB");
    lv_obj_align(s_status, LV_ALIGN_LEFT_MID, 568, 0);

    s_clock = label(bar, &lv_font_montserrat_20, C_TEXT, "--:--:--");
    lv_obj_align(s_clock, LV_ALIGN_RIGHT_MID, -14, -7);
    s_date = label(bar, &lv_font_montserrat_12, C_DIM, "");
    lv_obj_align(s_date, LV_ALIGN_RIGHT_MID, -14, 12);
}

/* ======================================================================== refresh */
static void show(lv_obj_t *o, bool on)
{
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void refresh_claude(void)
{
    float v[2] = { s_m.cl_s, s_m.cl_w };
    const char *r[2] = { s_m.cl_sr, s_m.cl_wr };
    for (int i = 0; i < 2; i++) {
        if (s_m.cl_err[0] || isnan(v[i])) {
            lv_bar_set_value(s_cl_bar[i], 0, LV_ANIM_OFF);
            lv_label_set_text(s_cl_val[i], !s_m.cl_err[0] ? "--" : !strcmp(s_m.cl_err, "no data") ? "waiting" : s_m.cl_err);
            continue;
        }
        lv_bar_set_value(s_cl_bar[i], (int32_t)v[i], LV_ANIM_OFF);
        lv_obj_set_style_bg_color(s_cl_bar[i], lv_color_hex(v[i] >= 90 ? C_BAD : v[i] >= 70 ? C_WARN : C_CLAUDE), LV_PART_INDICATOR);
        lv_label_set_text_fmt(s_cl_val[i], "%.0f%%  %s", v[i], r[i]);
    }
}

static void refresh(lv_timer_t *t)
{
    (void)t;
    link_snapshot(&s_m);
    bool alive = link_companion_alive();
    bool usb = usb_hci_mounted();

    bool bt = ble_hid_connected();
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(alive ? C_OK : (usb || bt) ? C_WARN : C_BAD), 0);
    if (alive) lv_label_set_text(s_status, hci_data_link() == HCI_LINK_BLE ? "PC " LV_SYMBOL_BLUETOOTH " BT" : "PC " LV_SYMBOL_USB " USB");
    else lv_label_set_text(s_status, usb ? "USB ONLY" : bt ? LV_SYMBOL_BLUETOOTH " BT ONLY" : "NO LINK");

    /* firmware update overlay */
    int ota = link_ota_progress();
    show(s_ota_box, ota >= 0);
    if (ota >= 0) {
        lv_bar_set_value(s_ota_bar, ota, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_ota_lbl, ota >= 100 ? "Update installed, restarting..." : "Updating firmware  %d%%", ota);
    }
    lv_label_set_text(s_clock, alive && s_m.clk[0] ? s_m.clk : "--:--:--");
    lv_label_set_text(s_date, alive ? s_m.dat : "");

    char a[32], b[32], c[32];
    if (s_m.stats_seq != s_seen_seq) {
        s_seen_seq = s_m.stats_seq;

        fmt(a, sizeof a, "%.0f%%", s_m.cpu_l); lv_label_set_text(s_cpu.big, a);
        fmt(a, sizeof a, "TEMP %.0f°C", s_m.cpu_t); lv_label_set_text(s_cpu.sub1, a);
        fmt(a, sizeof a, "%.0f MHz", s_m.cpu_c); lv_label_set_text(s_cpu.sub2, a);
        push(&s_cpu, s_m.cpu_l);

        for (int i = 0; i < 2; i++) {
            card_t *g = &s_gpu[i];
            bool off = !s_m.gpu_n[i][0];
            lv_label_set_text(g->title, off ? (i ? "GPU 1  (asleep)" : "GPU 0") : s_m.gpu_n[i]);
            lv_obj_set_style_opa(g->card, off ? LV_OPA_50 : LV_OPA_COVER, 0);
            fmt(a, sizeof a, "%.0f%%", s_m.gpu_l[i]); lv_label_set_text(g->big, a);
            fmt(a, sizeof a, "TEMP %.0f°C", s_m.gpu_t[i]); lv_label_set_text(g->sub1, a);
            fmt(a, sizeof a, "VRAM %.0f MB", s_m.gpu_v[i]); lv_label_set_text(g->sub2, a);
            push(g, s_m.gpu_l[i]);
        }

        fmt(a, sizeof a, "%.0f%%", s_m.ram_l); lv_label_set_text(s_mem.big, a);
        fmt(b, sizeof b, "%.1f", s_m.ram_u); fmt(c, sizeof c, "%.1f GB", s_m.ram_t);
        lv_label_set_text_fmt(s_mem.sub1, "%s / %s", b, c);
        lv_label_set_text(s_mem.sub2, "");
        push(&s_mem, s_m.ram_l);

        fmt(b, sizeof b, "%.0f", s_m.net_u); fmt(c, sizeof c, "%.0f", s_m.net_d);
        lv_label_set_text_fmt(s_t_net, LV_SYMBOL_UP "%s " LV_SYMBOL_DOWN "%s KB/s", b, c);
        fmt(b, sizeof b, "%.0f°C", s_m.dsk_t); fmt(c, sizeof c, "%.0f%%", s_m.dsk_l);
        lv_label_set_text_fmt(s_t_dsk, "%s  %s", b, c);
        fmt(b, sizeof b, "%.0f%%", s_m.bat_p); fmt(c, sizeof c, "%.1fW", s_m.bat_w);
        lv_label_set_text_fmt(s_t_bat, "%s %s%s", b, s_m.bat_c == 1 ? LV_SYMBOL_CHARGE " " : "", c);
        refresh_claude();
    }
    if (!alive) {
        lv_label_set_text(s_cl_val[0], "--");
        lv_label_set_text(s_cl_val[1], "--");
    }

    /* master volume */
    bool dragging = lv_obj_has_state(s_vol_slider, LV_STATE_PRESSED);
    if (alive) lv_obj_remove_state(s_vol_slider, LV_STATE_DISABLED);
    else lv_obj_add_state(s_vol_slider, LV_STATE_DISABLED);
    if (s_m.vol >= 0 && s_vol_hold_until && VOL_MATCH(s_m.vol, lv_slider_get_value(s_vol_slider)))
        s_vol_hold_until = 0;                       /* the PC caught up */
    if (!dragging && esp_timer_get_time() > s_vol_hold_until && s_m.vol >= 0) {
        lv_slider_set_value(s_vol_slider, s_m.vol, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_vol_label, "%d%%", s_m.vol);
        s_last_sent_vol = s_m.vol;
    }
    lv_obj_set_style_bg_color(s_mute_btn, lv_color_hex(s_m.mute == 1 ? C_BAD : C_EDGE), 0);
    lv_label_set_text(s_mute_lbl, s_m.mute == 1 ? LV_SYMBOL_MUTE " MUTED" : LV_SYMBOL_VOLUME_MAX " MUTE");

    /* lists */
    if (s_m.aud_rev != s_seen_aud) { s_seen_aud = s_m.aud_rev; rebuild_audio(); }
    if (s_m.btn_rev != s_seen_btn) { s_seen_btn = s_m.btn_rev; rebuild_launchers(); }
    if (s_m.mix_rev != s_seen_mix) { s_seen_mix = s_m.mix_rev; rebuild_mixer(); }
    if (s_m.icon_rev != s_seen_icon) {
        s_seen_icon = s_m.icon_rev;
        for (int i = 0; i < s_m.btn_n; i++) tile_bind_icon(&s_launch[i], i);
        for (int i = 0; i < 5; i++) tile_bind_icon(&s_short[i], 8 + i);
        s_icon_img[DECK_ICON_CLAUDE] = s_ca_logo.img;
        if (s_m.icon[DECK_ICON_CLAUDE]) {
            lv_image_dsc_t *d = &s_icon_dsc[DECK_ICON_CLAUDE];
            lv_image_cache_drop(d);
            *d = (lv_image_dsc_t){ .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565A8,
                                               .w = DECK_ICON_SIZE, .h = DECK_ICON_SIZE, .stride = DECK_ICON_SIZE * 2 },
                                   .data_size = DECK_ICON_BYTES, .data = s_m.icon[DECK_ICON_CLAUDE] };
            lv_image_set_src(s_ca_logo.img, NULL);
            lv_image_set_src(s_ca_logo.img, d);
            lv_obj_remove_flag(s_ca_logo.img, LV_OBJ_FLAG_HIDDEN);
        }
    }
    update_mixer();
    refresh_claude_page(alive);
    shot_step();

    show(s_aud_hint, !(alive && s_m.aud_n));
    show(s_aud_list, alive);
    show(s_mix_hint, !(alive && s_m.mix_n));
    show(s_mix_list, alive);
    show(s_launch_hint, !(alive && s_m.btn_n));
    show(s_launch_box, alive && s_m.btn_n);
}

void ui_init(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(C_TEXT), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    build_topbar(scr);

    s_tv = lv_tabview_create(scr);
    lv_tabview_set_tab_bar_size(s_tv, 0);
    lv_obj_set_size(s_tv, 800, 436);
    lv_obj_align(s_tv, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(s_tv, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(lv_tabview_get_content(s_tv), LV_OBJ_FLAG_SCROLLABLE);

    build_system(lv_tabview_add_tab(s_tv, "SYSTEM"));
    build_control(lv_tabview_add_tab(s_tv, "CONTROL"));
    build_audio(lv_tabview_add_tab(s_tv, "AUDIO"));
    build_claude(lv_tabview_add_tab(s_tv, "CLAUDE"));

    s_ota_box = lv_obj_create(scr);
    lv_obj_remove_style_all(s_ota_box);
    lv_obj_set_size(s_ota_box, 800, 480);
    lv_obj_set_style_bg_color(s_ota_box, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s_ota_box, LV_OPA_90, 0);
    lv_obj_add_flag(s_ota_box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);   /* swallow taps */
    s_ota_lbl = label(s_ota_box, &lv_font_montserrat_28, C_TEXT, "");
    lv_obj_align(s_ota_lbl, LV_ALIGN_CENTER, 0, -40);
    s_ota_bar = lv_bar_create(s_ota_box);
    lv_obj_set_size(s_ota_bar, 520, 18);
    lv_bar_set_range(s_ota_bar, 0, 100);
    lv_obj_set_style_bg_color(s_ota_bar, lv_color_hex(C_EDGE), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ota_bar, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
    lv_obj_align(s_ota_bar, LV_ALIGN_CENTER, 0, 20);
    lv_obj_t *n = label(s_ota_box, &lv_font_montserrat_16, C_DIM, "Keep the board connected. It restarts by itself when done.");
    lv_obj_align(n, LV_ALIGN_CENTER, 0, 70);

    lv_timer_create(refresh, 250, NULL);
    stream_init();
    refresh(NULL);
}
