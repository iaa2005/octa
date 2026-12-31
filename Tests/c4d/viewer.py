"""Live Viewer and incremental synchronisation. Runs step by step between user interface events."""
import os

import c4d

from testlib import *

VIEWER, MESSAGES = 1000004, 1000005
START, PAUSE, STOP, CLAY, SUBSAMPLING, LOCK, DENOISE, CHANNEL, PUBLISH, PICK_MATERIAL, PICK_FOCUS, REGION, SAVE = range(1, 14)
RUNNING, COUNT, WIDTH, HEIGHT, SYNCS, READ, SENT, REFITTED, SYNC_MS, SPEED, TRIANGLES, MEMORY, DENOISER_USED, PICKED, FOCUS, ERROR, \
    RESTARTS, SERIAL, SAVE_PATH, SMALLEST = range(1, 21)


def send(command, value=0):
    c4d.SpecialEventAdd(MESSAGES, command, value)


def status():
    # Cinema 4D owns the container and replaces it, so only a copy may be kept.
    world = c4d.plugins.GetWorldPluginData(VIEWER)
    return world.GetClone(c4d.COPYFLAGS_NONE) if world else None


smallest = []           # widths since the list was last cleared; publishing starts a new count


def settle(samples=8, limit=20.0):
    """Waits until the viewer shows a full resolution picture with some samples."""
    waited = 0.0
    yield 0.6
    # The number of samples may still belong to the picture before the change.
    send(PUBLISH)
    yield 0.2
    restarts = status()[RESTARTS] if status() else -1
    smallest.append(status()[SMALLEST] if status() else 0)
    while waited < limit:
        send(PUBLISH)
        yield 0.15
        s = status()
        if s and s[ERROR]:
            break
        if s and s[COUNT] >= samples and s[RESTARTS] == restarts:
            break
        restarts = s[RESTARTS] if s else restarts
        waited += 0.15
    check("no error", not status()[ERROR], status()[ERROR])


def picture():
    path = os.path.join(OUTPUT, "c4d_viewer.png")
    if os.path.exists(path):
        os.remove(path)
    world = c4d.BaseContainer()
    world[SAVE_PATH] = path
    c4d.plugins.SetWorldPluginData(VIEWER, world, True)
    send(SAVE)
    yield 0.2
    bitmap = c4d.bitmaps.BaseBitmap()
    bitmap.InitWith(path)
    return bitmap


def color(bitmap, u, v):
    return tuple(c / 255.0 for c in bitmap.GetPixel(int(u * bitmap.GetBw()), int(v * bitmap.GetBh())))


