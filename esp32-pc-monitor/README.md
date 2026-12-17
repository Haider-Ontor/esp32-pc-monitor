# ESP32 PC Monitor

> ## Versions
>
> | Version | Board | PC side | Folder |
> |---------|-------|---------|--------|
> | **v2: P4 Deck** (current) | Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 | One-time install, plug and play over native USB HID. Volume mixer, output switching, app icons, Claude limits. | [`v2/`](v2/) |
> | v1 (this page) | Waveshare ESP32-S3-Touch-LCD-4B | Python agent + LibreHardwareMonitor, USB serial or Wi-Fi | root |

A desk-mounted hardware dashboard for a Windows PC, built on a Waveshare
ESP32-S3-Touch-LCD-4B. Live CPU / dual-GPU / memory telemetry with rolling
history graphs, network and battery tiles, and a touch macro pad that launches
apps and controls system volume.

Runs over USB serial or WiFi. Starts itself at login and needs no interaction.

![dashboard](docs/img/system.jpg)
![control page](docs/img/control.jpg)

> Replace the two images above with photos of your board. Put them in
> `docs/img/`. A dark room and a straight-on angle flatter an LCD.

---

## What it does

**System page** — four metric cards, each with a 46-sample rolling history
graph:

| Card | Shows |
|------|-------|
| CPU | package temperature, total load, average core clock |
| GPU0 | integrated GPU — temperature, load, VRAM |
| GPU1 | discrete GPU — dims automatically when the card powers down |
| MEM | physical RAM used / total, percentage |

Plus a tile strip for network throughput (up/down), SSD temperature and
activity, and battery percentage with charge/discharge rate.

**Control page** — master volume slider on a 0–100 scale with ±5 step buttons,
a mute button that reflects the PC's *actual* mute state, media transport keys,
and app launchers.

---

## Architecture

An ESP32 cannot read a PC's sensors. There is no protocol by which a USB device
asks Windows for a CPU temperature. So the work is split:

```
┌───────────────────────────┐         ┌──────────────────────────┐
│ Windows PC                │         │ ESP32-S3-Touch-LCD-4B    │
│                           │         │                          │
│  LibreHardwareMonitor     │         │  LVGL 9 UI (core 1)      │
│    │ HTTP :8085           │         │      ▲                   │
│    ▼                      │  JSON   │      │ shared struct     │
│  pc_agent.py  ────────────┼────────►│  link_task (core 0)      │
│    ▲                      │  USB /  │      │                   │
│    │ pycaw (volume)       │  WiFi   │      │                   │
│    └──────────────────────┼◄────────┼──────┘ ACTION: / SETVOL: │
└───────────────────────────┘         └──────────────────────────┘
```

`pc_agent.py` polls LibreHardwareMonitor's JSON endpoint, flattens a deeply
nested sensor tree into a compact flat object, and streams one line per second.
The board parses it, updates existing widgets, and sends back commands.

---

## Hardware

| Item | Notes |
|------|-------|
| Waveshare ESP32-S3-Touch-LCD-4B | 4″ 480×480 ST7701 RGB panel, GT911 touch |
| ESP32-S3-WROOM-1-N16R8 | 16 MB flash, 8 MB **octal** PSRAM |
| USB-C cable | the CH343 UART port doubles as power |

Note this is the **4B**, not the ESP32-S3-Touch-LCD-4. They share a name but
differ in IO expander, power architecture and pin routing. See
[docs/HARDWARE.md](docs/HARDWARE.md).

---

## Quick start

### PC side

```powershell
# 1. LibreHardwareMonitor, run AS ADMINISTRATOR
#    Options -> Remote Web Server -> Run   (port 8085)
#    Options -> Run On Windows Startup

# 2. dependencies
pip install -r agent/requirements.txt

# 3. check your sensors are found
python agent/pc_agent.py --sensors

# 4. run
python agent/pc_agent.py
```

### Board side

Open `firmware/pc_monitor/pc_monitor.ino` in the Arduino IDE.

```c
#define MODE  1        // 0 smoke test, 1 USB serial, 2 WiFi
```

Flash with `MODE 0` first to prove the display and touch work, then switch to
`MODE 1`. Board settings and library requirements are in
[docs/HARDWARE.md](docs/HARDWARE.md).

### Auto-start

```powershell
# from an ADMIN terminal
python agent/pc_agent.py --install
```

Registers LibreHardwareMonitor as an elevated logon task and the agent as a
silent Startup item. `--uninstall` reverses both.

---

## Design notes

**Never show a zero you didn't measure.** A sensor that isn't present returns
`null`, renders as `--`, and pushes `LV_CHART_POINT_NONE` so the history trace
*breaks* rather than drawing a dip to idle that never happened. This matters
most on hybrid graphics, where the discrete GPU genuinely leaves the sensor
tree when it sleeps — "absent" and "idle" must not look alike. The idea is
borrowed from [TMOG](https://tmog.org/).

**No flicker, by construction.** Widgets are built once; the update path only
writes to existing objects, so LVGL repaints dirty rectangles rather than all
230,400 pixels. Text is compared before writing, because rewriting a label with
identical text still marks it dirty. All I/O runs on core 0 while LVGL owns
core 1 — a blocking network call in the render loop stalls it for 50–300 ms and
shows up as stutter and dead touch.

**Absolute values, never deltas.** Volume steps are computed on the board and
sent as an absolute level. Deltas compound: one dropped packet would leave the
two ends permanently disagreeing, with every later adjustment inheriting the
error.

**Whitelisted commands only.** The board sends an action *name*; the agent maps
it to a function in a fixed dictionary. It never executes received text. An
endpoint that ran arbitrary commands would be a remote shell on your desk.

---

## Documentation

- [docs/HARDWARE.md](docs/HARDWARE.md) — pinout, board settings, libraries
- [docs/PROTOCOL.md](docs/PROTOCOL.md) — wire format both directions
- [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md) — every failure hit during
  development and what actually caused it

---

## Licence

MIT — see [LICENSE](LICENSE).

Hardware bring-up (panel timings, ST7701 init, expander reset sequence) is
adapted from Waveshare's demo code for this board.
