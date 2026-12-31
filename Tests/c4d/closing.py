"""Scenes are opened and closed while the Live Viewer renders them.

Files are opened with LoadFile(), so they are unchanged and closing them asks no questions.
"""
import os

import c4d

from testlib import *

VIEWER, MESSAGES, CLOSE = 1000004, 1000005, 12664
RUNNING, COUNT, ERROR, RESTARTS = 1, 2, 16, 17


def status():
    c4d.SpecialEventAdd(MESSAGES, 9, 0)
    yield 0.3
    return c4d.plugins.GetWorldPluginData(VIEWER).GetClone(c4d.COPYFLAGS_NONE)


def write(index):
    doc = document()
    paint = material(doc, c4d.Vector(0.2 + 0.2 * index, 0.5, 0.3))
    add(doc, c4d.Osphere, m=paint, PRIM_SPHERE_RAD=60.0, PRIM_SPHERE_SUB=48)
    camera(doc, (0, 0, -400))
    data = doc.GetActiveRenderData()
    data[c4d.RDATA_RENDERENGINE] = RENDERER
    post = c4d.documents.BaseVideoPost(RENDERER)
    post[SAMPLES], post[ENV_POWER] = 100000, 0.8
    data.InsertVideoPost(post)
    path = os.path.join(OUTPUT, "c4d_closing%d.c4d" % index)
    c4d.documents.SaveDocument(doc, path, c4d.SAVEDOCUMENTFLAGS_DONTADDTORECENTLIST, c4d.FORMAT_C4DEXPORT)
    return path


def steps():
    paths = [write(i) for i in range(3)]
    print("opening")
    check("file opens", c4d.documents.LoadFile(paths[0]))
    yield 0.5
    c4d.CallCommand(VIEWER)
    yield 1.5
    for i in range(6):
        c4d.documents.LoadFile(paths[1 + i % 2])
        yield 0.8
        name = c4d.documents.GetActiveDocument().GetDocumentName()
        c4d.CallCommand(CLOSE)
        yield 0.6
        now = c4d.documents.GetActiveDocument().GetDocumentName()
        # The first samples may have to wait for the scene and its shaders.
        for attempt in range(20):
            s = yield from status()
            if s[COUNT] > 0 or s[ERROR]:
                break
        check("closing %d: the viewer goes on" % i, name != now and s[RUNNING] and s[COUNT] > 0 and not s[ERROR], (name, now, s[COUNT], s[ERROR], attempt))
    c4d.CallCommand(CLOSE)
    yield 1.0
    s = yield from status()
    check("closing the last scene", not s[ERROR], s[ERROR])
    c4d.CallCommand(VIEWER)
    yield 0.3
    finish()
