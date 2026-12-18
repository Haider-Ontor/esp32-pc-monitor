#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_private/usb_phy.h"
#include "tusb.h"
#include "usb_descriptors.h"
#include "usb_hci.h"
#include "ble_hid.h"

static const char *TAG = "usb_hci";

/* Data channel framing (both directions), one 64-byte HID report per frame:
 *   byte 0 : bits 0..5 = payload length (0..63), bit 7 = more frames follow
 *   1..63  : payload
 * A message is the concatenation of frames up to the first frame without bit 7. */
#define FRAME_MORE 0x80
#define FRAME_LEN_MASK 0x3F
#define FRAME_PAYLOAD (DECK_REPORT_SIZE - 1)

typedef enum { TX_KEY, TX_CONSUMER, TX_LINE, TX_BLOB } tx_kind_t;
typedef struct {
    tx_kind_t kind;
    uint8_t mods, key;
    uint16_t usage;
    char text[120];
    const uint8_t *blob;
    size_t blob_len;
} tx_item_t;

static SemaphoreHandle_t s_blob_done;

static QueueHandle_t s_txq;
static usb_phy_handle_t s_phy;

/* ---------- receive (USB and Bluetooth frames use the same reassembly) ---------- */
static struct {
    char buf[8192];     /* largest message: one icon (6918 B) or a firmware chunk (4099 B) */
    size_t len;
    bool overflow;
} s_rx[2];
static volatile int s_active = HCI_LINK_USB;   /* link the companion last spoke on */

void hci_rx_frame(int link, const uint8_t *buf, size_t size)
{
    if (size == 0 || link < 0 || link > 1) return;
    typeof(s_rx[0]) *r = &s_rx[link];
    uint8_t hdr = buf[0];
    size_t n = hdr & FRAME_LEN_MASK;
    if (n > size - 1) n = size - 1;
    if (r->len + n < sizeof(r->buf) - 1) {
        memcpy(r->buf + r->len, buf + 1, n);
        r->len += n;
    } else {
        r->overflow = true;
    }
    if (!(hdr & FRAME_MORE)) {
        if (!r->overflow && r->len) {
            r->buf[r->len] = 0;
            if (s_active != link) ESP_LOGI(TAG, "companion now talking over %s", link == HCI_LINK_BLE ? "Bluetooth" : "USB");
            s_active = link;
            link_on_message(r->buf, r->len);
        }
        r->len = 0;
        r->overflow = false;
    }
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type,
                           uint8_t const *buf, uint16_t size)
{
    (void)report_id; (void)type;
    if (instance == HID_INST_DATA) hci_rx_frame(HCI_LINK_USB, buf, size);
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t type,
                               uint8_t *buf, uint16_t reqlen)
{
    (void)instance; (void)report_id; (void)type; (void)buf; (void)reqlen;
    return 0;
}

