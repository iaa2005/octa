"""The object tag of Octane: visibility, splines as hair and particles. Made by writing its number into a saved document."""
import glob
import os

import c4d

from testlib import *
from octane_data import SCENES
from octane_editing import nodes
from octane_layers import octane as octane_material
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


def light_mask():
    """White cubes in the light of the sky, which the tag can take away from them."""
    levels = {}
    for name, values in (("open", {}), ("masked", {1326: 1327, 1330: False}), ("switched off", {1326: 1328, 1330: False})):
        doc = document()
        levels[name] = view(tagged(doc, add(doc, c4d.Ocube, m=material(doc, c4d.Vector(0.8)), PRIM_CUBE_LEN=c4d.Vector(80)), values)).mean(28, 28, 36, 36)[1]
    check("the light mask keeps lights from an object", levels["open"] > 0.5 and levels["masked"] < 0.05 and levels["switched off"] > 0.5, levels)


def relief():
    """A black ball of radius 40 whose points move: how wide it is then."""
    def width(rows, values):
        doc = document()
        m = octane_material(doc, 2510, {2515: c4d.Vector(0)})
        shader = c4d.BaseShader(c4d.Xcolor)
        m.InsertShader(shader)
        bitmap = c4d.BaseShader(c4d.Xbitmap)
        bitmap[c4d.BITMAPSHADER_FILENAME] = write_test_picture("heights.png", rows)
        shader.InsertShader(bitmap)
        data = shader.GetDataInstance()
        data.SetLink(2050, bitmap)
        for key, value in {2051: 8, 2052: 40.0, 2053: 0.0, 2054: 0.0, 2055: 0, 2056: 0, 2057: 1.0, **values}.items():
            data[key] = value
        m.GetDataInstance().SetLink(2580, shader)
        m.GetDataInstance()[2580] = shader
        add(doc, c4d.Osphere, m=m, PRIM_SPHERE_RAD=40.0, PRIM_SPHERE_SUB=32, PRIM_SPHERE_PERFECT=False)
        image = view(patched(doc, [(c4d.Xcolor, 1031901)], "relief.c4d"))
        return sum(1 for x in range(64) if image.at(x, 32)[1] < 0.5) * 200 / 64

    flat = [[(0, 0, 0)] * 8] * 8
    near("black heights leave the surface in place", width(flat, {}), 80.0, 4.0)
    near("the shift moves it", width(flat, {2053: 25.0}), 130.0, 4.0)
    lines = [[(255, 255, 255) if x // 16 % 2 else (0, 0, 0) for x in range(256)]] * 256
    rough, smooth = width(lines, {}), width(lines, {2056: 2, 2057: 20.0})
    check("fine heights stand out", rough > 140, rough)
    near("the filter levels them", smooth, 120.0, 14.0)
    near("newer files number it differently", width(lines, {2055: 1, 2057: 2, 2058: 20.0}), smooth, 4.0)


def steps():
    for test in (visibility, hair, particles, light_mask, relief):
        print("-- " + test.__name__)
        try:
            test()
        except Exception as error:
            import traceback
            traceback.print_exc()
            check(test.__name__ + " finished", False, error)
        yield 0.01
    finish()
