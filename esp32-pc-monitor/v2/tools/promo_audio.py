"""Soundtrack for the promo, synthesised (no samples, nothing licensed): a music bed plus sound
effects timed from the storyboard and the recordings' real touches.

    python promo_audio.py promo.json out.wav      (promo.py calls make_audio() itself)

Music: 100 BPM, Am - F - C - G pads with sub bass, a plucked arpeggio and a light beat that comes
in with the first scene. Effects: a whoosh at every scene change, a soft tick on each real touch,
a two-note chime when the link switches to USB, and a swell into the end card.
"""
import json
import sys
import wave
from pathlib import Path

import numpy as np
from scipy.signal import butter, fftconvolve, sosfilt

SR = 48000
BPM = 100
BEAT = 60 / BPM
BAR = 4 * BEAT
RNG = np.random.default_rng(7)

# A minor, F, C, G (MIDI): pad voicing, bass root
CHORDS = [([57, 60, 64, 69], 45), ([53, 57, 60, 65], 41), ([48, 55, 60, 64], 36), ([50, 55, 59, 62], 43)]


def hz(m):
    return 440.0 * 2 ** ((m - 69) / 12)


def lp(x, f, order=2):
    return sosfilt(butter(order, f, "low", fs=SR, output="sos"), x)


def hp(x, f, order=2):
    return sosfilt(butter(order, f, "high", fs=SR, output="sos"), x)


def bp(x, lo, hi, order=2):
    return sosfilt(butter(order, [lo, hi], "band", fs=SR, output="sos"), x)


def saw(f, n, phase=0.0):
    t = np.arange(n) / SR
    return 2 * ((t * f + phase) % 1) - 1


def adsr(n, a, d, s, r):
    env = np.full(n, s, np.float32)
    na, nd, nr = int(a * SR), int(d * SR), int(r * SR)
    na, nd = min(na, n), min(nd, max(0, n - na))
    env[:na] = np.linspace(0, 1, na)
    env[na:na + nd] = np.linspace(1, s, nd)
    if nr:
        nr = min(nr, n)
        env[-nr:] *= np.linspace(1, 0, nr)
    return env


def put(buf, at, x, gain=1.0):
    i = int(at * SR)
    if i >= len(buf) or i + len(x) <= 0:
        return
    j = min(len(buf), i + len(x))
    buf[max(0, i):j] += gain * x[max(0, -i):j - i]


# ---------------------------------------------------------------- instruments

def pad(notes, dur):
    n = int(dur * SR)
    x = np.zeros(n)
    for m in notes:
        for det in (-0.08, 0.0, 0.08):                     # three detuned saws a note
            x += saw(hz(m + det), n, RNG.random())
    x = lp(x / (len(notes) * 3), 1400)
    return x * adsr(n, 0.6, 0.4, 0.8, 0.9)


def bass(m, dur):
    n = int(dur * SR)
    t = np.arange(n) / SR
    x = np.sin(2 * np.pi * hz(m) * t) + 0.25 * np.sin(4 * np.pi * hz(m) * t)
    return x * adsr(n, 0.02, 0.3, 0.7, 0.3)


def pluck(m, dur=0.45):
    n = int(dur * SR)
    t = np.arange(n) / SR
    x = sum(np.sin(2 * np.pi * hz(m) * k * t) / k ** 1.6 for k in (1, 2, 3, 4))
    return x * np.exp(-t * 9)


def kick():
    n = int(0.35 * SR)
    t = np.arange(n) / SR
    f = 48 + 90 * np.exp(-t * 30)
    return np.sin(2 * np.pi * np.cumsum(f) / SR) * np.exp(-t * 9)


def hat(open_=False):
    n = int((0.18 if open_ else 0.05) * SR)
    t = np.arange(n) / SR
    return hp(RNG.standard_normal(n), 7000) * np.exp(-t * (18 if open_ else 70))


def tick():
    n = int(0.06 * SR)
    t = np.arange(n) / SR
    x = np.sin(2 * np.pi * 2400 * t) * np.exp(-t * 90) + 0.4 * bp(RNG.standard_normal(n), 2500, 6000) * np.exp(-t * 160)
    return x


