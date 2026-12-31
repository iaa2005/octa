"""Kernels, special materials and Vectron in final renders."""
import math
import os

import c4d
import maxon

from testlib import *

VECTRON = 1000010
KERNEL, DIFFUSE_DEPTH, SPECULAR_DEPTH, GI_MODE, AO_DISTANCE, INFO, INFO_SCALE = 1020, 1021, 1022, 1024, 1025, 1026, 1027
FILTER, ALPHA, ADAPTIVE, NOISE, PHOTON_COUNT = 1029, 1031, 1034, 1035, 1041
PT, DL, CHANNELS, PHOTON, PMC = range(5)
TYPE, BOUNDS, RADIUS, SIZE, RADIUS1, RADIUS2, HEIGHT = 1000, 1001, 1002, 1003, 1004, 1005, 1006
COPIES, COUNT = 1012, 1013
UNION, INTERSECT, SUBTRACT, INK, INSET, OFFSET, CLIP, DOMAIN, DISPLACEMENT = range(1, 10)
BOX, CAPSULE, CYLINDER, PRISM, SPHERE, TORUS, TUBE = range(20, 27)
Color = maxon.Color


def node_material(doc, kind, **values):
    m = material(doc)
    g = Graph(doc, m, kind)
    g.set(g.end, **values)
    return m, g


def card(doc, m, z=0, size=100.0):
    return add(doc, c4d.Oplane, (0, 0, z), m=m, PRIM_AXIS=c4d.PRIM_AXIS_ZN, PRIM_PLANE_WIDTH=size, PRIM_PLANE_HEIGHT=size)


def ball(doc, m, radius=100.0, position=(0, 0, 0)):
    return add(doc, c4d.Osphere, position, m=m, PRIM_SPHERE_RAD=radius, PRIM_SPHERE_SUB=96)


def close(a, b, tolerance):
    return all(abs(x - y) <= tolerance for x, y in zip(a, b))


def kernels():
    doc = document()
    grey, _ = node_material(doc, "diffuse", albedo=Color(0.7, 0.7, 0.7))
    add(doc, c4d.Oplane, (0, -50, 0), m=grey, PRIM_PLANE_WIDTH=600.0, PRIM_PLANE_HEIGHT=600.0)
    add(doc, c4d.Oplane, (0, 100, 150), m=grey, PRIM_AXIS=c4d.PRIM_AXIS_ZN, PRIM_PLANE_WIDTH=600.0, PRIM_PLANE_HEIGHT=300.0)
    glass, _ = node_material(doc, "specular", index=1.5)
    ball(doc, glass, 40.0)
    camera(doc, (0, 30, -400))
    means = {}
    for name, kernel, more in (("path tracing", PT, {}), ("direct lighting", DL, {GI_MODE: 0}), ("ambient occlusion", DL, {GI_MODE: 1, AO_DISTANCE: 60.0}),
                               ("diffuse light", DL, {GI_MODE: 2, DIFFUSE_DEPTH: 16}), ("photon tracing", PHOTON, {}), ("PMC", PMC, {})):
        p = render(doc, samples=128, settings={ENV_POWER: 1.0, KERNEL: kernel, **more})
        means[name] = p.mean(0, 0, 64, 64)[1]
        p.save("c4d_kernel_" + name.replace(" ", "_"))
    print("        " + str({k: round(v, 4) for k, v in means.items()}))
    check("direct light alone is darker", means["direct lighting"] < 0.95 * means["path tracing"])
    check("ambient occlusion fills it up", means["direct lighting"] < means["ambient occlusion"] < 1.15 * means["path tracing"])
    for name in ("photon tracing", "PMC"):
        near(name + " agrees with path tracing", means[name] / means["path tracing"], 1.0, 0.03)
    near("diffuse light comes close", means["diffuse light"] / means["path tracing"], 1.0, 0.05)
    p = render(doc, samples=16, settings={KERNEL: CHANNELS, INFO: 3, INFO_SCALE: 1000.0})
    near("Z-depth is data without a curve", p.at(8, 8)[0], 0.55, 0.01)
    p = render(doc, samples=16, settings={KERNEL: CHANNELS, INFO: 1})
    check("shading normals", close(p.at(8, 8), (0.5, 0.5, 0.0), 0.02) or close(p.at(8, 8), (0.5, 0.5, 1.0), 0.02), p.at(8, 8))
    p = render(doc, samples=256, settings={ENV_POWER: 1.0, ADAPTIVE: True, NOISE: 0.05})
    near("adaptive sampling keeps the picture", p.mean(0, 0, 64, 64)[1] / means["path tracing"], 1.0, 0.02)


