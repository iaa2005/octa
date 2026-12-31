"""OSL nodes, Vectron shapes made of OSL code and relief from pictures, in final renders."""
import os

import c4d
import maxon

from testlib import *
from octane_parts import CHANNELS, FILTER, INFO, INFO_SCALE, KERNEL, card, close, node_material

VECTRON, TYPE, SIZE, RADIUS1 = 1000010, 1000, 1003, 1004
DISPLACEMENT, SPHERE, SCRIPT = 9, 24, 27
HEIGHT, OFFSET, TILE, TEXTURE, PROJECTION, CODE, VALUE_1 = 1014, 1015, 1016, 1018, 1019, 1021, 1030
Color = maxon.Color


def depth(doc):
    return render(doc, samples=4, settings={KERNEL: CHANNELS, INFO: 3, INFO_SCALE: 1000.0, FILTER: 0.1}).at(32, 32)[0] * 1000.0


def flat(doc):
    camera(doc, (0, 0, -300), parallel_width=100)
    return lambda: render(doc, samples=32, settings={ENV_POWER: 0.0}).mean(16, 16, 48, 48)


def nodes():
    doc = document()
    m, g = node_material(doc, "diffuse", albedo=Color(0, 0, 0))
    card(doc, m)
    look = flat(doc)
    osl = g.add("osl", code="shader Mix(color a = 0, float b = 0.25, color d = 0, output color c = 0) { c = a * b + d; }",
                input1=Color(0.8, 0.4, 0.2), value2=0.5, input3=Color(0.1, 0.1, 0.1))
    g.connect(osl, g.end, "emission")
    c = look()
    check("parameters take the ports of their number", close(c, (0.5, 0.3, 0.2), 0.02), c)
    rgb = g.add("rgb", color=Color(0, 1, 0))
    g.connect(rgb, osl, "input1")
    c = look()
    check("ports can be connected", close(c, (0.1, 0.6, 0.1), 0.02), c)
    g.set(osl, code="shader Uv(output color c = 0) { c = color(u, 0, 0.5); }")
    p = render(doc, samples=32, settings={ENV_POWER: 0.0})
    check("new code replaces the old one", abs(p.at(16, 32)[0] - p.at(48, 32)[0]) > 0.4 and abs(p.at(32, 32)[2] - 0.5) < 0.08, (p.at(16, 32), p.at(48, 32)))
    g.set(osl, code="shader Broken(output color c = 0) { c = nothing; }")
    c = look()
    check("wrong code does not stop the render", max(c) < 1.01, c)


def shapes():
    doc = document()
    camera(doc, (0, 0, -500), parallel_width=250)
    op = c4d.BaseObject(VECTRON)
    doc.InsertObject(op)
    op[TYPE] = SCRIPT
    op[SIZE] = c4d.Vector(300)
    op[CODE] = "shader Ball(float radius = 80, output _sdf d = _SDFDEF) { d.dist = length(P) - radius; }"
    near("a shape made of code", depth(doc), 420, 1.5)
    op[VALUE_1] = 60.0
    near("its parameter", depth(doc), 440, 1.5)
    op[CODE] = "shader Ball(float size = 90, output _sdf d = _SDFDEF) { d.dist = length(P) - size; }"
    near("new parameters begin with their default", depth(doc), 410, 1.5)

    picture = os.path.join(OUTPUT, "c4d_relief.png")
    b = c4d.bitmaps.BaseBitmap()
    b.Init(8, 8, 24)
    for y in range(8):
        for x in range(8):
            b.SetPixel(x, y, 255, 255, 255)
    b.Save(picture, c4d.FILTER_PNG)
    op[TYPE], op[RADIUS1] = SPHERE, 80.0
    relief = c4d.BaseObject(VECTRON)
    relief[TYPE], relief[HEIGHT], relief[OFFSET], relief[TILE], relief[TEXTURE] = DISPLACEMENT, 15.0, 0.0, 50.0, picture
    doc.InsertObject(relief)
    op.Remove()
    op.InsertUnder(relief)
    for projection in range(4):
        relief[PROJECTION] = projection
        near("relief of a white picture, projection %d" % projection, depth(doc), 405, 2.5)


def steps():
    for part in (nodes, shapes):
        print("-- " + part.__name__)
        try:
            part()
        except Exception as error:
            import traceback
            traceback.print_exc()
            check(part.__name__ + " finished", False, error)
        yield 0.01
    finish()
