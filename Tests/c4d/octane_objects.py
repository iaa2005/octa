"""The object tag of Octane: visibility, splines as hair and particles. Made by writing its number into a saved document."""
import glob
import os

import c4d

from testlib import *
from octane_data import SCENES
from octane_editing import nodes
from octane_volumes import patched

CAMERA, OBJECT = 1029524, 1029603
MATRIX = 1018545


def model():
    for path in sorted(glob.glob(os.path.join(SCENES, "direct", "*.c4d"))):
        doc = c4d.documents.LoadDocument(path, c4d.SCENEFILTER_OBJECTS)
        for n in nodes(doc):
            if isinstance(n, c4d.BaseTag) and n.GetType() == CAMERA:
                return n.GetClone()


def tagged(doc, op, values):
    """doc with an Octane object tag at op."""
    tag = model()
    op.InsertTag(tag)
    data = tag.GetDataInstance()
    for key in range(1280, 1530):
        data.RemoveData(key)
    for key, value in values.items():
        data[key] = value
    return patched(doc, [(CAMERA, OBJECT)], "objects.c4d")


def view(doc, power=1.0, **more):
    camera(doc, (0, 0, -300), parallel_width=200)
    return render(doc, samples=64, settings={ENV_MODE: 0, ENV_COLOR: c4d.Vector(1), ENV_POWER: power, DENOISER: 0, **more})


def black(doc):
    return material(doc, c4d.Vector(0))


def visibility():
    levels = {}
    for name, values in (("shown", {}), ("hidden", {1283: False}), ("gone", {1282: 0.0})):
        doc = document()
        levels[name] = view(tagged(doc, add(doc, c4d.Ocube, m=black(doc), PRIM_CUBE_LEN=c4d.Vector(80)), values)).mean(28, 28, 36, 36)[1]
    check("the camera can be kept from seeing an object", levels["shown"] < 0.1 and levels["hidden"] > 0.9 and levels["gone"] > 0.9, levels)


def hair():
    widths = {}
    for thickness in (10.0, 40.0):
        doc = document()
        line = c4d.SplineObject(2, c4d.SPLINETYPE_LINEAR)
        line.SetPoint(0, c4d.Vector(0, -200, 0))
        line.SetPoint(1, c4d.Vector(0, 200, 0))
        line.Message(c4d.MSG_UPDATE)
        doc.InsertObject(line)
        assign(line, black(doc))
        image = view(tagged(doc, line, {1303: True, 1305: thickness, 1306: thickness}))
        widths[thickness] = sum(1 for x in range(64) if image.at(x, 32)[1] < 0.5) * 200 / 64
    near("splines become hair of this thickness", widths[10.0], 10.0, 3.2)
    near("or of another", widths[40.0], 40.0, 3.2)


def particles():
    doc = document()
    grid = c4d.BaseObject(MATRIX)
    grid[c4d.ID_MG_MOTIONGENERATOR_MODE] = 1        # linear
    grid[c4d.MG_LINEAR_COUNT] = 3
    grid[c4d.MG_LINEAR_OBJECT_POSITION] = c4d.Vector(50, 0, 0)
    grid.SetRelPos(c4d.Vector(-50, 0, 0))
    doc.InsertObject(grid)
    assign(grid, black(doc))
    doc = tagged(doc, grid, {1295: 1, 1301: 20.0})
    doc.ExecutePasses(None, True, True, True, c4d.BUILDFLAGS_NONE)
    image = view(doc)
    spots = [image.at(x, 32)[1] < 0.5 for x in range(64)]
    count = sum(1 for a, b in zip(spots, spots[1:]) if b and not a) + spots[0]
    check("points of a matrix object show as balls", count == 3, (count, sum(spots)))


def steps():
    for test in (visibility, hair, particles):
        print("-- " + test.__name__)
        try:
            test()
        except Exception as error:
            import traceback
            traceback.print_exc()
            check(test.__name__ + " finished", False, error)
        yield 0.01
    finish()
