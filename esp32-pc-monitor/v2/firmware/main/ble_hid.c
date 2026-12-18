/* Bluetooth LE link: HID over GATT through the ESP32-C6 co-processor (ESP-Hosted, VHCI over SDIO).
 *
 * One HID service carries the same three things as USB:
 *   report 1  keyboard            (shortcuts)
 *   report 2  consumer control    (media / volume keys)
 *   report 3  vendor 64-byte in/out, the companion data channel (same framing as USB)
 * Windows pairs it like any Bluetooth keyboard ("Just Works", bonded), so keys work with no
 * software, and the companion finds the data channel by the same VID/PID as over USB. */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_hidd.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "os/os_mbuf.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "usb_descriptors.h"
#include "usb_hci.h"
#include "ble_hid.h"

static const char *TAG = "ble_hid";

/* Buffers kept free for the stack itself (ACKs, incoming writes from the PC). */
#define BLE_TX_RESERVE 28        /* of 80: leaves room for the PC's writes (firmware updates) */

/* Report map (built with TinyUSB's macros in usb_descriptors.c, whose headers clash with esp_hid's). */
static esp_hid_raw_report_map_t s_maps[1];

static esp_hid_device_config_t s_cfg = {
    .vendor_id = DECK_USB_VID,
    .product_id = DECK_USB_PID,
    .version = 0x0100,
    .device_name = "P4 Deck",
    .manufacturer_name = "Haider-Ontor",
    .serial_number = "P4DECK-0001",
    .report_maps = s_maps,
    .report_maps_len = 1,
};

static esp_hidd_dev_t *s_dev;
static volatile bool s_connected, s_encrypted;
static uint8_t s_own_addr_type;

static int gap_event(struct ble_gap_event *event, void *arg);

static void adv_start(void)
{
    struct ble_hs_adv_fields f = { 0 };
    static const ble_uuid16_t hid_uuid = BLE_UUID16_INIT(0x1812);
    const char *name = ble_svc_gap_device_name();
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.appearance = ESP_HID_APPEARANCE_KEYBOARD;
    f.appearance_is_present = 1;
    f.name = (uint8_t *)name;
    f.name_len = strlen(name);
    f.name_is_complete = 1;
    f.uuids16 = &hid_uuid;
    f.num_uuids16 = 1;
    f.uuids16_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&f);
    if (rc) { ESP_LOGE(TAG, "adv fields rc=%d", rc); return; }

    struct ble_gap_adv_params p = { 0 };
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    p.itvl_min = BLE_GAP_ADV_ITVL_MS(30);
    p.itvl_max = BLE_GAP_ADV_ITVL_MS(60);
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "adv start rc=%d", rc);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    struct ble_gap_conn_desc desc;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        ESP_LOGI(TAG, "connect status=%d", event->connect.status);
        if (event->connect.status != 0) adv_start();
        else {
            s_connected = true;
            /* Ask for a short interval: the data channel is chatty. */
            struct ble_gap_upd_params up = { .itvl_min = 6, .itvl_max = 12, .latency = 0,
                                             .supervision_timeout = 400 };
            ble_gap_update_params(event->connect.conn_handle, &up);
        }
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnect reason=0x%x", event->disconnect.reason);
        s_connected = s_encrypted = false;
        adv_start();
        return 0;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (!s_connected) adv_start();
        return 0;
    case BLE_GAP_EVENT_ENC_CHANGE:
        s_encrypted = event->enc_change.status == 0;
        ESP_LOGI(TAG, "encryption %s", s_encrypted ? "on" : "failed");
        return 0;
    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "mtu %d", event->mtu.value);
        return 0;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        /* The PC forgot us and pairs again: drop the old bond and accept. */
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0)
            ble_store_util_delete_peer(&desc.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        struct ble_sm_io io = { .action = event->passkey.params.action };
        if (io.action == BLE_SM_IOACT_NUMCMP) io.numcmp_accept = 1;
        ble_sm_inject_io(event->passkey.conn_handle, &io);
        return 0;
    }
    default:
        return 0;
    }
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    uint8_t a[6] = { 0 };
    ble_hs_id_copy_addr(s_own_addr_type, a, NULL);
    ESP_LOGI(TAG, "advertising as \"P4 Deck\" %02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
    adv_start();
}

static void on_reset(int reason) { ESP_LOGW(TAG, "host reset %d", reason); }

static void hidd_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_hidd_event_data_t *p = data;
    switch (id) {
    case ESP_HIDD_OUTPUT_EVENT:
        if (p->output.report_id == BLE_RID_DATA)
            hci_rx_frame(HCI_LINK_BLE, p->output.data, p->output.length);
        break;
    default:
        break;
    }
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_store_config_init(void);

void ble_hid_start(void)
{
    s_maps[0].data = deck_ble_report_map;
    s_maps[0].len = deck_ble_report_map_len;
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) { ESP_LOGE(TAG, "nimble init failed: %s", esp_err_to_name(err)); return; }

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;          /* Just Works: no PIN on a desk gadget */
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    esp_log_level_set("NIMBLE_HIDD", ESP_LOG_NONE);  /* reports a full TX queue as an error; ble_hid_send retries */
    err = esp_hidd_dev_init(&s_cfg, ESP_HID_TRANSPORT_BLE, hidd_event, &s_dev);
    if (err != ESP_OK) { ESP_LOGE(TAG, "hid device init failed: %s", esp_err_to_name(err)); return; }
    ble_svc_gap_device_name_set("P4 Deck");
    ble_svc_gap_device_appearance_set(ESP_HID_APPEARANCE_KEYBOARD);
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
}

bool ble_hid_connected(void)
{
    return s_dev && s_connected && s_encrypted;
}

bool ble_hid_send(uint8_t report_id, const uint8_t *data, size_t len)
{
    /* Flow control: each notification holds a buffer until the radio has sent it. Wait for
     * free buffers instead of letting esp_hid fail (it logs that as "Unable to fetch
     * protocol_mode"). Give up after 2 s: the link is gone or stuck. */
    for (int waited = 0; waited < 3000; waited += 2) {
        if (!ble_hid_connected()) return false;
        if (os_msys_num_free() >= BLE_TX_RESERVE &&
            esp_hidd_dev_input_set(s_dev, 0, report_id, (uint8_t *)data, len) == ESP_OK)
            return true;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    ESP_LOGW(TAG, "send timed out");
    return false;
}
