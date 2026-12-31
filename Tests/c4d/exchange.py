"""Node materials and displacement written to .orbx and read back must render the same."""
import math

import c4d
import maxon

from octanelib import *
from testlib import *

picture_file = write_test_picture("c4d_exchange.png", [[(int(255 * x / 15), int(200 * y / 15), 90) for x in range(16)] for y in range(16)])

doc = document()

# Relief from a picture with every placement parameter, in sRGB as pictures are by default.
ground = material(doc)
g = Graph(doc, ground, "universal")
g.set(g.end, albedo=maxon.Color(0.6, 0.6, 0.6), roughness=0.5, displacementHeight=60.0, displacementMid=0.3, displacementDetail="d256")
g.connect(g.add("image", file=maxon.Url(picture_file), wrap="mirror", scaleX=2.0, scaleY=1.5, offsetX=0.1, rotation=0.05, invert=True), g.end, "displacement")
add(doc, c4d.Oplane, (0, -40, 0), m=ground, PRIM_PLANE_WIDTH=600.0, PRIM_PLANE_HEIGHT=600.0)

# Relief from a procedural node: it has to become a picture.
wall = material(doc)
g = Graph(doc, wall, "universal")
g.set(g.end, albedo=maxon.Color(0.3, 0.5, 0.7), displacementHeight=50.0, displacementDetail="d256")
ramp = g.add("gradient", start=maxon.Color(0, 0, 0), middle=maxon.Color(1, 1, 1), end=maxon.Color(0, 0, 0), interpolation="smooth")
g.connect(g.add("uv"), ramp, "input")
g.connect(ramp, g.end, "displacement")
add(doc, c4d.Oplane, (0, 100, 200), m=wall, PRIM_AXIS=c4d.PRIM_AXIS_ZN, PRIM_PLANE_WIDTH=400.0, PRIM_PLANE_HEIGHT=250.0)

# Layers: half metal under a coating that a falloff controls, coloured by a gradient of three colours.
layered = material(doc)
g = Graph(doc, layered, "universal")
g.set(g.end, metallic=0.5, roughness=0.4, coatingRoughness=0.05, coatingIndex=1.8, index=1.6)
colors = g.add("gradient", start=maxon.Color(0.8, 0.1, 0.1), middle=maxon.Color(0.1, 0.8, 0.2), position=0.3, end=maxon.Color(0.1, 0.2, 0.9))
g.connect(g.add("image", file=maxon.Url(picture_file), colorspace="linear"), colors, "input")
g.connect(colors, g.end, "albedo")
g.connect(g.add("falloff", minimum=0.1, maximum=1.0, skew=2.0, mode="vector90", directionY=0.6, directionZ=-0.8), g.end, "coating")
add(doc, c4d.Osphere, (-90, 60, -40), m=layered, PRIM_SPHERE_RAD=55.0, PRIM_SPHERE_SUB=48)

# Partial transmission does not fit into the classic glass either.
milky = material(doc)
g = Graph(doc, milky, "universal")
g.set(g.end, albedo=maxon.Color(0.9, 0.6, 0.3), transmission=0.6, roughness=0.1, index=1.4)
add(doc, c4d.Osphere, (70, 60, -40), m=milky, PRIM_SPHERE_RAD=55.0, PRIM_SPHERE_SUB=48)
panel = add(doc, c4d.Olight, (0, 140, -150), LIGHT_TYPE=c4d.LIGHT_TYPE_AREA, LIGHT_AREADETAILS_SIZEX=120.0, LIGHT_AREADETAILS_SIZEY=60.0, LIGHT_BRIGHTNESS=0.4)
camera(doc, (0, 160, -480), (0, -14, 0))
SETTINGS = {ENV_POWER: 1.0}

original = render(doc, 160, 100, 256, settings=SETTINGS)
original.save("c4d_exchange_original")
copy = export(doc, "c4d_exchange.orbx")
if copy:
    without_imager(copy)
    result = render_opened(copy, 160, 100, 256)
    result.save("c4d_exchange_copy")
    compare("node materials and displacement survive the exchange", result, original.mean, 160, 100, 0.04)
    points = sorted(o.GetPointCount() for o in copy.GetObjects() if o.CheckType(c4d.Opolygon))
    check("the relief stays a parameter of the material", points and points[-1] < 20000, points)
    hidden = [o.GetTag(1000002) for o in copy.GetObjects() if o.GetTag(1000002)]
    check("the area light stays hidden from the camera", len(hidden) == 1 and not hidden[0][1000], [(t[1000], t[1002]) for t in hidden])
    # Without its relief the picture has to differ, otherwise the comparison proves nothing.
    for m in (ground, wall):
        graph = m.GetNodeMaterialReference().GetGraph(SPACE)
        end = [n for n in graph.GetRoot().GetChildren() if n.GetId().ToString().startswith("n1")][0]
        with graph.BeginTransaction() as t:
            end.GetInputs().FindChild("displacementHeight").SetDefaultValue(0.0)
            t.Commit()
    flat = render(doc, 160, 100, 256, settings=SETTINGS)
    error = sum(abs(a - b) for y in range(0, 96, 8) for x in range(0, 160, 8) for a, b in zip(flat.mean(x, y, x + 8, y + 8), original.mean(x, y, x + 8, y + 8)))
    total = sum(a for y in range(0, 96, 8) for x in range(0, 160, 8) for a in original.mean(x, y, x + 8, y + 8))
    check("the relief changes the picture", error / total > 0.04, error / total)
finish()
