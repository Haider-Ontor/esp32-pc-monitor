#include <string.h>
#include "tusb.h"
#include "usb_descriptors.h"

static tusb_desc_device_t const desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0x00,
    .bDeviceSubClass = 0x00,
    .bDeviceProtocol = 0x00,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = DECK_USB_VID,
    .idProduct = DECK_USB_PID,
    .bcdDevice = 0x0230,      /* bumped when descriptors change, so Windows re-reads them */
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

uint8_t const *tud_descriptor_device_cb(void)
{
    return (uint8_t const *)&desc_device;
}

/* ---- HID report descriptors ---- */
static uint8_t const desc_report_keys[] = {
    TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(REPORT_ID_KEYBOARD)),
    TUD_HID_REPORT_DESC_CONSUMER(HID_REPORT_ID(REPORT_ID_CONSUMER)),
};
static uint8_t const desc_report_data[] = {
    TUD_HID_REPORT_DESC_GENERIC_INOUT(DECK_REPORT_SIZE),
};

/* The Bluetooth HID service carries all three in one map, told apart by report ID. */
const uint8_t deck_ble_report_map[] = {
    TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(1)),
    TUD_HID_REPORT_DESC_CONSUMER(HID_REPORT_ID(2)),
    TUD_HID_REPORT_DESC_GENERIC_INOUT(DECK_REPORT_SIZE, HID_REPORT_ID(3)),
};
const size_t deck_ble_report_map_len = sizeof(deck_ble_report_map);

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    return instance == HID_INST_KEYS ? desc_report_keys : desc_report_data;
}

/* ---- configuration descriptors (FS and HS differ only in bInterval units) ---- */
#define EP_KEYS_IN   0x81
#define EP_DATA_OUT  0x02
#define EP_DATA_IN   0x82
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_HID_DESC_LEN + TUD_HID_INOUT_DESC_LEN)

#define DECK_CONFIG(interval)                                                                        \
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 500), \
    TUD_HID_DESCRIPTOR(ITF_NUM_KEYS, 4, HID_ITF_PROTOCOL_NONE, sizeof(desc_report_keys),             \
                       EP_KEYS_IN, 16, interval),                                                    \
    TUD_HID_INOUT_DESCRIPTOR(ITF_NUM_DATA, 5, HID_ITF_PROTOCOL_NONE, sizeof(desc_report_data),       \
                             EP_DATA_OUT, EP_DATA_IN, DECK_REPORT_SIZE, interval)

static uint8_t const desc_fs_configuration[] = { DECK_CONFIG(1) };      /* 1 ms */
#if TUD_OPT_HIGH_SPEED
static uint8_t const desc_hs_configuration[] = { DECK_CONFIG(1) };      /* every 125 us microframe: up to 512 KB/s */
static uint8_t desc_other_speed_config[CONFIG_TOTAL_LEN];

static tusb_desc_device_qualifier_t const desc_device_qualifier = {
    .bLength = sizeof(tusb_desc_device_qualifier_t),
    .bDescriptorType = TUSB_DESC_DEVICE_QUALIFIER,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0x00,
    .bDeviceSubClass = 0x00,
    .bDeviceProtocol = 0x00,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .bNumConfigurations = 1,
    .bReserved = 0,
};

uint8_t const *tud_descriptor_device_qualifier_cb(void)
{
    return (uint8_t const *)&desc_device_qualifier;
}

uint8_t const *tud_descriptor_other_speed_configuration_cb(uint8_t index)
{
    (void)index;
    memcpy(desc_other_speed_config,
           tud_speed_get() == TUSB_SPEED_HIGH ? desc_fs_configuration : desc_hs_configuration,
           CONFIG_TOTAL_LEN);
    desc_other_speed_config[1] = TUSB_DESC_OTHER_SPEED_CONFIG;
    return desc_other_speed_config;
}
#endif

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
#if TUD_OPT_HIGH_SPEED
    return tud_speed_get() == TUSB_SPEED_HIGH ? desc_hs_configuration : desc_fs_configuration;
#else
    return desc_fs_configuration;
#endif
}

/* ---- strings ---- */
static char const *string_desc_arr[] = {
    (const char[]){ 0x09, 0x04 },
    "Haider-Ontor",
    "P4 Deck",
    "P4DECK-0001",
    "P4 Deck Keys",
    "P4 Deck Data",
};

static uint16_t _desc_str[33];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;
    uint8_t chr_count;
    if (index == 0) {
        memcpy(&_desc_str[1], string_desc_arr[0], 2);
        chr_count = 1;
    } else {
        if (index >= sizeof(string_desc_arr) / sizeof(string_desc_arr[0])) return NULL;
        const char *str = string_desc_arr[index];
        chr_count = (uint8_t)strlen(str);
        if (chr_count > 32) chr_count = 32;
        for (uint8_t i = 0; i < chr_count; i++) _desc_str[1 + i] = str[i];
    }
    _desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));
    return _desc_str;
}
