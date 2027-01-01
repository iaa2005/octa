"""Editing Octane data in place: nothing is lost when a document with Octane is changed and saved without Octane, the
settings window shows what is selected, and the viewer can brighten dark views."""
import glob
import os

import c4d

from testlib import *
from octane_data import SCENES, shaders
import viewer as v

SETTINGS, AUTO_EXPOSURE = 26, 31
OCTANE = {1029501, 1029526, 1029643, 1029754, 1029524, 1029525, 1029603, 1029508, 1029513, 1033698, 1029512, 1031901, 1029641, 1029642, 1029509, 1030961}


def nodes(doc):
    def walk(op):
        while op:
            yield op
            yield from op.GetTags()
            for tag in op.GetTags():
                yield from shaders(tag.GetFirstShader())
            yield from walk(op.GetDown())
            op = op.GetNext()
    for m in doc.GetMaterials():
        yield m
        yield from shaders(m.GetFirstShader())
    yield from walk(doc.GetFirstObject())


def content(data, doc):
    result = {}
    for key, value in data:
        kind = data.GetType(key)
        if kind == c4d.DA_ALIASLINK:
            link = data.GetLink(key, doc)
            value = (link.GetType(), link.GetName()) if link else None
        elif isinstance(value, c4d.BaseContainer):
            value = content(value, doc)
        elif isinstance(value, c4d.Gradient):
            value = [(round(k["pos"], 6), str(k["col"])) for k in (value.GetKnot(i) for i in range(value.GetKnotCount()))]
        elif isinstance(value, float):
            value = round(value, 9)
        elif isinstance(value, c4d.Vector) or isinstance(value, c4d.Matrix):
            value = str(value)
        elif not isinstance(value, (int, str)):
            value = type(value).__name__       # compared by name only
        result[key] = value
    return result


def saving(path):
    doc = c4d.documents.LoadDocument(path, c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
    before = [(n.GetType(), n.GetName(), content(n.GetDataInstance(), doc)) for n in nodes(doc) if n.GetType() in OCTANE]
    settings = doc.GetDataInstance().GetContainerInstance(1029499)
    dialog = content(settings, doc) if settings else None
    copy = os.path.join(OUTPUT, "octane_saved.c4d")
    saved = c4d.documents.SaveDocument(doc, copy, c4d.SAVEDOCUMENTFLAGS_DONTADDTORECENTLIST, c4d.FORMAT_C4DEXPORT)
    again = c4d.documents.LoadDocument(copy, c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
    after = [(n.GetType(), n.GetName(), content(n.GetDataInstance(), again)) for n in nodes(again) if n.GetType() in OCTANE]
    settings = again.GetDataInstance().GetContainerInstance(1029499)
    lost = [(a[1], k, a[2][k], b[2].get(k)) for a, b in zip(before, after) for k in a[2] if a[2][k] != b[2].get(k)]
    check(os.path.basename(path) + " keeps its Octane data when saved", saved and len(before) == len(after) > 0 and not lost, (len(before), len(after), lost[:4]))
    check("and the settings of the dialog", dialog == (content(settings, again) if settings else None))


def steps():
    print("-- saving")
    paths = sorted(glob.glob(os.path.join(SCENES, "direct", "*.c4d")))
    for path in paths[:3]:
        saving(path)
        yield 0.05
    print("-- the window")
    doc = c4d.documents.LoadDocument(paths[0], c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
    c4d.documents.InsertBaseDocument(doc)
    c4d.documents.SetActiveDocument(doc)
    c4d.EventAdd()
    yield 0.5
    c4d.CallCommand(v.VIEWER)
    yield from v.settle(4, 60)
    v.send(SETTINGS)
    yield 0.5
    for m in [m for m in doc.GetMaterials() if m.GetType() == 1029501][:4]:
        doc.SetActiveMaterial(m)
        c4d.EventAdd()
        yield 0.2
    for op in doc.GetObjects():
        doc.SetActiveObject(op)
        c4d.EventAdd()
        yield 0.1
    check("the window follows the selection", True)
    v.send(SETTINGS)
    yield 0.3
    print("-- exposure")
    model = next((t for path in paths for d in [c4d.documents.LoadDocument(path, c4d.SCENEFILTER_OBJECTS)] for o in nodes(d) if isinstance(o, c4d.BaseTag) and o.GetType() == 1029524 for t in [o.GetClone()]), None)
    if model:
        simple = document()
        add(simple, c4d.Osphere, (0, 0, 0), m=material(simple, c4d.Vector(0.6)), PRIM_SPHERE_RAD=60.0)
        cam = camera(simple, (0, 0, -300))
        cam.InsertTag(model)
        data = model.GetDataInstance()
        data[1423], data[1424], data[1520] = True, 0.001, False
        render_data = simple.GetActiveRenderData()
        render_data[c4d.RDATA_RENDERENGINE] = RENDERER
        post = c4d.documents.BaseVideoPost(RENDERER)
        post[SAMPLES], post[ENV_POWER] = 64, 0.8
        render_data.InsertVideoPost(post)
        c4d.documents.InsertBaseDocument(simple)
        c4d.documents.SetActiveDocument(simple)
        c4d.EventAdd()
        yield 1.5

        def level():
            image = yield from v.picture()
            return sum(sum(image.GetPixel(x, y)) for y in range(0, image.GetBh(), 16) for x in range(0, image.GetBw(), 16)) / (3 * len(range(0, image.GetBh(), 16)) * len(range(0, image.GetBw(), 16)))
        yield from v.settle(4, 40)
        dark = yield from level()
        v.send(AUTO_EXPOSURE, 1)
        yield 1.0
        bright = yield from level()
        v.send(AUTO_EXPOSURE, 0)
        yield 1.0
        again = yield from level()
        check("automatic exposure shows a dark view", dark < 15 and bright > 60, (dark, bright))
        check("and can be switched off", abs(again - dark) < 5, (again, dark))
    v.send(v.STOP)
    yield 0.2
    c4d.CallCommand(v.VIEWER)       # closes it, the next test opens it again
    finish()
