# ESP32 PC Monitor

A touch-screen control deck for your Windows PC, built on Espressif ESP32 boards. It shows live hardware telemetry and controls volume, audio devices, media and apps. The current version also shows your Claude plan limits.

[![Latest release](https://img.shields.io/github/v/release/Haider-Ontor/esp32-pc-monitor)](https://github.com/Haider-Ontor/esp32-pc-monitor/releases/latest)
[![Licence: MIT](https://img.shields.io/badge/licence-MIT-blue)](LICENSE)

## v2 · P4 Deck (current)

Waveshare **ESP32-P4-WIFI6-Touch-LCD-4.3**, 800×480. Connects over **one USB-C cable or Bluetooth**, plug and play.

[![P4 Deck promo video, playing](esp32-pc-monitor/v2/docs/video/p4deck-promo.webp)](esp32-pc-monitor/v2/docs/video/p4deck-promo.mp4)

<sub>The loop plays by itself; click it for the full video with sound (39 s, 1920×1080 at 60 fps). Everything on the screen is recorded from the board itself; the white rings are real touches.</sub>

<table>
<tr>
<td><img src="esp32-pc-monitor/v2/docs/img/system.png" alt="SYSTEM page"></td>
<td><img src="esp32-pc-monitor/v2/docs/img/control.png" alt="CONTROL page"></td>
</tr>
<tr>
<td><b>SYSTEM</b>: CPU, memory and both GPUs, with load, temperature and 60-second history; network, disk, battery and a Claude summary</td>
<td><b>CONTROL</b>: media keys, Windows shortcuts and eight launchers, each with the app's real icon</td>
</tr>
<tr>
<td><img src="esp32-pc-monitor/v2/docs/img/audio.png" alt="AUDIO page"></td>
<td><img src="esp32-pc-monitor/v2/docs/img/claude.png" alt="CLAUDE page"></td>
</tr>
<tr>
<td><b>AUDIO</b>: master volume, default output device, and a per-app volume mixer</td>
<td><b>CLAUDE</b>: 5-hour session and weekly plan limits with reset times, reported by Claude Code in a terminal, with no login</td>
</tr>
</table>

<sub>The screenshots are captured by the board itself, here over Bluetooth, so they match the screen pixel for pixel.</sub>

**Highlights**
- **No script to run.** The board is a native HID device over USB or Bluetooth. Keys and media controls work on any PC with nothing installed.
- **USB or Bluetooth, one port.** Pair it once and it works wirelessly; plug in USB-C and the companion switches to it within seconds.
- **Firmware updates from the tray**, over the same link (USB or Bluetooth), with automatic rollback if an update doesn't start. The UART port is needed only for the very first flash.
- **One-time install** of a small tray companion (`P4Deck.exe`) adds telemetry, volume, mixer, output switching, launchers and the Claude page. It starts by itself at every login.
- **Real app icons**, rendered on the PC and sent to the board, so adding an app needs no firmware change.
- **Claude limits without a login.** The companion asks the official Claude Code CLI, which reports the 5-hour and weekly limits with every reply. No token is read or stored.

### Quick start

You need the [board above](esp32-pc-monitor/v2/docs/HARDWARE.md), a USB-C cable, a Windows PC and Python (for the first flash only). There is nothing to compile.

1. Download `P4Deck.exe` and the file ending in `-full.bin` from the [latest release](https://github.com/Haider-Ontor/esp32-pc-monitor/releases/latest).
2. Connect the board's **USB TO UART** port and flash it once, using your own COM port and file name:

   ```powershell
   pip install esptool
   python -m esptool --chip esp32p4 -p COM12 write_flash 0x0 p4deck-v2.3.1-full.bin
   ```

3. Run `P4Deck.exe` once to install the companion.
4. Move the cable to the **USB OTG** port, or pair **P4 Deck** in Windows Bluetooth settings.

Stuck? See [Troubleshooting](esp32-pc-monitor/v2/docs/TROUBLESHOOTING.md) or [open an issue](https://github.com/Haider-Ontor/esp32-pc-monitor/issues).

**Learn more:** [v2 README](esp32-pc-monitor/v2/README.md) · [Download the latest release](https://github.com/Haider-Ontor/esp32-pc-monitor/releases/latest) · [Build & flash](esp32-pc-monitor/v2/docs/BUILD.md) · [Companion & config](esp32-pc-monitor/v2/docs/COMPANION.md)

**Reference:** [Architecture](esp32-pc-monitor/v2/docs/ARCHITECTURE.md) · [Protocol](esp32-pc-monitor/v2/docs/PROTOCOL.md) · [Hardware](esp32-pc-monitor/v2/docs/HARDWARE.md) · [Troubleshooting](esp32-pc-monitor/v2/docs/TROUBLESHOOTING.md)

## v1 · ESP32-S3 monitor

Waveshare ESP32-S3-Touch-LCD-4B, with a Python agent and LibreHardwareMonitor over USB serial or Wi-Fi. See the [v1 README](esp32-pc-monitor/README.md).

| | v1 | v2 (P4 Deck) |
|---|---|---|
| Board | ESP32-S3-Touch-LCD-4B, 480×480 | ESP32-P4-WIFI6-Touch-LCD-4.3, 800×480 |
| PC side | Python agent + LibreHardwareMonitor running | One-time install, starts at login |
| Link | USB serial (COM port) or Wi-Fi | Native USB HID or Bluetooth LE HID, no driver, no COM port |
| Audio | Volume | Volume, output switching, per-app mixer |
| Extras | Macro pad | Real app icons, Claude plan limits, on-device screenshots, updates over the link |

## Contributing

Bug reports, ideas and pull requests are welcome. For a bug, please include your board, the firmware version and whether you use USB or Bluetooth. If the project is useful to you, a star helps other people find it.

## Licence

MIT. See [LICENSE](LICENSE).
