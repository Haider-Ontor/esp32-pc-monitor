#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/message_buffer.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "cJSON.h"
#include "link.h"
#include "usb_hci.h"

static const char *TAG = "link";
static deck_model_t s_m;
static SemaphoreHandle_t s_lock;
static MessageBufferHandle_t s_mb;
static int64_t s_last_rx_us;
static volatile int s_shot = -1;
static char s_buf[8192];
static uint8_t *s_icon_old[DECK_ICON_SLOTS];   /* previous generation, freed on next replace */

static float num(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? (float)v->valuedouble : NAN;
}

static void str(const cJSON *o, const char *k, char *dst, size_t n)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (cJSON_IsString(v)) strlcpy(dst, v->valuestring, n);
    else dst[0] = 0;
}

static int tri(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsBool(v) ? cJSON_IsTrue(v) : -1;
}

static void parse(const char *txt)
{
    cJSON *j = cJSON_Parse(txt);
    if (!j) { ESP_LOGW(TAG, "bad json"); return; }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    deck_model_t *m = &s_m;
    const cJSON *o;

    if ((o = cJSON_GetObjectItem(j, "cpu"))) { m->cpu_t = num(o, "t"); m->cpu_l = num(o, "l"); m->cpu_c = num(o, "c"); }
    const char *gk[2] = { "gpu0", "gpu1" };
    for (int i = 0; i < 2; i++) {
        if ((o = cJSON_GetObjectItem(j, gk[i]))) {
            str(o, "n", m->gpu_n[i], sizeof(m->gpu_n[i]));
            m->gpu_t[i] = num(o, "t"); m->gpu_l[i] = num(o, "l"); m->gpu_v[i] = num(o, "v");
        }
    }
    if ((o = cJSON_GetObjectItem(j, "ram"))) { m->ram_u = num(o, "u"); m->ram_t = num(o, "t"); m->ram_l = num(o, "l"); }
    if ((o = cJSON_GetObjectItem(j, "net"))) { m->net_u = num(o, "u"); m->net_d = num(o, "d"); }
    if ((o = cJSON_GetObjectItem(j, "bat"))) { m->bat_p = num(o, "p"); m->bat_w = num(o, "w"); m->bat_c = tri(o, "c"); }
    if ((o = cJSON_GetObjectItem(j, "dsk"))) { m->dsk_t = num(o, "t"); m->dsk_l = num(o, "l"); }
    if ((o = cJSON_GetObjectItem(j, "vol"))) {
        float p = num(o, "p");
        m->vol = isnan(p) ? -1 : (int)p;
        m->mute = tri(o, "m");
    }
    str(j, "clk", m->clk, sizeof(m->clk));
    str(j, "dat", m->dat, sizeof(m->dat));
    if (cJSON_GetObjectItem(j, "cpu")) m->stats_seq++;

    /* Optional, sent on change: audio outputs {"aud":{"c":1,"l":["Speakers","Headphones"]}} */
    if ((o = cJSON_GetObjectItem(j, "aud"))) {
        const cJSON *l = cJSON_GetObjectItem(o, "l");
        int n = 0;
        const cJSON *e;
        cJSON_ArrayForEach(e, l) {
            if (n >= DECK_MAX_AUDIO) break;
            if (cJSON_IsString(e)) strlcpy(m->aud[n++], e->valuestring, sizeof(m->aud[0]));
        }
        m->aud_n = n;
        float c = num(o, "c");
        m->aud_cur = isnan(c) ? -1 : (int)c;
        m->aud_rev++;
    }
    /* Optional, sent on change: launchers {"btn":[["firefox","Firefox"],...]} */
    const cJSON *b = cJSON_GetObjectItem(j, "btn");
    if (cJSON_IsArray(b)) {
        int n = 0;
        const cJSON *e;
        cJSON_ArrayForEach(e, b) {
            if (n >= DECK_MAX_BUTTONS) break;
            const cJSON *id = cJSON_GetArrayItem(e, 0), *lb = cJSON_GetArrayItem(e, 1);
            if (cJSON_IsString(id) && cJSON_IsString(lb)) {
                strlcpy(m->btn_id[n], id->valuestring, sizeof(m->btn_id[0]));
                strlcpy(m->btn_label[n], lb->valuestring, sizeof(m->btn_label[0]));
                n++;
            }
        }
        m->btn_n = n;
        m->btn_rev++;
    }
    /* Volume mixer {"mix":[[pid,"name",vol,muted],...]} - sent every tick */
    const cJSON *mx = cJSON_GetObjectItem(j, "mix");
    if (cJSON_IsArray(mx)) {
        int n = 0;
        bool changed = false;
        const cJSON *e;
        cJSON_ArrayForEach(e, mx) {
            if (n >= DECK_MAX_MIX) break;
            const cJSON *pid = cJSON_GetArrayItem(e, 0), *nm = cJSON_GetArrayItem(e, 1),
                        *v = cJSON_GetArrayItem(e, 2), *mu = cJSON_GetArrayItem(e, 3);
            if (!cJSON_IsNumber(pid) || !cJSON_IsString(nm)) continue;
            uint32_t p = (uint32_t)pid->valuedouble;
            if (n >= m->mix_n || m->mix_pid[n] != p || strncmp(m->mix_name[n], nm->valuestring, sizeof(m->mix_name[0]) - 1)) changed = true;
            m->mix_pid[n] = p;
            strlcpy(m->mix_name[n], nm->valuestring, sizeof(m->mix_name[0]));
            m->mix_vol[n] = cJSON_IsNumber(v) ? (int)v->valuedouble : 0;
            m->mix_mute[n] = cJSON_IsTrue(mu);
            n++;
        }
        if (n != m->mix_n) changed = true;
        m->mix_n = n;
        if (changed) m->mix_rev++;
    }

    /* Claude limits {"cl":{"s":34,"sr":"2h10m","w":61,"wr":"Mon 09:00"}} or {"cl":{"e":"no login"}} */
    if ((o = cJSON_GetObjectItem(j, "cl"))) {
        m->cl_s = num(o, "s"); m->cl_w = num(o, "w");
        str(o, "sr", m->cl_sr, sizeof(m->cl_sr));
        str(o, "wr", m->cl_wr, sizeof(m->cl_wr));
        str(o, "e", m->cl_err, sizeof(m->cl_err));
        m->cl_m = num(o, "m");
        str(o, "mr", m->cl_mr, sizeof(m->cl_mr));
        str(o, "mn", m->cl_mn, sizeof(m->cl_mn));
        str(o, "pl", m->cl_plan, sizeof(m->cl_plan));
        str(o, "u", m->cl_upd, sizeof(m->cl_upd));
    }
    xSemaphoreGive(s_lock);
    cJSON_Delete(j);
}

