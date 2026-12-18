#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <math.h>

/* Anything not measured is NAN (rendered as "--"). */
#define DECK_MAX_AUDIO   10
#define DECK_MAX_BUTTONS 8
#define DECK_MAX_MIX     8
#define DECK_ICON_SLOTS  14          /* 0-7 launchers, 8-12 fixed shortcuts, 13 Claude */
#define DECK_ICON_CLAUDE 13
#define DECK_ICON_SIZE   48
#define DECK_ICON_BYTES  (DECK_ICON_SIZE * DECK_ICON_SIZE * 3)   /* RGB565A8 */

typedef struct {
    float cpu_t, cpu_l, cpu_c;
    char  gpu_n[2][32];
    float gpu_t[2], gpu_l[2], gpu_v[2];
    float ram_u, ram_t, ram_l;
    float net_u, net_d;
    float bat_p, bat_w; int bat_c;       /* bat_c: -1 unknown, 0 discharging, 1 charging */
    float dsk_t, dsk_l;
    int   vol, mute;                     /* -1 unknown */
    char  clk[12], dat[24];

    uint32_t aud_rev;                    /* bumps when the device list changes */
    int   aud_cur, aud_n;
    char  aud[DECK_MAX_AUDIO][48];

    uint32_t btn_rev;
    int   btn_n;
    char  btn_id[DECK_MAX_BUTTONS][24];
    char  btn_label[DECK_MAX_BUTTONS][20];

    /* Volume mixer: per-app sessions. mix_rev bumps when the set of apps changes. */
    uint32_t mix_rev;
    int   mix_n;
    uint32_t mix_pid[DECK_MAX_MIX];
    char  mix_name[DECK_MAX_MIX][28];
    int   mix_vol[DECK_MAX_MIX];
    bool  mix_mute[DECK_MAX_MIX];

    /* Claude plan limits: percent used + reset text; cl_err set when unavailable. */
    float cl_s, cl_w, cl_m;              /* session, weekly, weekly per-model (cl_mn) */
    char  cl_sr[16], cl_wr[16], cl_mr[16], cl_mn[12], cl_err[24];
    char  cl_plan[16], cl_upd[8];        /* plan name, time of last successful update */

    /* App icons from the companion (RGB565A8, PSRAM). NULL until received. */
    uint32_t icon_rev;
    const uint8_t *icon[DECK_ICON_SLOTS];

    uint32_t stats_seq;                  /* bumps on every stats packet */
} deck_model_t;

void link_init(void);
/* Copy the latest model out under the lock. */
void link_snapshot(deck_model_t *out);
/* True when the companion app has spoken within the last 3 s. */
bool link_companion_alive(void);
/* Screenshot request from the companion: page index, or -1 when none pending. */
int link_take_shot_request(void);
/* Firmware update progress 0-100, or -1 when no update is running. */
int link_ota_progress(void);
