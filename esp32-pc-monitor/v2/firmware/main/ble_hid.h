#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Report IDs on the Bluetooth HID service (USB uses two interfaces instead). */
#define BLE_RID_KEYBOARD 1
#define BLE_RID_CONSUMER 2
#define BLE_RID_DATA     3

void ble_hid_start(void);
/* Connected, paired and encrypted. */
bool ble_hid_connected(void);
/* Send one input report; retries briefly while the radio is busy. */
bool ble_hid_send(uint8_t report_id, const uint8_t *data, size_t len);