def layers():
    doc = document()
    m, g = node_material(doc, "layered")
    base = g.add("diffuse", albedo=Color(0, 0, 0), emission=Color(1, 0, 0))
    top = g.add("layerdiffuse", albedo=Color(0, 0, 0), opacity=0.25)
    g.connect(base, g.end, "base")
    g.connect(top, g.end, "layer1")
    card(doc, m)
    camera(doc, (0, 0, -300), parallel_width=100)
    near("a layer hides by its opacity", render(doc, samples=256).mean(16, 16, 48, 48)[0], 0.75, 0.02)
    gloss = g.add("layerspecular", roughness=0.1, index=1.5)
    g.connect(gloss, g.end, "layer2")
    near("a specular layer lets the rest pass", render(doc, samples=256).mean(16, 16, 48, 48)[0], 0.75 * 0.96, 0.02)

    doc = document()
    m, g = node_material(doc, "composite")
    for i, (color, opacity) in enumerate(((Color(1, 0, 0), 1.0), (Color(0, 1, 0), 0.5), (Color(0, 0, 1), 0.25))):
        part = g.add("diffuse", albedo=Color(0, 0, 0), emission=color, opacity=opacity)
        g.connect(part, g.end, "material%d" % (i + 1))
    card(doc, m)
    camera(doc, (0, 0, -300), parallel_width=100)
    c = render(doc, samples=512).mean(16, 16, 48, 48)
    check("composite stacks by opacity", close(c, (0.375, 0.375, 0.25), 0.02), c)


def special():
    # Toon, lit from the camera, then by a toon light.
    doc = document()
    m, g = node_material(doc, "toon", albedo=Color(0.8, 0.4, 0.2), lighting="camera", outlineColor=Color(0, 0, 1), outlineThickness=0.3)
    ball(doc, m)
    camera(doc, (0, 0, -1000), parallel_width=210)
    p = render(doc, samples=256)
    check("toon colour in the middle", close(p.at(32, 32), (0.8, 0.4, 0.2), 0.03), p.at(32, 32))
    check("toon outline", p.at(32, 2)[2] > 0.5 and p.at(32, 2)[0] < 0.2, p.at(32, 2))
    ramp = g.add("gradient", start=Color(0, 0, 0), middle=Color(0.5, 0.5, 0.5), end=Color(0.5, 0.5, 0.5), position=0.1, interpolation="constant")
    g.connect(ramp, g.end, "diffuseRamp")
    check("a gradient is the ramp", close(render(doc, samples=256).at(32, 32), (0.4, 0.2, 0.1), 0.03))
    g.set(g.end, lighting="lights")
    check("without toon lights it is black", max(render(doc, samples=16).at(32, 32)) < 0.01)
    light = add(doc, c4d.Olight, (0, 0, -500), LIGHT_TYPE=c4d.LIGHT_TYPE_OMNI)
    light.MakeTag(OBJECT_TAG)[1004] = True
    check("a toon light brings it back", close(render(doc, samples=256).at(32, 32), (0.4, 0.2, 0.1), 0.03))

    # Hair: a clear fibre in white light is white.
    doc = document()
    m, g = node_material(doc, "hair", mode="melanin", melanin=0.0, pheomelanin=0.0)
    spline = add(doc, c4d.Osplinecircle, m=m, PRIM_CIRCLE_RADIUS=60.0)
    tag = spline.MakeTag(OBJECT_TAG)
    tag[1100], tag[1101], tag[1102] = True, 12.0, 12.0
    camera(doc, (0, 0, -1000), parallel_width=160)
    white = render(doc, samples=256, settings={ENV_POWER: 1.0}).at(56, 32)
    g.set(g.end, melanin=2.0)
    brown = render(doc, samples=256, settings={ENV_POWER: 1.0}).at(56, 32)
    check("clear hair", white[1] > 0.9, white)
    check("melanin makes it brown", brown[0] > brown[2] and brown[1] < 0.8 * white[1], brown)

    # A lamp in a box that is cut open.
    doc = document()
    lamp, _ = node_material(doc, "diffuse", albedo=Color(0, 0, 0), emission=Color(1, 0, 0))
    cover, g = node_material(doc, "clipping")
    inside = g.add("diffuse", albedo=Color(0, 0, 0), emission=Color(0, 0, 1))
    g.connect(inside, g.end, "intersection")
    ball(doc, lamp)
    add(doc, c4d.Ocube, (0, 0, -100), m=cover, PRIM_CUBE_LEN=c4d.Vector(60))
    camera(doc, (0, 0, -1000), parallel_width=210)
    p = render(doc, samples=256)
    check("clipping shows its cover", p.at(32, 32)[2] > 0.8 and p.at(32, 32)[0] < 0.1, p.at(32, 32))
    check("clipping leaves the rest", p.at(12, 32)[0] > 0.8, p.at(12, 32))

    # Null, portal and shadow catcher are not in the picture.
    for kind in ("null", "portal", "shadowcatcher"):
        doc = document()
        m, _ = node_material(doc, kind)
        lamp, _ = node_material(doc, "diffuse", albedo=Color(0, 0, 0), emission=Color(0, 1, 0))
        card(doc, m, z=-50)
        card(doc, lamp)
        camera(doc, (0, 0, -300), parallel_width=100)
        c = render(doc, samples=128).mean(16, 16, 48, 48)
        check("%s material is invisible" % kind, abs(c[1] - 1.0) < 0.05 and c[0] < 0.05, c)

    # Standard Surface: weights scale colours.
    doc = document()
    m, _ = node_material(doc, "standardsurface", baseWeight=0.5, albedo=Color(1, 0.5, 0), specularWeight=0.0)
    ball(doc, m)
    camera(doc, (0, 0, -1000), parallel_width=210)
    c = render(doc, samples=256, settings={ENV_POWER: 1.0}).at(32, 32)
    check("standard surface weights", close(c, (0.5, 0.25, 0.0), 0.05), c)


