"""Render the P4 Deck promo video from board recordings (tray -> Record video).

    python promo.py promo.json out.mp4

promo.json is the storyboard: an intro card, scenes (a time range of a recording, played at a
speed, with a headline and optional callouts) and an end card. The soundtrack comes from
promo_audio.py and is muxed in as AAC. The board's screen is always shown
1:1 (800x480, never scaled); the device body, text and highlights are drawn around it.
"""
import datetime as dt
import json
import math
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

sys.path.insert(0, str(Path(__file__).parent))
from make_video import load, ms_of  # noqa: E402

W, H, FPS = 1920, 1080, 30
SCR = (910, 300)                  # screen origin while scenes play
BEZEL = 26
TEXT_X = 150

FONTS = Path("C:/Windows/Fonts")


def font(name, size):
    return ImageFont.truetype(str(FONTS / name), size)


F_EYEBROW = font("seguisb.ttf", 22)
F_HEAD = font("segoeuib.ttf", 70)
F_SUB = font("segoeui.ttf", 30)
F_TITLE = font("segoeuib.ttf", 150)
F_TAG = font("segoeuil.ttf", 46)
F_PILL = font("seguisb.ttf", 24)
F_SMALL = font("seguisb.ttf", 20)
F_END = font("segoeuib.ttf", 84)
F_END2 = font("segoeui.ttf", 30)
F_MARK = font("segoeuib.ttf", 24)

WHITE = (240, 244, 248)
GREY = (150, 162, 178)


def hexrgb(s):
    s = s.lstrip("#")
    return tuple(int(s[i:i + 2], 16) for i in (0, 2, 4))


def ease_out(x):
    x = min(1.0, max(0.0, x))
    return 1 - (1 - x) ** 3


def ease_io(x):
    x = min(1.0, max(0.0, x))
    return 4 * x ** 3 if x < 0.5 else 1 - (-2 * x + 2) ** 3 / 2


def mix(a, b, k):
    return tuple(int(round(a[i] + (b[i] - a[i]) * k)) for i in range(3))


# ---------- static layers ----------

yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
BASE = np.zeros((H, W, 3), np.float32)
BASE[:] = np.array([7, 9, 14], np.float32)
BASE += (yy / H)[..., None] * np.array([4, 5, 10], np.float32)


def glow_mask(cx, cy, r):
    d = np.sqrt(((xx - cx) / r) ** 2 + ((yy - cy) / (r * 0.75)) ** 2)
    return np.clip(1 - d, 0, 1) ** 2


GLOW_SCENE = glow_mask(SCR[0] + 400, SCR[1] + 240, 900)
GLOW_CENTER = glow_mask(W / 2, H / 2 - 60, 950)


def device_layer():
    """Device body (bezel + shadow) as RGBA, screen hole at (pad+BEZEL, pad+BEZEL)."""
    pad = 80
    w, h = 800 + 2 * BEZEL, 480 + 2 * BEZEL
    img = Image.new("RGBA", (w + 2 * pad, h + 2 * pad), (0, 0, 0, 0))
    sh = Image.new("L", img.size, 0)
    ImageDraw.Draw(sh).rounded_rectangle((pad + 10, pad + 34, pad + w - 10, pad + h + 26), 40, fill=190)
    sh = sh.filter(ImageFilter.GaussianBlur(34))
    img.putalpha(sh)
    d = ImageDraw.Draw(img)
    d.rounded_rectangle((pad, pad, pad + w, pad + h), 30, fill=(20, 23, 29, 255), outline=(58, 64, 76, 255), width=2)
    d.rounded_rectangle((pad + 3, pad + 3, pad + w - 3, pad + h - 3), 28, outline=(32, 36, 44, 255), width=1)
    d.rounded_rectangle((pad + BEZEL - 3, pad + BEZEL - 3, pad + BEZEL + 803, pad + BEZEL + 483), 6, fill=(0, 0, 0, 255))
    return img, pad + BEZEL


DEVICE, HOLE = device_layer()


# ---------- story ----------

def build(story):
    scenes = []
    t = 0.0
    for c in story["scenes"]:
        c = dict(c)
        if "rec" in c:
            date = dt.datetime.strptime(Path(c["rec"]).name[:8], "%Y%m%d").date()
            c["t0"], c["t1"] = ms_of(date, c["from"]), ms_of(date, c["to"])
            c["dur"] = (c["t1"] - c["t0"]) / 1000 / c.get("speed", 1) + c.get("hold", 0)   # hold: freeze the last frame
            for k in ("at", "switch_at"):
                if k in c:
                    c[k + "_ms"] = ms_of(date, c[k])
        c["start"] = t
        t += c["dur"]
        scenes.append(c)
    return scenes, t


