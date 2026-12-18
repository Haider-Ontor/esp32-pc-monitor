# Protocol

## USB device

| Field | Value |
|-------|-------|
| VID / PID | `0x303A` / `0x4D44` |
| Speed | High-Speed (USB OTG 2.0 port) |
| Product | `P4 Deck`, serial `P4DECK-0001` |

| Interface | Class | Endpoints | Purpose |
|-----------|-------|-----------|---------|
| 0 | HID: keyboard (report 1) + consumer control (report 2) | IN 0x81 | Keystrokes and media keys. Needs no software. |
| 1 | HID: vendor page `0xFF00`, 64-byte input/output, no report ID | OUT 0x02, IN 0x82 | Companion data channel |

Polling interval is 1 ms at Full Speed (`bInterval` 1) and 125 µs at High Speed (`bInterval` 1), so the data channel moves up to 512 KB/s at High Speed.

The companion finds the data interface as the `303A:4D44` HID whose max input and output report length is **65** (64 bytes plus Windows' report-ID byte).

## Bluetooth LE

The board advertises as **P4 Deck** (appearance: keyboard) through the ESP32-C6 co-processor and accepts "Just Works" bonding with LE Secure Connections. Bonds are kept in NVS. It exposes one HID-over-GATT service whose report map holds all three reports:

| Report ID | Type | Contents |
|-----------|------|----------|
| 1 | input (+ LED output) | keyboard |
| 2 | input | consumer control |
| 3 | input + output, 64 bytes | the data channel, same framing as USB |

Device Information carries PnP ID `0x02, 303A, 4D44`, but Windows doesn't pass VID/PID through to Bluetooth HID devices (they read as `0000:0000`). The companion therefore picks the 65-byte collection under the HID service UUID `{00001812-…}` whose Bluetooth device Windows lists as **P4 Deck**, and writes reports with byte 0 = `3`. The MTU is 256 and the connection interval 7.5-15 ms; throughput is about 37 KB/s board → PC and 21 KB/s PC → board.

The board answers on the link the companion last spoke on. Keys go over USB when it's connected, otherwise over Bluetooth.

## Framing (data channel, both directions)

```
byte 0     bits 0-5: payload length (0..63)    bit 7: more frames follow
bytes 1-63 payload
```

A message is the payload of consecutive frames, up to and including the first frame with bit 7 clear. Messages can be text or binary.

## PC → board

### Stats (JSON, every second)

```json
{"ok":true,
 "cpu":{"t":53.3,"l":8.5,"c":2702},
 "gpu0":{"n":"AMD Radeon 780M","t":49.0,"l":15.0,"v":335},
 "gpu1":{"n":null,"t":null,"l":null,"v":null},
 "ram":{"u":9.9,"t":15.3,"l":64.9},
 "net":{"u":12.4,"d":180.2},
 "bat":{"p":68,"c":true,"w":57.5},
 "dsk":{"t":44,"l":1},
 "vol":{"p":70,"m":false},
 "mix":[[7504,"Spotify",80,false],[0,"System sounds",100,false]],
 "cl":{"s":34,"sr":"2h10m","w":61,"wr":"Mon 09:00"},
 "clk":"14:32:07","dat":"TUE 09 SEP"}
```

| Key | Meaning |
|-----|---------|
| `cpu` `gpu0` `gpu1` `ram` `net` `bat` `dsk` `vol` `clk` `dat` | Same as v1 (see v1's PROTOCOL.md). `null` means not measured. |
| `mix` | Per-app sessions on the default output: `[pid, name, volume 0-100, muted]`, at most 8, active first |
| `cl.s` / `cl.w` | Claude 5-hour session and 7-day weekly utilisation, in % |
| `cl.sr` / `cl.wr` | Session reset countdown and weekly reset day/time, preformatted |
| `cl.mn` / `cl.m` | Model and context-window use (%) of the latest Claude Code session |
| `cl.u` | Local time of Claude Code's last report |
| `cl.e` | Present instead when unavailable: `no data` |

### Sent when it changes, and on every HELLO

```json
{"aud":{"c":0,"l":["Speakers (Realtek(R) Audio)","Headphones (Nothing Headphone (1))"]}}
{"btn":[["firefox","Firefox"],["whatsapp","WhatsApp"]]}
```

These keys ride inside the stats object of the same tick.

### Screenshots

`SHOT:<page>` (text, pages 0-3) makes the board switch to that page, wait for it to render, and reply with an `IMG` message (below). `SHOT:99` returns to the first page.

### Icons (binary, after `btn`)

```
"ICN"  slot(1)  w(1)=48  h(1)=48  pixels(6912)
```

`slot` 0-7 is launchers in `btn` order; 8-12 is the fixed shortcuts (Task Manager, Explorer, Desktop, Snip, Lock); 13 is the Claude logo for the CLAUDE page. Pixels are LVGL **RGB565A8**: 48×48 little-endian RGB565 followed by 48×48 alpha bytes, with straight (non-premultiplied) alpha.

## Board → PC (text)

| Message | Meaning |
|---------|---------|
| `HELLO` | Board has just started hearing the companion; resend `aud`, `btn` and icons |
| `SETVOL:<0-100>` | Set master volume (absolute) |
| `AUDIO:<index>` | Make output device `index` of the last `aud.l` the default (console, multimedia and communications roles) |
| `MIXVOL:<pid>:<0-100>` | Set one app's volume |
| `MIXMUTE:<pid>` | Toggle one app's mute |
| `ACTION:<id>` | Run the launcher with this id from `config.json` |
| `VER:<version>` | Reply to `VER`: firmware version |
| `OTA:READY` / `OTA:ACK:<n>` / `OTA:OK` / `OTA:ERR:<reason>` | Firmware update replies (below) |
| `IMG` page(1) w(2, LE) + pixels | Binary reply to `SHOT`: the screen as RGB565 little-endian, `w` wide; height = (length - 6) / (2·w) |

Master mute and ± use HID consumer keys (interface 0), so they work without the companion.

## Firmware update

The board has two 8 MB app slots (`ota_0`, `ota_1`). An update writes the inactive one:

| PC | Board |
|----|-------|
| `OTA:BEGIN:<size>` | erases what's needed in the inactive slot, then `OTA:READY` |
| `OTD` offset(4, LE) crc32(4, LE) + up to 4000 bytes of the image (binary) | checks offset and CRC, writes, then `OTA:ACK:<bytes so far>`; a damaged or out-of-order chunk gets `OTA:NAK:<offset needed>` |
| … repeated, one chunk per answer, continuing from the offset the board gave … | |
| `OTA:END` | checks the image (header, checksum, SHA-256), makes it the boot slot, `OTA:OK`, restarts |

The companion resends a chunk that gets no answer (4 s over USB, 8 s over Bluetooth), so a lost report only costs a resend. The CRC is the standard CRC-32 (`esp_rom_crc32_le(0, …)`). Firmware before 2.3.0 takes `OTD` + data with no offset or CRC; the companion uses that format for boards that report an older `VER`. Any failure answers `OTA:ERR:<reason>`, and the running firmware stays. The image is the app binary (`build/p4_deck.bin`, magic `0xE9`, app-description magic `0xABCD5432`, project name `p4_deck`), not the merged flash image. Rollback is enabled: a new image that doesn't reach a working UI on first boot is abandoned at the next reset and the previous slot boots again. While an update runs the board shows a progress overlay.

`VER` (PC → board) asks for the running version; the companion sends it on every connect and logs the answer.

## Video stream

`STREAM:1` (PC → board) starts the stream, or asks for a fresh keyframe if it's running; `STREAM:0` stops it. While it runs, the board snapshots its screen up to 10 times a second (2 during a firmware update) and sends:

```
"VID" flags(1, bit 0 = keyframe) t_ms(4) w(2) h(2) sum(4) ntouch(1) touch[ntouch] tokens…
touch  = t_ms(4) x(2) y(2) state(1: 1 pressed, 0 released)     every touch-controller read while pressed, plus the release
token  = u16 LE: 00nnnnnnnnnnnnnn  skip n pixels (unchanged from the previous frame)
                 01nnnnnnnnnnnnnn  n RGB565 pixels follow
                 10nnnnnnnnnnnnnn  one RGB565 pixel follows, repeated n times
sum    = 32-bit sum of every pixel of the resulting frame
```

A keyframe is coded against an all-black frame. If the result doesn't add up to `sum` (a report was lost), the companion sends `STREAM:1` for a new keyframe. Before each frame the board sends the log lines written since the last one as `"LOG"` + text; it keeps the last 8 KB from boot, so the boot log arrives after a restart. A frame is skipped while the previous one is still being sent, so the rate adapts to the link.
