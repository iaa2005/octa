"""Light linking, AI Light, Round Edges and deep images in final renders."""
import os
import struct

import c4d
import maxon

from testlib import *
from octane_parts import node_material

LIGHT_ID, LINK_SUN, LINK_ENVIRONMENT, LINK_1 = 1005, 1006, 1007, 1010
AI_LIGHT, DEEP, DEEP_FILE = 1044, 1103, 1106
Color = maxon.Color


def two_cards():
    doc = document()
    grey, _ = node_material(doc, "diffuse", albedo=Color(0.7, 0.7, 0.7))
    cards = [add(doc, c4d.Oplane, (x, 0, 0), m=grey, PRIM_AXIS=c4d.PRIM_AXIS_ZN, PRIM_PLANE_WIDTH=100.0, PRIM_PLANE_HEIGHT=200.0) for x in (-50, 50)]
    camera(doc, (0, 0, -500), parallel_width=200)
    return doc, cards


def halves(doc, samples=64, settings=None):
    p = render(doc, samples=samples, settings={ENV_POWER: 0.0, **(settings or {})})
    return p.mean(8, 16, 24, 48)[1], p.mean(40, 16, 56, 48)[1]


def lists():
    for kind, name in ((c4d.LIGHT_TYPE_OMNI, "point light"), (c4d.LIGHT_TYPE_AREA, "area light")):
        doc, (left, right) = two_cards()
        lamp = add(doc, c4d.Olight, (0, 0, -300), LIGHT_TYPE=kind)
        l, r = halves(doc)
        check(name + " reaches both", min(l, r) > 0.8 * max(l, r) > 0, (l, r))
        chosen = c4d.InExcludeData()
        chosen.InsertObject(left, 15)
        lamp[c4d.LIGHT_EXCLUSION_LIST] = chosen
        lamp[c4d.LIGHT_EXCLUSION_MODE] = c4d.LIGHT_EXCLUSION_MODE_EXCLUDE
        a, b = halves(doc)
        check(name + ": excluded object is dark", a < 0.05 * l and abs(b / r - 1) < 0.1, (a, b))
        lamp[c4d.LIGHT_EXCLUSION_MODE] = c4d.LIGHT_EXCLUSION_MODE_INCLUDE
        a, b = halves(doc)
        check(name + ": only the included one is lit", b < 0.05 * r and abs(a / l - 1) < 0.1, (a, b))


def hierarchy():
    doc, (left, right) = two_cards()
    group = c4d.BaseObject(c4d.Onull)
    doc.InsertObject(group)
    left.Remove()
    left.InsertUnder(group)
    lamp = add(doc, c4d.Olight, (0, 0, -300), LIGHT_TYPE=c4d.LIGHT_TYPE_OMNI)
    for flags, dark in ((15, True), (7, False)):
        chosen = c4d.InExcludeData()
        chosen.InsertObject(group, flags)
        lamp[c4d.LIGHT_EXCLUSION_LIST] = chosen
        lamp[c4d.LIGHT_EXCLUSION_MODE] = c4d.LIGHT_EXCLUSION_MODE_EXCLUDE
        a, b = halves(doc)
        check("children follow the list" if dark else "unless the hierarchy is off", (a < 0.05 * b) == dark and b > 0, (a, b))


def ids():
    doc, (left, right) = two_cards()
    lamp = add(doc, c4d.Olight, (0, 0, -300), LIGHT_TYPE=c4d.LIGHT_TYPE_OMNI)
    lamp.MakeTag(OBJECT_TAG)[LIGHT_ID] = 3
    tag = left.MakeTag(OBJECT_TAG)
    tag[LINK_1 + 1] = False
    a, b = halves(doc)
    check("another id changes nothing", a > 0.8 * b > 0, (a, b))
    tag[LINK_1 + 2] = False
    a, b = halves(doc)
    check("light id 3 does not reach the card", a < 0.05 * b, (a, b))
    lamp.Remove()
    tag[LINK_ENVIRONMENT] = False
    a, b = halves(doc, settings={ENV_POWER: 1.0})
    check("nor does the environment", a < 0.05 * b, (a, b))


def ai_light():
    doc, _ = two_cards()
    for i in range(12):
        add(doc, c4d.Olight, (-90 + 180 * i / 11, 0, -40), LIGHT_TYPE=c4d.LIGHT_TYPE_OMNI, LIGHT_BRIGHTNESS=0.02)
    a, b = sum(halves(doc, 256)), sum(halves(doc, 256, {AI_LIGHT: True}))
    near("AI Light keeps the brightness", b / a, 1.0, 0.03)


def round_edges():
    doc = document()
    m, g = node_material(doc, "metallic", roughness=0.05)
    cube = add(doc, c4d.Ocube, (0, 0, 0), m=m)
    cube.SetAbsRot(c4d.Vector(0.7, 0.5, 0))
    camera(doc, (0, 0, -700))
    settings = {1020: 2, 1026: 1, 1028: True}
    sharp = render(doc, samples=32, settings=settings)
    g.set(g.end, roundRadius=15.0, roundSamples=8)
    soft = render(doc, samples=32, settings=settings)
    changed = sum(max(abs(a - b) for a, b in zip(sharp.at(x, y), soft.at(x, y))) > 0.03 for x in range(64) for y in range(64))
    check("round edges bend normals along the edges only", 40 < changed < 1500, changed)


def deep():
    doc, _ = two_cards()
    folder = os.path.join(OUTPUT, "c4d_deep")
    os.makedirs(folder, exist_ok=True)
    path = os.path.join(folder, "picture_0000.exr")
    if os.path.exists(path):
        os.remove(path)
    render(doc, samples=16, settings={ENV_POWER: 1.0, DEEP: True, DEEP_FILE: os.path.join(folder, "picture.exr")})
    check("the deep image is written", os.path.exists(path))
    if os.path.exists(path):
        data = open(path, "rb").read()
        magic, version = struct.unpack("<II", data[:8])
        check("as a deep scan line OpenEXR file", magic == 20000630 and version & 0x800 and b"deepscanline" in data[:2048], hex(version))


def steps():
    for part in (lists, hierarchy, ids, ai_light, round_edges, deep):
        print("-- " + part.__name__)
        try:
            part()
        except Exception as error:
            import traceback
            traceback.print_exc()
            check(part.__name__ + " finished", False, error)
        yield 0.01
    finish()
