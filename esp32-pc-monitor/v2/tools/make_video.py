"""Compose a demo video from P4 Deck recordings (tray -> Record video).

    python make_video.py story.json out.mp4

story.json lists chapters, each a time range of one recording played at a speed:
    {"fps": 30, "chapters": [{"rec": "<folder>", "from": "00:59:54.1", "to": "00:59:58",
                              "speed": 1, "title": "Live dashboard"}, ...]}
Times are the PC's local clock on the recording's date. The board's frames are shown 1:1
(800x480); everything else (log, touch marks, link badge, chapter bar) is drawn around them from
the recording's own data.
"""
import datetime as dt
import json
import re
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, str(Path(__file__).parent))
import deckvid  # noqa: E402

W, H = 1280, 720
DEV = (24, 92)                      # device frame position (800x480, 1:1)
PANEL = (848, 92, 1256, 572)        # log panel
BG = (9, 12, 17)
EDGE = (43, 54, 68)
DIM = (125, 138, 155)
TEXT = (230, 236, 242)
ACCENT = (34, 211, 238)
USB_C = (74, 222, 128)
BT_C = (96, 165, 250)
BOARD_C = (103, 232, 249)
PC_C = (251, 191, 36)

FONTS = Path("C:/Windows/Fonts")
f_title = ImageFont.truetype(str(FONTS / "segoeuib.ttf"), 28)
f_cap = ImageFont.truetype(str(FONTS / "segoeui.ttf"), 26)
f_small = ImageFont.truetype(str(FONTS / "segoeui.ttf"), 15)
f_smallb = ImageFont.truetype(str(FONTS / "segoeuib.ttf"), 15)
f_badge = ImageFont.truetype(str(FONTS / "segoeuib.ttf"), 17)
f_mono = ImageFont.truetype(str(FONTS / "consola.ttf"), 13)
f_big = ImageFont.truetype(str(FONTS / "segoeuib.ttf"), 30)

NOISE = re.compile(r"esp_image: segment|transport: EVENT|claude usage:|tick: |os_wrapper|sdio_wrapper: (Queues|Function)|"
                   r"H_SDIO_DRV: (generate|Starting)|st7701|ESP32_P4_4_3|ledc:|i2c.master|esp_lvgl:touch|vhci_drv|"
                   r"usb_phy|stream: streaming (started|stopped)|^board (dis)?connected$|^firmware update \d")


def ms_of(rec_date, hhmmss):
    h, m, s = hhmmss.split(":")
    t = dt.datetime.combine(rec_date, dt.time(int(h), int(m))) + dt.timedelta(seconds=float(s))
    return int(t.timestamp() * 1000)


def load(rec, t0, t1):
    """Frames (display time, rgb, touches with display times) and events, around [t0, t1]."""
    frames, offset, last_board = [], None, None
    for pc_ms, board_ms, rgb, touches in deckvid.frames(rec):
        if last_board is not None and board_ms < last_board:
            offset = None                         # the board restarted: new clock
        last_board = board_ms
        o = pc_ms - board_ms
        offset = o if offset is None else min(offset, o + 0)   # smallest latency seen this boot
        t = board_ms + offset
        if t < t0 - 30000 or t > t1 + 2000:
            continue
        frames.append((t, rgb.copy(), [(bt + offset, x, y, st) for bt, x, y, st in touches]))
    return frames, deckvid.events(rec)


def rounded(d, box, r, fill=None, outline=None, width=1):
    d.rounded_rectangle(box, r, fill=fill, outline=outline, width=width)


def log_lines(events, t, n):
    out = []
    for e in events:
        if e["t"] > t:
            break
        text = re.sub(r"\x1b\[[0-9;]*m", "", e["text"]).strip()
        if not text or NOISE.search(text):
            continue
        level = "I"
        m = re.match(r"^([IWE]) \(\d+\) (.*)$", text)
        if m:
            level, text = m.group(1), m.group(2)
        out.append((e["t"], e["src"], level, text))
    return out[-n:]


def link_at(events, t):
    link = None
    for e in events:
        if e["t"] > t:
            break
        m = re.search(r"linked over (USB|Bluetooth)", e["text"])
        if m and e["src"] == "pc":
            link = m.group(1)
    return link


