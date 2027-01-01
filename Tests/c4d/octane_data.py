"""Shaders of Octane inside .c4d files. They exist only in files saved with Octane, so this needs scenes in Library/octane_scenes."""
import glob
import os

import c4d

from testlib import *
from octane_parts import card

SCENES = os.environ.get("SPEKTRA_OCTANE_SCENES") or os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "Library", "octane_scenes")
COLOR_CORRECTION, DIRT = 1029512, 1029975
DIFFUSE_TYPE, TYPE, DIFFUSE, SPECULAR = 2510, 2509, 2517, 2522


def shaders(shader):
    while shader:
        yield shader
        yield from shaders(shader.GetDown())
        shader = shader.GetNext()


def find(kind):
    """A material and its shader of this kind, together with the document that owns them."""
    for path in sorted(glob.glob(os.path.join(SCENES, "direct", "*.c4d"))) + sorted(glob.glob(os.path.join(SCENES, "**", "*.c4d"), recursive=True)):
        source = c4d.documents.LoadDocument(path, c4d.SCENEFILTER_MATERIALS)
        for m in source.GetMaterials() if source else []:
            if m.GetType() == 1029501:
                for shader in shaders(m.GetFirstShader()):
                    if shader.GetType() == kind:
                        return source, m, shader
    return None, None, None


def diffuse_only(doc, m, shader):
    """The material with nothing but this shader in its diffuse colour."""
    clone = m.GetClone()
    doc.InsertMaterial(clone)
    data = clone.GetDataInstance()
    for channel in (2533, 2539, 2542, 2557, 2560, 2580, 2524):
        data.RemoveData(channel)
    data.SetInt32(TYPE, DIFFUSE_TYPE)
    copy = shader.GetClone()
    clone.InsertShader(copy)
    data.SetBool(2563, True)
    data.SetLink(DIFFUSE, copy)
    return clone, copy


def view(doc, samples=32):
    camera(doc, (0, 0, -300), parallel_width=20)
    settings = {ENV_MODE: 0, ENV_COLOR: c4d.Vector(1), ENV_POWER: 1.0, DENOISER: 0}
    return sum(render(doc, 32, 32, samples, settings).mean(8, 8, 24, 24)) / 3


def color_correction():
    source, m, shader = find(COLOR_CORRECTION)
    if not m:
        print("no scene with a colour correction")
        return
    levels = {}
    for name, values in (("plain", {}), ("gamma", {1055: 0.5}), ("brightness", {1057: 2.0}), ("scale", {1053: 2.0})):
        doc = document()
        clone, copy = diffuse_only(doc, m, shader)
        grey = c4d.BaseShader(c4d.Xcolor)
        grey[c4d.COLORSHADER_COLOR] = c4d.Vector(0.5)
        copy.InsertShader(grey)
        data = copy.GetDataInstance()
        data.SetLink(1050, grey)
        for key, value in {1051: 0, 1053: 1.0, 1055: 1.0, 1057: 1.0, 1058: 0.0, 1059: 1.0, 1060: 0.001, **values}.items():
            data[key] = value
        card(doc, clone, size=400)
        levels[name] = view(doc)
    plain = levels["plain"]
    check("grey shows", 0.1 < plain < 0.6, plain)
    near("gamma is an exponent", levels["gamma"], plain ** 0.5, 0.02)
    near("brightness multiplies", levels["brightness"], 2 * plain, 0.02)
    near("so does its scale", levels["scale"], 2 * plain, 0.02)


def dirt():
    source, m, shader = find(DIRT)
    if not m:
        print("no scene with dirt")
        return
    levels = {}
    for radius in (0.1, 3.0):
        doc = document()
        clone, copy = diffuse_only(doc, m, shader)
        data = copy.GetDataInstance()
        for key, value in {1240: 1.0, 1241: 0.0, 1242: radius, 1243: 0, 1244: 0.0}.items():
            data[key] = value
        card(doc, clone, size=400)
        # A wall 40 cm beside the spot that is seen.
        add(doc, c4d.Ocube, (50, 0, -200), m=material(doc, c4d.Vector(0.0)), PRIM_CUBE_LEN=c4d.Vector(20, 400, 400))
        levels[radius] = view(doc, 128)
    check("a radius of 10 cm does not reach the wall, 3 m does", levels[3.0] < 0.93 * levels[0.1], levels)


def steps():
    for test in (color_correction, dirt):
        print("-- " + test.__name__)
        try:
            test()
        except Exception as error:
            import traceback
            traceback.print_exc()
            check(test.__name__ + " finished", False, error)
        yield 0.01
    finish()
