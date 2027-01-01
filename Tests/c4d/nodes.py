"""The Octa node space: reading graphs, conversion of standard materials."""
import os

import c4d
import maxon

from testlib import *

def ocio_document():
    doc = c4d.documents.BaseDocument()
    doc[c4d.DOCUMENT_COLOR_MANAGEMENT] = c4d.DOCUMENT_COLOR_MANAGEMENT_OCIO
    return doc


def card(doc, m):
    add(doc, c4d.Oplane, m=m, PRIM_AXIS=c4d.PRIM_AXIS_ZN, PRIM_PLANE_WIDTH=100.0, PRIM_PLANE_HEIGHT=100.0)
    camera(doc, (0, 0, -300), parallel_width=100)


def space():
    for name in ("universal", "diffuse", "glossy", "specular", "metallic", "mixmaterial", "image", "imagetiles", "outputtint",
                 "checks", "side", "wcoordinate", "ridgedfractal", "imageadjustment", "sinewave", "curvature",
                 "channelinvert", "channelmerge", "channelpick", "rayswitch", "cosinemix", "cinemanoise", "voronoi",
                 "instancehighlight", "noise", "gradient", "dirt", "mix"):
        doc = document()
        m = material(doc)
        g = Graph(doc, m, name)
        check("node " + name, g.end.IsValid())


def constants():
    doc = document()
    m = material(doc)
    g = Graph(doc, m, "diffuse")
    g.set(g.end, albedo=maxon.Color(0, 0, 0), emission=maxon.Color(1, 0, 0.5), emissionPower=0.5)
    card(doc, m)
    p = render(doc)
    c = p.mean(24, 24, 40, 40)
    check("emission of a diffuse material", abs(c[0] - 0.5) < 0.01 and c[1] < 0.01 and abs(c[2] - 0.25) < 0.01, c)


def pattern_graph():
    doc = document()
    m = material(doc)
    g = Graph(doc, m, "diffuse")
    g.set(g.end, albedo=maxon.Color(0, 0, 0))
    merge = g.add("channelmerge", red=maxon.Color(0.1, 0.1, 0.1), green=maxon.Color(0.2, 0.2, 0.2))
    invert = g.add("channelinvert", green=True)
    pick = g.add("channelpick", channel=1)
    mix = g.add("cosinemix", amount=maxon.Color(0.5, 0.5, 0.5))
    switch = g.add("rayswitch")
    adjust = g.add("imageadjustment", brightness=2.0)
    tint = g.add("outputtint", level=0.8, midtones=maxon.Color(0, 1, 0))
    g.connect(merge, invert, "input")
    g.connect(invert, pick, "input")
    g.connect(pick, mix, "second")
    g.connect(mix, switch, "camera")
    g.connect(switch, adjust, "input")
    g.connect(adjust, tint, "input")
    g.connect(tint, g.end, "emission")
    card(doc, m)
    c = render(doc).mean(16, 16, 48, 48)
    check("channel mix reaches the green midtone on camera rays", c[0] < 0.03 and c[1] > 0.97 and c[2] < 0.03, c)


