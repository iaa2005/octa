"""Another computer helps with renders and with the Live Viewer. Both are played by this one, with folders of their own."""
import os
import queue
import shutil
import subprocess
import threading
import time

import c4d

from testlib import *
import viewer as v

PROGRAM = os.path.normpath(os.path.join(os.environ["SPEKTRA_TEST_OUTPUT"], "bin/Release/OctaNetwork.exe"))
FOLDER = os.path.join(os.environ["SPEKTRA_TEST_OUTPUT"], "network_test")


class Computer:
    def __init__(self, name, port):
        self.port, self.said = port, queue.Queue()
        self.process = subprocess.Popen([PROGRAM, "/console", "/folder=" + os.path.join(FOLDER, name), "/port=%d" % port], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        encoding="utf-8", creationflags=subprocess.CREATE_NO_WINDOW)
        threading.Thread(target=lambda: [self.said.put(line.strip()) for line in self.process.stdout], daemon=True).start()
        self.said.get(timeout=20)
        self.ask("name " + name)

    def ask(self, text):
        self.process.stdin.write(text + "\n")
        self.process.stdin.flush()
        return self.said.get(timeout=30)

    def end(self):
        self.process.stdin.close()
        self.process.wait(15)


def picture(doc):
    data = doc.GetActiveRenderData().GetData()
    bitmap = c4d.bitmaps.MultipassBitmap(int(data[c4d.RDATA_XRES]), int(data[c4d.RDATA_YRES]), c4d.COLORMODE_RGBf)
    started = time.time()
    result = c4d.documents.RenderDocument(doc, data, bitmap, c4d.RENDERFLAGS_EXTERNAL)
    total = 0.0
    for y in range(0, bitmap.GetBh(), 6):
        for x in range(0, bitmap.GetBw(), 6):
            total += sum(bitmap.GetPixel(x, y))
    return result, total, time.time() - started


def steps():
    shutil.rmtree(FOLDER, ignore_errors=True)
    os.environ["OCTA_NETWORK"] = os.path.join(FOLDER, "here")
    here, there = Computer("here", 47401), Computer("there", 47402)
    try:
        code = there.ask("code").split()[1]
        check("computers pair", here.ask("pair 127.0.0.1:47402 " + code) == "pair done")
        doc = document()
        paint = material(doc, c4d.Vector(0.7, 0.3, 0.1))
        add(doc, c4d.Oplane, (0, 0, 0), m=paint, PRIM_PLANE_WIDTH=800.0, PRIM_PLANE_HEIGHT=800.0)
        add(doc, c4d.Osphere, (0, 100, 0), m=paint)
        camera(doc, (0, 260, -700), (0, -20, 0))
        data = doc.GetActiveRenderData()
        data[c4d.RDATA_RENDERENGINE] = v.RENDERER
        data[c4d.RDATA_XRES], data[c4d.RDATA_YRES] = 480, 270
        post = c4d.documents.BaseVideoPost(v.RENDERER)
        post[v.SAMPLES] = 400
        data.InsertVideoPost(post)
        here.ask("enable 0 0")
        alone = picture(doc)
        yield 0.1
        here.ask("enable 0 1")
        post[v.SAMPLES] = 1500
        together = picture(doc)
        films = os.listdir(os.path.join(FOLDER, "here", "incoming"))
        check("a render gets samples of the other computer", len(films) > 0, "%d pictures, %.1f s" % (len(films), together[2]))
        check("the picture stays the same", alone[0] == c4d.RENDERRESULT_OK and together[0] == c4d.RENDERRESULT_OK and abs(alone[1] / together[1] - 1) < 0.005, "%.4f" % (alone[1] / together[1]))

        post[v.SAMPLES] = 100000
        c4d.documents.InsertBaseDocument(doc)
        c4d.documents.SetActiveDocument(doc)
        c4d.EventAdd()
        yield 0.5
        c4d.CallCommand(v.VIEWER)
        yield 15.0
        v.send(v.PUBLISH)
        yield 0.5

        def helper():
            here.process.stdin.write("list\n")
            here.process.stdin.flush()
            lines = []
            while not lines or lines[-1] != "end":
                lines.append(here.said.get(timeout=20))
            return int(next(l for l in lines if l.startswith("computer there")).split("|")[2])

        check("the Live Viewer gets samples of the other computer", helper() > 0, helper())
        check("no error", not v.status()[v.ERROR], v.status()[v.ERROR])
        v.send(v.STOP)
        yield 0.5
    finally:
        here.end()
        there.end()
        del os.environ["OCTA_NETWORK"]
    finish()
