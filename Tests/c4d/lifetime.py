"""Materials are exchanged and documents freed while the Live Viewer renders.

Nothing here switches or closes the document on screen: SetActiveDocument(), KillDocument() and
the close command sometimes block Cinema 4D 2024.2 for good when Python calls them, even without
Octa. Try that by hand.
"""
import gc

import c4d

from testlib import *

VIEWER, MESSAGES = 1000004, 1000005
START, PUBLISH = 1, 9
RUNNING, COUNT, ERROR = 1, 2, 16


def scene(index):
    doc = document()
    paint = material(doc, c4d.Vector(0.2 + 0.1 * (index % 6), 0.5, 0.3))
    path = write_test_picture("c4d_lifetime.png", [[(255, 0, 0), (0, 255, 0)], [(0, 0, 255), (255, 255, 0)]])
    picture(paint, c4d.MATERIAL_COLOR_SHADER, path)
    add(doc, c4d.Osphere, m=paint, PRIM_SPHERE_RAD=60.0)
    camera(doc, (0, 0, -400))
    data = doc.GetActiveRenderData()
    data[c4d.RDATA_RENDERENGINE] = RENDERER
    post = c4d.documents.BaseVideoPost(RENDERER)
    post[SAMPLES], post[ENV_POWER] = 100000, 0.8
    data.InsertVideoPost(post)
    return doc


def publish():
    c4d.SpecialEventAdd(MESSAGES, PUBLISH, 0)


def status():
    return c4d.plugins.GetWorldPluginData(VIEWER).GetClone(c4d.COPYFLAGS_NONE)


def steps():
    print("exchanging materials under the viewer")
    first = scene(0)
    c4d.documents.InsertBaseDocument(first)
    c4d.documents.SetActiveDocument(first)
    c4d.EventAdd()
    yield 0.3
    c4d.CallCommand(VIEWER)
    yield 1.5
    for m in first.GetMaterials():
        m.Remove()
    fresh = material(first, c4d.Vector(0.2, 0.5, 0.8))
    for op in first.GetObjects():
        assign(op, fresh)
    c4d.EventAdd()
    yield 1.0
    publish()
    yield 0.4
    s = status()
    check("the viewer shows the new material", s[RUNNING] and s[COUNT] > 0 and not s[ERROR], (s[RUNNING], s[COUNT], s[ERROR]))

    print("rendering documents that are never shown")
    kept = []
    for index in range(6):
        doc = scene(index)
        p = render(doc, samples=4, settings={ENV_POWER: 0.8})
        # A cycle, so that only the garbage collector frees the document.
        kept.append([doc, p])
        kept[-1].append(kept[-1])
        yield 0.1
    kept.clear()
    del doc, p
    print("collected", gc.collect())
    yield 0.5
    # An edit restarts the picture, so both counts have to be fresh.
    publish()
    yield 0.4
    before = status()[COUNT]
    yield 0.6
    publish()
    yield 0.4
    check("the viewer keeps rendering", status()[COUNT] > before, (before, status()[COUNT]))
    c4d.CallCommand(VIEWER)
    yield 0.3
    finish()
