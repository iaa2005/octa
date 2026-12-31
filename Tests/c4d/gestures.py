"""Real mouse input: the node editor and the Live Viewer. Needs the desktop for about a minute."""
import ctypes
import threading
import time
from ctypes import wintypes

import c4d

from testlib import *
from editor import ADD, ARRANGE, CREATE_MATERIAL, LINK, LIST, NODE_EDITOR, SELECT, TABLE, VIEWER, add, index, link, read, send

user = ctypes.windll.user32
user.FindWindowW.restype = user.GetForegroundWindow.restype = wintypes.HWND
user.SetForegroundWindow.argtypes = [wintypes.HWND]
user.GetWindowRect.argtypes = [wintypes.HWND, ctypes.c_void_p]
LEFT, RIGHT, MIDDLE = (0x2, 0x4), (0x8, 0x10), (0x20, 0x40)
ALT, SHIFT, ESCAPE = 0x12, 0x10, 0x1B


def window(title):
    # Reading the titles of all windows would wait for threads of Cinema 4D that never answer.
    return user.FindWindowW(None, title)


def front(title):
    handle = window(title)
    # Windows lets a program come to the front only after some input.
    user.keybd_event(ALT, 0, 0, 0)
    user.SetForegroundWindow(handle)
    user.keybd_event(ALT, 0, 2, 0)
    area = wintypes.RECT()
    user.GetWindowRect(handle, ctypes.byref(area))
    return area, user.GetForegroundWindow() == handle


