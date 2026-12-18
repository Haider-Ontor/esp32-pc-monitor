#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "usb_hci.h"
#include "ble_hid.h"
#include "stream.h"
#include "esp_ota_ops.h"
#include "link.h"
#include "ui.h"

static const char *TAG = "p4_deck";

void app_main(void)
{
    stream_log_init();                 /* keep log lines from boot for the video stream */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    link_init();
    usb_hci_start();
    ble_hid_start();

    bsp_display_cfg_t cfg = {
        .lv_adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG(),
        .rotation = ESP_LV_ADAPTER_ROTATE_90,          /* 800x480 landscape */
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_TRIPLE_PARTIAL,
        /* The adapter rotates pixels in software (phy_x = 479 - y, phy_y = x) but hands LVGL raw
         * portrait touch points, so apply the inverse here: mirror X, then swap. */
        .touch_flags = { .swap_xy = 1, .mirror_x = 1, .mirror_y = 0 },
    };
    bsp_display_start_with_config(&cfg);
    bsp_display_backlight_on();

    bsp_display_lock(-1);
    ui_init();
    bsp_display_unlock();

    /* We got as far as a working UI: keep this firmware (otherwise the bootloader rolls back). */
    esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI(TAG, "running");
}
