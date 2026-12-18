# Architecture

## Components

| Part | Where | Language | Job |
|------|-------|----------|-----|
| Firmware | `firmware/` | C, ESP-IDF 5.5.7, LVGL 9.5, NimBLE | USB and Bluetooth HID device, UI, touch, firmware updates |
| Companion | `companion/` | C# (.NET 8, WinForms tray) | sensors, audio, icons, launchers, Claude usage, firmware updates |

## Firmware

```
app_main
 ├─ link_init()      link task (core 0, prio 4): parses messages into the model
 ├─ usb_hci_start()  tud task (core 0, prio 6): TinyUSB device stack
 │                   hci_tx task (core 0, prio 5): sends key, consumer and data reports
 │                   over USB or Bluetooth
 ├─ ble_hid_start()  NimBLE host task + esp_hid event loop; ESP-Hosted SDIO to the C6
 └─ bsp_display_start_with_config()
                     LVGL task (esp_lvgl_adapter): rendering + touch
                     ui refresh timer (250 ms, in LVGL context)
```

| File | Responsibility |
|------|----------------|
| `main/main.c` | Start-up: NVS, link, USB, Bluetooth, display; marks the firmware good once the UI runs |
| `main/usb_hci.c` | PHY init, TinyUSB callbacks, frame reassembly per link, TX queue and link choice |
| `main/stream.c` | Video stream: screen snapshots coded as changes, touch samples, the log ring buffer |
| `main/ble_hid.c` | Bluetooth: HID-over-GATT device, advertising, bonding, flow-controlled sends |
| `main/tusb/usb_descriptors.c` | Device, configuration (FS + HS), HID report and string descriptors |
| `main/link.c` | cJSON parsing, binary icon messages, firmware update, shared model under a mutex |
| `main/ui.c` | All LVGL screens; reads a snapshot of the model every 250 ms |

### Links

USB and Bluetooth feed the same frame reassembly (`hci_rx_frame`, one buffer per link). Replies go to the link the companion last spoke on; keys go over USB when it's mounted, otherwise Bluetooth. Bluetooth sends wait for free NimBLE buffers before queuing a notification, because notifications have no flow control and esp_hid fails a send when the pool is empty.

### Threading rules

- **The model is the only shared state.** `link.c` writes it under `s_lock`. The UI calls `link_snapshot()`, copies the whole struct, and never touches the original.
- **The TinyUSB callback does no parsing.** `tud_hid_set_report_cb` reassembles frames and pushes the complete message into a FreeRTOS message buffer (32 KB). The link task parses it.
- **UI events never block.** A button press queues a `tx_item_t`, and `hci_tx` sends it. Key presses are press, 20 ms, release.
- **Icons live in PSRAM.** Each new icon gets a fresh buffer. The previous one is kept for one more generation and freed on the next replacement, so the UI is never left pointing at freed memory.

### Update strategy

Widgets are built once. The refresh timer only writes values. Lists (output devices, mixer rows, launchers) are rebuilt only when their *revision counter* changes, which happens when the set of items changes, not their values. Sliders ignore the PC's reports while pressed and after release until the PC reports the value you set (5 s at most), so your finger and the PC don't fight even when Bluetooth adds latency. The companion skips intermediate slider steps it has fallen behind on.

## Companion

```
Program (STA, tray icon)
 └─ DeckService worker thread (MTA)
     ├─ every 1 s: Sensors.Read() + CoreAudio + Mixer + ClaudeUsage.Latest → JSON → board
     ├─ on HELLO / connect: launcher list + 14 icons (binary)
     ├─ screenshots: SHOT:n → board snapshots the page → IMG → PNG
     ├─ commands from board (BlockingCollection): SETVOL, AUDIO, MIXVOL, MIXMUTE, ACTION
     └─ reader thread: HID input reports → frames → commands
```

| File | Responsibility |
|------|----------------|
| `DeckService.cs` | Finding the device (VID/PID + 65-byte reports), framing, main loop, commands |
| `Sensors.cs` | LibreHardwareMonitorLib in-process. Sensor names follow v1's tuned maps. |
| `CoreAudio.cs` | Output devices, master volume/mute (NAudio); default device (IPolicyConfig) |
| `Mixer.cs` | Per-app audio sessions (NAudio `AudioSessionManager`) |
| `Icons.cs` | Shell icon extraction → 48×48 → `RGB565A8` |
| `StatusLine.cs` | Claude Code status line mode: saves the plan limits Claude Code reports; registers/unregisters itself in Claude Code's settings |
| `ClaudeUsage.cs` | Turns the saved limits into the board's `cl` object (reset countdowns, stale windows) |
| `Config.cs` | `config.json`, `app:` Start-menu lookup, non-elevated launching |
| `Installer.cs` | Program Files copy + logon task (`HighestAvailable`) |
| `SelfTest.cs` | `--selftest <dir>`: icons as PNG, mixer and outputs as text |

### Why the companion runs elevated

CPU package temperature needs ring-0 MSR access, which LibreHardwareMonitor gets through the **PawnIO** driver, and only an elevated process can use it. The logon task runs with `HighestAvailable`, so there is one UAC prompt at install time and none afterwards.

Apps launched from the deck must **not** inherit elevation, so launchers start through `explorer.exe "<target>"`, which hands off to the user's normal shell.
