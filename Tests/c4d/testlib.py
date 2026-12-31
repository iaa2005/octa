"""Helpers for the tests that run inside Cinema 4D."""
import array
import math
import os

import c4d
import maxon

RENDERER, OBJECT_TAG, CAMERA_TAG = 1000001, 1000002, 1000003
OUTPUT = os.environ.get("SPEKTRA_TEST_OUTPUT", os.getcwd())

# Render settings, see vpspektra.h.
SAMPLES, DEPTH, CLAMP, ENV_COLOR, ENV_POWER, LIGHT_POWER = 1000, 1001, 1002, 1003, 1004, 1005
ENV_MODE, TURBIDITY, MOTION_BLUR, SHUTTER, MOTION_KEYS, DENOISER = 1007, 1008, 1009, 1010, 1011, 1012
LAYER, HAIR_DETAIL, AOV_LIGHT, AOV_GEOMETRY, AOV_CRYPTOMATTE = 1013, 1014, 1100, 1101, 1102

_failed = []
_count = 0


def check(name, passed, detail=""):
    global _count
    _count += 1
    print(("ok      " if passed else "FAILED  ") + name + ("  " + str(detail) if detail != "" else ""))
    if not passed:
        _failed.append(name)


def near(name, actual, expected, tolerance):
    check(name, abs(actual - expected) <= tolerance, "%.5f expected %.5f" % (actual, expected))


def finish():
    print("RESULT %s (%d checks, %d failed)" % ("FAILED" if _failed else "PASSED", _count, len(_failed)))


def document():
    doc = c4d.documents.BaseDocument()
    doc[c4d.DOCUMENT_COLOR_MANAGEMENT] = c4d.DOCUMENT_COLOR_MANAGEMENT_BASIC
    return doc


def material(doc, color=None, **channels):
    m = c4d.BaseMaterial(c4d.Mmaterial)
    m[c4d.MATERIAL_USE_REFLECTION] = False
    if color is not None:
        m[c4d.MATERIAL_COLOR_COLOR] = color
    for name, value in channels.items():
        m[getattr(c4d, name)] = value
    doc.InsertMaterial(m)
    return m


def picture(m, channel, path):
    shader = c4d.BaseShader(c4d.Xbitmap)
    shader[c4d.BITMAPSHADER_FILENAME] = path
    m.InsertShader(shader)
    m[channel] = shader
    return shader


def assign(op, m, selection=""):
    tag = op.MakeTag(c4d.Ttexture)
    tag[c4d.TEXTURETAG_MATERIAL] = m
    tag[c4d.TEXTURETAG_RESTRICTION] = selection
    tag[c4d.TEXTURETAG_PROJECTION] = c4d.TEXTURETAG_PROJECTION_UVW
    return tag


def add(doc, kind, position=(0, 0, 0), m=None, **parameters):
    op = c4d.BaseObject(kind)
    op.SetRelPos(c4d.Vector(*position))
    for name, value in parameters.items():
        op[getattr(c4d, name)] = value
    if m is not None:
        assign(op, m)
    doc.InsertObject(op)
    return op


def camera(doc, position, rotation=(0, 0, 0), parallel_width=None):
    cam = c4d.BaseObject(c4d.Ocamera)
    cam.SetRelPos(c4d.Vector(*position))
    cam.SetRelRot(c4d.Vector(*(math.radians(a) for a in rotation)))
    if parallel_width:
        cam[c4d.CAMERA_PROJECTION] = c4d.Pparallel
        cam[c4d.CAMERA_ZOOM] = 1024.0 / parallel_width
    doc.InsertObject(cam)
    doc.GetRenderBaseDraw().SetSceneCamera(cam)
    return cam