/* ---------- transmit ---------- */
static bool wait_ready(uint8_t inst)
{
    for (int i = 0; i < 50; i++) {
        if (!tud_mounted()) return false;
        if (tud_hid_n_ready(inst)) return true;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return false;
}

static void send_report(uint8_t inst, uint8_t id, const void *data, uint16_t len)
{
    if (tud_suspended()) {
        tud_remote_wakeup();
        return;
    }
    if (wait_ready(inst)) tud_hid_n_report(inst, id, data, len);
}

/* Data goes back on the link the companion is using; keys go over USB when plugged in. */
static int data_link(void)
{
    if (s_active == HCI_LINK_BLE && ble_hid_connected()) return HCI_LINK_BLE;
    if (tud_mounted()) return HCI_LINK_USB;
    if (ble_hid_connected()) return HCI_LINK_BLE;
    return -1;
}

static int key_link(void)
{
    if (usb_hci_mounted()) return HCI_LINK_USB;
    if (ble_hid_connected()) return HCI_LINK_BLE;
    return -1;
}

int hci_data_link(void) { return data_link(); }

static void send_frames(const uint8_t *d, size_t len)
{
    int link = data_link();
    if (link < 0) return;
    size_t off = 0;
    do {
        uint8_t frame[DECK_REPORT_SIZE] = { 0 };
        size_t n = len - off > FRAME_PAYLOAD ? FRAME_PAYLOAD : len - off;
        frame[0] = (uint8_t)n | (off + n < len ? FRAME_MORE : 0);
        memcpy(frame + 1, d + off, n);
        if (link == HCI_LINK_USB) {
            if (!tud_mounted()) return;
            send_report(HID_INST_DATA, 0, frame, sizeof(frame));
        } else if (!ble_hid_send(BLE_RID_DATA, frame, sizeof(frame))) {
            return;
        }
        off += n;
    } while (off < len);
}

static void key_report(int link, uint8_t mods, uint8_t key)
{
    if (link == HCI_LINK_USB) {
        uint8_t keys[6] = { key };
        if (wait_ready(HID_INST_KEYS)) tud_hid_n_keyboard_report(HID_INST_KEYS, REPORT_ID_KEYBOARD, mods, keys);
    } else {
        uint8_t r[8] = { mods, 0, key };
        ble_hid_send(BLE_RID_KEYBOARD, r, sizeof r);
    }
}

static void consumer_report(int link, uint16_t usage)
{
    if (link == HCI_LINK_USB) send_report(HID_INST_KEYS, REPORT_ID_CONSUMER, &usage, 2);
    else ble_hid_send(BLE_RID_CONSUMER, (const uint8_t *)&usage, 2);
}

static void tx_task(void *arg)
{
    tx_item_t it;
    for (;;) {
        if (!xQueueReceive(s_txq, &it, portMAX_DELAY)) continue;
        switch (it.kind) {
        case TX_KEY: {
            int link = key_link();
            if (link < 0) break;
            key_report(link, it.mods, it.key);
            vTaskDelay(pdMS_TO_TICKS(20));
            key_report(link, 0, 0);
            break;
        }
        case TX_CONSUMER: {
            int link = key_link();
            if (link < 0) break;
            consumer_report(link, it.usage);
            vTaskDelay(pdMS_TO_TICKS(20));
            consumer_report(link, 0);
            break;
        }
        case TX_BLOB:
            send_frames(it.blob, it.blob_len);
            xSemaphoreGive(s_blob_done);
            break;
        case TX_LINE:
            send_frames((const uint8_t *)it.text, strlen(it.text));
            break;
        }
    }
}

static void tud_task_fn(void *arg)
{
    for (;;) tud_task();
}

/* ---------- public ---------- */
static void enqueue(const tx_item_t *it)
{
    if (s_txq && xQueueSend(s_txq, it, 0) != pdPASS) ESP_LOGW(TAG, "tx queue full");
}

void hci_key_combo(uint8_t modifiers, uint8_t keycode)
{
    tx_item_t it = { .kind = TX_KEY, .mods = modifiers, .key = keycode };
    enqueue(&it);
}

void hci_consumer(uint16_t usage)
{
    tx_item_t it = { .kind = TX_CONSUMER, .usage = usage };
    enqueue(&it);
}

void hci_send_line(const char *line)
{
    tx_item_t it = { .kind = TX_LINE };
    strlcpy(it.text, line, sizeof(it.text));
    enqueue(&it);
}

void hci_send_blob(const uint8_t *data, size_t len)
{
    tx_item_t it = { .kind = TX_BLOB, .blob = data, .blob_len = len };
    if (!s_txq || xQueueSend(s_txq, &it, pdMS_TO_TICKS(1000)) != pdPASS) return;
    xSemaphoreTake(s_blob_done, portMAX_DELAY);
}

bool usb_hci_mounted(void)
{
    return tud_mounted() && !tud_suspended();
}

void usb_hci_start(void)
{
    usb_phy_config_t phy_conf = {
        .controller = USB_PHY_CTRL_OTG,
        .target = USB_PHY_TARGET_INT,
        .otg_mode = USB_OTG_MODE_DEVICE,
    };
#ifdef CONFIG_TINYUSB_RHPORT_HS
    phy_conf.otg_speed = USB_PHY_SPEED_HIGH;
#endif
    ESP_ERROR_CHECK(usb_new_phy(&phy_conf, &s_phy));
    if (!tusb_init()) {
        ESP_LOGE(TAG, "tusb_init failed");
        return;
    }
    s_txq = xQueueCreate(24, sizeof(tx_item_t));
    s_blob_done = xSemaphoreCreateBinary();
    xTaskCreatePinnedToCore(tud_task_fn, "tud", 4096, NULL, 6, NULL, 0);
    xTaskCreatePinnedToCore(tx_task, "hci_tx", 4096, NULL, 5, NULL, 0);
    ESP_LOGI(TAG, "USB composite HID started (VID %04x PID %04x)", DECK_USB_VID, DECK_USB_PID);
}

void tud_mount_cb(void) { ESP_LOGI(TAG, "mounted"); }
void tud_umount_cb(void) { ESP_LOGI(TAG, "unmounted"); }
void tud_suspend_cb(bool remote_wakeup_en) { (void)remote_wakeup_en; }
void tud_resume_cb(void) {}
