"""Kernel switcher, information channels, statistics of the graphics card, and the menus Vectron and GUI."""
import os

import c4d

from testlib import *
from viewer import CHANNEL, COUNT, LOCK, PUBLISH, VIEWER, color, picture, send, settle, status

CREATE_OBJECT, CREATE_MATERIAL, SETTINGS, VECTRON, APPEARANCE = 14, 15, 26, 29, 30
KERNEL_USED, CONVERGED, LOAD, TEMPERATURE, LOOK = 21, 22, 23, 24, 100
KERNEL, ADAPTIVE, NOISE, MIN_SAMPLES, OCTANE_KERNEL = 1020, 1034, 1035, 1036, 1046
SOLID, TYPE = 1000010, 1000


def steps():
    doc = document()
    red = material(doc, c4d.Vector(0.8, 0.05, 0.05))
    add(doc, c4d.Osphere, (-80, 0, 0), m=red, PRIM_SPHERE_RAD=60.0)
    camera(doc, (0, 0, -600))
    data = doc.GetActiveRenderData()
    data[c4d.RDATA_RENDERENGINE] = RENDERER
    data[c4d.RDATA_XRES], data[c4d.RDATA_YRES] = 480, 270
    post = c4d.documents.BaseVideoPost(RENDERER)
    post[SAMPLES], post[ENV_POWER] = 100000, 0.8
    data.InsertVideoPost(post)
    c4d.documents.InsertBaseDocument(doc)
    c4d.documents.SetActiveDocument(doc)
    c4d.EventAdd()
    yield 0.5
    c4d.CallCommand(VIEWER)
    send(APPEARANCE, 0)
    send(LOCK, 1)
    yield from settle()
    check("starts with path tracing", status()[KERNEL_USED] == 0, status()[KERNEL_USED])
    reference = color((yield from picture()), 0.35, 0.5)
    for kernel, name in ((1, "direct lighting"), (3, "photon tracing"), (4, "PMC"), (0, "path tracing")):
        send(CHANNEL, 100 + kernel)
        yield from settle(48)
        shown = color((yield from picture()), 0.35, 0.5)
        check("%s in the viewer" % name, status()[KERNEL_USED] == kernel and post[KERNEL] == kernel, (status()[KERNEL_USED], post[KERNEL]))
        check("it shows the red ball", shown[0] > 2 * shown[1] and abs(shown[0] - reference[0]) < 0.12, (shown, reference))
    send(CHANNEL, 201)
    yield from settle()
    shown = color((yield from picture()), 0.35, 0.5)
    check("shading normals as data", status()[KERNEL_USED] == 2 and abs(shown[0] - 0.5) < 0.12 and abs(shown[1] - 0.5) < 0.12, shown)
    check("the document keeps its kernel", post[KERNEL] == 0, post[KERNEL])
    for channel in range(200, 220):
        send(CHANNEL, channel)
        yield from settle(2)
    send(CHANNEL, 100)

    post[ADAPTIVE], post[NOISE], post[MIN_SAMPLES] = True, 0.05, 16
    c4d.EventAdd()
    yield from settle(64)
    yield 0.5
    send(PUBLISH)
    yield 0.3
    check("adaptive sampling reports its progress", status()[CONVERGED] > 0.3, status()[CONVERGED])
    post[ADAPTIVE] = False
    c4d.EventAdd()
    yield 2.5
    send(PUBLISH)
    yield 0.3
    check("load of the graphics card", 0 <= status()[LOAD] <= 100, status()[LOAD])
    check("temperature of the graphics card", 10 < status()[TEMPERATURE] < 120, status()[TEMPERATURE])

    # Solids join a selected operator, operators take the selected solids.
    doc.SetActiveObject(None)
    send(VECTRON, 24)
    yield 0.3
    ball = doc.GetActiveObject()
    check("vectron sphere is created", ball.GetType() == SOLID and ball[TYPE] == 24 and ball.GetName() == "Vectron Sphere", ball.GetName())
    send(VECTRON, 3)
    yield 0.3
    cut = doc.GetActiveObject()
    check("the operator takes it", cut[TYPE] == 3 and cut.GetDown() == ball, cut.GetDown())
    send(VECTRON, 20)
    yield 0.3
    box = doc.GetActiveObject()
    check("the next solid joins the operator", box[TYPE] == 20 and box.GetUp() == cut and box.GetPred() == ball, box.GetPred())
    box.SetRelPos(c4d.Vector(60, 60, -60))
    c4d.EventAdd()
    yield from settle(24)
    count = sum(1 for _ in cut.GetChildren())
    doc.DoUndo()
    yield 0.3
    check("one undo takes one object", len(cut.GetChildren()) == count - 1, len(cut.GetChildren()))
    doc.DoRedo()
    yield 0.3

    # What the dialog of Octane saved in a document counts unless the box is cleared.
    saved = c4d.BaseContainer()
    for number, value in ((3001, 1), (3012, 2), (3005, 3), (3006, 3), (3007, 6), (3008, 1.2)):
        saved[number] = value
    doc.GetDataInstance()[1029499] = saved
    for taken, expected in ((False, 0), (True, 1)):
        post[OCTANE_KERNEL] = taken
        c4d.EventAdd()
        yield from settle()
        check("kernel of Octane %s" % ("used" if taken else "ignored"), status()[KERNEL_USED] == expected, status()[KERNEL_USED])
    doc.GetDataInstance().RemoveData(1029499)
    c4d.EventAdd()
    yield from settle()

    for kind in range(15):
        send(CREATE_MATERIAL, kind)
        yield 0.2
    names = [m.GetName() for m in doc.GetMaterials()]
    check("all fifteen materials", len(names) == 16 and "Octa Hair" in names and "Octa Layered" in names and "Octa Portal" in names, names)
    for kind, name in ((12, "Octa Toon Point Light"), (13, "Octa Toon Directional Light")):
        send(CREATE_OBJECT, kind)
        yield 0.3
        light = doc.GetActiveObject()
        check(name, light.GetName() == name and light.GetTag(OBJECT_TAG)[1004], light.GetName())
    yield from settle()

    send(APPEARANCE, 1 << 2 | 1 << 20)
    yield 0.5
    send(PUBLISH)
    yield 0.3
    check("the look of the window is kept", status()[LOOK] == (1 << 2 | 1 << 20), status()[LOOK])
    send(APPEARANCE, 0)
    yield 0.5
    if os.environ.get("SPEKTRA_SHOW"):
        send(SETTINGS)
        yield 2.0
        open(os.path.join(OUTPUT, "c4d_show"), "w").close()
        yield float(os.environ["SPEKTRA_SHOW"])
        send(SETTINGS)
    c4d.CallCommand(VIEWER)
    yield 0.3
    finish()