def vectron(doc, kind, position=(0, 0, 0), parent=None, m=None, **values):
    op = c4d.BaseObject(VECTRON)
    op[TYPE] = kind
    op.SetRelPos(c4d.Vector(*position))
    for name, value in values.items():
        op[globals()[name]] = value
    if m:
        assign(op, m)
    if parent:
        op.InsertUnderLast(parent)
    else:
        doc.InsertObject(op)
    return op


def solids():
    def depth(doc, x=32, y=32):
        return render(doc, samples=4, settings={KERNEL: CHANNELS, INFO: 3, INFO_SCALE: 1000.0, FILTER: 0.1}).at(x, y)[0] * 1000.0

    def scene():
        doc = document()
        camera(doc, (0, 0, -500), parallel_width=640)      # ten units per pixel
        return doc

    for name, kind, values, expected in (("sphere", SPHERE, dict(RADIUS1=100.0), 400), ("box", BOX, dict(SIZE=c4d.Vector(200, 100, 300)), 350),
                                         ("capsule", CAPSULE, dict(RADIUS1=50.0, HEIGHT=300.0), 450), ("cylinder", CYLINDER, dict(RADIUS1=80.0, HEIGHT=200.0), 420),
                                         ("torus", TORUS, dict(RADIUS1=100.0, RADIUS2=30.0), 370), ("tube", TUBE, dict(RADIUS1=100.0, RADIUS2=60.0, HEIGHT=200.0), 400)):
        doc = scene()
        vectron(doc, kind, **values)
        near("vectron " + name, depth(doc), expected, 1.5)
    doc = scene()
    red, _ = node_material(doc, "diffuse", albedo=Color(0, 0, 0), emission=Color(1, 0, 0))
    green, _ = node_material(doc, "diffuse", albedo=Color(0, 0, 0), emission=Color(0, 1, 0))
    op = vectron(doc, SUBTRACT)
    vectron(doc, SPHERE, parent=op, m=red, RADIUS1=100.0)
    second = vectron(doc, SPHERE, (0, 0, -100), parent=op, m=green, RADIUS1=60.0)
    near("vectron subtract", depth(doc), 460, 1.5)
    c = render(doc, samples=256).at(32, 32)
    check("the cut has the material of the second solid", c[1] > 0.8 and c[0] < 0.1, c)
    op[TYPE] = UNION
    near("vectron union", depth(doc), 340, 1.5)
    op[TYPE] = INTERSECT
    near("vectron intersect", depth(doc), 400, 1.5)
    op[TYPE] = INK
    c = render(doc, samples=256).at(32, 32)
    check("vectron ink", c[1] > 0.8 and abs(depth(doc) - 400) < 1.5, c)
    second.Remove()
    op[TYPE], op[RADIUS] = OFFSET, 20.0
    near("vectron offset", depth(doc), 380, 1.5)
    op[TYPE] = INSET
    near("vectron inset", depth(doc), 420, 1.5)
    op[TYPE], op[COPIES], op[COUNT] = DOMAIN, c4d.Vector(210, 0, 0), 1
    near("vectron copies", depth(doc, 53, 32), 400, 2.5)
    op.SetRelRot(c4d.Vector(0, math.radians(90), 0))
    op[TYPE] = CLIP
    clipped = depth(doc)
    check("vectron clip", abs(clipped - 500) < 2 or abs(clipped - 400) < 2, clipped)


def steps():
    wanted = os.environ.get("SPEKTRA_PARTS", "kernels,layers,special,solids").split(",")
    for test in (kernels, layers, special, solids):
        if test.__name__ not in wanted:
            continue
        print("-- " + test.__name__)
        try:
            test()
        except Exception as error:
            import traceback
            traceback.print_exc()
            check(test.__name__ + " finished", False, error)
        yield 0.01
    finish()
