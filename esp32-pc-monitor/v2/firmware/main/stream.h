#pragma once
#include <stdbool.h>

/* Capture the board's log output from boot (call first in app_main). */
void stream_log_init(void);
/* Hook touch input and start the stream timer (call from ui_init, in LVGL context). */
void stream_init(void);
/* STREAM:1 / STREAM:0 from the companion. */
void stream_set(bool on);
