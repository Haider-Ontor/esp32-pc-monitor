"""Soundtrack for the promo, synthesised (no samples, nothing licensed), timed from the storyboard
and the recordings' real touches.

    python promo_audio.py promo.json out.wav      (promo.py calls make_audio() itself)

Sound map:
  - reveal: a deep, soft sub thump with an air swoosh as the device slides in
  - taps (tab switches, buttons): a light, crisp tick, about -16 dBFS
  - slider drags (scenes with "ratchet"): fine mechanical ticks that follow the finger
  - "pop_at": a soft pop (the headphones appearing)
  - "pulse" rings on the link switch: a soft dual-tone ping on each ring
  - "done_at": a warm confirmation chime when the update completes
  - music: a minimal lo-fi bed (84 BPM, Am7 - Fmaj7 - Cmaj7 - G6) around -21 dBFS RMS,
    ducked under the effects
"""
import json
import sys
import wave
from pathlib import Path

import numpy as np
from scipy.signal import butter, fftconvolve, sosfilt

SR = 48000
BPM = 84
BEAT = 60 / BPM
BAR = 4 * BEAT
RNG = np.random.default_rng(11)

CHORDS = [([57, 60, 64, 67], 45), ([53, 57, 60, 64], 41), ([48, 55, 59, 64], 36), ([50, 55, 59, 64], 43)]


def db(x):
    return 10 ** (x / 20)


def hz(m):
    return 440.0 * 2 ** ((m - 69) / 12)


def lp(x, f, order=2):
    return sosfilt(butter(order, f, "low", fs=SR, output="sos"), x)


def hp(x, f, order=2):
    return sosfilt(butter(order, f, "high", fs=SR, output="sos"), x)


def bp(x, lo, hi, order=2):
    return sosfilt(butter(order, [lo, hi], "band", fs=SR, output="sos"), x)


def norm(x):
    return x / max(1e-9, np.abs(x).max())


def put(buf, at, x, peak_db):
    """Mix x into buf at time `at`, scaled so its own peak is peak_db dBFS."""
    x = norm(x) * db(peak_db)
    i = int(at * SR)
    if i >= len(buf) or i + len(x) <= 0:
        return
    j = min(len(buf), i + len(x))
    buf[max(0, i):j] += x[max(0, -i):j - i]


def adsr(n, a, d, s, r):
    env = np.full(n, s, np.float64)
    na, nd, nr = min(int(a * SR), n), int(d * SR), min(int(r * SR), n)
    nd = min(nd, max(0, n - na))
    env[:na] = np.linspace(0, 1, na)
    env[na:na + nd] = np.linspace(1, s, nd)
    if nr:
        env[-nr:] *= np.linspace(1, 0, nr)
    return env


def tt(n):
    return np.arange(n) / SR


# ---------------------------------------------------------------- music

def epiano(notes, dur):
    n = int(dur * SR)
    t = tt(n)
    x = np.zeros(n)
    for m in notes:
        f = hz(m) * (1 + RNG.normal(0, 0.0015))
        x += (np.sin(2 * np.pi * f * t) + 0.35 * np.sin(4 * np.pi * f * t) * np.exp(-t * 3)
              + 0.08 * np.sin(6 * np.pi * f * t) * np.exp(-t * 6))
    x *= 1 + 0.12 * np.sin(2 * np.pi * 4.2 * t)          # tremolo
    return lp(x, 2600) * adsr(n, 0.02, 1.2, 0.55, 0.6)


def sub_bass(m, dur):
    n = int(dur * SR)
    t = tt(n)
    return np.sin(2 * np.pi * hz(m) * t) * adsr(n, 0.015, 0.4, 0.6, 0.25)


def kick(soft=1.0):
    n = int(0.4 * SR)
    t = tt(n)
    f = 45 + 75 * np.exp(-t * 28)
    return np.sin(2 * np.pi * np.cumsum(f) / SR) * np.exp(-t * 8 * soft)


def snare():
    n = int(0.22 * SR)
    t = tt(n)
    body = np.sin(2 * np.pi * 190 * t) * np.exp(-t * 30)
    return lp(0.6 * body + bp(RNG.standard_normal(n), 1200, 5000) * np.exp(-t * 22), 4500)


def hat():
    n = int(0.05 * SR)
    return hp(RNG.standard_normal(n), 7500) * np.exp(-tt(n) * 75)