def whoosh(dur=0.7):
    n = int(dur * SR)
    t = np.arange(n) / SR
    noise = RNG.standard_normal(n)
    out = np.zeros(n)
    for i, lo in enumerate(np.linspace(300, 3500, 12)):    # band sweeps upward then fades
        seg = slice(i * n // 12, (i + 1) * n // 12 + n // 24)
        out[seg] += bp(noise, lo, lo * 1.8)[seg]
    env = np.sin(np.pi * np.clip(t / dur, 0, 1)) ** 2
    return lp(out, 6000) * env


def chime():
    out = np.zeros(int(1.4 * SR))
    for k, m in enumerate((84, 88)):                       # C6 then E6
        n = len(out) - int(k * 0.11 * SR)
        t = np.arange(n) / SR
        x = (np.sin(2 * np.pi * hz(m) * t) + 0.3 * np.sin(2 * np.pi * hz(m) * 2.76 * t)) * np.exp(-t * 3.5)
        out[int(k * 0.11 * SR):] += x
    return out


def riser(dur):
    n = int(dur * SR)
    t = np.arange(n) / SR
    noise = hp(RNG.standard_normal(n), 800)
    f = 200 * (8 ** (t / dur))
    tone = np.sin(2 * np.pi * np.cumsum(f) / SR)
    return (0.6 * noise + 0.4 * tone) * (t / dur) ** 2


def reverb(x, secs=1.8, wet=0.25):
    n = int(secs * SR)
    ir = RNG.standard_normal(n) * np.exp(-np.arange(n) / SR * 4.2)
    ir = lp(ir, 5000)
    ir /= np.sqrt((ir ** 2).sum())
    return x + wet * fftconvolve(x, ir)[:len(x)]


# ---------------------------------------------------------------- timeline

def touch_downs(c):
    """Output times of the real touch presses in a scene."""
    clip = c.get("clip")
    if clip is None:
        return []
    samples = sorted({(tt, st) for _, _, ts in clip.frames for tt, _, _, st in ts if c["t0"] <= tt <= c["t1"]})
    out, prev_t, prev_st = [], -1e9, 0
    for tt, st in samples:
        if st and (not prev_st or tt - prev_t > 150):
            out.append(c["start"] + (tt - c["t0"]) / 1000 / c.get("speed", 1))
        prev_t, prev_st = tt, st
    return out


def make_audio(scenes, total, path):
    n = int((total + 0.5) * SR)
    music, sfx = np.zeros(n), np.zeros(n)
    first = next(c["start"] for c in scenes if c.get("kind", "scene") == "scene")
    outro = next((c["start"] for c in scenes if c.get("kind") == "outro"), total)

    # music bed: chords every bar from t=0, beat and arpeggio from the first scene until the end card
    bars = int(np.ceil(total / BAR)) + 1
    for b in range(bars):
        t0 = b * BAR
        if t0 >= total:
            break
        notes, root = CHORDS[b % 4]
        last = t0 + BAR >= outro
        dur = (total - t0 + 0.4) if last else BAR + 0.5
        put(music, t0, pad(notes, dur), 0.32)
        if t0 + BAR > first - 0.01 or b > 0:
            put(music, t0, bass(root, min(dur, BAR)), 0.28 if t0 >= first - BEAT else 0.12)
        if last:
            put(music, t0, pad([n + 12 for n in notes[1:]], dur), 0.12)   # lift on the end card
            break
        for s in range(8):                                  # eighth notes
            ts = t0 + s * BEAT / 2
            if ts < first - 0.05 or ts >= outro - 0.05:
                continue
            arp = notes[[0, 1, 2, 3, 2, 1, 3, 2][s]] + 12
            put(music, ts, pluck(arp), 0.10)
            put(music, ts, hat(open_=s % 4 == 3), 0.05)
            if s % 4 == 0:
                put(music, ts, kick(), 0.42)
    music = reverb(music, 2.2, 0.22)

    # effects
    for c in scenes[1:]:
        put(sfx, c["start"] - 0.38, whoosh(0.7), 0.16)
    for c in scenes:
        speed = c.get("speed", 1)
        for i, t in enumerate(touch_downs(c)):
            if speed > 1 and i % 3:                         # sped-up scene: thin the ticks out
                continue
            put(sfx, t, tick(), 0.22)
        if "switch_at_ms" in c:
            put(sfx, c["start"] + (c["switch_at_ms"] - c["t0"]) / 1000 / speed, chime(), 0.16)
    if outro < total:
        put(sfx, outro - 1.6, riser(1.6), 0.10)
        put(sfx, outro, kick(), 0.5)
    sfx = reverb(sfx, 1.0, 0.15)

    mix = music + sfx
    t = np.arange(n) / SR
    mix *= np.clip(t / 0.6, 0, 1) * np.clip((total - t) / 1.4, 0, 1)        # fade in, fade out with the picture
    mix = np.tanh(mix * 1.1) / np.tanh(1.1)                                 # gentle limiter
    mix *= 0.85 / max(1e-9, np.abs(mix).max())
    # stereo: a tiny delay on the right for width
    d = int(0.012 * SR)
    left, right = mix, np.concatenate([np.zeros(d), mix[:-d]]) * 0.92 + mix * 0.08
    pcm = (np.stack([left, right], 1) * 32767).astype(np.int16)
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