class Picture:
    """Linear floating point result of a render."""

    def __init__(self, bitmap, result):
        self.bitmap, self.result = bitmap, result
        self.width = bitmap.GetBw()
        self.rows = {}

    def at(self, x, y):
        if y not in self.rows:
            data = bytearray(self.width * 12)
            self.bitmap.GetPixelCnt(0, y, self.width, memoryview(data), 12, c4d.COLORMODE_RGBf, c4d.PIXELCNT_0)
            self.rows[y] = array.array("f", bytes(data))
        row = self.rows[y]
        return row[3 * x], row[3 * x + 1], row[3 * x + 2]

    def mean(self, x0, y0, x1, y1):
        n, total = 0, [0.0, 0.0, 0.0]
        for y in range(y0, y1):
            for x in range(x0, x1):
                p = self.at(x, y)
                total = [a + b for a, b in zip(total, p)]
                n += 1
        return [t / n for t in total]

    def layer(self, name):
        for i in range(self.bitmap.GetLayerCount()):
            layer = self.bitmap.GetLayerNum(i)
            if layer.GetParameter(c4d.MPBTYPE_NAME) == name:
                child = Picture(layer, self.result)
                child.owner = self      # the layer dies with its bitmap
                return child
        return None

    def save(self, name):
        copy = c4d.bitmaps.BaseBitmap()
        w, h = self.bitmap.GetBw(), self.bitmap.GetBh()
        copy.Init(w, h, 24)
        for y in range(h):
            for x in range(w):
                copy.SetPixel(x, y, *(int(255 * min(max(v, 0.0), 1.0) ** (1 / 2.2) + 0.5) for v in self.at(x, y)))
        copy.Save(os.path.join(OUTPUT, name + ".png"), c4d.FILTER_PNG)


def render(doc, width=64, height=64, samples=64, settings=None, multipass=False):
    data = doc.GetActiveRenderData()
    data[c4d.RDATA_XRES], data[c4d.RDATA_YRES] = width, height
    data[c4d.RDATA_FRAMESEQUENCE] = c4d.RDATA_FRAMESEQUENCE_CURRENTFRAME
    data[c4d.RDATA_FORMATDEPTH] = c4d.RDATA_FORMATDEPTH_32
    data[c4d.RDATA_RENDERENGINE] = RENDERER
    data[c4d.RDATA_MULTIPASS_ENABLE] = multipass
    old = data.GetFirstVideoPost()
    while old:
        following = old.GetNext()
        old.Remove()
        old = following
    post = c4d.documents.BaseVideoPost(RENDERER)
    post[SAMPLES] = samples
    post[ENV_POWER] = 0.0
    for key, value in (settings or {}).items():
        post[key] = value
    data.InsertVideoPost(post)
    if multipass and data.GetFirstMultipass() is None:
        effects = c4d.BaseList2D(c4d.Zmultipass)
        effects[c4d.MULTIPASSOBJECT_TYPE] = c4d.VPBUFFER_ALLPOSTEFFECTS
        data.InsertMultipass(effects)
    bitmap = c4d.bitmaps.MultipassBitmap(width, height, c4d.COLORMODE_RGBf)
    bitmap.AddChannel(True, True)
    result = c4d.documents.RenderDocument(doc, data.GetDataInstance(), bitmap, c4d.RENDERFLAGS_EXTERNAL)
    return Picture(bitmap, result)


def write_test_picture(name, pixels):
    """pixels: rows of (r, g, b), first row at the top."""
    path = os.path.join(OUTPUT, name)
    bitmap = c4d.bitmaps.BaseBitmap()
    bitmap.Init(len(pixels[0]), len(pixels), 24)
    for y, row in enumerate(pixels):
        for x, p in enumerate(row):
            bitmap.SetPixel(x, y, *p)
    bitmap.Save(path, c4d.FILTER_PNG)
    return path


SPACE = maxon.Id("net.spektra.nodespace")
P = "net.spektra.node."


class Graph:
    def __init__(self, doc, material, end="universal"):
        self.graph = material.GetNodeMaterialReference().CreateEmptyGraph(SPACE)
        self.count = 0
        self.end = self.add(end)

    def add(self, name, **values):
        self.count += 1
        with self.graph.BeginTransaction() as t:
            node = self.graph.AddChild("n%d" % self.count, P + name)
            t.Commit()
        self.set(node, **values)
        return node

    def port(self, node, name):
        port = node.GetInputs().FindChild(name)
        if not port.IsValid():
            raise RuntimeError("no port " + name)
        return port

    def set(self, node, **values):
        with self.graph.BeginTransaction() as t:
            for name, value in values.items():
                self.port(node, name).SetDefaultValue(value)      # SetPortValue since 2024.4
            t.Commit()

    def connect(self, source, target, name):
        with self.graph.BeginTransaction() as t:
            source.GetOutputs().FindChild("result").Connect(self.port(target, name))
            t.Commit()
