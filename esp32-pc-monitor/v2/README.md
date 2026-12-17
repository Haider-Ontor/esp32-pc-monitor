# P4 Deck: ESP32 PC Monitor v2

A desk control surface on the Waveshare **ESP32-P4-WIFI6-Touch-LCD-4.3**. It shows live PC telemetry, a master volume control, a per-app volume mixer and an audio output switcher, plus media keys, app launchers with real Windows icons, and your Claude plan limits. Everything runs over one USB cable.

v2 replaces v1's Python agent with a native USB device plus a small Windows companion you install once. There is no script to start, no COM port to pick and no LibreHardwareMonitor window. Plug it in and it works.

| | |
|---|---|
| ![SYSTEM page](docs/img/system.png) | ![CONTROL page](docs/img/control.png) |
| **SYSTEM:** load, temperatures and history for CPU, memory and both GPUs | **CONTROL:** media keys, Windows shortcuts and launchers with real app icons |
| ![AUDIO page](docs/img/audio.png) | ![CLAUDE page](docs/img/claude.png) |
| **AUDIO:** master volume, output device, per-app volume mixer | **CLAUDE:** 5-hour session and weekly plan limits |

These images are the board's own frame buffer, captured over USB (tray menu → **Save screenshots**), so they match the screen pixel for pixel.

---

## What it does

| Page | Contents |
|------|----------|
| **SYSTEM** | CPU, memory, GPU 0 (iGPU) and GPU 1 (dGPU) cards. Load is large, temperature and clock or VRAM are smaller, and each card has a 60-sample history graph. Tiles show network up/down, disk temperature and activity, battery, and a Claude summary that opens the CLAUDE page. |
| **CONTROL** | Previous, play/pause and next. Task Manager, Explorer, Desktop, Snip and Lock, each with its real Windows icon. Up to 8 launcher tiles with each app's actual icon (Firefox, WhatsApp, Terminal and so on). |
| **AUDIO** | Master volume slider, ±, and a mute button that shows the PC's real state. An output-device list (tap a device to make it the Windows default). A **volume mixer** with one slider and mute button per app playing sound. |
| **CLAUDE** | Gauges for the 5-hour session and 7-day weekly plan limits with reset times (the numbers `/usage` shows), plus the latest Claude Code session's model and context-window use. |

The top bar shows the link state (**PC LINKED**, **USB ONLY** or **NO USB**) and the PC's clock.

### Works with nothing installed

On its OTG port the board is a standard USB HID keyboard plus media keys, so these work on any PC with no driver or software:

- volume up and down, mute, previous, play/pause and next
- Task Manager, Explorer, Show Desktop, Snip and Lock
- the Windows sound-output picker (Win + Ctrl + V)

### Needs the companion (installed once)

The companion adds the telemetry, Claude limits, absolute volume, mixer, output switching and launchers with icons.

### Claude limits, without a login

The installer registers P4 Deck as Claude Code's **status line** command. After each reply, Claude Code passes it the plan's rate limits, which P4 Deck saves for the board. P4 Deck never reads or stores a Claude login or token, and makes no requests to Anthropic. A status line you already had keeps working: P4 Deck passes the same input on to it. The numbers update while you use Claude Code **in a terminal** (`claude`, including IDE terminals) and stay valid until their reset time. Claude Code sessions inside the Claude desktop app don't run a status line, so they don't update the page.

---

## Architecture

```
 ESP32-P4 board (USB OTG, High-Speed)                       Windows PC
 ┌───────────────────────────────────────┐                 ┌──────────────────────────────────────┐
 │ HID #0  keyboard + consumer control   │── no driver ───►│ Windows: keys, media, shortcuts      │
 │ HID #1  vendor, 64-byte in/out reports│◄─ no driver ───►│ P4Deck.exe (tray, starts at logon)   │
 │                                       │                 │  ├ LibreHardwareMonitorLib + PawnIO  │
 │ LVGL 9 UI, 800×480, GT911 touch       │                 │  ├ Core Audio: volume, mixer, output │
 │ link task ◄─ JSON + binary icons      │                 │  ├ Shell: app icons, launching       │
 └───────────────────────────────────────┘                 │  └ Claude usage (from Claude Code)   │
                                                           └──────────────────────────────────────┘
```

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for the full design.

