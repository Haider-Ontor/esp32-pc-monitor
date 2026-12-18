/* Live screen stream, for recording the deck as video (companion: tray → Record video).
 *
 * While the companion has sent STREAM:1, an LVGL timer snapshots the screen (up to 10 times a
 * second, skipping a tick while the previous frame is still being sent) and a sender task
 * encodes it against the previous frame and sends it on the data link:
 *
 *   "VID" flags(1: bit0 keyframe) t_ms(4) w(2) h(2) sum(4) ntouch(1) touch[ntouch] tokens...
 *   touch = t_ms(4) x(2) y(2) state(1: 1 pressed, 0 released)
 *   token = u16: 00nnnnnnnnnnnnnn  skip n pixels (unchanged)
 *                01nnnnnnnnnnnnnn  n literal RGB565 pixels follow
 *                10nnnnnnnnnnnnnn  one pixel follows, repeated n times
 *   sum   = 32-bit sum of all pixels of the resulting frame, to detect a lost report
 *
 * A keyframe is encoded against an all-black frame. Touch samples are the raw reads of the
 * touch controller (every read while pressed, plus the release). The board's own log lines are
 * kept in a ring buffer from boot and sent as "LOG" + text before each frame. */
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "lvgl.h"
#include "usb_hci.h"
#include "stream.h"
#include "link.h"

static const char *TAG = "stream";

static volatile bool s_want, s_on, s_busy, s_key;
static lv_draw_buf_t *s_snap;
static uint16_t *s_cur, *s_prev;
static uint8_t *s_out;
static size_t s_out_cap, s_hdr_len;
static uint32_t s_w, s_h;
static SemaphoreHandle_t s_go;

/* ---- touch samples ---- */
#define TMAX 48
static struct { uint32_t t; uint16_t x, y; uint8_t st; } s_tch[TMAX];
static int s_tn;
static bool s_was_pressed;
static lv_indev_read_cb_t s_orig_read;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void read_wrap(lv_indev_t *indev, lv_indev_data_t *data)
{
    s_orig_read(indev, data);
    bool pressed = data->state == LV_INDEV_STATE_PRESSED;
    if (s_on && (pressed || s_was_pressed) && s_tn < TMAX) {
        s_tch[s_tn].t = now_ms();
        s_tch[s_tn].x = (uint16_t)data->point.x;
        s_tch[s_tn].y = (uint16_t)data->point.y;
        s_tch[s_tn].st = pressed;
        s_tn++;
    }
    if (pressed != s_was_pressed) ESP_LOGI(TAG, "touch %s at %d,%d", pressed ? "down" : "up", (int)data->point.x, (int)data->point.y);
    s_was_pressed = pressed;
}

/* ---- log ring ---- */
#define LOGCAP 8192
static char s_log[LOGCAP];
static size_t s_lh, s_lt;                 /* head (write), tail (read) */
static portMUX_TYPE s_lmux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_orig_vprintf;

static int log_vprintf(const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    char line[200];
    int n = vsnprintf(line, sizeof line, fmt, ap2);
    va_end(ap2);
    if (n > (int)sizeof line - 1) n = sizeof line - 1;
    if (n > 0) {
        portENTER_CRITICAL(&s_lmux);
        for (int i = 0; i < n; i++) {
            s_log[s_lh] = line[i];
            s_lh = (s_lh + 1) % LOGCAP;
            if (s_lh == s_lt) s_lt = (s_lt + 1) % LOGCAP;     /* full: drop the oldest */
        }
        portEXIT_CRITICAL(&s_lmux);
    }
    return s_orig_vprintf ? s_orig_vprintf(fmt, ap) : n;
}

void stream_log_init(void)
{
    s_orig_vprintf = esp_log_set_vprintf(log_vprintf);
}

static size_t log_take(char *dst, size_t cap)
{
    size_t n = 0;
    portENTER_CRITICAL(&s_lmux);
    while (s_lt != s_lh && n < cap) { dst[n++] = s_log[s_lt]; s_lt = (s_lt + 1) % LOGCAP; }
    portEXIT_CRITICAL(&s_lmux);
    return n;
}

/* ---- encoder ---- */
static inline uint8_t *put16(uint8_t *o, uint16_t v) { o[0] = v & 0xFF; o[1] = v >> 8; return o + 2; }

static size_t encode(uint8_t *o, const uint16_t *cur, const uint16_t *prev, size_t n, uint32_t *sum_out)
{
    uint8_t *start = o;
    uint32_t sum = 0;
    size_t i = 0;
    while (i < n) {
        if (cur[i] == prev[i]) {
            size_t j = i + 1;
            while (j < n && j - i < 16383 && cur[j] == prev[j]) j++;
            o = put16(o, (uint16_t)(j - i));
            for (size_t k = i; k < j; k++) sum += cur[k];
            i = j;
            continue;
        }
        uint16_t c = cur[i];
        size_t j = i + 1;
        while (j < n && j - i < 16383 && cur[j] == c) j++;
        if (j - i >= 3) {
            o = put16(o, 0x8000 | (uint16_t)(j - i));
            o = put16(o, c);
            sum += (uint32_t)c * (uint32_t)(j - i);
            i = j;
            continue;
        }
        /* literal run: until an unchanged pixel or a run of 3 equal pixels */
        j = i;
        while (j < n && j - i < 16383 && cur[j] != prev[j]
               && !(j + 2 < n && cur[j] == cur[j + 1] && cur[j] == cur[j + 2])) j++;
        if (j == i) j = i + 1;
        o = put16(o, 0x4000 | (uint16_t)(j - i));
        for (size_t k = i; k < j; k++) { o = put16(o, cur[k]); sum += cur[k]; }
        i = j;
    }
    *sum_out = sum;
    return o - start;
}

