#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* USB composite device on the OTG HS port: keyboard/consumer HID + vendor HID data channel. */
void usb_hci_start(void);
bool usb_hci_mounted(void);

/* Driverless controls (work with no PC software). */
void hci_key_combo(uint8_t modifiers, uint8_t keycode);
void hci_consumer(uint16_t usage);

/* Send one text line to the companion app over the data channel. */
void hci_send_line(const char *line);
/* Send a binary message (any length); blocks until it has been sent. */
void hci_send_blob(const uint8_t *data, size_t len);

#define HCI_LINK_USB 0
#define HCI_LINK_BLE 1
/* Feed one 64-byte data frame received on a link (USB or BLE). */
void hci_rx_frame(int link, const uint8_t *buf, size_t size);
/* Link the data channel currently uses: HCI_LINK_USB, HCI_LINK_BLE or -1. */
int hci_data_link(void);

/* Implemented in link.c: a complete message from the companion. */
void link_on_message(const char *msg, size_t len);
