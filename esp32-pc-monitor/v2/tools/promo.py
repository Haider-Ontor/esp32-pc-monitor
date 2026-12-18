"""Render the P4 Deck promo video from board recordings (tray -> Record video).

    python promo.py promo.json out.mp4 [--fps 60] [--frames a:b] [--stills dir]

promo.json is the storyboard: an intro, scenes (a time range of a recording, played at a speed,
with a headline and optional callouts and camera keys) and an end card. The board's screen sits in
a drawn device body, the "Device_Master": a 3D-tilted plane with a two-layer drop shadow and a
glass sheen, on a light background. Camera keys ("cam") move it: tilt (rx, ry), scale (s),
offset (x, y) and punch-in zoom (z) towards a focus point on the screen (fx, fy); a key's time is
scene-local seconds ("t") or a recording time ("rt"). The soundtrack comes from promo_audio.py and
is muxed in as AAC. --stills writes PNG frames instead of a video, for checking.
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

W, H = 1920, 1080
FPS = 60

# ---------------------------------------------------------------- look

BG = (0xF4, 0xF6, 0xF9)
INK = (0x11, 0x18, 0x27)          # headings
SLATE = (0x4B, 0x55, 0x63)        # body
MUTED = (0x94, 0xA3, 0xB8)
SHADOW = (0x0F, 0x17, 0x2A)
EMERALD = (0x10, 0xB9, 0x81)
CLAUDE_TINT = (0xF9, 0x73, 0x16)

FONTS = Path("C:/Windows/Fonts")


def font(name, size):
    return ImageFont.truetype(str(FONTS / name), size)


F_EYEBROW = font("seguisb.ttf", 21)
F_HEAD = font("segoeuib.ttf", 60)
F_SUB = font("segoeui.ttf", 25)
F_TITLE = font("segoeuib.ttf", 112)
F_TAG = font("seguisb.ttf", 36)
F_PILL = font("seguisb.ttf", 23)
F_SMALL = font("segoeui.ttf", 20)
F_MARK = font("segoeuib.ttf", 22)
F_END = font("segoeuib.ttf", 76)
F_END2 = font("segoeui.ttf", 28)
F_BADGE = font("seguisb.ttf", 19)

TEXT_X = 120

# device texture: the board's 800x480 screen at 2x inside a bezel
K = 2
BZ = 22 * K
TW, TH = 800 * K + 2 * BZ, 480 * K + 2 * BZ
DW = 1300                                   # device width on screen at s=1 (about 68% of the frame)
CENTER = (1240.0, 548.0)
FOCAL = (W / 2) / math.tan(math.radians(39.6 / 2))   # 50 mm lens on a 36 mm frame


def hexrgb(s):
    s = s.lstrip("#")
    return tuple(int(s[i:i + 2], 16) for i in (0, 2, 4))


def mix(a, b, k):
    return tuple(int(round(a[i] + (b[i] - a[i]) * k)) for i in range(3))


def _bezier(p1x, p1y, p2x, p2y, n=2048):
    """cubic-bezier easing as a lookup table on x."""
    t = np.linspace(0, 1, n * 4)
    bx = 3 * (1 - t) ** 2 * t * p1x + 3 * (1 - t) * t ** 2 * p2x + t ** 3
    by = 3 * (1 - t) ** 2 * t * p1y + 3 * (1 - t) * t ** 2 * p2y + t ** 3
    xs = np.linspace(0, 1, n)
    return xs, np.interp(xs, bx, by)


_EX, _EY = _bezier(0.22, 1, 0.36, 1)       # fast out, slow in


def ease(x):
    x = min(1.0, max(0.0, x))
    return float(np.interp(x, _EX, _EY))


def ease_io(x):
    x = min(1.0, max(0.0, x))
    return 4 * x ** 3 if x < 0.5 else 1 - (-2 * x + 2) ** 3 / 2


# ---------------------------------------------------------------- static layers

yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)


def _background():
    """#F4F6F9 base, a white-to-#E6EBF2 radial centred right of middle, a faint dot grid."""
    d = np.sqrt(((xx - 1180) / 1250) ** 2 + ((yy - 540) / 900) ** 2)
    k = np.clip(d, 0, 1) ** 1.4
    img = (1 - k)[..., None] * np.array([255, 255, 255], np.float32) + k[..., None] * np.array([0xE6, 0xEB, 0xF2], np.float32)
    img = img * 0.85 + np.array(BG, np.float32) * 0.15
    dots = ((xx % 32 < 2) & (yy % 32 < 2)).astype(np.float32)
    img -= dots[..., None] * (img - np.array(INK, np.float32)) * 0.05
    return img