/* Binary icon: "ICN" slot w h + RGB565A8 pixels */
static void icon(const uint8_t *b, size_t n)
{
    if (n < 6 + DECK_ICON_BYTES) return;
    uint8_t slot = b[3];
    if (slot >= DECK_ICON_SLOTS || b[4] != DECK_ICON_SIZE || b[5] != DECK_ICON_SIZE) return;
    uint8_t *px = heap_caps_malloc(DECK_ICON_BYTES, MALLOC_CAP_SPIRAM);
    if (!px) return;
    memcpy(px, b + 6, DECK_ICON_BYTES);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    free(s_icon_old[slot]);                       /* UI moved off this one long ago */
    s_icon_old[slot] = (uint8_t *)s_m.icon[slot];
    s_m.icon[slot] = px;
    s_m.icon_rev++;
    xSemaphoreGive(s_lock);
}

/* Called from the TinyUSB task: just hand the bytes off. */
void link_on_message(const char *msg, size_t len)
{
    s_last_rx_us = esp_timer_get_time();
    if (s_mb) xMessageBufferSend(s_mb, msg, len, 0);
}

static void link_task(void *arg)
{
    bool was_alive = false;
    for (;;) {
        size_t n = xMessageBufferReceive(s_mb, s_buf, sizeof(s_buf) - 1, pdMS_TO_TICKS(500));
        if (n) {
            s_buf[n] = 0;
            if (s_buf[0] == '{') parse(s_buf);
            else if (n > 3 && !memcmp(s_buf, "ICN", 3)) icon((const uint8_t *)s_buf, n);
            else if (!strncmp(s_buf, "PING", 4)) hci_send_line("PONG");
            else if (!strncmp(s_buf, "SHOT:", 5)) s_shot = atoi(s_buf + 5);
        }
        bool alive = link_companion_alive();
        if (alive && !was_alive) hci_send_line("HELLO");   /* ask for full state (aud/btn) */
        was_alive = alive;
    }
}

void link_snapshot(deck_model_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_m;
    xSemaphoreGive(s_lock);
}

int link_take_shot_request(void)
{
    int t = s_shot;
    s_shot = -1;
    return t;
}

bool link_companion_alive(void)
{
    return s_last_rx_us && (esp_timer_get_time() - s_last_rx_us) < 3000000;
}

void link_init(void)
{
    float *f[] = { &s_m.cpu_t, &s_m.cpu_l, &s_m.cpu_c, &s_m.gpu_t[0], &s_m.gpu_l[0], &s_m.gpu_v[0],
                   &s_m.gpu_t[1], &s_m.gpu_l[1], &s_m.gpu_v[1], &s_m.ram_u, &s_m.ram_t, &s_m.ram_l,
                   &s_m.net_u, &s_m.net_d, &s_m.bat_p, &s_m.bat_w, &s_m.dsk_t, &s_m.dsk_l, &s_m.cl_s, &s_m.cl_w, &s_m.cl_m };
    for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++) *f[i] = NAN;
    s_m.vol = s_m.mute = s_m.bat_c = s_m.aud_cur = -1;
    s_lock = xSemaphoreCreateMutex();
    s_mb = xMessageBufferCreate(32768);
    xTaskCreatePinnedToCore(link_task, "link", 8192, NULL, 4, NULL, 0);
}