def textures():
    path = write_test_picture("c4d_nodes.png", [[(255, 0, 0), (0, 255, 0)], [(0, 0, 255), (255, 255, 0)]])
    doc = document()
    m = material(doc)
    g = Graph(doc, m, "diffuse")
    g.set(g.end, albedo=maxon.Color(0, 0, 0))
    image = g.add("image", file=maxon.Url(path), wrap="clamp")
    g.connect(image, g.end, "emission")
    card(doc, m)
    p = render(doc)
    corners = [p.at(4, 4), p.at(60, 4), p.at(4, 60), p.at(60, 60)]
    check("image texture", corners[0][0] > 0.9 and corners[1][1] > 0.9 and corners[2][2] > 0.9 and corners[3][0] > 0.9 and corners[3][1] > 0.9
          and corners[0][1] < 0.1, [[round(v, 2) for v in c] for c in corners])

    path = write_test_picture("c4d_tiles.1001.png", [[(255, 0, 0)] * 2] * 2)
    for name in ("imagetiles", "image"):
        doc = document()
        m = material(doc)
        g = Graph(doc, m, "diffuse")
        g.set(g.end, albedo=maxon.Color(0, 0, 0))
        if name == "image":
            tiles = g.add(name, file=maxon.Url(path.replace("1001.png", "<UDIM>.png")))
        else:
            tiles = g.add(name, file=maxon.Url(path), pattern="c4d_tiles.%i.png", columns=2, rows=1, scaleX=2.0, offsetX=0.5, empty=maxon.Color(0, 1, 0))
        g.connect(tiles, g.end, "emission")
        card(doc, m)
        p = render(doc)
        left, right = p.at(12, 32), p.at(52, 32)
        check(name + " UDIM", left[0] > 0.9 and right[1 if name == "imagetiles" else 0] > 0.9, (left, right))

    # invert(mix(checks, red, 0.25)) * 0.5, through three levels of nodes
    doc = document()
    m = material(doc)
    g = Graph(doc, m, "diffuse")
    g.set(g.end, albedo=maxon.Color(0, 0, 0))
    checks = g.add("checks", scaleX=2.0, scaleY=2.0)
    mix = g.add("mix", amount=0.25, input2=maxon.Color(1, 0, 0))
    invert = g.add("invert")
    multiply = g.add("multiply", input2=maxon.Color(1, 1, 1))
    half = g.add("float", value=0.5)
    g.connect(checks, mix, "input1")
    g.connect(mix, invert, "input")
    g.connect(invert, multiply, "input1")
    g.connect(half, multiply, "input2")
    g.connect(multiply, g.end, "emission")
    card(doc, m)
    p = render(doc)
    a, b = p.mean(12, 12, 20, 20), p.mean(44, 12, 52, 20)
    dark, light = (a, b) if a[1] < b[1] else (b, a)
    check("nested nodes", all(abs(x - y) < 0.02 for x, y in zip(dark, (0.0, 0.125, 0.125))) and all(abs(x - y) < 0.02 for x, y in zip(light, (0.375, 0.5, 0.5))),
          (dark, light))

    doc = document()
    m = material(doc)
    g = Graph(doc, m, "diffuse")
    g.set(g.end, albedo=maxon.Color(0, 0, 0))
    uv = g.add("uv")
    ramp = g.add("gradient", start=maxon.Color(0, 0, 0), middle=maxon.Color(0, 1, 0), end=maxon.Color(1, 1, 1), position=0.5)
    g.connect(uv, ramp, "input")
    g.connect(ramp, g.end, "emission")
    card(doc, m)
    p = render(doc)
    check("gradient", p.at(32, 32)[1] > 0.9 and p.at(32, 32)[0] < 0.1 and p.at(2, 32)[1] < 0.15, (p.at(2, 32), p.at(32, 32), p.at(61, 32)))


def mix():
    # Red and green lamps, one quarter to three quarters; then a texture as the amount.
    doc = document()
    m = material(doc)
    g = Graph(doc, m, "mixmaterial")
    red = g.add("diffuse", albedo=maxon.Color(0, 0, 0), emission=maxon.Color(1, 0, 0))
    green = g.add("universal", albedo=maxon.Color(0, 0, 0), specular=maxon.Color(0, 0, 0), emission=maxon.Color(0, 1, 0))
    g.connect(red, g.end, "material1")
    g.connect(green, g.end, "material2")
    g.set(g.end, amount=0.25)
    card(doc, m)
    c = render(doc, samples=256).mean(16, 16, 48, 48)
    check("mix material", abs(c[0] - 0.25) < 0.01 and abs(c[1] - 0.75) < 0.01, c)
    checks = g.add("checks", scaleX=2.0, scaleY=2.0)
    g.connect(checks, g.end, "amount")
    p = render(doc)
    a, b = p.mean(12, 12, 20, 20), p.mean(44, 12, 52, 20)
    check("texture as mix amount", abs(a[0] - b[0]) > 0.95 and abs(a[1] - b[1]) > 0.95 and a[0] + a[1] > 0.95, (a, b))


def seen_from_above(doc, m, height=1000):
    """Depth layer of a 100 x 100 plane, minus the distance of the camera."""
    add(doc, c4d.Oplane, m=m, PRIM_PLANE_WIDTH=100.0, PRIM_PLANE_HEIGHT=100.0)
    camera(doc, (0, height, 0), (0, -90, 0), parallel_width=100)
    depth = render(doc, samples=4, settings={ENV_POWER: 1.0, AOV_GEOMETRY: True}, multipass=True).layer("Octa Depth")
    return lambda x, y: height - depth.at(x, y)[0]


