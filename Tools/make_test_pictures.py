"""Writes the OpenEXR files used by the tests: 40 x 19 pixels, value = f(x, y, channel)."""
import os
import struct
import sys
import zlib

import numpy as np

W, H = 40, 19


def expected():
    y, x = np.mgrid[0:H, 0:W]
    return {"R": x / 8.0, "G": y / 4.0, "B": (x * y % 7) * 1.0}


def attribute(name, kind, data):
    return name.encode() + b"\0" + kind.encode() + b"\0" + struct.pack("<I", len(data)) + data


def predict(raw):
    a = np.frombuffer(raw, np.uint8)
    a = np.concatenate([a[0::2], a[1::2]]).astype(int)
    d = a.copy()
    d[1:] = (a[1:] - a[:-1] + 128) & 255
    return d.astype(np.uint8).tobytes()


def rle(data):
    out, i = b"", 0
    while i < len(data):
        n = 1
        while i + n < len(data) and n < 128 and data[i + n] == data[i]:
            n += 1
        if n > 2:
            out += struct.pack("b", n - 1) + data[i:i + 1]
        else:
            n = 1
            while i + n < len(data) and n < 127 and data[i + n] != data[i + n - 1]:
                n += 1
            out += struct.pack("b", -n) + data[i:i + n]
        i += n
    return out


def write(path, compression, lines, pack, blue_float):
    image = expected()
    kinds = {"B": 2 if blue_float else 1, "G": 1, "R": 1}
    channels = b"".join(c.encode() + b"\0" + struct.pack("<IIII", kinds[c], 0, 1, 1) for c in "BGR") + b"\0"
    box = struct.pack("<4i", 5, 7, 5 + W - 1, 7 + H - 1)
    header = struct.pack("<II", 20000630, 2) + attribute("channels", "chlist", channels) + attribute("compression", "compression", bytes([compression])) \
        + attribute("dataWindow", "box2i", box) + attribute("displayWindow", "box2i", box) + attribute("lineOrder", "lineOrder", b"\0") \
        + attribute("pixelAspectRatio", "float", struct.pack("<f", 1)) + attribute("screenWindowCenter", "v2f", struct.pack("<ff", 0, 0)) \
        + attribute("screenWindowWidth", "float", struct.pack("<f", 1)) + b"\0"
    blocks = []
    for y in range(0, H, lines):
        raw = b"".join(image[c][row].astype("<f4" if kinds[c] == 2 else "<f2").tobytes() for row in range(y, min(y + lines, H)) for c in "BGR")
        packed = pack(raw)
        blocks.append(struct.pack("<iI", y + 7, min(len(packed), len(raw))) + (packed if len(packed) < len(raw) else raw))
    offset = len(header) + 8 * len(blocks)
    table = b""
    for b in blocks:
        table += struct.pack("<Q", offset)
        offset += len(b)
    with open(path, "wb") as f:
        f.write(header + table + b"".join(blocks))


folder = sys.argv[1]
write(os.path.join(folder, "none.exr"), 0, 1, lambda raw: raw, True)
write(os.path.join(folder, "rle.exr"), 1, 1, lambda raw: rle(predict(raw)), False)
write(os.path.join(folder, "zips.exr"), 2, 1, lambda raw: zlib.compress(predict(raw), 9), False)
write(os.path.join(folder, "zip.exr"), 3, 16, lambda raw: zlib.compress(predict(raw), 9), True)