BG_IMG = _background()
TINT_MASK = (np.clip(1 - np.sqrt(((xx - 1190) / 1000) ** 2 + ((yy - 540) / 700) ** 2), 0, 1) ** 2)[..., None]


def _device_texture():
    img = Image.new("RGBA", (TW, TH), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.rounded_rectangle((0, 0, TW - 1, TH - 1), 68, fill=(24, 27, 33, 255))
    d.rounded_rectangle((2, 2, TW - 3, TH - 3), 66, outline=(74, 80, 92, 255), width=3)
    d.rounded_rectangle((8, 8, TW - 9, TH - 9), 60, outline=(36, 40, 48, 255), width=2)
    d.rectangle((BZ - 2, BZ - 2, BZ + 800 * K + 1, BZ + 480 * K + 1), fill=(0, 0, 0, 255))
    return img


DEVICE = _device_texture()


def _sheen():
    """Soft white 35-degree strips, wider than the screen so they can slide."""
    w, h = 800 * K + 900, 480 * K
    m = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(m)
    cx = w / 2
    dx = math.tan(math.radians(35)) * h
    d.polygon([(cx - 110, 0), (cx + 110, 0), (cx + 110 - dx, h), (cx - 110 - dx, h)], fill=18)
    d.polygon([(cx + 190, 0), (cx + 230, 0), (cx + 230 - dx, h), (cx + 190 - dx, h)], fill=12)
    return m.filter(ImageFilter.GaussianBlur(40))


SHEEN = _sheen()
SHEEN_WHITE = Image.new("RGBA", SHEEN.size, (255, 255, 255, 0))
SHEEN_WHITE.putalpha(SHEEN)


# ---------------------------------------------------------------- story

def build(story):
    scenes = []
    t = 0.0
    for c in story["scenes"]:
        c = dict(c)
        if "rec" in c:
            date = dt.datetime.strptime(Path(c["rec"]).name[:8], "%Y%m%d").date()
            c["date"] = date
            c["t0"], c["t1"] = ms_of(date, c["from"]), ms_of(date, c["to"])
            c["dur"] = (c["t1"] - c["t0"]) / 1000 / c.get("speed", 1) + c.get("hold", 0)
            for k in ("at", "switch_at", "done_at", "pop_at"):
                if k in c:
                    c[k + "_ms"] = ms_of(date, c[k])
        c["start"] = t
        t += c["dur"]
        scenes.append(c)
    return scenes, t


def local_of(c, rt_ms):
    """Scene-local seconds at which recording time rt_ms plays."""
    return (rt_ms - c["t0"]) / 1000 / c.get("speed", 1)


CAM0 = {"ry": -8.0, "rx": 3.0, "rz": 0.0, "s": 1.0, "x": 0.0, "y": 0.0, "z": 1.0, "fx": 400.0, "fy": 240.0}


def camera_keys(scenes):
    """Absolute-time camera keys, each holding every value; 'ease' is the curve into that key."""
    raw = []
    for c in scenes:
        for k in c.get("cam", []):
            lt = local_of(c, ms_of(c["date"], k["rt"])) if "rt" in k else k.get("t", 0)
            raw.append((c["start"] + lt, k))
    raw.sort(key=lambda kv: kv[0])
    out, cur = [], dict(CAM0)
    for t, k in raw:
        cur.update({a: float(b) for a, b in k.items() if a in CAM0})
        out.append((t, dict(cur), k.get("ease", "out")))
    return out


def cam_at(keys, t):
    if not keys:
        return dict(CAM0)
    if t <= keys[0][0]:
        return dict(keys[0][1])
    for i in range(1, len(keys)):
        t1, v1, kind = keys[i]
        t0, v0 = keys[i - 1][0], keys[i - 1][1]
        if t < t1:
            u = (t - t0) / max(1e-6, t1 - t0)
            e = u if kind == "linear" else ease(u)
            return {a: v0[a] + (v1[a] - v0[a]) * e for a in v0}
    return dict(keys[-1][1])


class Clip:
    """Frames of a recording within a range, looked up by recording time."""

    def __init__(self, rec, t0, t1):
        frames, events = load(rec, t0, t1)
        self.frames = frames
        self.events = events

    def at(self, t):
        best = self.frames[0][1]
        for ft, rgb, _ in self.frames:
            if ft <= t:
                best = rgb
            else:
                break
        return best

    def touches(self, t, window=550):
        out = []
        for ft, _, ts in self.frames:
            if ft > t + 200:
                break
            for tt, x, y, st in ts:
                if t - window <= tt <= t:
                    out.append((tt, x, y, st))
        return out


# ---------------------------------------------------------------- geometry

def project(cam):
    """A function mapping texture (u, v) to output (x, y) for this camera."""
    s = cam["s"] * DW / TW
    ry, rx, rz = (math.radians(cam[a]) for a in ("ry", "rx", "rz"))
    ry = -ry                                  # negative ry turns the screen towards the text (left edge back)
    cy_, sy_ = math.cos(ry), math.sin(ry)
    cx_, sx_ = math.cos(rx), math.sin(rx)
    cz_, sz_ = math.cos(rz), math.sin(rz)
    ox, oy = CENTER[0] + cam["x"], CENTER[1] + cam["y"]

    def raw(u, v):
        X, Y, Z = (u - TW / 2) * s, (v - TH / 2) * s, 0.0
        X, Y = X * cz_ - Y * sz_, X * sz_ + Y * cz_
        Y, Z = Y * cx_ - Z * sx_, Y * sx_ + Z * cx_
        X, Z = X * cy_ + Z * sy_, -X * sy_ + Z * cy_
        k = FOCAL / (FOCAL + Z)
        return ox + X * k, oy + Y * k

    fx, fy = raw(BZ + cam["fx"] * K, BZ + cam["fy"] * K)
    z = cam["z"]
    pan = min(1.0, max(0.0, (z - 1) / 0.35)) * 0.85
    shift = ((1240 + cam["x"] - fx) * pan, (540 - fy) * pan)

    def proj(u, v):
        x, y = raw(u, v)
        return fx + (x - fx) * z + shift[0], fy + (y - fy) * z + shift[1]

    return proj


def perspective_coeffs(dst, src):
    """PIL PERSPECTIVE coefficients mapping output points dst to input points src."""
    A, b = [], []
    for (x, y), (u, v) in zip(dst, src):
        A.append([x, y, 1, 0, 0, 0, -u * x, -u * y]); b.append(u)
        A.append([0, 0, 0, x, y, 1, -v * x, -v * y]); b.append(v)
    return np.linalg.solve(np.array(A, float), np.array(b, float)).tolist()


def shadow_layer(quad, scale):
    """Two-layer drop shadow (14% y12 blur24, 10% y36 blur72) as an alpha map (H, W)."""
    q = 4
    m = np.zeros((H // q, W // q), np.float32)
    for alpha, off, blur in ((0.14, 12, 24), (0.10, 36, 72)):
        im = Image.new("L", (W // q, H // q), 0)
        ImageDraw.Draw(im).polygon([(x / q, (y + off * scale) / q) for x, y in quad], fill=255)
        im = im.filter(ImageFilter.GaussianBlur(blur * scale / q))
        m += np.asarray(im, np.float32) / 255 * alpha
    return np.asarray(Image.fromarray((np.clip(m, 0, 1) * 255).astype(np.uint8)).resize((W, H), Image.BILINEAR),
                      np.float32) / 255


# ---------------------------------------------------------------- text

def masked_line(ov, x, y, text, f, col, p, alpha=1.0, rise=24):
    """A line sliding up out of a mask (rise px to 0) while fading in; p in 0..1."""
    if p <= 0 or alpha <= 0 or not text:
        return
    bbox = f.getbbox(text)
    w, h = bbox[2] + 8, bbox[3] + 10
    strip = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    ImageDraw.Draw(strip).text((0, (1 - p) * rise), text, font=f, fill=col + (int(255 * p * alpha),))
    ov.alpha_composite(strip, (int(x), int(y)))


def text_block(ov, c, lt, x, y0):
    acc = hexrgb(c.get("accent", "#0EA5E9"))
    out_k = ease_io((lt - (c["dur"] - 0.3)) / 0.3)       # slide out over the last 0.3 s
    alpha = 1 - out_k
    y = y0 - 18 * out_k
    d = ImageDraw.Draw(ov)
    p = ease((lt - 0.05) / 0.5)
    if p > 0 and alpha > 0:
        d.rounded_rectangle((x, y + 11, x + 30 * p, y + 15), 2, fill=acc + (int(255 * p * alpha),))
        masked_line(ov, x + 44, y - 2, " ".join(c.get("eyebrow", "").upper()), F_EYEBROW, acc, p, alpha)
    y += 50
    for i, line in enumerate(c.get("headline", "").split("\n")):
        masked_line(ov, x - 3, y, line, F_HEAD, INK, ease((lt - 0.12 - 0.07 * i) / 0.5), alpha)
        y += 72
    y += 18
    for i, line in enumerate(c.get("sub", "").split("\n")):
        masked_line(ov, x, y, line, F_SUB, SLATE, ease((lt - 0.3 - 0.06 * i) / 0.5), alpha)
        y += 36
    return y + 28, alpha


def pill(d, x, y, text, col, a, fill_k=0.0, icon=None):
    w = d.textlength(text, font=F_PILL) + 40 + (24 if icon else 0)
    fill = mix((255, 255, 255), col, 0.08 + 0.10 * fill_k)
    d.rounded_rectangle((x, y + 3, x + w, y + 49), 23, fill=SHADOW + (int(a * 0.06),))
    d.rounded_rectangle((x, y, x + w, y + 46), 23, fill=fill + (a,), outline=col + (a,), width=2)
    tx = x + 20
    if icon == "dot":
        d.ellipse((tx, y + 18, tx + 10, y + 28), fill=col + (a,))
        tx += 24
    elif icon == "check":
        d.line((tx, y + 23, tx + 5, y + 29, tx + 14, y + 16), fill=col + (a,), width=3)
        tx += 24
    d.text((tx, y + 8), text, font=F_PILL, fill=col + (a,))
    return w


# ---------------------------------------------------------------- frame

_up_cache = {}


def screen_2x(rgb):
    key = id(rgb)
    if key not in _up_cache:
        if len(_up_cache) > 64:
            _up_cache.clear()
        _up_cache[key] = Image.fromarray(rgb).resize((800 * K, 480 * K), Image.LANCZOS).convert("RGBA")
    return _up_cache[key]


def screen_overlays(c, lt, rt, tex):
    """Touches, highlights, rings and the update payoff, drawn on the screen in texture space."""
    acc = hexrgb(c.get("accent", "#0EA5E9"))
    ov = Image.new("RGBA", (800 * K, 480 * K), (0, 0, 0, 0))
    d = ImageDraw.Draw(ov)
    fade_out = 1 - ease_io((lt - (c["dur"] - 0.3)) / 0.3)

    def S(v):
        return v * K

    for tt, x, y, st in c["clip"].touches(rt):
        age = (rt - tt) / 550.0
        cx, cy = S(x), S(y)
        if st:
            if age > 0.3:
                continue                         # pressed: only the latest samples, so a drag doesn't smear
            age /= 0.3
            r = S(20 - 6 * age)
            d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=(255, 255, 255, int(70 * (1 - age))),
                      outline=(255, 255, 255, int(230 * (1 - age))), width=5)
        else:
            r = S(20 + 34 * age)
            d.ellipse((cx - r, cy - r, cx + r, cy + r), outline=(255, 255, 255, int(210 * (1 - age))), width=5)

    if "highlight" in c:
        a = ease((lt - local_of(c, c["at_ms"])) / 0.4) * fade_out
        if a > 0:
            x0, y0, x1, y1 = c["highlight"]
            g = 5 + 3 * math.sin(lt * 5)
            d.rounded_rectangle((S(x0 - g), S(y0 - g), S(x1 + g), S(y1 + g)), S(14), outline=acc + (int(240 * a),), width=6)

    for j, (cx, cy, r) in enumerate(c.get("rings", [])):
        a = ease((lt - c.get("pills_at", 1.0) - 0.15 * j) / 0.5) * fade_out
        if a > 0:
            rr = r * (0.9 + 0.1 * a)
            d.ellipse((S(cx - rr), S(cy - rr), S(cx + rr), S(cy + rr)), outline=acc + (int(220 * a),), width=6)

    if "spotlight" in c:
        a = ease((lt - 0.2) / 0.5) * fade_out
        x0, y0, x1, y1 = c["spotlight"]
        m = Image.new("L", ov.size, int(150 * a))
        ImageDraw.Draw(m).rounded_rectangle((S(x0), S(y0), S(x1), S(y1)), S(12), fill=0)
        dark = Image.new("RGBA", ov.size, (0, 0, 0, 255))
        dark.putalpha(m)
        ov.alpha_composite(dark)
        d = ImageDraw.Draw(ov)
        d.rounded_rectangle((S(x0 - 4), S(y0 - 4), S(x1 + 4), S(y1 + 4)), S(13), outline=acc + (int(230 * a),), width=5)

    if "pulse" in c and "switch_at_ms" in c:
        px, py, pr = c["pulse"]
        for k in range(2):                                   # two pulses, 0.6 s each: 100% -> 160%, 90% -> 0%
            u = (lt - local_of(c, c["switch_at_ms"]) - 0.6 * k) / 0.6
            if 0 <= u <= 1:
                r = pr * (1 + 0.6 * ease(u))
                d.ellipse((S(px - r), S(py - r), S(px + r), S(py + r)), outline=acc + (int(230 * (1 - u)),), width=4)

    if "done_at_ms" in c:
        u = lt - local_of(c, c["done_at_ms"])
        if u >= 0:
            x0, y0, x1, y1 = c["bar"]
            a = ease(u / 0.25) * fade_out
            glow = Image.new("RGBA", ov.size, (0, 0, 0, 0))
            ImageDraw.Draw(glow).rounded_rectangle((S(x0 - 6), S(y0 - 6), S(x1 + 6), S(y1 + 6)), S(14),
                                                   outline=EMERALD + (int(255 * a),), width=10)
            ov.alpha_composite(glow.filter(ImageFilter.GaussianBlur(8)))
            ov.alpha_composite(glow)
            d = ImageDraw.Draw(ov)
            pop = ease(u / 0.35)
            r = S(22) * (0.6 + 0.4 * pop) * (1 + 0.12 * math.sin(min(1, u / 0.35) * math.pi))
            cx, cy = S(x1 + 38), S((y0 + y1) / 2)
            d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=EMERALD + (int(255 * a),))
            k = r / S(22)
            d.line((cx - S(9) * k, cy + S(1) * k, cx - S(3) * k, cy + S(8) * k, cx + S(10) * k, cy - S(7) * k),
                   fill=(255, 255, 255, int(255 * a)), width=int(S(4) * k + 1), joint="curve")

    tex.alpha_composite(ov, (BZ, BZ))


def render(story, out, fps=FPS, frames=None, stills=None):
    scenes, total = build(story)
    clips = {}
    for c in scenes:
        if "rec" in c:
            key = (c["rec"], c["t0"], c["t1"])
            if key not in clips:
                print(f"loading {Path(c['rec']).name} {c['from']}-{c['to']}", flush=True)
                clips[key] = Clip(c["rec"], c["t0"], c["t1"])
            c["clip"] = clips[key]
    keys = camera_keys(scenes)
    print(f"total {total:.2f} s", flush=True)

    ff = wav = None
    if not stills:
        from promo_audio import make_audio
        wav = Path(out).with_suffix(".wav")
        make_audio(scenes, total, wav)
        ff = subprocess.Popen(["ffmpeg", "-y", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}",
                               "-r", str(fps), "-i", "-", "-i", str(wav), "-map", "0:v", "-map", "1:a",
                               "-c:v", "libx264", "-preset", "medium", "-crf", "16", "-pix_fmt", "yuv420p",
                               "-c:a", "aac", "-b:a", "192k", "-shortest", "-movflags", "+faststart", out],
                              stdin=subprocess.PIPE)
    n = int(round(total * fps))
    for fi in (range(n) if frames is None else range(*frames)):
        t = fi / fps
        k = max(i for i, c in enumerate(scenes) if c["start"] <= t + 1e-9)
        c = scenes[k]
        lt = t - c["start"]
        kind = c.get("kind", "scene")
        acc = hexrgb(c.get("accent", "#0EA5E9"))

        # background, with a faint warm tint for the Claude scene
        tint_prev = scenes[k - 1].get("tint", 0) if k > 0 else 0
        tk = tint_prev + (c.get("tint", 0) - tint_prev) * ease_io(lt / 0.8)
        frame = BG_IMG
        if tk > 0.001:
            frame = frame + TINT_MASK * (np.array(CLAUDE_TINT, np.float32) - frame) * (0.07 * tk)

        # device pose and its shadow
        cam = cam_at(keys, t)
        proj = project(cam)
        corners = [(0, 0), (TW, 0), (TW, TH), (0, TH)]
        quad = [proj(u, v) for u, v in corners]
        sh = shadow_layer(quad, cam["s"] * cam["z"])
        frame = frame + sh[..., None] * (np.array(SHADOW, np.float32) - frame)
        img = Image.fromarray(np.clip(frame, 0, 255).astype(np.uint8)).convert("RGBA")

        # the device: screen, overlays, glass sheen, then the perspective warp
        rt = min(c["t1"], c["t0"] + lt * c.get("speed", 1) * 1000)
        tex = DEVICE.copy()
        tex.alpha_composite(screen_2x(c["clip"].at(rt)), (BZ, BZ))
        screen_overlays(c, lt, rt, tex)
        sx = int(450 + cam["ry"] * 22)                       # the sheen slides against the tilt
        tex.alpha_composite(SHEEN_WHITE.crop((sx, 0, sx + 800 * K, 480 * K)), (BZ, BZ))

        xs, ys = [p[0] for p in quad], [p[1] for p in quad]
        bx0, by0 = max(0, int(min(xs)) - 2), max(0, int(min(ys)) - 2)
        bx1, by1 = min(W, int(max(xs)) + 3), min(H, int(max(ys)) + 3)
        if bx1 > bx0 and by1 > by0:
            coeffs = perspective_coeffs([(x - bx0, y - by0) for x, y in quad], corners)
            img.alpha_composite(tex.transform((bx1 - bx0, by1 - by0), Image.PERSPECTIVE, coeffs, Image.BICUBIC),
                                (bx0, by0))

        ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        d = ImageDraw.Draw(ov)

        if kind == "intro":
            fade = 1 - ease_io((lt - (c["dur"] - 0.3)) / 0.3)
            masked_line(ov, TEXT_X - 6, 330, c.get("title", "P4 Deck"), F_TITLE, INK, ease((lt - 0.4) / 0.5), fade)
            masked_line(ov, TEXT_X, 500, c.get("tagline", ""), F_TAG, SLATE, ease((lt - 0.55) / 0.5), fade)
            a = ease((lt - 0.7) / 0.5) * fade
            d.rounded_rectangle((TEXT_X, 580, TEXT_X + 70 * a, 585), 3, fill=acc + (int(255 * a),))

        if kind == "scene":
            mark = ease(lt / 0.6) if scenes[k - 1].get("kind") == "intro" else 1
            d.text((TEXT_X, 92), "P4 DECK", font=F_MARK, fill=INK + (int(170 * mark),))
            y, fade_out = text_block(ov, c, lt, TEXT_X, 300)
            d = ImageDraw.Draw(ov)

            for j, label in enumerate(c.get("pills", [])):
                a = ease((lt - c.get("pills_at", 1.0) - 0.15 * j) / 0.5) * fade_out
                if a > 0:
                    pill(d, TEXT_X, y + 60 * j + (1 - a) * 16, label, acc, int(255 * a), icon="dot")

            if c.get("badges"):
                a = ease((lt - 0.4) / 0.5) * fade_out
                sw = c.get("switch_at_ms")
                k2 = ease((rt - sw) / 400) if sw is not None and rt >= sw else 0
                bt_col, usb_col, off = hexrgb("#3B82F6"), hexrgb("#0EA5E9"), (160, 170, 184)
                w1 = pill(d, TEXT_X, y + (1 - a) * 16, "Bluetooth", mix(bt_col, off, k2), int(255 * a), 1 - k2, icon="dot")
                pill(d, TEXT_X + w1 + 14, y + (1 - a) * 16, "USB-C", mix(off, usb_col, k2), int(255 * a), k2, icon="dot")

            if c.get("speed_tag"):
                a = ease((lt - 0.3) / 0.4) * fade_out
                d.text((TEXT_X, y), c["speed_tag"], font=F_SMALL, fill=MUTED + (int(255 * a),))
                if "done_at_ms" in c:
                    a2 = ease((lt - local_of(c, c["done_at_ms"])) / 0.35) * fade_out
                    if a2 > 0:
                        pill(d, TEXT_X, y + 44 + (1 - a2) * 14, "Update complete", EMERALD, int(255 * a2), 1, icon="check")

        if kind == "outro":
            lines = [(c.get("title", "P4 Deck"), F_END, INK, 0.6, 0), (c.get("line2", ""), F_END2, SLATE, 0.8, 96),
                     (c.get("line3", ""), F_END2, acc, 0.95, 142)]
            for text, f, col, delay, dy in lines:
                tw = d.textlength(text, font=f)
                masked_line(ov, (W - tw) / 2, 730 + dy, text, f, col, ease((lt - delay) / 0.5))
            d = ImageDraw.Draw(ov)
            stack = c.get("stack", [])
            ws = [d.textlength(s_, font=F_BADGE) + 32 for s_ in stack]
            x = (W - (sum(ws) + 12 * (len(ws) - 1))) / 2
            for j, (s_, w_) in enumerate(zip(stack, ws)):
                a = ease((lt - 1.15 - 0.07 * j) / 0.45)
                if a > 0:
                    yb = 962 + (1 - a) * 12
                    d.rounded_rectangle((x, yb, x + w_, yb + 36), 18, fill=(255, 255, 255, int(200 * a)),
                                        outline=MUTED + (int(255 * a),), width=1)
                    d.text((x + 16, yb + 6), s_, font=F_BADGE, fill=SLATE + (int(255 * a),))
                x += w_ + 12

        zk = min(1.0, max(0.0, (cam["z"] - 1.02) / 0.12))   # punch-in: the text steps aside
        if zk > 0 and kind == "scene":
            ov.putalpha(ov.getchannel("A").point(lambda v: int(v * (1 - zk))))
        img.alpha_composite(ov)
        arr = np.asarray(img.convert("RGB"))
        fb = min(1.0, (total - t) / 0.6)                     # the end eases into the background colour
        if fb < 1:
            arr = (arr.astype(np.float32) * fb + np.array(BG, np.float32) * (1 - fb)).astype(np.uint8)
        if stills:
            Image.fromarray(arr).save(Path(stills) / f"f{fi:05d}.png")
        else:
            ff.stdin.write(arr.tobytes())
        if fi % 300 == 0:
            print(f"{fi}/{n}", flush=True)
    if ff:
        ff.stdin.close()
        ff.wait()
        wav.unlink(missing_ok=True)
        print(f"wrote {out} ({n} frames, {total:.1f} s, {fps} fps)")


if __name__ == "__main__":
    args = sys.argv[1:]
    fps, frames, stills = FPS, None, None
    if "--fps" in args:
        i = args.index("--fps"); fps = int(args[i + 1]); del args[i:i + 2]
    if "--frames" in args:
        i = args.index("--frames"); frames = tuple(int(v) for v in args[i + 1].split(":")); del args[i:i + 2]
    if "--stills" in args:
        i = args.index("--stills"); stills = args[i + 1]; del args[i:i + 2]
    render(json.loads(Path(args[0]).read_text(encoding="utf-8")), args[1] if len(args) > 1 else "out.mp4",
           fps, frames, stills)