def displacement():
    white = write_test_picture("c4d_white.png", [[(255, 255, 255)] * 2] * 2)
    steps = write_test_picture("c4d_steps.png", [[(0, 0, 0)] * 8 + [(255, 255, 255)] * 8] * 16)
    doc = document()
    m = material(doc, c4d.Vector(0.5), MATERIAL_USE_DISPLACEMENT=True, MATERIAL_DISPLACEMENT_HEIGHT=20.0, MATERIAL_DISPLACEMENT_STRENGTH=0.5,
                 MATERIAL_DISPLACEMENT_TYPE=c4d.MATERIAL_DISPLACEMENT_TYPE_INTENSITY)
    picture(m, c4d.MATERIAL_DISPLACEMENT_SHADER, white)
    near("standard displacement lifts by its height", seen_from_above(doc, m)(32, 32), 10.0, 0.01)

    doc = document()
    m = material(doc, c4d.Vector(0.5), MATERIAL_USE_DISPLACEMENT=True, MATERIAL_DISPLACEMENT_HEIGHT=5.0, MATERIAL_DISPLACEMENT_STRENGTH=1.0,
                 MATERIAL_DISPLACEMENT_TYPE=c4d.MATERIAL_DISPLACEMENT_TYPE_CENTEREDINTENSITY, MATERIAL_DISPLACEMENT_SUBPOLY=True)
    picture(m, c4d.MATERIAL_DISPLACEMENT_SHADER, steps)
    at = seen_from_above(doc, m)
    check("centred displacement moves both ways", abs(at(12, 32) + 5) < 0.05 and abs(at(52, 32) - 5) < 0.05, (at(12, 32), at(52, 32)))
    similar(doc, "displacement", m, {ENV_POWER: 1.0}, 0.02)

    doc = document()
    m = material(doc)
    g = Graph(doc, m, "universal")
    g.set(g.end, displacementHeight=20.0, displacementMid=0.5, displacementDetail="d512")
    image = g.add("image", file=maxon.Url(steps), wrap="clamp")
    g.connect(image, g.end, "displacement")
    at = seen_from_above(doc, m)
    check("displacement of an image node", abs(at(12, 32) + 10) < 0.05 and abs(at(52, 32) - 10) < 0.05, (at(12, 32), at(52, 32)))

    # Any other node is drawn into a height map first: a ramp along u.
    doc = document()
    m = material(doc)
    g = Graph(doc, m, "universal")
    g.set(g.end, displacementHeight=30.0)
    ramp = g.add("gradient", start=maxon.Color(0, 0, 0), middle=maxon.Color(0.5, 0.5, 0.5), end=maxon.Color(1, 1, 1))
    g.connect(g.add("uv"), ramp, "input")
    g.connect(ramp, g.end, "displacement")
    at = seen_from_above(doc, m)
    heights = [at(x, 32) for x in (8, 24, 40, 56)]
    check("displacement of a procedural node", all(abs(h - 30.0 * (x + 0.5) / 64) < 0.4 for h, x in zip(heights, (8, 24, 40, 56))), heights)


def similar(doc, name, m, settings=None, tolerance=0.01):
    before = render(doc, samples=256, settings=settings)
    c4d.documents.InsertBaseDocument(doc)
    c4d.documents.SetActiveDocument(doc)
    c4d.CallCommand(1000007)
    check(name + ": converted", m.GetNodeMaterialReference().HasSpace(SPACE))
    after = render(doc, samples=256, settings=settings)
    worst = max(abs(a - b) for y in range(2, 62, 6) for x in range(2, 62, 6) for a, b in zip(before.mean(x - 1, y - 1, x + 2, y + 2), after.mean(x - 1, y - 1, x + 2, y + 2)))
    check(name + ": renders the same", worst < tolerance, worst)
    after.save("c4d_convert_" + name.replace(" ", "_"))


def conversion():
    path = write_test_picture("c4d_nodes.png", [[(255, 0, 0), (0, 255, 0)], [(0, 0, 255), (255, 255, 0)]])
    sky = {ENV_POWER: 1.0}
    doc = document()
    m = material(doc, c4d.Vector(0.7, 0.3, 0.1))
    card(doc, m)
    similar(doc, "colour", m, sky, 0.02)

    doc = document()
    m = material(doc, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    picture(m, c4d.MATERIAL_LUMINANCE_SHADER, path)
    card(doc, m)
    similar(doc, "picture", m)

    doc = document()
    m = material(doc, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True, MATERIAL_LUMINANCE_BRIGHTNESS=0.8)
    shader = c4d.BaseShader(c4d.Xcheckerboard)
    m.InsertShader(shader)
    m[c4d.MATERIAL_LUMINANCE_SHADER] = shader
    card(doc, m)
    similar(doc, "baked shader", m, None, 0.02)

    doc = document()
    m = material(doc, c4d.Vector(0.2), MATERIAL_USE_ALPHA=True)
    picture(m, c4d.MATERIAL_ALPHA_SHADER, path)
    card(doc, m)
    similar(doc, "alpha", m, sky, 0.05)


for test in (space, constants, textures, pattern_graph, mix, conversion, displacement):
    print("[%s]" % test.__name__)
    try:
        test()
    except Exception as error:
        import traceback
        traceback.print_exc()
        check(test.__name__ + " finished", False, error)
finish()
