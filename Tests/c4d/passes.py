"""Multipass layers, Cryptomatte, IES lights and the AI denoiser in final renders."""
import os
import struct

import c4d

from testlib import *

LIGHT_LAYERS = ["Diffuse Direct", "Diffuse Indirect", "Reflection Direct", "Reflection Indirect", "Refraction", "Subsurface", "Volume", "Emission", "Environment"]


def room():
    doc = document()
    red = material(doc, c4d.Vector(0.8, 0.2, 0.2))
    red.SetName("Red")
    white = material(doc, c4d.Vector(0.8))
    white.SetName("White")
    lamp = material(doc, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    lamp.SetName("Lamp")
    floor = add(doc, c4d.Oplane, (0, -50, 0), m=white, PRIM_PLANE_WIDTH=1000.0, PRIM_PLANE_HEIGHT=1000.0)
    floor.SetName("Floor")
    box = add(doc, c4d.Ocube, (-60, 0, 0), m=red, PRIM_CUBE_LEN=c4d.Vector(100))
    box.SetName("Box")
    light = add(doc, c4d.Ocube, (90, 40, 0), m=lamp, PRIM_CUBE_LEN=c4d.Vector(30))
    light.SetName("Glow")
    camera(doc, (0, 60, -500), (0, -8, 0))
    return doc


def difference(a, b, tolerance=0.02):
    """Largest difference of means over 8 x 8 blocks."""
    worst = 0.0
    for y in range(0, 64, 8):
        for x in range(0, 64, 8):
            worst = max(worst, max(abs(p - q) for p, q in zip(a.mean(x, y, x + 8, y + 8), b(x, y, x + 8, y + 8))))
    return worst


def layers():
    doc = room()
    p = render(doc, settings={ENV_POWER: 0.5, AOV_LIGHT: True, AOV_GEOMETRY: True}, multipass=True)
    parts = [p.layer("Octa " + name) for name in LIGHT_LAYERS]
    check("light layers exist", all(parts), [name for name, part in zip(LIGHT_LAYERS, parts) if not part])
    if all(parts):
        total = lambda *box: [sum(c) for c in zip(*(part.mean(*box) for part in parts))]
        worst = difference(p, total)
        check("light layers add up to the picture", worst < 0.002, worst)
        check("emission layer holds the lamp", max(parts[7].at(x, y)[0] for x in range(64) for y in range(64)) > 0.9)
        check("diffuse light arrives indirectly", parts[1].mean(0, 40, 64, 64)[0] > 0.001, parts[1].mean(0, 40, 64, 64))
    depth, normal, uv = p.layer("Octa Depth"), p.layer("Octa Normal"), p.layer("Octa UV")
    check("geometry layers exist", bool(depth and normal and uv))

    doc = document()
    add(doc, c4d.Oplane, m=material(doc, c4d.Vector(0.8)), PRIM_AXIS=c4d.PRIM_AXIS_ZN, PRIM_PLANE_WIDTH=100.0, PRIM_PLANE_HEIGHT=100.0)
    camera(doc, (0, 0, -300), parallel_width=100)
    p = render(doc, settings={ENV_POWER: 1.0, AOV_GEOMETRY: True}, multipass=True)
    near("depth layer", p.layer("Octa Depth").at(32, 32)[0], 300.0, 0.05)
    n = p.layer("Octa Normal").at(32, 32)
    check("normal layer", abs(n[0]) < 0.01 and abs(n[1]) < 0.01 and abs(n[2] + 1) < 0.01, n)
    a, b = p.layer("Octa UV").at(8, 8), p.layer("Octa UV").at(56, 56)
    check("uv layer", abs(abs(b[0] - a[0]) - 0.75) < 0.03 and abs(abs(b[1] - a[1]) - 0.75) < 0.03, (a, b))


def murmur(text):
    """MurmurHash3 x86 32 and the conversion to float of the Cryptomatte specification."""
    data, mask = text.encode(), 0xFFFFFFFF
    rotate = lambda x, r: ((x << r) | (x >> (32 - r))) & mask
    h, tail = 0, len(data) // 4 * 4
    for i in range(0, tail, 4):
        k = rotate(struct.unpack_from("<I", data, i)[0] * 0xCC9E2D51 & mask, 15) * 0x1B873593 & mask
        h = (rotate(h ^ k, 13) * 5 + 0xE6546B64) & mask
    if tail < len(data):
        k = int.from_bytes(data[tail:], "little")
        h ^= rotate(k * 0xCC9E2D51 & mask, 15) * 0x1B873593 & mask
    h ^= len(data)
    h = (h ^ h >> 16) * 0x85EBCA6B & mask
    h = (h ^ h >> 13) * 0xC2B2AE35 & mask
    h ^= h >> 16
    if (h >> 23) & 255 in (0, 255):
        h ^= 1 << 23
    return struct.unpack("<f", struct.pack("<I", h))[0]


def cryptomatte():
    check("hash follows the specification", struct.pack("<f", murmur("hello")).hex() == struct.pack("<I", 0x248BFA47).hex(), murmur("hello"))
    p = render(room(), settings={ENV_POWER: 0.5, AOV_CRYPTOMATTE: True}, multipass=True)
    for kind, names in (("CryptoObject", ("Box", "Floor", "Glow")), ("CryptoMaterial", ("Red", "White", "Lamp"))):
        first = p.layer(kind + "00")
        check(kind + " layer exists", first is not None)
        if first is None:
            continue
        found = {name: 0 for name in names}
        for y in range(64):
            for x in range(64):
                value, coverage, _ = first.at(x, y)
                for name in names:
                    if value == murmur(name) and coverage > 0.99:
                        found[name] += 1
        check(kind + " isolates every name", all(count >= 4 for count in found.values()), found)


def ies():
    # A lamp that shines downwards only and loses half its strength at 30 degrees.
    path = os.path.join(OUTPUT, "c4d_test.ies")
    with open(path, "w") as f:
        f.write("IESNA:LM-63-1995\n[TEST] spektra\nTILT=NONE\n1 1000 1 4 1 1 2 0 0 0\n1 1 100\n0 30 60 90\n0\n1000 500 0 0\n")
    doc = document()
    add(doc, c4d.Oplane, m=material(doc, c4d.Vector(0.8)), PRIM_PLANE_WIDTH=2000.0, PRIM_PLANE_HEIGHT=2000.0)
    lamp = add(doc, c4d.Olight, (0, 200, 0), LIGHT_TYPE=c4d.LIGHT_TYPE_PHOTOMETRIC)
    lamp.SetRelRot(c4d.Vector(0, math.radians(-90), 0))
    lamp[c4d.LIGHT_PHOTOMETRIC_DATA] = True
    lamp[c4d.LIGHT_PHOTOMETRIC_FILE] = path
    camera(doc, (0, 1000, 0), (0, -90, 0), parallel_width=640)
    p = render(doc, samples=256)
    centre = p.mean(30, 30, 34, 34)[1]
    offset = 200 * math.tan(math.radians(30)) / 10       # in pixels
    side = p.mean(int(32 + offset) - 1, 30, int(32 + offset) + 2, 34)[1]
    check("photometric light shines", centre > 1e-4, centre)
    near("photometric profile at 30 degrees", side / max(centre, 1e-9), 0.5 * math.cos(math.radians(30)) ** 3, 0.04)
    near("photometric cut-off", p.mean(0, 30, 2, 34)[1] / max(centre, 1e-9), 0.0, 0.01)


def error(p, reference):
    """Relative root mean square difference."""
    pairs = [(p.at(x, y)[1], reference.at(x, y)[1]) for y in range(4, 60) for x in range(4, 60)]
    return math.sqrt(sum((a - b) ** 2 for a, b in pairs) / len(pairs)) / (sum(b for _, b in pairs) / len(pairs))


def denoiser():
    doc = document()
    add(doc, c4d.Oplane, m=material(doc, c4d.Vector(0.8)), PRIM_PLANE_WIDTH=2000.0, PRIM_PLANE_HEIGHT=2000.0)
    add(doc, c4d.Olight, (0, 300, 0), LIGHT_TYPE=c4d.LIGHT_TYPE_AREA, LIGHT_AREADETAILS_SIZEX=400.0, LIGHT_AREADETAILS_SIZEY=400.0)
    camera(doc, (0, 1000, 0), (0, -90, 0), parallel_width=100)
    reference = render(doc, samples=2048, settings={ENV_POWER: 0.3})
    raw, fast, ai = (error(render(doc, samples=4, settings={ENV_POWER: 0.3, DENOISER: mode}), reference) for mode in (0, 1, 2))
    check("fast denoiser", fast < 0.35 * raw, (raw, fast))
    check("AI denoiser", ai < 0.2 * raw and ai != fast, (raw, ai))


for test in (layers, cryptomatte, ies, denoiser):
    print("[%s]" % test.__name__)
    try:
        test()
    except Exception as error:
        import traceback
        traceback.print_exc()
        check(test.__name__ + " finished", False, error)
finish()