static void sender_task(void *arg)
{
    static char logbuf[2048 + 3];
    uint32_t frames = 0, bytes = 0;
    int64_t since = esp_timer_get_time();
    for (;;) {
        xSemaphoreTake(s_go, portMAX_DELAY);
        size_t ln = log_take(logbuf + 3, sizeof logbuf - 3);
        if (ln) { memcpy(logbuf, "LOG", 3); hci_send_blob((uint8_t *)logbuf, ln + 3); }

        if (s_out[3] & 1) memset(s_prev, 0, s_w * s_h * 2);
        uint32_t sum;
        size_t len = s_hdr_len + encode(s_out + s_hdr_len, s_cur, s_prev, s_w * s_h, &sum);
        memcpy(s_out + 12, &sum, 4);
        memcpy(s_prev, s_cur, s_w * s_h * 2);
        hci_send_blob(s_out, len);
        frames++;
        bytes += len;
        int64_t t = esp_timer_get_time();
        if (t - since > 5000000) {
            ESP_LOGI(TAG, "%.1f fps, %u KB/s", frames * 1e6 / (double)(t - since), (unsigned)(bytes * 1000000ULL / (uint64_t)(t - since) / 1024));
            frames = bytes = 0;
            since = t;
        }
        s_busy = false;
    }
}

static bool alloc_buffers(void)
{
    if (s_cur) return true;
    lv_obj_t *scr = lv_screen_active();
    s_w = lv_obj_get_width(scr);
    s_h = lv_obj_get_height(scr);
    size_t px = s_w * s_h;
    s_snap = lv_snapshot_create_draw_buf(scr, LV_COLOR_FORMAT_RGB565);
    s_cur = heap_caps_malloc(px * 2, MALLOC_CAP_SPIRAM);
    s_prev = heap_caps_malloc(px * 2, MALLOC_CAP_SPIRAM);
    s_out_cap = 32 + TMAX * 9 + px * 2 + (px / 16383 + 2) * 2;
    s_out = heap_caps_malloc(s_out_cap, MALLOC_CAP_SPIRAM);
    if (!s_snap || !s_cur || !s_prev || !s_out) { ESP_LOGE(TAG, "out of memory"); return false; }
    s_go = xSemaphoreCreateBinary();
    xTaskCreatePinnedToCore(sender_task, "stream", 4096, NULL, 3, NULL, 0);
    return true;
}

static void tick(lv_timer_t *t)
{
    if (s_want != s_on) {
        if (s_want && !alloc_buffers()) { s_want = false; return; }
        s_on = s_want;
        s_key = s_on;
        s_tn = 0;
        ESP_LOGI(TAG, "%s", s_on ? "streaming started" : "streaming stopped");
    }
    if (!s_on || s_busy) return;
    /* During a firmware update the link carries the image: 2 frames a second is plenty. */
    static int skip;
    if (link_ota_progress() >= 0 && ++skip % 5) return;
    if (lv_snapshot_take_to_draw_buf(lv_screen_active(), LV_COLOR_FORMAT_RGB565, s_snap) != LV_RESULT_OK) return;
    for (uint32_t y = 0; y < s_h; y++)
        memcpy(s_cur + y * s_w, s_snap->data + y * s_snap->header.stride, s_w * 2);

    uint8_t *o = s_out;
    memcpy(o, "VID", 3);
    o[3] = s_key ? 1 : 0;
    uint32_t ms = now_ms();
    memcpy(o + 4, &ms, 4);
    o[8] = s_w & 0xFF; o[9] = s_w >> 8; o[10] = s_h & 0xFF; o[11] = s_h >> 8;
    o[16] = (uint8_t)s_tn;
    uint8_t *p = o + 17;
    for (int i = 0; i < s_tn; i++) {
        memcpy(p, &s_tch[i].t, 4);
        p[4] = s_tch[i].x & 0xFF; p[5] = s_tch[i].x >> 8;
        p[6] = s_tch[i].y & 0xFF; p[7] = s_tch[i].y >> 8;
        p[8] = s_tch[i].st;
        p += 9;
    }
    s_hdr_len = p - o;
    s_tn = 0;
    s_key = false;
    s_busy = true;
    xSemaphoreGive(s_go);
}

void stream_init(void)
{
    for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i)) {
        if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER) {
            s_orig_read = lv_indev_get_read_cb(i);
            if (s_orig_read) lv_indev_set_read_cb(i, read_wrap);
            break;
        }
    }
    lv_timer_create(tick, 100, NULL);
}

void stream_set(bool on)
{
    if (on && s_on) s_key = true;      /* STREAM:1 while streaming asks for a fresh keyframe */
    s_want = on;
}
