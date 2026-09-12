# Protocol

Newline-delimited JSON in one direction, newline-delimited commands in the
other. Self-resynchronising: a corrupted line costs one update, and the next
newline puts both ends back in step.

## PC → board (once per second)

```json
{"ok":true,
 "cpu":{"t":53.3,"l":8.5,"c":2702.0},
 "gpu0":{"n":"AMD Radeon 780M","t":49.0,"l":15.0,"v":335.0},
 "gpu1":{"n":"GeForce RTX 5060","t":52.7,"l":0.0,"v":252.0},
 "ram":{"u":9.9,"t":15.3,"l":64.9},
 "net":{"u":12.4,"d":180.2},
 "bat":{"p":68.0,"c":true,"w":57.5},
 "dsk":{"t":44.0,"l":1.0},
 "vol":{"p":70,"m":false},
 "clk":"14:32:07","dat":"TUE 09 SEP"}
```

Keys are single letters to keep the payload near 470 bytes.

| Group | Key | Meaning | Unit |
|-------|-----|---------|------|
| `cpu` | `t` `l` `c` | temperature, load, clock | °C, %, MHz |
| `gpu0` `gpu1` | `n` `t` `l` `v` | name, temp, load, VRAM used | –, °C, %, MB |
| `ram` | `u` `t` `l` | used, total, load | GB, GB, % |
| `net` | `u` `d` | upload, download | KB/s |
| `bat` | `p` `c` `w` | percent, charging, rate | %, bool, W |
| `dsk` | `t` `l` | temperature, activity | °C, % |
| `vol` | `p` `m` | level, muted | 0–100, bool |
| — | `clk` `dat` | host wall clock, host date | `HH:MM:SS`, free text |

### null is meaningful

Any value may be `null`, meaning **not measured**. The board renders `--` and
breaks the history trace rather than plotting zero. `"gpu1":{"n":null,...}`
means no discrete GPU is visible — on a hybrid laptop that's the normal state
whenever the card is asleep.

### Clock

Sent pre-formatted; date formatting on an MCU costs more than the bytes it
saves, and the board has no timezone or locale. The board latches the value and
ticks it forward locally between packets, so the clock keeps running through a
link drop. An agent that omits `clk` leaves the board showing `--:--:--`.

## Board → PC

```
ACTION:open_firefox
SETVOL:75
#any other line is debug output
```

`ACTION:` names must exist in the agent's `ACTIONS` dictionary; unknown names
are rejected and logged. The agent never executes received text as a command.

`SETVOL:` carries an **absolute** 0–100 level, never a delta. Deltas compound —
a single dropped packet would leave the two ends permanently disagreeing, and
every later adjustment would inherit the error.

Lines starting with `#` are board diagnostics. The agent prints them prefixed
`[board]` so you keep visibility without a second serial connection.

## Transports

### USB serial (default)

115200 baud over the CH343 bridge. Windows grants a COM port to one process
exclusively — **close the Arduino Serial Monitor before starting the agent**,
or it fails with `Access is denied`.

The agent reconnects automatically when the port disappears, which happens on
every reflash, so it can stay running through an edit cycle.

Set `Serial.setRxBufferSize(4096)` **before** `Serial.begin()`. The ESP32
default is 256 bytes; a ~470-byte payload arriving in one burst loses its tail,
the JSON fails to parse, and the link silently never comes up.

### WiFi

`python pc_agent.py --wifi` serves:

| Method | Path | Purpose |
|--------|------|---------|
| GET | `/stats` | the object above |
| GET | `/sensors` | every sensor LHM exposes, for tuning |
| GET | `/actions` | valid macro names |
| POST | `/action` | `{"action":"open_firefox"}` |
| POST | `/volume` | `{"level":75}` |

Requires a firewall rule on port 8080, a VPN configured to allow local network
access, and AP isolation disabled on the router. USB avoids all three.
