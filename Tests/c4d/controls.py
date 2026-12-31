"""Menus, tools and navigation of the Live Viewer."""
import math
import os

import c4d

from testlib import *
from viewer import VIEWER, PUBLISH, START, STOP, LOCK, REGION, SAVE_PATH, SAVE, RUNNING, COUNT, WIDTH, HEIGHT, READ, RESTARTS, PICKED, color, picture, send, settle, status

CREATE_OBJECT, CREATE_MATERIAL, HOLD, COLOR_SPACE, FILM, STORE, COMPARE, NAVIGATE, SELECT, SCALE, MOTION, RESTART, SETTINGS = range(14, 27)
HOLD_ALL, HOLD_CAMERA, HOLD_MATERIALS, HOLD_LIGHTS, HOLD_GEOMETRY = 1, 2, 4, 8, 16


def place(u, v):
    return int(u * 65535) | int(v * 65535) << 16


def move(button, dx, dy):
    return button | (dx + 512) << 2 | (dy + 512) << 12


def restarts():
    send(PUBLISH)
    yield 0.2
    return status()[RESTARTS]


def steps():
    for name, number in (("node editor", 465002211), ("texture manager", 1029486), ("remove unused", 12168), ("remove duplicates", 12211)):
        print("        command for %s: %s" % (name, c4d.GetCommandName(number)))
        check("command for %s exists" % name, bool(c4d.GetCommandName(number)))

    doc = document()
    red, green = material(doc, c4d.Vector(0.8, 0.05, 0.05)), material(doc, c4d.Vector(0.05, 0.6, 0.05))
    red.SetName("Red paint")
    ball = add(doc, c4d.Osphere, (-80, 0, 0), m=red, PRIM_SPHERE_RAD=60.0, PRIM_SPHERE_PERFECT=False)
    ball.SetName("Red ball")
    add(doc, c4d.Ocube, (80, 0, 0), m=green, PRIM_CUBE_LEN=c4d.Vector(90))
    cam = camera(doc, (0, 0, -600))
    cam[c4d.CAMERAOBJECT_TARGETDISTANCE] = 600.0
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
    send(LOCK, 1)
    yield from settle()
    check("locked resolution", (status()[WIDTH], status()[HEIGHT]) == (480, 270), (status()[WIDTH], status()[HEIGHT]))
    send(SCALE, 50)
    yield from settle()
    check("half of the locked resolution", (status()[WIDTH], status()[HEIGHT]) == (240, 135), (status()[WIDTH], status()[HEIGHT]))
    send(SCALE, 100)

    # Selecting
    doc.SetActiveObject(None)
    send(SELECT, place(0.35, 0.5))
    yield 0.5
    check("select an object in the picture", doc.GetActiveObject() == ball, doc.GetActiveObject())

    # Holding updates
    yield from settle()
    before = color((yield from picture()), 0.35, 0.5)
    send(HOLD, HOLD_MATERIALS)
    yield from settle()
    red[c4d.MATERIAL_COLOR_COLOR] = c4d.Vector(0.05, 0.05, 0.8)
    c4d.EventAdd()
    yield from settle()
    held = color((yield from picture()), 0.35, 0.5)
    check("materials on hold", held[0] > 2 * held[2], (before, held))
    send(HOLD, 0)
    yield from settle()
    fresh = color((yield from picture()), 0.35, 0.5)
    check("materials update again", fresh[2] > 2 * fresh[0], fresh)

    send(HOLD, HOLD_CAMERA)
    yield from settle()
    first = yield from restarts()
    cam.SetRelPos(c4d.Vector(500, 0, -600))
    c4d.EventAdd()
    yield 0.8
    second = yield from restarts()
    check("camera on hold", first == second, (first, second))
    send(HOLD, 0)
    yield 0.8
    third = yield from restarts()
    check("camera updates again", third > second, (second, third))
    cam.SetRelPos(c4d.Vector(0, 0, -600))
    c4d.EventAdd()
    yield 0.5

    send(HOLD, HOLD_ALL)
    yield 0.5
    first = yield from restarts()
    ball.SetRelPos(c4d.Vector(-80, 100, 0))
    c4d.EventAdd()
    yield 0.8
    second = yield from restarts()
    check("everything on hold", first == second, (first, second))
    send(HOLD, 0)
    yield 0.8
    check("updates again", (yield from restarts()) > second)

    ball.SetRelPos(c4d.Vector(-80, 0, 0))
    send(HOLD, HOLD_GEOMETRY)
    yield 0.6
    send(PUBLISH)
    yield 0.2
    first = status()[READ]
    ball[c4d.PRIM_SPHERE_RAD] = 30.0
    c4d.EventAdd()
    yield 0.8
    send(PUBLISH)
    yield 0.2
    check("geometry on hold", status()[READ] == first, (first, status()[READ]))
    send(HOLD, 0)
    yield 0.8
    send(PUBLISH)
    yield 0.2
    check("geometry updates again", status()[READ] > first, (first, status()[READ]))
    ball[c4d.PRIM_SPHERE_RAD] = 60.0
    c4d.EventAdd()

    # Navigation keeps the point under the mouse, here the middle of the picture.
    yield from settle()
    start = cam.GetMg()
    send(NAVIGATE, move(1, 100, 0))
    yield 0.5
    turned = cam.GetMg()
    a, b = start.off.GetLength(), turned.off.GetLength()
    check("orbit moves the camera", (turned.off - start.off).GetLength() > 100, turned.off)
    check("orbit keeps the camera upright", abs(turned.v1.y) < 1e-6 and abs(turned.off.y) < 1e-6, turned.v1)
    check("orbit turns the scene with the mouse", turned.off.x < 0 and turned.v3.x > 0, (turned.off, turned.v3))
    c4d.documents.GetActiveDocument().DoUndo()
    yield 0.3
    check("undo brings the camera back", (cam.GetMg().off - start.off).GetLength() < 1e-6, cam.GetMg().off)
    send(NAVIGATE, move(2, 100, 0))
    yield 0.5
    closer = cam.GetMg()
    check("dolly moves forward", closer.off.z > start.off.z + 50 and abs(closer.off.x) < 1e-6, closer.off)
    cam.SetMg(start)
    c4d.EventAdd()
    yield 0.4
    send(NAVIGATE, move(3, 60, 0))
    yield 0.5
    panned = cam.GetMg()
    check("pan moves sideways against the mouse", panned.off.x < -10 and abs(panned.off.z - start.off.z) < 1e-6, panned.off)
    cam.SetMg(start)
    c4d.EventAdd()

    # Colours of the picture
    yield from settle()
    plain = color((yield from picture()), 0.68, 0.5)
    send(COLOR_SPACE, 2)
    yield from settle()
    linear = color((yield from picture()), 0.68, 0.5)
    check("linear view is darker", linear[1] < plain[1] * 0.85, (plain, linear))
    send(COLOR_SPACE, 0)
    yield from settle()

    path = os.path.join(OUTPUT, "c4d_viewer.exr")
    if os.path.exists(path):
        os.remove(path)
    world = c4d.BaseContainer()
    world[SAVE_PATH] = path
    c4d.plugins.SetWorldPluginData(VIEWER, world, True)
    send(SAVE)
    yield 0.5
    check("linear EXR is written", os.path.exists(path) and os.path.getsize(path) > 10000, os.path.exists(path) and os.path.getsize(path))

    # Film region
    send(FILM, 1)
    send(REGION, 0 | 0 << 8 | 127 << 16 | 255 << 24)
    yield from settle()
    image = yield from picture()
    a, b = color(image, 0.33, 0.5), color(image, 0.75, 0.5)
    check("film region is black outside", max(b) == 0 and max(a) > 0.1, (a, b))
    send(REGION, 0)
    send(FILM, 0)
    yield from settle()

    # Everything the menus can create
    names = ["Octa Camera", "Octa Texture Environment", None, "Octa Daylight", "Octa Arealight", "Octa Targeted Arealight",
             None, "Octa Spot Light", "Octa Point Light", "Octa Directional Light", "Octa Scatter", "Octa VDB Volume"]
    for index, name in enumerate(names):
        if name is None:            # these ask for a file
            continue
        send(CREATE_OBJECT, index)
        yield 0.4
        op = doc.GetActiveObject()
        check("creates " + name, op is not None and op.GetName() == name, op)
        if name == "Octa Camera":
            check("camera has its tag", op.GetTag(1000003) is not None)
        if name == "Octa Daylight":
            check("daylight is switched on", post[c4d.VP_SPEKTRA_ENVIRONMENT_MODE] == 1 if hasattr(c4d, "VP_SPEKTRA_ENVIRONMENT_MODE") else True)
        if op and name != "Octa Texture Environment":
            op.Remove()
            c4d.EventAdd()
            yield 0.2
    for index, name in enumerate(["Diffuse", "Glossy", "Specular", "Metallic", "Universal", "Mix"]):
        send(CREATE_MATERIAL, index)
        yield 0.4
        m = doc.GetActiveMaterial()
        check("creates the %s material" % name, m is not None and m.GetName() == "Octa " + name and m.GetNodeMaterialReference().HasSpace("net.spektra.nodespace"),
              m and m.GetName())
    yield from settle(4)
    ball[c4d.ID_BASELIST_NAME] = "Ball"

    send(STORE)
    yield 0.3
    red[c4d.MATERIAL_COLOR_COLOR] = c4d.Vector(0.9, 0.6, 0.05)
    c4d.EventAdd()
    send(COMPARE, 1)
    yield from settle(8)
    send(SETTINGS)
    yield 1.0
    # Time for a picture of the windows from outside.
    if os.environ.get("SPEKTRA_SHOW"):
        open(os.path.join(OUTPUT, "c4d_show"), "w").close()
        yield float(os.environ["SPEKTRA_SHOW"])
    send(SETTINGS)
    yield 0.3
    send(COMPARE, 0)
    c4d.CallCommand(VIEWER)
    yield 0.3
    finish()