class Clip:
    """Frames of a recording within a range, looked up by recording time."""

    def __init__(self, rec, t0, t1):
        frames, events = load(rec, t0, t1)
        self.frames = frames
        self.events = events
        self.i = 0

    def at(self, t):
        best = None
        for ft, rgb, _ in self.frames:
            if ft <= t:
                best = rgb
            else:
                break
        return best if best is not None else self.frames[0][1]

    def touches(self, t, window=550):
        out = []
        for ft, _, ts in self.frames:
            if ft > t + 200:
                break
            for tt, x, y, st in ts:
                if t - window <= tt <= t:
                    out.append((tt, x, y, st))
        return out


def draw_text_block(d, c, lt, dur, x, y_head):
    """Eyebrow, headline and subline: staggered rise-in, fade-out at the end."""
    acc = hexrgb(c.get("accent", "#22d3ee"))
    out = 1 - ease_io((lt - (dur - 0.35)) / 0.35) if c.get("fade_out", True) else 1
    items = [("eyebrow", c.get("eyebrow", "").upper(), F_EYEBROW, acc, 0.0)]
    for i, line in enumerate(c.get("headline", "").split("\n")):
        items.append(("head", line, F_HEAD, WHITE, 0.12 + 0.08 * i))
    for i, line in enumerate(c.get("sub", "").split("\n")):
        items.append(("sub", line, F_SUB, GREY, 0.3 + 0.06 * i))
    y = y_head
    first_sub = True
    for kind, text, f, col, delay in items:
        p = ease_out((lt - delay) / 0.55)
        a = int(255 * p * out)
        off = (1 - p) * 36
        if kind == "eyebrow":
            if a > 0:
                d.rounded_rectangle((x, y + off + 8, x + 34, y + off + 12), 2, fill=acc + (a,))
                spaced = " ".join(text)
                d.text((x + 48, y + off - 6), spaced, font=f, fill=col + (a,))
            y += 54
        elif kind == "head":
            if a > 0:
                d.text((x - 3, y + off), text, font=f, fill=col + (a,))
            y += 84
        else:
            if first_sub:
                y += 16
                first_sub = False
            if a > 0:
                d.text((x, y + off), text, font=f, fill=col + (a,))
            y += 42


def pill(d, x, y, text, col, a, f=F_PILL, icon=None):
    w = d.textlength(text, font=f) + 40 + (26 if icon else 0)
    d.rounded_rectangle((x, y, x + w, y + 46), 23, fill=col + (int(a * 0.16),), outline=col + (a,), width=2)
    tx = x + 20
    if icon == "dot":
        d.ellipse((tx, y + 18, tx + 10, y + 28), fill=col + (a,))
        tx += 24
    d.text((tx, y + 8), text, font=f, fill=col + (a,))
    return w