def restarting(events, frames, t):
    """True between 'it is restarting' and the first frame after it."""
    last = None
    for e in events:
        if e["t"] > t:
            break
        if "it is restarting" in e["text"]:
            last = e["t"]
    if last is None:
        return False
    return not any(last + 500 < ft <= t for ft, _, _ in frames)


def draw_frame(ch, chapters, k, t, frame, touches_recent, events, frames, total_out, out_t):
    img = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(img, "RGBA")

    # header
    d.text((24, 26), "P4 Deck", font=f_title, fill=TEXT)
    d.text((24 + d.textlength("P4 Deck  ", font=f_title), 28), ch["title"], font=f_cap, fill=ACCENT)

    # device frame
    x0, y0 = DEV
    rounded(d, (x0 - 6, y0 - 6, x0 + 806, y0 + 486), 14, fill=(0, 0, 0), outline=EDGE, width=2)
    if frame is not None:
        img.paste(Image.fromarray(frame), (x0, y0))
    d = ImageDraw.Draw(img, "RGBA")
    if restarting(events, frames, t):
        d.rectangle((x0, y0, x0 + 800, y0 + 480), fill=(0, 0, 0, 190))
        msg = "Restarting into the new firmware..."
        d.text((x0 + 400 - d.textlength(msg, font=f_big) / 2, y0 + 220), msg, font=f_big, fill=TEXT)

    # touches: a fading trail of the last 0.5 s of samples, a filled dot while pressed, a ripple on release
    for tt, x, y, st in touches_recent:
        age = (t - tt) / 500.0
        if age < 0 or age > 1:
            continue
        cx, cy = x0 + x, y0 + y
        if st:
            r = 16 if age < 0.12 else 10 * (1 - age) + 4
            a = int(200 * (1 - age))
            d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=(255, 255, 255, a // 2), outline=(255, 255, 255, a), width=2)
        else:
            r = 16 + 30 * age
            d.ellipse((cx - r, cy - r, cx + r, cy + r), outline=(255, 255, 255, int(220 * (1 - age))), width=3)

    # right header: link badge, speed, real clock
    link = link_at(events, t) or ch.get("link")    # "link": the link when the recording started
    bx = PANEL[0]
    if link:
        col = USB_C if link == "USB" else BT_C
        label = "USB-C" if link == "USB" else "Bluetooth"
        wdt = d.textlength(label, font=f_badge) + 44
        rounded(d, (bx, 26, bx + wdt, 60), 17, fill=col + (40,), outline=col, width=2)
        d.ellipse((bx + 14, 38, bx + 24, 48), fill=col)
        d.text((bx + 32, 31), label, font=f_badge, fill=col)
        bx += wdt + 10
    sp = ch["speed"]
    if sp != 1:
        label = f"{sp:g}x speed"
        wdt = d.textlength(label, font=f_badge) + 28
        rounded(d, (bx, 26, bx + wdt, 60), 17, fill=(255, 255, 255, 18), outline=EDGE, width=2)
        d.text((bx + 14, 31), label, font=f_badge, fill=DIM)
    clock = dt.datetime.fromtimestamp(t / 1000).strftime("%H:%M:%S")
    d.text((PANEL[2] - d.textlength(clock, font=f_badge), 33), clock, font=f_badge, fill=DIM)

    # log panel
    px0, py0, px1, py1 = PANEL
    rounded(d, (px0, py0 - 6, px1, py1 + 6), 12, fill=(16, 21, 29), outline=EDGE, width=1)
    d.text((px0 + 16, py0 + 6), "LIVE LOG", font=f_smallb, fill=DIM)
    leg = "P4 board    PC companion"
    lx = px1 - 16 - d.textlength(leg, font=f_small)
    d.text((lx, py0 + 6), "P4", font=f_smallb, fill=BOARD_C)
    d.text((lx + d.textlength("P4 ", font=f_small), py0 + 6), "board", font=f_small, fill=DIM)
    lx2 = lx + d.textlength("P4 board    ", font=f_small)
    d.text((lx2, py0 + 6), "PC", font=f_smallb, fill=PC_C)
    d.text((lx2 + d.textlength("PC ", font=f_small), py0 + 6), "companion", font=f_small, fill=DIM)
    lines = log_lines(events, t, 25)
    y = py0 + 36
    for et, src, level, text in lines:
        fresh = max(0.0, 1 - (t - et) / 600.0)
        tag_col = BOARD_C if src == "board" else PC_C
        col = TEXT if level == "I" else ((250, 204, 21) if level == "W" else (248, 113, 113))
        if fresh > 0:
            d.rectangle((px0 + 8, y - 1, px1 - 8, y + 15), fill=tag_col + (int(40 * fresh),))
        stamp = dt.datetime.fromtimestamp(et / 1000).strftime("%H:%M:%S")
        d.text((px0 + 14, y), stamp, font=f_mono, fill=DIM)
        d.text((px0 + 82, y), "P4" if src == "board" else "PC", font=f_mono, fill=tag_col)
        d.text((px0 + 104, y), text[:41], font=f_mono, fill=col)
        y += 17.5

    # chapter bar
    by0, by1 = 604, 612
    x = 24
    span = W - 48
    acc = 0.0
    for i, c in enumerate(chapters):
        wdt = span * c["out"] / total_out
        done = min(1.0, max(0.0, (out_t - acc) / c["out"]))
        rounded(d, (x, by0, x + wdt - 6, by1), 4, fill=(255, 255, 255, 25))
        if done > 0:
            rounded(d, (x, by0, x + max(8, (wdt - 6) * done), by1), 4, fill=ACCENT if i == k else (ACCENT + (120,)))
        d.text((x, by1 + 10), c["title"], font=f_smallb if i == k else f_small, fill=TEXT if i == k else DIM)
        x += wdt
        acc += c["out"]
    foot = "Recorded live from the board over its own USB / Bluetooth link: real frames, real touches, real logs."
    d.text((24, 676), foot, font=f_small, fill=DIM)
    return img


def main():
    story = json.loads(Path(sys.argv[1]).read_text())
    out = sys.argv[2]
    fps = story.get("fps", 30)
    chapters = story["chapters"]
    cache = {}
    for c in chapters:
        rec = c["rec"]
        date = dt.datetime.strptime(Path(rec).name[:8], "%Y%m%d").date()
        c["t0"], c["t1"] = ms_of(date, c["from"]), ms_of(date, c["to"])
        c["out"] = (c["t1"] - c["t0"]) / 1000.0 / c["speed"]
        key = (rec, c["t0"], c["t1"])
        print(f"loading {Path(rec).name} {c['from']}-{c['to']}", flush=True)
        cache[key] = load(rec, c["t0"], c["t1"])
        c["key"] = key
    total = sum(c["out"] for c in chapters)
    print(f"total {total:.2f} s", flush=True)

    ff = subprocess.Popen(["ffmpeg", "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}",
                           "-r", str(fps), "-i", "-", "-c:v", "libx264", "-preset", "slow", "-crf", "12", "-tune", "animation",
                           "-pix_fmt", "yuv420p", "-movflags", "+faststart", out], stdin=subprocess.PIPE)
    out_t = 0.0
    n_total = int(round(total * fps))
    acc = 0.0
    for k, c in enumerate(chapters):
        frames, events = cache[c["key"]]
        n = int(round((acc + c["out"]) * fps)) - int(round(acc * fps))
        for i in range(n):
            out_t = acc + i / fps
            t = c["t0"] + (i / fps) * c["speed"] * 1000
            frame, recent = None, []
            for ft, rgb, touches in frames:
                if ft <= t:
                    frame = rgb
                for tt, x, y, st in touches:
                    if t - 500 <= tt <= t:
                        recent.append((tt, x, y, st))
            img = draw_frame(c, chapters, k, t, frame, recent, events, frames, total, out_t)
            ff.stdin.write(img.tobytes())
        acc += c["out"]
        print(f"chapter {k + 1}/{len(chapters)} done", flush=True)
    ff.stdin.close()
    ff.wait()
    print(f"wrote {out} ({n_total} frames)")


if __name__ == "__main__":
    main()
