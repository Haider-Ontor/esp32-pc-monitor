"""Read a P4 Deck recording (companion: tray -> Record video).

A recording folder holds frames.bin and events.jsonl; see companion/Recorder.cs and
firmware/main/stream.c for the formats. frames() yields every frame that decodes and passes its
checksum, as (pc_ms, board_ms, rgb888 numpy array, touches); frames after a damaged one are
skipped until the next keyframe.
"""
import json
import struct
from pathlib import Path

import numpy as np


def _decode(msg, cur):
    """Apply one VID message to cur (uint16 array). Returns (ok, board_ms, touches)."""
    key = msg[3] & 1
    board_ms, w, h, total = struct.unpack_from("<IHHI", msg, 4)
    nt = msg[16]
    touches = [struct.unpack_from("<IHHB", msg, 17 + i * 9) for i in range(nt)]
    if key:
        cur[:] = 0
    i, px, n_px = 17 + nt * 9, 0, w * h
    data = np.frombuffer(msg, dtype=np.uint8)
    while i + 1 < len(msg):
        tok = msg[i] | msg[i + 1] << 8
        i += 2
        n, kind = tok & 0x3FFF, tok >> 14
        if px + n > n_px or (kind == 1 and i + 2 * n > len(msg)) or (kind == 2 and i + 2 > len(msg)):
            return False, board_ms, touches          # damaged: runs past the frame or the message
        if kind == 0:
            px += n
        elif kind == 1:
            cur[px:px + n] = data[i:i + 2 * n].view("<u2")
            i += 2 * n
            px += n
        elif kind == 2:
            cur[px:px + n] = msg[i] | msg[i + 1] << 8
            i += 2
            px += n
        else:
            return False, board_ms, touches
    ok = px == n_px and (int(cur.sum(dtype=np.uint64)) & 0xFFFFFFFF) == total
    return ok, board_ms, touches


def frames(folder):
    raw = (Path(folder) / "frames.bin").read_bytes()
    off, cur, synced, shape = 0, None, False, None
    while off + 12 <= len(raw):
        ln, pc_ms = struct.unpack_from("<Iq", raw, off)
        msg = raw[off + 12: off + 12 + ln]
        off += 12 + ln
        w, h = struct.unpack_from("<HH", msg, 8)
        if cur is None or shape != (h, w):
            cur, shape, synced = np.zeros(w * h, dtype=np.uint16), (h, w), False
        if msg[3] & 1:
            synced = True
        if not synced:
            continue
        ok, board_ms, touches = _decode(msg, cur)
        if not ok:
            synced = False
            continue
        yield pc_ms, board_ms, to_rgb(cur.reshape(shape)), touches


def to_rgb(px):
    r = ((px >> 11) & 0x1F).astype(np.uint8)
    g = ((px >> 5) & 0x3F).astype(np.uint8)
    b = (px & 0x1F).astype(np.uint8)
    return np.dstack(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))


def events(folder):
    with open(Path(folder) / "events.jsonl", encoding="utf-8") as f:
        return [json.loads(line) for line in f if line.strip()]


if __name__ == "__main__":
    import sys
    from PIL import Image
    folder = sys.argv[1]
    n = 0
    for pc_ms, board_ms, rgb, touches in frames(folder):
        n += 1
        last = rgb
    print(f"{n} good frames")
    Image.fromarray(last).save(Path(folder) / "last.png")