def music_bed(total, first, outro):
    n = int((total + 1) * SR)
    pad = np.zeros(n)
    drums = np.zeros(n)
    b = 0
    while b * BAR < total:
        t0 = b * BAR
        notes, root = CHORDS[b % 4]
        last = t0 + BAR >= outro
        dur = (total - t0 + 0.6) if last else BAR + 0.4
        put(pad, t0, epiano(notes, dur), -6)
        put(pad, t0, sub_bass(root, min(dur, BAR) if not last else dur), -8 if t0 + BAR > first else -16)
        for s in range(8):
            ts = t0 + s * BEAT / 2 + (0.045 if s % 2 else 0)   # swung eighths
            if ts < first or ts >= outro - 0.05:
                continue
            put(drums, ts, hat(), -24 if s % 2 else -21)
            if s in (0, 5):
                put(drums, ts, kick(), -7)
            if s in (2, 6):
                put(drums, ts, snare(), -15)
        b += 1
        if last:
            break
    m = pad + drums
    # vinyl: faint hiss and sparse crackle
    hiss = lp(hp(RNG.standard_normal(n), 300), 6000)
    crackle = np.zeros(n)
    for i in RNG.integers(0, n - 200, size=int(total * 6)):
        crackle[i:i + 60] += RNG.standard_normal(60) * np.exp(-np.arange(60) / 12)
    m += norm(hiss) * db(-42) + norm(hp(crackle, 1500)) * db(-34)
    m = lp(m, 5200)                                     # lo-fi top end
    m = m + 0.2 * fftconvolve(m, room(1.6))[:n]
    rms = np.sqrt(np.mean(m[int(first * SR):int(outro * SR)] ** 2))
    return m * db(-21) / max(1e-9, rms)


def room(secs):
    k = int(secs * SR)
    ir = lp(RNG.standard_normal(k) * np.exp(-tt(k) * 4.5), 4500)
    return ir / np.sqrt((ir ** 2).sum())


# ---------------------------------------------------------------- effects

def tick():
    n = int(0.05 * SR)
    t = tt(n)
    return np.sin(2 * np.pi * 3200 * t) * np.exp(-t * 120) + 0.5 * bp(RNG.standard_normal(n), 3000, 9000) * np.exp(-t * 200)


def ratchet():
    n = int(0.018 * SR)
    t = tt(n)
    return bp(RNG.standard_normal(n), 2500, 7000) * np.exp(-t * 400) + 0.4 * np.sin(2 * np.pi * 1800 * t) * np.exp(-t * 300)


def pop():
    n = int(0.16 * SR)
    t = tt(n)
    f = 420 + 380 * np.exp(-t * 40)
    return np.sin(2 * np.pi * np.cumsum(f) / SR) * np.exp(-t * 26)


def ping(m1, m2):
    out = np.zeros(int(0.9 * SR))
    for k, m in enumerate((m1, m2)):
        o = int(k * 0.09 * SR)
        t = tt(len(out) - o)
        out[o:] += (np.sin(2 * np.pi * hz(m) * t) + 0.2 * np.sin(2 * np.pi * hz(m) * 3 * t)) * np.exp(-t * 7)
    return out


def chime():
    """Warm major arpeggio (C - E - G - C) with a soft bell partial."""
    out = np.zeros(int(2.4 * SR))
    for k, m in enumerate((72, 76, 79, 84)):
        o = int(k * 0.07 * SR)
        t = tt(len(out) - o)
        f = hz(m)
        out[o:] += (np.sin(2 * np.pi * f * t) + 0.25 * np.sin(2 * np.pi * f * 2 * t) * np.exp(-t * 4)
                    + 0.1 * np.sin(2 * np.pi * f * 2.76 * t) * np.exp(-t * 6)) * np.exp(-t * 2.2) * (1 - 0.12 * k)
    return out


