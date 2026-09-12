# Troubleshooting

Every entry below is a failure actually encountered building this, with the
cause that turned out to be real rather than the one it looked like.

---

## Build failures

### `Invalid argument` on an `#include`

```
error: .../SensorLib/src/touch/TouchDrvInterface.hpp: Invalid argument
```

**OneDrive.** Not a missing file — a missing file gives `No such file or
directory`. `Invalid argument` is what the compiler gets when it opens a
OneDrive *placeholder*: a file that shows a real size in Explorer but whose
contents live in the cloud. gcc can't dereference the reparse point.

Move the Arduino sketchbook out of any synced folder — `C:\Arduino` works.
File → Preferences → Sketchbook location. Right-click → "Always keep on this
device" fixes it temporarily, but OneDrive will dematerialise the files again
on its own schedule and the error reappears weeks later.

### `demos/lv_demos.h: No such file or directory`

LVGL keeps `demos/` outside `src/`, and Arduino only puts `src/` on the include
path for libraries that have one. The file exists; it just isn't reachable.

You don't need it. Comment out the include and replace `lv_demo_widgets()`
with your own UI — this project never touches it.

### `class Arduino_RGB_Display has no member named Display_Brightness`

You installed `GFX_Library_for_Arduino` from the Library Manager. This board's
backlight runs through the AXP2101 PMU, and only Waveshare's patched
`Arduino_GFX` has that method. Delete it and copy Waveshare's from the demo
pack's `libraries/` folder.

### `invalid conversion from 'int' to 'lv_part_t'`

LVGL's style **getters** take `lv_part_t` (an enum); the **setters** take
`lv_style_selector_t` (a uint32). C++ won't implicitly convert `0` to an enum,
so getters need `LV_PART_MAIN` spelled out even where setters accept `0`.

### Builds take forever

Add Windows Defender exclusions for `%LOCALAPPDATA%\Temp`,
`%LOCALAPPDATA%\Arduino15` and your sketchbook. Defender scans every one of the
thousands of object files as it's written; excluding them typically halves
build time.

Also: changing **any** Tools-menu setting invalidates the cached library build
and forces a full rebuild. Set them once, then leave them alone.

---

## Runtime failures

### Black screen, but the code compiled and uploaded

**PSRAM is not set to OPI.** The module has octal-bus PSRAM; set wrong, the
framebuffer allocation fails. Tools → PSRAM → OPI PSRAM.

Second suspect: the expander reset sequence ran in the wrong order, or
`gfx->begin()` ran before it. See [HARDWARE.md](HARDWARE.md).

### `Access is denied` opening the COM port

Windows grants a serial port to one process exclusively. Close the Arduino
Serial Monitor — the whole IDE if unsure, since it can hold the port with the
monitor tab closed. A previous agent process still running is the other common
cause.

### Board says `waiting for host`, but macros work

Traffic flows board → PC but not PC → board. Macro lines are ~20 bytes;
telemetry is ~470.

**The UART RX buffer defaults to 256 bytes.** A burst larger than that loses
its tail, the JSON fails to parse, and the link never comes up — silently,
because a rejected parse looks exactly like no data at all.

```c
Serial.setRxBufferSize(4096);   // MUST be before Serial.begin()
Serial.begin(115200);
```

The header shows `rx ok/bad` counters to tell these apart:

| Display | Meaning |
|---------|---------|
| `rx 0/0` | nothing arriving — wrong port, or agent not running |
| `rx 0/N` | arriving but not parsing — truncation or protocol mismatch |

### Agent connected, but nothing on screen, and no macros either

Wrong COM port. The board presents two, and only one matches your **USB CDC On
Boot** setting.

```
python agent/pc_agent.py --list
```

`1A86` is the CH343 UART bridge (CDC On Boot = Disabled). `303A` is native USB
(CDC On Boot = Enabled). Press RESET with the agent connected — if the port is
right you'll see `[board] #boot pc_monitor` immediately.

### Clock shows `--:--:--`

The agent isn't sending `clk`. Older versions didn't. Update the agent.

---

## Sensor problems

### Temperatures all read zero

LibreHardwareMonitor isn't running as Administrator. Right-click → Run as
administrator.

### `LHM unreachable`

Options → Remote Web Server → **Run**. This toggle doesn't reliably persist
across restarts. Verify with `curl http://localhost:8085/data.json`.

### A field reads `null`

Sensor names differ between vendors. Dump yours and edit `MATCHERS`:

```
python agent/pc_agent.py --sensors
```

Known differences found during development:

- AMD CPUs report `Core (Tctl/Tdie)`; Intel reports `CPU Package`.
- The Radeon 780M iGPU has **no** `GPU Core` temperature — only `GPU VR SoC`,
  which is the voltage-regulator sensor, not the die.
- AMD integrated graphics often report `GPU Core` load as a flat 0%; `D3D 3D`
  tracks real work.
- `Virtual Memory` includes the pagefile and reports a much larger total than
  you have. Match `Total Memory` for physical RAM.
- A CPU named `AMD Ryzen 7 260 w/ Radeon 780M Graphics` collides with GPU
  matchers keyed on `radeon`. Match `amd radeon` — the CPU string doesn't
  contain it.

### GPU1 always shows `dgpu powered down`

Usually correct. On hybrid-graphics laptops the discrete GPU leaves the sensor
tree entirely when idle. Open something that uses it and the row lights up.

If it never appears even under load, confirm LHM itself lists it — re-run
`--sensors` while the GPU is busy.

### Volume slider does nothing

`pip install pycaw comtypes`. Without pycaw the agent can only send media keys,
which nudge blindly and can't report the current level or mute state.

---

## WiFi mode

In order of likelihood:

1. **Firewall** — allow Python on Private networks, port 8080.
2. **VPN** — clients like Surfshark can swallow LAN traffic. Enable local
   network access or disconnect.
3. **AP isolation** — blocks device-to-device traffic entirely. Common on
   university, hotel and guest networks.
4. **DHCP** — give the PC a static reservation, or the address changes and the
   board silently stops finding it.

Test from a phone browser at `http://<pc-ip>:8080/stats`. If the phone can't
load it, neither can the board, and it isn't a firmware problem.