---

## Hardware

| Item | Notes |
|------|-------|
| Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 | ESP32-P4 with 32 MB PSRAM and 32 MB flash. 4.3″ 480×800 MIPI-DSI IPS panel (ST7701), run in landscape. GT911 touch. |
| USB-C **USB OTG** port | the PC link in normal use (it also powers the board) |
| USB-C **USB TO UART** port | flashing and logs only |

> Check your chip revision. Boards with **ESP32-P4 v3.x** silicon need **ESP-IDF v5.5.7 or later**. v5.5.2's bootloader hangs on v3.2 with a watchdog reset loop and prints nothing. See [docs/HARDWARE.md](docs/HARDWARE.md).

---

## Quick start

### 1. Flash the board

```powershell
cd firmware
idf.py set-target esp32p4
idf.py -p COM12 build flash monitor
```

Use the COM port of the **USB TO UART** connector. Full instructions, including VS Code, are in [docs/BUILD.md](docs/BUILD.md).

### 2. Install the companion (once)

Download `P4Deck.exe` from the release, or build it from [companion/](companion/). Run it and click **Yes**, then accept the single Windows admin prompt.

It installs to `C:\Program Files\P4Deck`, registers a logon task that runs it elevated (needed for CPU temperatures) with no prompt at later logins, and starts it immediately.

### 3. Plug the OTG port into the PC

The top bar turns green (**PC LINKED**) within a second. That's it.

---

## Customising

Launchers are configured in `C:\ProgramData\P4Deck\config.json`; open it from the tray icon with **Edit launchers…**, then choose **Reload launchers**:

```json
{
  "version": 2,
  "launchers": [
    { "id": "firefox",   "label": "Firefox",   "target": "app:Firefox" },
    { "id": "downloads", "label": "Downloads", "target": "shell:Downloads" },
    { "id": "code",      "label": "VS Code",   "target": "C:\\Users\\me\\AppData\\Local\\Programs\\Microsoft VS Code\\Code.exe" }
  ]
}
```

`app:<name>` finds any Start-menu app by name, including Store apps such as WhatsApp. Icons are taken from the target automatically. See [docs/COMPANION.md](docs/COMPANION.md) for every option.

---

## Design notes

These carry over from v1.

**Never show a zero you didn't measure.** Missing sensors are `null`, shown as `--`, and break the history trace.

**Absolute values, never deltas.** Volume is sent as a level, so a dropped packet can't leave the two ends disagreeing.

**Whitelisted commands only.** The board sends a launcher *id*, and the companion looks it up in its own config. It never executes received text.

v2 adds the following.

**The board must be useful on its own.** Keys and media controls are plain HID, so the deck still does something on a PC that has never seen it.

**No COM port.** The data channel is a vendor HID interface. Windows binds HID without drivers, any number of processes can open it, and a COM port's "Access is denied" lock can't happen. The UART port stays free for flashing while the deck runs.

**Icons are pixels, not names.** The companion renders each app's real Windows icon at 48×48 and sends it as LVGL `RGB565A8` bytes. The board needs no image decoder and no font, and new apps need no firmware change.

---

## Documentation

- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): components, tasks, data flow and threading
- [docs/PROTOCOL.md](docs/PROTOCOL.md): USB descriptors, framing, every message both ways
- [docs/HARDWARE.md](docs/HARDWARE.md): ports, chip revision, display and touch orientation
- [docs/BUILD.md](docs/BUILD.md): toolchain install, building, flashing, VS Code
- [docs/COMPANION.md](docs/COMPANION.md): install, config, tray menu, logs, uninstall
- [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md): every failure hit during development and its real cause

## Licence

MIT. Display and touch bring-up uses Waveshare's BSP component for this board.
