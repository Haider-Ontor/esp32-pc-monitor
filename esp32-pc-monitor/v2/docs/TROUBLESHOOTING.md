# Troubleshooting

Every problem below happened during development. Each entry gives the symptom, the real cause and the fix.

## Build

**`ninja: error: loading 'CMakeFiles/rules.ninja': The system cannot find the path specified`**
The project path is too long: CMake's object-file paths went past 250 characters. Move the project to a short path such as `C:\dev\p4-deck`.

**`File .component_hash or CHECKSUMS.json for component "espressif/button" ... does not exist`**
Same cause: the managed-component download was cut off by the path length. Use a short path, then delete `managed_components/` and `dependencies.lock`.

**`Bootloader binary size 0x60e0 bytes is too large for partition table offset 0x8000`**
The bootloader log level was raised to INFO. Keep `CONFIG_BOOTLOADER_LOG_LEVEL_WARN=y`.

## Flashing and boot

**Update firmware… says `not an app image`**
You picked the merged flash image. Use `p4_deck.bin`.

**Update fails with `no reply (waiting for OTA:READY)`**
The board didn't answer. Check that it shows as connected, then try again; a failed update leaves the running firmware untouched.

**After an update the board shows the old version again**
The new firmware didn't reach a working UI on its first boot, so the bootloader rolled back. Check the boot log on the UART port.

**esptool: `bootloader.bin requires chip revision in range v0.1 - v1.99 (this chip is revision v3.2)`**
The build targeted pre-v3 silicon. `sdkconfig.defaults` must have `# CONFIG_ESP32P4_SELECTS_REV_LESS_V3 is not set` and `CONFIG_ESP32P4_REV_MIN_300=y`. Delete `sdkconfig` and rebuild.

**Endless `rst:0x10 (CHIP_LP_WDT_RESET)` right after `entry 0x4ffac2c0`, with no bootloader output**
ESP-IDF v5.5.2's bootloader on v3.2 (ECO7) silicon. Use ESP-IDF v5.5.7 or newer.

**esptool `No serial data received`, and the board stays silent**
The board needed a power cycle. Unplug both cables and reconnect.

## Display and touch

**Screen draws correctly but taps do nothing, or hit the wrong control**
The display is rotated in software but touch isn't. Keep `.touch_flags = { .swap_xy = 1, .mirror_x = 1 }` with `ESP_LV_ADAPTER_ROTATE_90`. See HARDWARE.md.

## Link

**Top bar shows USB ONLY**
The board is plugged in and enumerated, but the companion isn't talking to it. Check the tray icon, or run `schtasks /Query /TN P4Deck /V /FO LIST`.

**Top bar shows NO LINK**
Neither link is up. For USB, the OTG cable must be connected (the UART port doesn't carry the link); check Device Manager for **USB Composite Device** `VID_303A&PID_4D44`. For Bluetooth, pair it first (Settings → Bluetooth & devices → Add device → **P4 Deck**).

**Top bar shows BT ONLY**
Windows is connected over Bluetooth but the companion isn't. It retries every 10 s; check the tray icon and the log.

**P4 Deck doesn't appear in Add device, or pairing fails**
Check the boot log for `ble_hid: advertising as "P4 Deck"`. If it's missing, look for ESP-Hosted errors. If Windows had paired it before, remove the old entry first; the board accepts re-pairing on its own.

**Volume slider jumps back over Bluetooth**
Fixed in 2.2.0 (the slider now waits for the PC to confirm). Update both the firmware and the companion.

**The logon task's last result is `0x80070002` (file not found)**
The exe was installed somewhere the Task Scheduler can't see. Current builds install to Program Files. Re-run `P4Deck.exe --install`.

## Companion

**CPU temperature shows `--`**
The companion isn't elevated. It must run from the logon task (`HighestAvailable`), not by double-clicking the installed exe. The PawnIO driver must also be installed; LibreHardwareMonitor's installer adds it.

**Mixer is empty, or shows only "System sounds"**
Only apps with an audio session on the **default** output device are listed. Start playback in the app.

**Launcher shows text but no icon**
`app:` didn't match a Start-menu name, or the target is a bare URI. Set `"icon"` explicitly, and check the log or `--selftest`.

**`InvalidCastException: ... MMDeviceEnumeratorComObject to type 'MMDeviceEnumerator'`**
A development note: if you mix your own `[ComImport]` class for `MMDeviceEnumerator` with NAudio's, .NET caches one RCW type per CLSID. Use one wrapper everywhere.

## Claude page

**Shows "Waiting for Claude Code"**
Claude Code hasn't run the status line since P4 Deck was installed. Start a new Claude Code session (sessions read their settings when they start) and send a message. Check that `statusLine.command` in `%USERPROFILE%\.claude\settings.json` starts with `'C:/Program Files/P4Deck/P4Deck.exe'`. Plan limits are only reported on Pro, Max and Ultra plans, and only by Claude Code in a terminal: sessions in the Claude desktop app don't run a status line. Install the CLI (`winget install Anthropic.ClaudeCode`) and use `claude` once.

**Flashing fails with `A serial exception error occurred: Write timeout`**
The CH343 USB-serial bridge stopped responding mid-flash. Unplug both cables for a few seconds, plug them back in, and flash again.