def reveal():
    n = int(1.3 * SR)
    t = tt(n)
    f = 38 + 50 * np.exp(-t * 9)
    thump = np.sin(2 * np.pi * np.cumsum(f) / SR) * np.exp(-t * 3.2) * np.clip(t / 0.01, 0, 1)
    noise = RNG.standard_normal(n)
    swoosh = np.zeros(n)
    for i, lo in enumerate(np.linspace(250, 2200, 10)):
        seg = slice(i * n // 14, (i + 1) * n // 14 + n // 28)
        swoosh[seg] += bp(noise, lo, lo * 1.9)[seg]
    swoosh *= np.sin(np.pi * np.clip(t / 0.9, 0, 1)) ** 2
    return norm(thump) + 0.35 * norm(lp(swoosh, 5000))


def swell(dur):
    n = int(dur * SR)
    t = tt(n)
    return lp(hp(RNG.standard_normal(n), 500), 3000) * (t / dur) ** 2.5


# ---------------------------------------------------------------- timeline

def touch_samples(c):
    clip = c.get("clip")
    if clip is None:
        return []
    return sorted({(t, x, y, st) for _, _, ts in clip.frames for t, x, y, st in ts if c["t0"] <= t <= c["t1"]})


def out_time(c, ms):
    return c["start"] + (ms - c["t0"]) / 1000 / c.get("speed", 1)


def make_audio(scenes, total, path):
    n = int((total + 0.5) * SR)
    sfx = np.zeros(n)
    first = next(c["start"] for c in scenes if c.get("kind", "scene") == "scene")
    outro = next((c["start"] for c in scenes if c.get("kind") == "outro"), total)

    put(sfx, 0.0, reveal(), -8)
    for c in scenes:
        speed = c.get("speed", 1)
        prev_t, prev_st, last_x, acc, last_r = -1e9, 0, None, 0.0, -1.0
        for i, (tm, x, y, st) in enumerate(touch_samples(c)):
            at = out_time(c, tm)
            if st and (not prev_st or tm - prev_t > 150):
                if speed == 1:
                    put(sfx, at, tick(), -16)
                last_x, acc = x, 0.0
            elif st and c.get("ratchet") and last_x is not None:
                acc += abs(x - last_x)
                last_x = x
                while acc >= 9 and at - last_r > 0.022:
                    put(sfx, at, ratchet(), -21)
                    acc -= 9
                    last_r = at
            prev_t, prev_st = tm, st
        if "pop_at_ms" in c:
            put(sfx, out_time(c, c["pop_at_ms"]), pop(), -14)
        if "pulse" in c and "switch_at_ms" in c:
            t0 = out_time(c, c["switch_at_ms"])
            put(sfx, t0, ping(81, 88), -13)
            put(sfx, t0 + 0.6, ping(81, 88), -17)
        if "done_at_ms" in c:
            put(sfx, out_time(c, c["done_at_ms"]), chime(), -10)
    if outro < total:
        put(sfx, outro - 1.2, swell(1.2), -26)
    sfx = sfx + 0.12 * fftconvolve(sfx, room(0.9))[:n]

    music = music_bed(total, first, outro)[:n]
    # duck the music under the effects
    env = np.abs(sfx)
    att, rel = np.exp(-1 / (0.005 * SR)), np.exp(-1 / (0.25 * SR))
    follow = np.zeros(n)
    e = 0.0
    for i in range(0, n, 48):                               # 1 ms steps
        v = env[i:i + 48].max()
        e = att * e + (1 - att) * v if v > e else rel * e
        follow[i:i + 48] = e
    duck = 1 - 0.5 * np.clip(follow / db(-20), 0, 1)
    mix = music * duck + sfx

    t = tt(n)
    mix *= np.clip(t / 0.05, 0, 1) * np.clip((total - t) / 1.2, 0, 1)
    peak = np.abs(mix).max()
    mix *= min(db(6), db(-1) / max(1e-9, peak))             # lift towards -1 dBFS, at most +6 dB
    mix = np.tanh(mix * 1.05) / np.tanh(1.05)
    d = int(0.011 * SR)
    left = mix
    right = np.concatenate([np.zeros(d), mix[:-d]]) * 0.1 + mix * 0.9
    pcm = (np.clip(np.stack([left, right], 1), -1, 1) * 32767).astype(np.int16)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(pcm.tobytes())
    print(f"wrote {path} ({total:.1f} s audio)", flush=True)


if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).parent))
    from promo import build, Clip  # noqa: E402

    scenes, total = build(json.loads(Path(sys.argv[1]).read_text(encoding="utf-8")))
    for c in scenes:
        if "rec" in c:
            c["clip"] = Clip(c["rec"], c["t0"], c["t1"])
    make_audio(scenes, total, sys.argv[2])