def render(story, out):
    scenes, total = build(story)
    clips = {}
    for c in scenes:
        if "rec" in c:
            key = (c["rec"], c["t0"], c["t1"])
            if key not in clips:
                print(f"loading {Path(c['rec']).name} {c['from']}-{c['to']}", flush=True)
                clips[key] = Clip(c["rec"], c["t0"], c["t1"])
            c["clip"] = clips[key]
    first_scene = next(c for c in scenes if "rec" in c)
    print(f"total {total:.2f} s", flush=True)

    from promo_audio import make_audio
    wav = Path(out).with_suffix(".wav")
    make_audio(scenes, total, wav)
    ff = subprocess.Popen(["ffmpeg", "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}",
                           "-r", str(FPS), "-i", "-", "-i", str(wav), "-map", "0:v", "-map", "1:a",
                           "-c:v", "libx264", "-preset", "slow", "-crf", "14", "-pix_fmt", "yuv420p",
                           "-c:a", "aac", "-b:a", "192k", "-shortest", "-movflags", "+faststart", out],
                          stdin=subprocess.PIPE)
    n = int(round(total * FPS))
    prev_accent = hexrgb(scenes[0].get("accent", "#22d3ee"))
    for fi in range(n):
        t = fi / FPS
        k = max(i for i, c in enumerate(scenes) if c["start"] <= t + 1e-9)
        c = scenes[k]
        lt = t - c["start"]
        kind = c.get("kind", "scene")

        # background glow, colour eased from the previous scene's accent
        acc = hexrgb(c.get("accent", "#22d3ee"))
        pacc = hexrgb(scenes[k - 1].get("accent", "#22d3ee")) if k > 0 else acc
        gcol = mix(pacc, acc, ease_io(lt / 0.8))
        if kind == "intro":
            mask, gain = GLOW_CENTER, 0.16 + 0.10 * (1 - ease_io(lt / c["dur"]))
        elif kind == "outro":
            mask, gain = GLOW_CENTER, 0.16 * ease_io(lt / 0.8) + 0.12 * (1 - ease_io(lt / 0.8))
        else:
            mask, gain = GLOW_SCENE, 0.13
        frame = BASE + mask[..., None] * (np.array(gcol, np.float32) * gain)
        img = Image.fromarray(np.clip(frame, 0, 255).astype(np.uint8)).convert("RGBA")
        ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        d = ImageDraw.Draw(ov)

        # where the screen sits, and what it shows
        sx, sy = SCR
        screen = None
        if kind == "intro":
            p = ease_out((lt - (c["dur"] - 1.1)) / 1.1)
            sx = int(round(SCR[0] + (1 - p) * 1100))
            screen = first_scene["clip"].at(first_scene["t0"])
            # title card
            a = ease_out(lt / 0.8) * (1 - ease_io((lt - (c["dur"] - 1.0)) / 0.6))
            if a > 0:
                ttl = c.get("title", "P4 Deck")
                tw = d.textlength(ttl, font=F_TITLE)
                rise = (1 - ease_out(lt / 0.8)) * 30 + ease_io((lt - (c["dur"] - 1.0)) / 0.6) * -30
                d.text(((W - tw) / 2, 330 + rise), ttl, font=F_TITLE, fill=WHITE + (int(255 * a),))
                a2 = ease_out((lt - 0.35) / 0.8) * (1 - ease_io((lt - (c["dur"] - 1.0)) / 0.6))
                tag = c.get("tagline", "")
                tw = d.textlength(tag, font=F_TAG)
                d.text(((W - tw) / 2, 540 + rise), tag, font=F_TAG, fill=GREY + (int(255 * a2),))
        elif kind == "outro":
            p = ease_io(lt / 0.9)
            tx, ty = (W - 800) // 2, 150
            sx = int(round(SCR[0] + (tx - SCR[0]) * p))
            sy = int(round(SCR[1] + (ty - SCR[1]) * p))
        if "clip" in c:
            rt = min(c["t1"], c["t0"] + lt * c.get("speed", 1) * 1000)
            screen = c["clip"].at(rt)
            # short crossfade from the previous scene's last frame
            if k > 0 and "clip" in scenes[k - 1] and lt < 0.25:
                pc = scenes[k - 1]
                prev = pc["clip"].at(pc["t1"])
                f = lt / 0.25
                screen = (prev.astype(np.float32) * (1 - f) + screen.astype(np.float32) * f).astype(np.uint8)

        # device + screen (1:1)
        img.alpha_composite(DEVICE, (sx - HOLE, sy - HOLE))
        if screen is not None:
            img.paste(Image.fromarray(screen), (sx, sy))

        # brand mark during scenes
        if kind == "scene":
            fade = ease_out((t - first_scene["start"]) / 0.6)
            d.text((TEXT_X, 92), "P4 DECK", font=F_MARK, fill=WHITE + (int(200 * fade),))

        if kind == "scene":
            draw_text_block(d, c, lt, c["dur"], TEXT_X, 330)
            rt = min(c["t1"], c["t0"] + lt * c.get("speed", 1) * 1000)
            fade_out = 1 - ease_io((lt - (c["dur"] - 0.3)) / 0.3)

            # touches: ring + ripple
            for tt, x, y, st in c["clip"].touches(rt):
                age = (rt - tt) / 550.0
                cx, cy = sx + x, sy + y
                if st:
                    if age > 0.3:
                        continue                  # pressed: only the latest samples, so a drag doesn't smear
                    age /= 0.3
                    r = 20 - 6 * age
                    d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=(255, 255, 255, int(70 * (1 - age))),
                              outline=(255, 255, 255, int(220 * (1 - age))), width=3)
                else:
                    r = 20 + 34 * age
                    d.ellipse((cx - r, cy - r, cx + r, cy + r), outline=(255, 255, 255, int(200 * (1 - age))), width=3)

            # highlight: a glowing outline around part of the screen
            if "highlight" in c:
                h0 = (c.get("at_ms", c["t0"]) - c["t0"]) / 1000 / c.get("speed", 1)
                a = ease_out((lt - h0) / 0.4) * fade_out
                if a > 0:
                    x0, y0, x1, y1 = c["highlight"]
                    g = 6 + 4 * math.sin(lt * 5)
                    d.rounded_rectangle((sx + x0 - g, sy + y0 - g, sx + x1 + g, sy + y1 + g), 16,
                                        outline=acc + (int(230 * a),), width=3)

            # callouts above the device, joined to a ring around their target
            for j, co in enumerate(c.get("callouts", [])):
                a = ease_out((lt - co.get("delay", 0.6) - 0.15 * j) / 0.5) * fade_out
                if a <= 0:
                    continue
                cx, cy, r = co["ring"]
                cx, cy = sx + cx, sy + cy
                d.ellipse((cx - r, cy - r, cx + r, cy + r), outline=acc + (int(200 * a),), width=3)
                label = co["label"]
                lw = d.textlength(label, font=F_PILL) + 40
                lx, ly = cx - lw / 2, sy - 96
                pill(d, lx, ly, label, acc, int(255 * a))
                line_end = cy - r
                d.line((cx, ly + 46, cx, ly + 46 + (line_end - ly - 46) * a), fill=acc + (int(200 * a),), width=2)

            # spotlight: dim the screen except one area
            if "spotlight" in c:
                a = ease_out((lt - 0.2) / 0.5) * fade_out
                x0, y0, x1, y1 = c["spotlight"]
                m = Image.new("L", (800, 480), int(215 * a))
                ImageDraw.Draw(m).rounded_rectangle((x0, y0, x1, y1), 12, fill=0)
                dark = Image.new("RGBA", (800, 480), (0, 0, 0, 255))
                dark.putalpha(m)
                img.alpha_composite(dark, (sx, sy))
                d.rounded_rectangle((sx + x0 - 4, sy + y0 - 4, sx + x1 + 4, sy + y1 + 4), 14, outline=acc + (int(230 * a),), width=3)

            # link badges: which link is live, switching at the moment the PC did
            if c.get("badges"):
                a = ease_out((lt - 0.3) / 0.5) * fade_out
                sw = c.get("switch_at_ms")
                on_usb = sw is not None and rt >= sw
                k2 = ease_out((rt - sw) / 400) if on_usb else 0
                bt_col, usb_col, off = (96, 165, 250), (74, 222, 128), (70, 78, 92)
                y = sy - 96
                w1 = pill(d, sx, y, "Bluetooth", mix(bt_col, off, k2), int(255 * a), icon="dot")
                pill(d, sx + w1 + 16, y, "USB-C", mix(off, usb_col, k2), int(255 * a), icon="dot")

            if c.get("speed_tag"):
                a = ease_out((lt - 0.3) / 0.4) * fade_out
                label = c["speed_tag"]
                lw = d.textlength(label, font=F_SMALL)
                d.text((sx + 800 - lw, sy + 480 + BEZEL + 22), label, font=F_SMALL, fill=GREY + (int(220 * a),))

        if kind == "outro":
            lines = [(c.get("title", "P4 Deck"), F_END, WHITE, 0.5), (c.get("line2", ""), F_END2, GREY, 0.7),
                     (c.get("line3", ""), F_END2, acc, 0.9)]
            y = 150 + 480 + BEZEL + 70
            for text, f, col, delay in lines:
                p = ease_out((lt - delay) / 0.6)
                if p > 0:
                    tw = d.textlength(text, font=f)
                    d.text(((W - tw) / 2, y + (1 - p) * 24), text, font=f, fill=col + (int(255 * p),))
                y += 104 if f is F_END else 48

        # fade from and to black
        img.alpha_composite(ov)
        fb = min(1.0, t / 0.5, (total - t) / 0.6)
        arr = np.asarray(img.convert("RGB"))
        if fb < 1:
            arr = (arr.astype(np.float32) * max(0.0, fb)).astype(np.uint8)
        ff.stdin.write(arr.tobytes())
        if fi % 150 == 0:
            print(f"{fi}/{n}", flush=True)
    ff.stdin.close()
    ff.wait()
    wav.unlink(missing_ok=True)
    print(f"wrote {out} ({n} frames, {total:.1f} s)")


if __name__ == "__main__":
    render(json.loads(Path(sys.argv[1]).read_text(encoding="utf-8")), sys.argv[2])
