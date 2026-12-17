# Hardware

## Board

**Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3**

| Part | Detail |
|------|--------|
| SoC | ESP32-P4, dual-core RISC-V 400 MHz, 32 MB in-package PSRAM |
| Flash | 32 MB NOR (GD) |
| Display | 4.3″ IPS 480×800, MIPI-DSI 2-lane, ST7701. Used rotated 90° as 800×480. |
| Touch | GT911, I²C address 0x5D, polled |
| Wi-Fi/BT | ESP32-C6 over SDIO (not used by P4 Deck) |
| Audio | ES8311 codec, NS4150B amp, speaker header (not used yet) |

## USB ports

| Port | Connected to | Use |
|------|--------------|-----|
| **USB TO UART** (Type-C) | CH343 USB-serial bridge → UART0 | Flashing, boot log, `idf.py monitor` |
| **USB OTG** (Type-C) | ESP32-P4 USB 2.0 HS OTG PHY | The P4 Deck USB device; also powers the board |

You can connect both at once, and that's the normal development setup. In daily use only OTG is needed.

## Chip revision

Find your revision with:

```powershell
python -m esptool --port COM12 chip_id
```

The development board reports `Chip is ESP32-P4 (revision v3.2)` with ROM `esp32p4-eco7`.

- v3.x silicon needs `CONFIG_ESP32P4_SELECTS_REV_LESS_V3` **unset** and `CONFIG_ESP32P4_REV_MIN_300=y`. Both are already set in `sdkconfig.defaults`. Without them, esptool refuses to flash: *requires chip revision in range v0.1 - v1.99*.
- On v3.2 you need ESP-IDF **v5.5.7** or newer. v5.5.2 builds and flashes fine, but its bootloader resets by `CHIP_LP_WDT_RESET` before printing a single line.
- For an older v1.x board, delete those two lines from `sdkconfig.defaults` and run `idf.py fullclean`.

## Display orientation

The BSP's LVGL adapter rotates the image in software (`ESP_LV_ADAPTER_ROTATE_90`):

```
phy_x = 479 - lv_y
phy_y = lv_x
```

It does **not** rotate touch points, so the GT911 coordinates are transformed in `esp_lcd_touch` with `swap_xy = 1, mirror_x = 1` (in `main.c`). Without this the screen draws correctly but every tap lands somewhere else.
