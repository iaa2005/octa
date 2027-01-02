"""Coats, sheen, anisotropy, metals, Standard Surface and hair materials of Octane documents.

Octane is not installed, so materials are clones of one from a scene in Library/octane_scenes. Types that no scene
has are made by writing their number into a saved document."""
import glob
import os
import struct

import c4d

from testlib import *
from octane_data import SCENES, view
from octane_parts import card

MATERIAL, STANDARD, HAIR = 1029501, 1058763, 1054119
DIFFUSE, GLOSSY, GLASS, METAL, UNIVERSAL = 2510, 2511, 2513, 2514, 2516
TYPE = 2509
CURVES, CURVE_RADIUS = 1100, 1101

_source = None


def original():
    global _source
    if _source is None:
        for path in sorted(glob.glob(os.path.join(SCENES, "direct", "*.c4d"))) + sorted(glob.glob(os.path.join(SCENES, "**", "*.c4d"), recursive=True)):
            _source = c4d.documents.LoadDocument(path, c4d.SCENEFILTER_MATERIALS)
            if _source and any(m.GetType() == MATERIAL for m in _source.GetMaterials()):
                break
    return next(m for m in _source.GetMaterials() if m.GetType() == MATERIAL)


def blank(material):
    data = material.GetDataInstance()
    for key in range(2510, 2662):
        data.RemoveData(key)
    return data


def put(data, values):
    for key, value in values.items():
        data[key] = value


def octane(doc, kind, values):
    m = original().GetClone()
    doc.InsertMaterial(m)
    data = blank(m)
    data.SetInt32(TYPE, kind)
    put(data, values)
    return m


def retyped(kind, values, layer=False):
    """A document whose only material has another type."""
    doc = c4d.documents.BaseDocument()
    m = original().GetClone()
    doc.InsertMaterial(m)
    put(blank(m), values)
    if layer:
        shader = c4d.BaseShader(c4d.Xcolor)
        m.InsertShader(shader)
        shader.SetName("Layer")
        put(shader.GetDataInstance(), {1191: 1, 1194: True})
        m.GetDataInstance().SetLink(1301, shader)
    path = os.path.join(OUTPUT, "retyped.c4d")
    c4d.documents.SaveDocument(doc, path, c4d.SAVEDOCUMENTFLAGS_DONTADDTORECENTLIST, c4d.FORMAT_C4DEXPORT)
    with open(path, "rb") as file:
        content = file.read()
    found = 0
    for order in (">i", "<i"):
        old, new = struct.pack(order, MATERIAL), struct.pack(order, kind)
        found += content.count(old)
        content = content.replace(old, new)
        if layer:
            content = content.replace(struct.pack(order, c4d.Xcolor), struct.pack(order, 1052932))
    with open(path, "wb") as file:
        file.write(content)
    loaded = c4d.documents.LoadDocument(path, c4d.SCENEFILTER_MATERIALS)
    result = loaded.GetFirstMaterial() if loaded else None
    check("a material of type %d can be made" % kind, result is not None and result.GetType() == kind, (found, result))
    return loaded, result


def level(make):
    """Brightness of a card in a white room, which shows how much a surface reflects."""
    doc = document()
    card(doc, make(doc), size=400)
    return view(doc, 64)


def ball(make, samples=64):
    """Picture of a sphere with one lamp, for the shape of reflections."""
    doc = document()
    add(doc, c4d.Osphere, (0, 0, 0), m=make(doc), PRIM_SPHERE_RAD=50.0, PRIM_SPHERE_SUB=64)
    add(doc, c4d.Olight, (0, 0, -400), LIGHT_TYPE=8, LIGHT_AREADETAILS_SIZEX=60.0, LIGHT_AREADETAILS_SIZEY=60.0, LIGHT_BRIGHTNESS=4.0)
    camera(doc, (0, 0, -300), parallel_width=110)
    return render(doc, 64, 64, samples, {ENV_MODE: 0, ENV_COLOR: c4d.Vector(0), ENV_POWER: 0.0, DENOISER: 0})


def grey(image, x0, y0, x1, y1):
    return sum(image.mean(x0, y0, x1, y1)) / 3


BLACK = {2515: c4d.Vector(0), 2518: 0.0, 2523: 0.0, 2532: 0.2}


def stacked():
    source, m = retyped(1052933, {1200: 2}, layer=True)

    def make(enabled):
        def build(doc):
            copy = m.GetClone()
            doc.InsertMaterial(copy)
            base = octane(doc, DIFFUSE, {2515: c4d.Vector(0.1)})
            copy.GetDataInstance().SetLink(1300, base)
            copy.GetDataInstance().GetLink(1301, doc).GetDataInstance().SetBool(1194, enabled)
            return copy
        return build
    near("disabled layer leaves the base", level(make(False)), 0.1, 0.03)
    near("opaque diffuse layer covers the base", level(make(True)), 1.0, 0.05)