def hand(*steps):
    """Plays (action, ...) steps from a thread, as the drag loops of Cinema 4D block the main one."""
    def play():
        for step in steps:
            kind = step[0]
            if kind == "move":
                old = wintypes.POINT()
                user.GetCursorPos(ctypes.byref(old))
                for i in range(1, 13):
                    user.SetCursorPos(old.x + (step[1] - old.x) * i // 12, old.y + (step[2] - old.y) * i // 12)
                    user.mouse_event(1, 0, 0, 0, 0)
                    time.sleep(0.012)
            elif kind == "down":
                user.mouse_event(step[1][0], 0, 0, 0, 0)
            elif kind == "up":
                user.mouse_event(step[1][1], 0, 0, 0, 0)
            elif kind == "wheel":
                user.mouse_event(0x800, 0, 0, step[1], 0)
            elif kind == "key":
                user.keybd_event(step[1], 0, 0 if step[2] else 2, 0)
            elif kind == "wait":
                time.sleep(0.5)
            time.sleep(0.06)
    thread = threading.Thread(target=play)
    thread.start()
    while thread.is_alive():
        yield 0.05
    yield 0.4


def drag(a, b, button=LEFT):
    return (("move", *a), ("down", button), ("move", *b), ("up", button))


def spot(node, x, y):
    """Screen position of a place of a node."""
    return int(node.screen[0] + x * node.zoom), int(node.screen[1] + y * node.zoom)


def row(node, port):
    """Middle of the row of a port of a node without groups above it."""
    return 22 + 112 + 10 + (node.order.index(port) + 0.5) * 17


def steps():
    keep = wintypes.POINT()
    user.GetCursorPos(ctypes.byref(keep))
    doc = document()
    ball = add_ball(doc)
    cam = camera(doc, (0, 0, -600))
    c4d.documents.InsertBaseDocument(doc)
    c4d.documents.SetActiveDocument(doc)
    c4d.EventAdd()
    yield 0.5
    c4d.CallCommand(VIEWER)
    yield 1.5
    area, ahead = front("Octa Live Viewer")
    check("the viewer is in front", ahead)
    if ahead:
        x, y = (area.left + area.right) // 2, (area.top + area.bottom) // 2
        start = cam.GetMg()
        yield from hand(("move", x, y), ("key", ALT, True), ("down", LEFT), ("move", x + 120, y), ("up", LEFT), ("key", ALT, False))
        check("Alt and the left button turn the camera", (cam.GetMg().off - start.off).GetLength() > 50, cam.GetMg().off)
        start = cam.GetMg()
        yield from hand(("move", x, y), ("key", ALT, True), ("down", MIDDLE), ("move", x + 80, y + 30), ("up", MIDDLE), ("key", ALT, False))
        check("Alt and the middle button pan", (cam.GetMg().off - start.off).GetLength() > 5 and (cam.GetMg().v3 - start.v3).GetLength() < 1e-6, cam.GetMg().off - start.off)
        start = cam.GetMg()
        yield from hand(("move", x, y), ("key", ALT, True), ("down", RIGHT), ("move", x + 100, y), ("up", RIGHT), ("key", ALT, False))
        check("Alt and the right button come closer", cam.GetMg().off.GetLength() < start.off.GetLength() - 20, (start.off.GetLength(), cam.GetMg().off.GetLength()))
        doc.SetActiveObject(None)
        yield from hand(("move", x, y), ("key", SHIFT, True), ("down", LEFT), ("up", LEFT), ("key", SHIFT, False))
        check("Shift and a click select an object", doc.GetActiveObject() == ball, doc.GetActiveObject())
        # The lock is the sixth icon of the tool bar.
        yield from hand(("move", area.left + 8 + 4 + 5 * 30 + 15, area.top + 71), ("down", LEFT), ("up", LEFT))
        send(9)
        yield 0.3
        size = c4d.plugins.GetWorldPluginData(VIEWER)
        data = doc.GetActiveRenderData()
        check("the lock takes the size of the render settings", (size[3], size[4]) == (int(data[c4d.RDATA_XRES]), int(data[c4d.RDATA_YRES])), (size[3], size[4]))

    send(CREATE_MATERIAL, 1)
    yield 0.5
    send(NODE_EDITOR)
    yield 1.2
    area, ahead = front("Octa Node Editor")
    check("the editor is in front", ahead)
    if ahead:
        add("noise", -400, -100)
        yield 0.4
        # Brings both nodes into view.
        nodes, _, _ = yield from read()
        link(nodes, "noise", "glossy", "index")
        yield 0.3
        send(ARRANGE)
        yield 0.4
        send(SELECT, 0)
        yield 0.3
        nodes, _, _ = yield from read()
        glossy, noise = nodes[index(nodes, "glossy")], nodes[index(nodes, "noise")]
        yield from hand(*drag(spot(noise, 90, 11), spot(noise, -10, 61)))
        nodes, _, _ = yield from read()
        moved = nodes[index(nodes, "noise")]
        # The first pixels start the drag, and edges snap to other nodes.
        check("a node follows the mouse", abs(moved.x - noise.x + 100) < 14 and abs(moved.y - noise.y - 50) < 14, (noise.x, noise.y, moved.x, moved.y))
        noise = moved
        yield from hand(*drag(spot(noise, 179, 11), spot(glossy, 2, row(glossy, "roughness"))), ("wait",), ("key", ESCAPE, True), ("key", ESCAPE, False))     # a menu opens when it misses
        nodes, _, _ = yield from read()
        print("        drawing takes %.1f ms" % c4d.plugins.GetWorldPluginData(LIST)[5])
        check("a wire from the output to an input", nodes[index(nodes, "glossy")].ports["roughness"]["source"] == index(nodes, "noise"),
              {k: v["source"] for k, v in nodes[index(nodes, "glossy")].ports.items() if v["source"] != -1})
        yield from hand(*drag(spot(glossy, 0, row(glossy, "roughness")), spot(glossy, 0, row(glossy, "albedo"))))
        nodes, _, _ = yield from read()
        g = nodes[index(nodes, "glossy")]
        check("the wire moves to another input", g.ports["albedo"]["source"] == index(nodes, "noise") and g.ports["roughness"]["source"] == -1,
              {k: v["source"] for k, v in g.ports.items() if v["source"] != -1})
        # Halfway along the wire
        a, b = spot(noise, 179, 11), spot(glossy, 0, row(glossy, "albedo"))
        middle = ((a[0] + b[0]) // 2, (a[1] + b[1]) // 2)
        yield from hand(("move", *middle), ("down", LEFT), ("up", LEFT), ("down", LEFT), ("up", LEFT))
        nodes, _, _ = yield from read()
        check("a double click cuts the wire", nodes[index(nodes, "glossy")].ports["albedo"]["source"] == -1, nodes[index(nodes, "glossy")].ports["albedo"])
        yield from hand(("move", *spot(noise, 10, 11)), ("down", LEFT), ("up", LEFT))
        nodes, _, _ = yield from read()
        check("the triangle folds a node", nodes[index(nodes, "noise")].folded)
        before = nodes[0].zoom
        yield from hand(("move", (area.left + area.right) // 2 - 140, area.bottom - 60), ("wheel", 120), ("wheel", 120))
        nodes, _, _ = yield from read()
        check("the wheel zooms", nodes[0].zoom > before * 1.2, (before, nodes[0].zoom))
        # An entry of the palette is dropped on the canvas.
        kinds = [n.kind for n in nodes]
        yield from hand(*drag((area.left + 80, area.top + 230), (area.left + 230, area.bottom - 60)))
        nodes, _, _ = yield from read()
        check("a node from the palette", len(nodes) == len(kinds) + 1, [n.kind for n in nodes])
        send(NODE_EDITOR)
        yield 0.4
    c4d.CallCommand(VIEWER)
    user.SetCursorPos(keep.x, keep.y)
    yield 0.3
    finish()


def add_ball(doc):
    import testlib
    ball = testlib.add(doc, c4d.Osphere, (0, 0, 0), PRIM_SPHERE_RAD=120.0)
    ball.SetName("Ball")
    return ball
