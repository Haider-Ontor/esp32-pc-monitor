# Hardware reference

## Which board

This targets the **Waveshare ESP32-S3-Touch-LCD-4B**. Check the silkscreen on
the back before anything else — Waveshare sells a **Touch-LCD-4** (no B) that
is a different board despite the near-identical name.

| | Touch-LCD-4 | Touch-LCD-4**B** (this one) |
|---|---|---|
| Display | 4″ **round** 480×480 | 4″ square 480×480 |
| Helper chip | CH32V003 @ I²C `0x24` | XCA9554 expander @ `0x20` + AXP2101 PMU |
| I²C bus | SDA 15 / SCL 7 | **SDA 47 / SCL 48** |
| Also has | microSD, RS485, CAN | ES8311+ES7210 audio, QMI8658 IMU |

Code written for one will not run on the other. Pin definitions, reset
sequence and backlight control all differ.

---

## Pinout

Taken from Waveshare demo `06_LVGL_Arduino_v9` and verified working.

### RGB panel (ST7701, 16-bit parallel)

| Signal | GPIO | Signal | GPIO |
|--------|------|--------|------|
| DE | 17 | VSYNC | 3 |
| HSYNC | 46 | PCLK | 9 |
| B0–B4 | 10, 11, 12, 13, 14 | G0–G5 | 21, 8, 18, 45, 38, 39 |
| R0–R4 | 40, 41, 42, 2, 1 | | |

Timings: HSYNC polarity 1, front porch 10, pulse 8, back porch 50.
VSYNC polarity 1, front porch 10, pulse 8, back porch 20.

### I²C devices

| Device | Address | Purpose |
|--------|---------|---------|
| XCA9554 | `0x20` | IO expander — LCD reset, backlight enable |
| GT911 | `GT911_SLAVE_ADDRESS_L` | capacitive touch |

Bus: **SDA GPIO 47, SCL GPIO 48**.

---

## Init order

Not negotiable. Get it wrong and you get a backlit but blank panel, which
looks like a code bug and isn't.

```c
Wire.begin(47, 48);
expander->pinMode(5, OUTPUT);
expander->pinMode(6, OUTPUT);
expander->digitalWrite(6, LOW);   delay(200);
expander->digitalWrite(5, LOW);   delay(200);
expander->digitalWrite(5, HIGH);  delay(200);
gfx->begin();
GT911.begin(Wire, GT911_SLAVE_ADDRESS_L, 47, 48);
lv_init();
```

---

## Arduino IDE settings

Every one of these matters.

| Setting | Value |
|---------|-------|
| Board | ESP32S3 Dev Module |
| USB CDC On Boot | **Disabled** for the CH343 UART port, Enabled for native USB |
| CPU Frequency | 240 MHz (WiFi) |
| Flash Mode | QIO 80 MHz |
| Flash Size | 16 MB (128 Mb) |
| **PSRAM** | **OPI PSRAM** |
| Partition Scheme | Default, or Custom with `partitions.csv` if the sketch overflows |
| Arduino Runs On | Core 1 |
| Events Run On | Core 1 |
| Upload Speed | 921600 |

**PSRAM = OPI is the one that silently breaks everything.** The module is an
N16R8 with octal-bus PSRAM. Set wrong, the framebuffer allocation fails and you
get a black screen with code that compiled and uploaded perfectly.

**USB CDC On Boot** decides which physical port `Serial` maps to. The board has
two USB-C sockets:

- **CH343 UART port** — VID `1A86`. Has the auto-download circuit, so flashing
  needs no button holding. Set USB CDC On Boot **Disabled**.
- **Native USB port** — VID `303A`. Set USB CDC On Boot **Enabled**.

Pick one and stay consistent. Run `python agent/pc_agent.py --list` to see
which ports actually enumerate.

---

## Libraries

Install from Waveshare's demo pack, **not** the Arduino Library Manager:

1. Download `ESP32-S3-Touch-LCD-4B-Demos.zip` from the Waveshare wiki
2. Copy everything in its `libraries/` folder into your Arduino `libraries/`

That gives you Waveshare's **patched** `Arduino_GFX`, plus `XPowersLib`,
`SensorLib` and a preconfigured `lvgl`.

Do not substitute `GFX_Library_for_Arduino` from the Library Manager. The stock
version has no `Display_Brightness()` method and the backlight on this board is
driven through the AXP2101 PMU, not a GPIO — it will fail to compile.

From the Library Manager, install only:

- **ArduinoJson** v7.x (Benoit Blanchon)

### Optional: proper monospace

In `lvgl/lv_conf.h`:

```c
#define LV_FONT_UNSCII_16  1
```

Gives true fixed-width columns instead of Montserrat, whose proportional digits
shift the layout a pixel or two as values change. The sketch auto-detects it
and falls back cleanly. Editing `lv_conf.h` forces a full LVGL rebuild.

---

## Keep the sketchbook out of OneDrive

Put your Arduino folder somewhere like `C:\Arduino`, not
`Documents\Arduino` if Documents is synced.

OneDrive's Files On-Demand turns files into cloud placeholders that look
present in Explorer but aren't on disk. The compiler then fails with
`Invalid argument` on `#include` — not the `No such file or directory` you'd
expect — which makes it very hard to diagnose. It also tries to sync thousands
of build artefacts, which is why builds crawl.
