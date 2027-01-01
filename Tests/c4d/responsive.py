"""Cinema 4D stays free while the Live Viewer builds relief in the background."""
import time

import c4d

from testlib import *
import viewer as v


def steps():
    doc = document()
    paint = material(doc, c4d.Vector(0.6))
    noise = c4d.BaseShader(c4d.Xnoise)
    paint.InsertShader(noise)
    paint[c4d.MATERIAL_USE_DISPLACEMENT] = True
    paint[c4d.MATERIAL_DISPLACEMENT_SHADER] = noise
    paint[c4d.MATERIAL_DISPLACEMENT_HEIGHT] = 30.0
    paint[c4d.MATERIAL_DISPLACEMENT_SUBPOLY] = True
    ground = add(doc, c4d.Oplane, (0, 0, 0), m=paint, PRIM_PLANE_WIDTH=800.0, PRIM_PLANE_HEIGHT=800.0)
    cam = camera(doc, (0, 260, -700), (0, -20, 0))
    data = doc.GetActiveRenderData()
    data[c4d.RDATA_RENDERENGINE] = v.RENDERER
    data[c4d.RDATA_XRES], data[c4d.RDATA_YRES] = 1280, 720
    post = c4d.documents.BaseVideoPost(v.RENDERER)
    post[v.SAMPLES] = 100000
    data.InsertVideoPost(post)
    c4d.documents.InsertBaseDocument(doc)
    c4d.documents.SetActiveDocument(doc)
    c4d.EventAdd()
    yield 0.5
    c4d.CallCommand(v.VIEWER)
    v.send(v.LOCK, 1)

    worst = 0.0

    def watch(seconds, change=None):
        nonlocal worst
        end, last, i = time.time() + seconds, time.time(), 0
        while time.time() < end:
            if change:
                change(i)
                c4d.EventAdd()
            i += 1
            yield 0.02
            worst, last = max(worst, time.time() - last), time.time()

    def relief(wanted, limit=25.0):
        end = time.time() + limit
        while time.time() < end:
            v.send(v.PUBLISH)
            yield 0.1
            if v.status() and v.status()[v.TRIANGLES] > wanted:
                break
        return v.status()[v.TRIANGLES] if v.status() else 0

    found = yield from relief(100000)
    check("relief arrives", found > 100000, found)
    yield from v.settle(2)
    worst = 0.0
    yield from watch(2.5, lambda i: cam.SetRelPos(c4d.Vector(0, 260, -700 + 12 * (i % 40))))
    check("a moving camera does not wait for relief", worst < 0.6, "%.2f s" % worst)
    worst = 0.0

    def higher(i):
        if i == 0:
            paint[c4d.MATERIAL_DISPLACEMENT_HEIGHT] = 60.0
            paint.Message(c4d.MSG_UPDATE)
    yield from watch(2.5, higher)
    check("nor does a change of its height", worst < 1.5, "%.2f s" % worst)
    sent = v.status()[v.SENT]
    ground[c4d.PRIM_PLANE_WIDTH] = 900.0
    c4d.EventAdd()
    end = time.time() + 25
    while time.time() < end and v.status()[v.SENT] == sent:
        v.send(v.PUBLISH)
        yield 0.1
    check("a changed object gets new relief", v.status()[v.SENT] > sent and v.status()[v.TRIANGLES] > 100000, v.status()[v.TRIANGLES])
    # Ends in the middle of the work.
    ground[c4d.PRIM_PLANE_WIDTH] = 1000.0
    c4d.EventAdd()
    yield 0.1
    started = time.time()
    v.send(v.STOP)
    yield 0.02
    check("stops at once", time.time() - started < 0.6, "%.2f s" % (time.time() - started))
    check("no error", not v.status()[v.ERROR], v.status()[v.ERROR])
    finish()
