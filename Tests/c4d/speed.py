"""How quickly the Live Viewer follows edits of a heavy scene, and how long they block Cinema 4D.

The scene is Examples/desert_crawler/desert_crawler.c4d, or the file in SPEKTRA_SPEED_SCENE.
"""
import os
import time

import c4d

from testlib import *

VIEWER, MESSAGES, PUBLISH = 1000004, 1000005, 9
RUNNING, COUNT, WIDTH, HEIGHT, SYNCS, SYNC_MS, SPEED, ERROR, RESTARTS, SERIAL = 1, 2, 3, 4, 5, 9, 10, 16, 17, 18


def status():
    return c4d.plugins.GetWorldPluginData(VIEWER).GetClone(c4d.COPYFLAGS_NONE)


def publish():
    c4d.SpecialEventAdd(MESSAGES, PUBLISH, 0)


def middle(values):
    return sorted(values)[len(values) // 2] if values else 0.0


def follow(name, edit, limit, seconds=6.0):
    """Edits again and again, as a hand on the mouse does, and watches the pictures arrive."""
    publish()
    yield 0.05
    start = last = time.time()
    s = status()
    serial, restarts = s[SERIAL], s[RESTARTS]
    gaps, calls, widths, syncs, pictures, edits = [], [], [], [], 0, 0
    first = None
    while time.time() - start < seconds:
        before = time.time()
        edit(edits)
        c4d.EventAdd()
        edits += 1
        calls.append((time.time() - before) * 1000)
        publish()
        yield 0.0
        now = time.time()
        gaps.append((now - last) * 1000)
        last = now
        s = status()
        syncs.append(s[SYNC_MS])
        if s[SERIAL] != serial:
            pictures += s[SERIAL] - serial
            serial = s[SERIAL]
            widths.append(s[WIDTH])
            first = first or now - start
    print("%-22s %5.1f pictures/s, first after %4.0f ms, width %d, reading the scene %.1f ms (worst %.0f), interface step %.0f ms (worst %.0f), %d edits"
          % (name, pictures / seconds, (first or 0) * 1000, middle(widths), middle(syncs), max(syncs), middle(gaps), max(gaps), edits))
    check(name + ": the picture follows", pictures / seconds >= limit, pictures / seconds)
    check(name + ": no error", not status()[ERROR], status()[ERROR])
    # Quiet again: the full picture has to come back.
    begin = time.time()
    full = 0
    while time.time() - begin < 12:
        publish()
        yield 0.05
        s = status()
        if s[WIDTH] >= size[0] and s[COUNT] > 0:
            full = time.time() - begin
            break
    print("%-22s full size after %.2f s" % ("", full))
    check(name + ": the full size returns", full > 0)


size = [0, 0]


def steps():
    path = os.environ.get("SPEKTRA_SPEED_SCENE") or os.path.join(os.path.dirname(os.path.abspath(OUTPUT)), "Examples", "desert_crawler", "desert_crawler.c4d")
    check("scene opens", c4d.documents.LoadFile(path))
    yield 2.0
    doc = c4d.documents.GetActiveDocument()
    for name in ("Haze", "Dust"):
        op = doc.SearchObject(name)
        if op:
            op[c4d.ID_BASEOBJECT_VISIBILITY_EDITOR] = c4d.OBJECT_OFF
            if os.environ.get("SPEKTRA_SPEED_CLEAR"):
                op[c4d.ID_BASEOBJECT_VISIBILITY_RENDER] = c4d.OBJECT_OFF
    c4d.EventAdd()
    c4d.CallCommand(VIEWER)
    began = time.time()
    while time.time() - began < 60:
        yield 0.2
        publish()
        yield 0.05
        s = status()
        if s and s[RUNNING] and s[COUNT] > 1:
            break
    print("first picture after %.1f s, %d x %d, %.2f Ms/s, scene read in %.0f ms" % (time.time() - began, s[WIDTH], s[HEIGHT], s[SPEED], s[SYNC_MS]))
    # Node graphs may still be on their way.
    yield 6.0
    publish()
    yield 0.1
    s = status()
    size[0], size[1] = s[WIDTH], s[HEIGHT]
    print("settled at %d x %d with %d samples, %.2f Ms/s, error '%s'" % (s[WIDTH], s[HEIGHT], s[COUNT], s[SPEED], s[ERROR]))

    cam = doc.GetRenderBaseDraw().GetSceneCamera(doc)
    home = cam.GetRelPos()

    def move_camera(i):
        cam.SetRelPos(home + c4d.Vector(math.sin(i * 0.1) * 120, 0, 0))
    yield from follow("moving the camera", move_camera, 8)
    cam.SetRelPos(home)

    part = doc.SearchObject("Cab")
    place = part.GetRelPos()

    def move_part(i):
        part.SetRelPos(place + c4d.Vector(0, math.sin(i * 0.1) * 60, 0))
    yield from follow("moving the cab", move_part, 6)
    part.SetRelPos(place)

    paint = doc.SearchMaterial("Orange paint")
    graph = paint.GetNodeMaterialReference().GetGraph(SPACE)
    end = [n for n in graph.GetRoot().GetChildren() if n.GetId().ToString().startswith("n1@") or n.GetId().ToString() == "n1"][0]

    def change_paint(i):
        with graph.BeginTransaction() as t:
            end.GetInputs().FindChild("coating").SetDefaultValue(0.5 + 0.5 * math.sin(i * 0.2))
            t.Commit()
    yield from follow("dragging a slider", change_paint, 6)

    # A node is added: its program is compiled while the picture goes on.
    def add_node(i):
        if i % 40 == 0:
            with graph.BeginTransaction() as t:
                node = graph.AddChild("speed%d" % i, P + "invert")
                node.GetOutputs().FindChild("result").Connect(end.GetInputs().FindChild("sheen" if i % 80 else "specular"))
                t.Commit()
        else:
            change_paint(i)
    yield from follow("adding nodes", add_node, 4)
    c4d.CallCommand(VIEWER)
    yield 0.3
    finish()
