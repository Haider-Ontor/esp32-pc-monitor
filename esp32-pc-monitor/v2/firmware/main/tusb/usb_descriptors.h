#pragma once
#include <stdint.h>

#define DECK_USB_VID 0x303A
#define DECK_USB_PID 0x4D44   /* "MD" - must match companion */

enum { ITF_NUM_KEYS = 0, ITF_NUM_DATA, ITF_NUM_TOTAL };
enum { HID_INST_KEYS = 0, HID_INST_DATA = 1 };
enum { REPORT_ID_KEYBOARD = 1, REPORT_ID_CONSUMER = 2 };

#define DECK_REPORT_SIZE 64

/* Combined keyboard(1) + consumer(2) + data(3) report map for the Bluetooth HID service. */
#include <stddef.h>
#include <stdint.h>
extern const uint8_t deck_ble_report_map[];
extern const size_t deck_ble_report_map_len;
