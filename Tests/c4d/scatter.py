"""Exercise a serialized Scatter generator on a synthetic card."""
import glob
import os

import c4d
from testlib import *
from octane_data import SCENES


def objects(op):
    while op:
        yield op
        yield from objects(op.GetDown())
        op = op.GetNext()


def steps():
    for path in glob.glob(os.path.join(SCENES, "direct", "*.c4d")):
        owner = c4d.documents.LoadDocument(path, c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
        source = next((o for o in objects(owner.GetFirstObject()) if o.GetType() == 1035961), None)
        if source:
            break
    else:
        raise RuntimeError("Missing Scatter fixture")
    doc = document()
    camera(doc, (0, 0, -300), parallel_width=100)
    surface = add(doc, c4d.Oplane, m=material(doc, c4d.Vector(0.0)), PRIM_AXIS=c4d.PRIM_AXIS_ZN,
                  PRIM_PLANE_WIDTH=80.0, PRIM_PLANE_HEIGHT=80.0)
    scatter = source.GetClone()
    while scatter.GetDown():
        scatter.GetDown().Remove()
    doc.InsertObject(scatter)
    scatter[c4d.ID_BASEOBJECT_VISIBILITY_RENDER] = c4d.MODE_ON
    d = scatter.GetDataInstance()
    d.SetLink(10000, surface)
    d.RemoveData(10007)
    d[10043] = c4d.Vector(0.0)
    light = material(doc, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    ball = add(doc, c4d.Osphere, m=light, PRIM_SPHERE_RAD=3.0)
    ball.Remove()
    ball.InsertUnder(scatter)

    def pixels(count, seed, separation):
        d[10004], d[10019], d[10041] = count, float(seed), float(separation)
        scatter.SetDirty(c4d.DIRTYFLAGS_DATA)
        pic = render(doc, 64, 64, 4)
        return {(x, y) for x in range(64) for y in range(64) if pic.at(x, y)[0] > 0.5}

    check("zero copies hides prototype", not pixels(0, 1, 0))
    dots = pixels(30, 1, 0)
    check("instances cover the card", len(dots) > 160, len(dots))
    check("seed is deterministic", dots == pixels(30, 1, 0))
    check("new seed changes distribution", dots != pixels(30, 2, 0))
    check("keep-away exceeds diagonal", 3 < len(pixels(30, 1, 120)) < 22)
    yield 0.01
    finish()