def layers():
    plain = level(lambda doc: octane(doc, UNIVERSAL, BLACK))
    coated = level(lambda doc: octane(doc, UNIVERSAL, {**BLACK, 2614: True, 2620: 1.0, 2616: 0.0, 2617: 3.0}))
    off = level(lambda doc: octane(doc, UNIVERSAL, {**BLACK, 2614: False, 2620: 1.0, 2616: 0.0, 2617: 3.0}))
    check("a coat reflects", coated > plain + 0.1, (plain, coated))
    near("unless it is switched off", off, plain, 0.01)
    fuzzy = level(lambda doc: octane(doc, UNIVERSAL, {**BLACK, 2604: True, 2624: 1.0, 2611: 0.5}))
    check("sheen brightens", fuzzy > plain + 0.02, (plain, fuzzy))
    glossy = {2515: c4d.Vector(0), 2522: c4d.Vector(1), 2532: 0.4, 2551: 3.0}
    chrome = level(lambda doc: octane(doc, GLOSSY, {2515: c4d.Vector(0), 2522: c4d.Vector(0), 2523: 0.8, 2532: 0.0, 2551: 1.0}))
    near("an index of one makes a mirror", chrome, 0.8, 0.03)
    round_, wide = (ball(lambda doc: octane(doc, GLOSSY, {**glossy, 2597: True, 2590: a})) for a in (0.0, 0.9))

    def shape(image):
        across, along = grey(image, 12, 30, 20, 34), grey(image, 30, 12, 34, 20)
        return across / max(along, 1e-6)
    ratio = shape(wide) / shape(round_)
    check("anisotropy stretches the highlight", ratio > 1.5 or ratio < 0.67, ratio)
    # Gold by its index: red is reflected, blue is not.
    gold = document()
    card(gold, octane(gold, METAL, {2606: 2, 2588: 0.18, 2589: 3.4, 2607: 0.42, 2608: 2.35, 2609: 1.37, 2610: 1.77, 2532: 0.1}), size=400)
    camera(gold, (0, 0, -300), parallel_width=20)
    red, green, blue = render(gold, 32, 32, 64, {ENV_MODE: 0, ENV_COLOR: c4d.Vector(1), ENV_POWER: 1.0, DENOISER: 0}).mean(8, 8, 24, 24)
    check("metals take their colour from the index", red > green > blue and blue < 0.6 * red, (red, green, blue))


def standard():
    source, m = retyped(STANDARD, {})
    if not m or m.GetType() != STANDARD:
        return

    def make(values):
        def build(doc):
            copy = m.GetClone()
            doc.InsertMaterial(copy)
            put(blank(copy), values)
            return copy
        return build
    base = {2515: 1.0, 2517: c4d.Vector(0.5), 2523: 0.0, 2535: 0.0, 2549: 0.0, 2557: 0.0, 2571: 0.0, 2577: 0.0, 2591: 1.0}
    plain = level(make(base))
    near("the base colour", plain, 0.5, 0.03)
    near("times its weight", level(make({**base, 2515: 0.5})), 0.25, 0.03)
    check("a coat covers it", abs(level(make({**base, 2517: c4d.Vector(0), 2557: 1.0, 2561: 0.0, 2563: 2.5, 2559: c4d.Vector(1)})) - 0.18) < 0.06,
        level(make({**base, 2517: c4d.Vector(0), 2557: 1.0, 2561: 0.0, 2563: 2.5, 2559: c4d.Vector(1)})))
    lit = level(make({**base, 2577: 1.0, 2579: c4d.Vector(1)}))
    near("emission adds", lit - plain, 1.0, 0.05)
    near("opacity lets the room through", level(make({**base, 2517: c4d.Vector(0), 2591: 0.25})), 0.75, 0.05)
    doc = document()
    wax = make({**base, 2515: 0.0, 2523: 1.0, 2549: 1.0, 2551: c4d.Vector(0.8), 2553: c4d.Vector(1), 2555: 0.01})(doc)
    add(doc, c4d.Ocube, (0, 0, 100), m=wax, PRIM_CUBE_LEN=c4d.Vector(200))
    camera(doc, (0, 0, -300), parallel_width=20)
    # Light that wants out is often thrown back, which takes some depth.
    wax = sum(render(doc, 32, 32, 64, {ENV_MODE: 0, ENV_COLOR: c4d.Vector(1), ENV_POWER: 1.0, DENOISER: 0, DEPTH: 64}).mean(8, 8, 24, 24)) / 3
    near("light comes back from below the surface", wax, 0.8, 0.15)


def hair():
    source, m = retyped(HAIR, {})
    if not m or m.GetType() != HAIR:
        return

    def strand(values):
        doc = document()
        copy = m.GetClone()
        doc.InsertMaterial(copy)
        put(blank(copy), values)
        line = c4d.SplineObject(2, c4d.SPLINETYPE_LINEAR)
        line.SetPoint(0, c4d.Vector(0, -200, 0))
        line.SetPoint(1, c4d.Vector(0, 200, 0))
        line.Message(c4d.MSG_UPDATE)
        doc.InsertObject(line)
        assign(line, copy)
        tag = line.MakeTag(OBJECT_TAG)
        tag[CURVES], tag[CURVE_RADIUS] = True, 20.0
        return tuple(channel for channel in _view(doc))

    def _view(doc):
        camera(doc, (0, 0, -300), parallel_width=20)
        return render(doc, 32, 32, 128, {ENV_MODE: 0, ENV_COLOR: c4d.Vector(1), ENV_POWER: 1.0, DENOISER: 0}).mean(8, 8, 24, 24)
    red = strand({2606: 0, 2601: c4d.Vector(0.8, 0.1, 0.1), 2608: 0.3, 2610: 0.3, 2619: 1.55})
    check("hair has its colour", red[0] > 1.25 * red[2], red)     # one strand alone lets much light through
    blond, dark = (strand({2606: 1, 2603: v, 2605: 0.0, 2608: 0.3, 2610: 0.3, 2619: 1.55}) for v in (0.1, 0.9))
    check("melanin darkens it", sum(dark) < 0.5 * sum(blond), (blond, dark))


def steps():
    for test in (layers, standard, hair, stacked):
        print("-- " + test.__name__)
        try:
            test()
        except Exception as error:
            import traceback
            traceback.print_exc()
            check(test.__name__ + " finished", False, error)
        yield 0.01
    finish()