def steps():
    doc = document()
    red, green = material(doc, c4d.Vector(0.8, 0.05, 0.05)), material(doc, c4d.Vector(0.05, 0.6, 0.05))
    red.SetName("Red paint")
    green.SetName("Green paint")
    ball = add(doc, c4d.Osphere, (-80, 0, 0), m=red, PRIM_SPHERE_RAD=60.0, PRIM_SPHERE_SUB=64, PRIM_SPHERE_PERFECT=False)
    block = c4d.utils.SendModelingCommand(c4d.MCOMMAND_CURRENTSTATETOOBJECT, [add(doc, c4d.Ocube, (80, 0, 0), PRIM_CUBE_LEN=c4d.Vector(90))], doc=doc)[0]
    doc.GetFirstObject().Remove()
    doc.InsertObject(block)
    assign(block, green)
    cam = camera(doc, (0, 0, -600))
    data = doc.GetActiveRenderData()
    data[c4d.RDATA_RENDERENGINE] = RENDERER
    data[c4d.RDATA_XRES], data[c4d.RDATA_YRES] = 200, 120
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
    first = c4d.BaseContainer(status().GetClone(c4d.COPYFLAGS_NONE))
    check("viewer renders", first[RUNNING] and first[COUNT] > 0 and first[SPEED] > 0, (first[COUNT], first[SPEED]))
    check("locked resolution", (first[WIDTH], first[HEIGHT]) == (200, 120), (first[WIDTH], first[HEIGHT]))
    check("both meshes were read", first[READ] == 2, first[READ])
    check("triangles are reported", first[TRIANGLES] > 1000, first[TRIANGLES])
    image = yield from picture()
    a, b = color(image, 0.33, 0.5), color(image, 0.67, 0.5)
    check("colours of the objects", a[0] > 2 * a[1] and b[1] > 2 * b[0], (a, b))

    def expectation(name, read, refitted=0):
        yield from settle(4)
        s = status()
        check(name + ": meshes read", s[READ] - before[READ] == read, s[READ] - before[READ])
        check(name + ": meshes refitted", s[REFITTED] - before[REFITTED] == refitted, s[REFITTED] - before[REFITTED])
        check(name + ": picture restarted", s[RESTARTS] > before[RESTARTS])
        print("        sync took %.2f ms" % s[SYNC_MS])

    before = status().GetClone(c4d.COPYFLAGS_NONE)
    # By default only pictures that would take too long start smaller; this one is quick.
    send(SUBSAMPLING, 2)
    yield from settle(2)
    before = status().GetClone(c4d.COPYFLAGS_NONE)
    smallest.clear()
    cam.SetRelPos(c4d.Vector(20, 0, -600))
    c4d.EventAdd()
    yield from expectation("camera", 0)
    check("subsampled while moving", status()[WIDTH] == 200 and 100 in smallest, smallest)

    before = status().GetClone(c4d.COPYFLAGS_NONE)
    ball.SetRelPos(c4d.Vector(-80, 20, 0))
    c4d.EventAdd()
    yield from expectation("moved object", 0)

    before = status().GetClone(c4d.COPYFLAGS_NONE)
    red[c4d.MATERIAL_COLOR_COLOR] = c4d.Vector(0.05, 0.05, 0.8)
    red.Message(c4d.MSG_UPDATE)
    c4d.EventAdd()
    yield from expectation("material", 0)
    image = yield from picture()
    a = color(image, 0.33, 0.45)
    check("material change is visible", a[2] > 2 * a[0], a)

    before = status().GetClone(c4d.COPYFLAGS_NONE)
    block.SetPoint(0, block.GetPoint(0) * 1.2)
    block.Message(c4d.MSG_UPDATE)
    c4d.EventAdd()
    yield from expectation("moved point", 1)       # from here on the mesh counts as deforming
    before = status().GetClone(c4d.COPYFLAGS_NONE)
    block.SetPoint(0, block.GetPoint(0) * 1.1)
    block.Message(c4d.MSG_UPDATE)
    c4d.EventAdd()
    yield from expectation("moved point again", 1, 1)

    before = status().GetClone(c4d.COPYFLAGS_NONE)
    ball[c4d.PRIM_SPHERE_SUB] = 32
    c4d.EventAdd()
    yield from expectation("new topology", 1)

    before = status().GetClone(c4d.COPYFLAGS_NONE)
    c4d.EventAdd()
    yield 0.6
    send(PUBLISH)
    yield 0.2
    check("an event without a change does not restart", status()[RESTARTS] == before[RESTARTS] and status()[COUNT] > before[COUNT],
          (before[RESTARTS], status()[RESTARTS]))

    send(PICK_MATERIAL, int(0.67 * 65535) | int(0.5 * 65535) << 16)
    yield 0.3
    send(PUBLISH)
    yield 0.2
    active = doc.GetActiveMaterial()
    check("material picker", status()[PICKED] == "Green paint" and active is not None and active.GetName() == "Green paint", status()[PICKED])
    send(PICK_FOCUS, int(0.67 * 65535) | int(0.5 * 65535) << 16)
    yield 0.4
    near("focus picker", cam[c4d.CAMERAOBJECT_TARGETDISTANCE], 555.0, 12.0)

    send(CLAY, 1)
    yield from settle()
    image = yield from picture()
    a = color(image, 0.33, 0.45)
    check("clay mode is grey", max(a) - min(a) < 0.06 and a[0] > 0.1, a)

    # Only the left half is updated from here on.
    send(REGION, 0 | 0 << 8 | 127 << 16 | 255 << 24)
    send(CLAY, 0)
    yield from settle()
    image = yield from picture()
    a, b = color(image, 0.33, 0.45), color(image, 0.67, 0.5)
    check("region render keeps the rest", a[2] > 2 * a[0] and max(b) - min(b) < 0.06, (a, b))
    send(REGION, 0)

    send(CHANNEL, 9)
    yield from settle(2)
    image = yield from picture()
    check("normal channel", color(image, 0.67, 0.5)[2] < 0.2, color(image, 0.67, 0.5))
    send(CHANNEL, 0)

    post[SAMPLES] = 16
    send(DENOISE, 2)
    send(START)
    c4d.EventAdd()
    yield from settle(16)
    for attempt in range(40):       # the first use loads the library
        if status()[DENOISER_USED] == 2:
            break
        send(PUBLISH)
        yield 0.2
    check("AI denoiser runs", status()[DENOISER_USED] == 2, status()[DENOISER_USED])
    check("rendering stops at the sample limit", status()[COUNT] == 16, status()[COUNT])
    send(DENOISE, 0)

    post[SAMPLES] = 100000
    send(PAUSE, 1)
    yield 0.8
    send(PUBLISH)
    yield 0.2
    count = status()[COUNT]
    yield 0.6
    send(PUBLISH)
    yield 0.2
    check("pause", status()[COUNT] == count, (count, status()[COUNT]))
    send(PAUSE, 0)
    yield 0.8
    send(PUBLISH)
    yield 0.2
    check("resume", status()[COUNT] > count, status()[COUNT])
    send(STOP)
    yield 0.3
    send(PUBLISH)
    yield 0.2
    check("stop", not status()[RUNNING])
    send(START)
    yield from settle(4)
    check("start again", status()[RUNNING] and status()[COUNT] >= 4)
    c4d.CallCommand(VIEWER)
    yield 0.3
    finish()
