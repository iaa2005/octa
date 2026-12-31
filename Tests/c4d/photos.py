"""The downloaded photo textures (Library/ambientcg, linked by Tools/link_library.ps1): the library shows them,
their thumbnails appear, and a sample of them reaches the picture with its textures."""
import os
import time

import c4d

from testlib import *

MESSAGES, LIST = 1000005, 1000007
VIEWER, LIBRARY = 1000004, 28
SHOW, ADD, PUBLISH = 200, 201, 202
SAMPLE = 12


def send(command, value=0):
    c4d.SpecialEventAdd(MESSAGES, command, value)


def read():
    send(PUBLISH)
    yield 0.2
    return c4d.plugins.GetWorldPluginData(LIST).GetClone(c4d.COPYFLAGS_NONE)


def picture(path):
    world = c4d.BaseContainer()
    world[19] = path
    c4d.plugins.SetWorldPluginData(VIEWER, world, True)
    send(13)
    yield 0.3
    image = c4d.bitmaps.BaseBitmap()
    image.InitWith(path)
    w, h = image.GetBw(), image.GetBh()
    return [image.GetPixel(w // 2 + (x - 4) * h // 24, h // 2 + (y - 4) * h // 24) for y in range(9) for x in range(9)]


def steps():
    doc = document()
    ball = add(doc, c4d.Osphere, (0, 0, 0), PRIM_SPHERE_RAD=100.0)
    camera(doc, (0, 0, -400))
    c4d.documents.InsertBaseDocument(doc)
    c4d.documents.SetActiveDocument(doc)
    c4d.EventAdd()
    yield 0.5
    c4d.CallCommand(VIEWER)
    yield 0.5
    began = time.time()
    send(LIBRARY)
    yield 0.2
    state = yield from read()
    names = [state[1000 + i] for i in range(state[1])]
    photos = [i for i, n in enumerate(names) if n.endswith(")")]
    print("        open after %.1f s" % (time.time() - began))
    check("the photo materials are listed", len(photos) >= int(os.environ.get("SPEKTRA_PHOTOS", "1000")), (len(photos), len(names)))
    check("the names are unique", len(set(names)) == len(names))

    # Several textures are read for every thumbnail.
    send(SHOW, state[2] - 1)
    began = time.time()
    while time.time() - began < 30:
        state = yield from read()
        if state[6] and state[5] == state[6]:
            break
    check("thumbnails of the last category", state[5] == state[6] and state[6] > 0, (state[5], state[6], round(time.time() - began, 1)))

    doc.SetActiveObject(ball)
    path = os.path.join(OUTPUT, "c4d_photos.png")
    flat, plain, before = [], [], None
    for k in range(SAMPLE):
        index = photos[k * (len(photos) - 1) // (SAMPLE - 1)]
        send(ADD, index)
        began, good = time.time(), False
        # Textured means: the picture changed and is not of one colour.
        while time.time() - began < 12 and not good:
            yield 0.4
            pixels = yield from picture(path)
            spread = max(max(p[c] for p in pixels) - min(p[c] for p in pixels) for c in range(3))
            good = pixels != before and spread > 6 and max(map(max, pixels)) > 8
            calm = pixels != before and max(map(max, pixels)) > 8
        m = doc.GetFirstMaterial()
        if calm and not good:
            plain.append(names[index])      # some plastics and metals have next to no pattern
        if not calm or m.GetName() != names[index]:
            flat.append((names[index], m.GetName(), spread))
        before = pixels
    check("a sample of %d is rendered" % SAMPLE, not flat, flat)
    check("nearly all of them show a pattern", len(plain) <= 2, plain)
    state = yield from read()
    check("no recipe fails", state[4] == 0, state[4])
    if os.environ.get("SPEKTRA_SHOW"):
        send(SHOW, state[2] - 1)
        yield 6.0
        open(os.path.join(OUTPUT, "c4d_show"), "w").close()
        yield float(os.environ["SPEKTRA_SHOW"])
    send(LIBRARY)
    yield 0.3
    c4d.CallCommand(VIEWER)
    yield 0.3
    finish()
