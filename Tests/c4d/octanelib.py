"""Opening, exporting and comparing Octane scenes inside Cinema 4D."""
import array
import os

import c4d

from testlib import *

CAMERA_EXPOSURE, CAMERA_IMAGER = 1101, 1100


def engine_picture(name, width):
    data = array.array("f")
    with open(os.path.join(OUTPUT, name), "rb") as f:
        data.frombytes(f.read())

    def mean(x0, y0, x1, y1):
        cells = [data[(y * width + x) * 4 + c] for y in range(y0, y1) for x in range(x0, x1) for c in range(3)]
        return [sum(cells[c::3]) / (len(cells) / 3) for c in range(3)]
    return mean


def compare(name, picture, reference, width, height, tolerance):
    total = error = 0.0
    for y in range(0, height - 7, 8):
        for x in range(0, width - 7, 8):
            for a, b in zip(picture.mean(x, y, x + 8, y + 8), reference(x, y, x + 8, y + 8)):
                error += abs(a - b)
                total += b
    check(name, error / total < tolerance, error / total)


def open_scene(name):
    path = os.path.join(OUTPUT, name)
    doc = c4d.documents.LoadDocument(path, c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
    check(name + " opens", doc is not None)
    return doc


def render_opened(doc, width, height, samples):
    """Keeps the settings of the file, except for size and samples."""
    data = doc.GetActiveRenderData()
    check("renderer and resolution are set", data[c4d.RDATA_RENDERENGINE] == RENDERER and data[c4d.RDATA_XRES] > 0, data[c4d.RDATA_XRES])
    data[c4d.RDATA_XRES], data[c4d.RDATA_YRES] = width, height
    data[c4d.RDATA_FRAMESEQUENCE] = c4d.RDATA_FRAMESEQUENCE_CURRENTFRAME
    data[c4d.RDATA_FORMATDEPTH] = c4d.RDATA_FORMATDEPTH_32
    post = data.GetFirstVideoPost()
    while post.GetType() != RENDERER:
        post = post.GetNext()
    post[SAMPLES] = samples
    bitmap = c4d.bitmaps.MultipassBitmap(width, height, c4d.COLORMODE_RGBf)
    result = c4d.documents.RenderDocument(doc, data.GetDataInstance(), bitmap, c4d.RENDERFLAGS_EXTERNAL)
    return Picture(bitmap, result)


SAVER = 1000009


def export(doc, name):
    path = os.path.join(OUTPUT, name)
    if os.path.exists(path):
        os.remove(path)
    saved = c4d.documents.SaveDocument(doc, path, c4d.SAVEDOCUMENTFLAGS_DONTADDTORECENTLIST, SAVER)
    check(name + " is written", saved and os.path.exists(path) and open(path, "rb").read(4) == bytes((14, 2)) + b"OX")
    return open_scene(name)


def without_imager(doc):
    for o in doc.GetObjects():
        if o.GetType() == c4d.Ocamera and o.GetTag(CAMERA_TAG):
            o.GetTag(CAMERA_TAG)[CAMERA_IMAGER] = False
