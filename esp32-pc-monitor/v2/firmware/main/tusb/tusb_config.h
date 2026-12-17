#pragma once
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef CONFIG_TINYUSB_RHPORT_HS
#define CFG_TUSB_RHPORT1_MODE   (OPT_MODE_DEVICE | OPT_MODE_HIGH_SPEED)
#define BOARD_TUD_RHPORT        1
#else
#define CFG_TUSB_RHPORT0_MODE   (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)
#define BOARD_TUD_RHPORT        0
#endif

#ifndef CFG_TUSB_OS
#define CFG_TUSB_OS             OPT_OS_FREERTOS
#endif
#ifndef ESP_PLATFORM
#define ESP_PLATFORM 1
#endif
#define CFG_TUSB_OS_INC_PATH    freertos/
#ifndef CFG_TUSB_DEBUG
#define CFG_TUSB_DEBUG          0
#endif
#define CFG_TUD_ENABLED         1
#define CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_ALIGN      __attribute__((aligned(4)))
#define CFG_TUD_ENDPOINT0_SIZE  64

/* Two HID interfaces:
 *  instance 0 - keyboard + consumer control (works with no software at all)
 *  instance 1 - vendor-defined 64-byte in/out reports (companion data channel) */
#define CFG_TUD_HID             2
#define CFG_TUD_HID_EP_BUFSIZE  64

#define CFG_TUD_CDC             0
#define CFG_TUD_MSC             0
#define CFG_TUD_MIDI            0
#define CFG_TUD_VENDOR          0
#define CFG_TUD_AUDIO           0
#define CFG_TUD_VIDEO           0

#ifdef __cplusplus
}
#endif
