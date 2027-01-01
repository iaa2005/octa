"""The fog object of Octane with OpenVDB files. Without Octane it is made by writing its number into a saved document."""
import math
import os
import struct

import c4d
import maxon

from testlib import *
from octane_data import find

VOLUME, BLACK_BODY = 1035792, 1029641


def grid_volume(name, value):
    """10 x 10 x 10 voxels of 10 units, centred on the origin."""
    volume = maxon.frameworks.volume.VolumeToolsInterface.CreateNewFloat32Volume(0.0)
    volume.SetGridClass(c4d.GRIDCLASS_FOG)
    volume.SetGridName(name)
    placement = maxon.Matrix(maxon.Vector(0), maxon.Vector(10, 0, 0), maxon.Vector(0, 10, 0), maxon.Vector(0, 0, 10))
    placement.off = maxon.Vector(-45, -45, -45)      # the constructor of 2024.2 drops the offset
    volume.SetGridTransform(placement)
    access = maxon.frameworks.volume.GridAccessorInterface.Create(maxon.Float32)
    access.InitWithWriteAccess(volume)
    for z in range(10):
        for y in range(10):
            for x in range(10):
                access.SetValue(maxon.IntVector32(x, y, z), value)
    return volume


def grid(name, value):
    op = c4d.BaseObject(c4d.Ovolume)
    op.SetVolume(grid_volume(name, value))
    return op


def patched(doc, replacements, name):
    path = os.path.join(OUTPUT, name)
    c4d.documents.SaveDocument(doc, path, c4d.SAVEDOCUMENTFLAGS_DONTADDTORECENTLIST, c4d.FORMAT_C4DEXPORT)
    with open(path, "rb") as file:
        content = file.read()
    for old, new in replacements:
        content = content.replace(struct.pack(">i", old), struct.pack(">i", new))
    with open(path, "wb") as file:
        file.write(content)
    loaded = c4d.documents.LoadDocument(path, c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
    loaded[c4d.DOCUMENT_COLOR_MANAGEMENT] = c4d.DOCUMENT_COLOR_MANAGEMENT_BASIC
    return loaded


def fog(path, values, frame=0, emission=None):
    """A fog object, made from a null."""
    doc = document()
    null = c4d.BaseObject(c4d.Onull)
    data = null.GetDataInstance()
    for key in (1000, 1001, 1002, 1003):
        data.RemoveData(key)
    data.SetInt32(10031, 2)
    data.SetFilename(10003, path)
    data.SetInt32(10011, 2)                 # centimetres
    for key, value in values.items():
        data[key] = value
    if emission:
        null.InsertShader(emission)
        data.SetLink(10006, emission)
    null.SetName("fog")
    doc.InsertObject(null)
    doc = patched(doc, [(c4d.Onull, VOLUME)], "fog.c4d")
    doc.SetTime(c4d.BaseTime(frame, doc.GetFps()))
    return doc


def save(name, *grids):
    path = os.path.join(OUTPUT, name)
    volumes = maxon.BaseArray(maxon.frameworks.volume.VolumeRef)
    for title, value in grids:
        volumes.Append(grid_volume(title, value))
    maxon.frameworks.volume.VolumeToolsInterface.SaveVDBFile(maxon.Url(path), 1.0, volumes, maxon.DataDictionary())
    return path


def look(doc, power=1.0):
    camera(doc, (0, 0, -300), parallel_width=200)
    return render(doc, samples=256, settings={ENV_MODE: 0, ENV_COLOR: c4d.Vector(1), ENV_POWER: power, DENOISER: 0})


def generated():
    settings = {10031: 1, 10000: c4d.Vector(100), 10021: 0.0, 10033: 2.0, 10044: 1, 10045: 1.0}
    image = look(fog("", settings))
    near("generated fog fills one metre", image.mean(24, 24, 40, 40)[1], math.exp(-1), 0.03)
    near("outside the box", image.at(10, 32)[1], 1.0, 0.03)
    soft = look(fog("", {**settings, 10010: 0.4}))
    check("feather fades the boundary", soft.at(18, 32)[1] > image.at(18, 32)[1] + 0.15, soft.at(18, 32))


def smoke():
    path = save("fog_0001.vdb", ("density", 1.0))
    doc = fog(path, {})
    found = doc.GetFirstObject()
    check("a fog object can be made", found is not None and found.GetType() == VOLUME, found)
    image = look(doc)
    # Absorption and scattering are one per metre each, the cube is one metre deep.
    centre, edge = image.mean(24, 24, 40, 40)[1], image.at(12, 32)[1]
    near("nothing around it", edge, 1.0, 0.03)
    check("it takes light away", math.exp(-2) < centre < 0.6, centre)
    thin = look(fog(path, {10020: 0.5, 10021: 0.0})).mean(24, 24, 40, 40)[1]
    near("absorption alone follows Beer's law", thin, math.exp(-0.5), 0.02)
    large = look(fog(path, {10011: 3, 10020: 0.1, 10021: 0.0})).at(4, 4)[1]
    near("the unit of the file counts", large, math.exp(-0.1 * 8), 0.03)     # the camera is 2 m inside


def fire():
    source, m, shader = find(BLACK_BODY)
    if not m:
        print("no scene with a black body")
        return
    path = save("flame.vdb", ("density", 1.0), ("temperature", 0.7))

    def brightness(kelvin, scale):
        body = shader.GetClone()
        data = body.GetDataInstance()
        for key in (2023, 2024):
            data.RemoveData(key)
        data[2020], data[2021] = kelvin, 100.0
        return look(fog(path, {10020: 5.0, 10021: 0.0, 10022: scale}, emission=body), power=0.0).mean(24, 24, 40, 40)
    warm, strong = brightness(2000.0, 1.0), brightness(2000.0, 2.0)
    check("fire shines", warm[1] > 0.1, warm)
    check("and is orange at 2000 kelvin", warm[0] > 2 * warm[1] > 4 * warm[2], warm)
    near("twice as bright at twice the scale", strong[0] / warm[0], 2.0, 0.05)


def sequence():
    save("fog_0002.vdb", ("density", 3.0))
    path = os.path.join(OUTPUT, "fog_0001.vdb")
    settings = {10020: 0.5, 10021: 0.0, 10013: 1, 10014: 2, 10015: 4, 10032: True}
    near("the file of a frame", look(fog(path, settings, frame=2)).mean(24, 24, 40, 40)[1], math.exp(-1.5), 0.02)
    near("starts again at the end", look(fog(path, settings, frame=3)).mean(24, 24, 40, 40)[1], math.exp(-0.5), 0.02)


def missing():
    doc = fog(os.path.join(OUTPUT, "no such file.vdb"), {})
    near("a missing file leaves an empty room", look(doc).mean(24, 24, 40, 40)[1], 1.0, 0.01)


def steps():
    for test in (smoke, fire, sequence, missing, generated):
        print("-- " + test.__name__)
        try:
            test()
        except Exception as error:
            import traceback
            traceback.print_exc()
            check(test.__name__ + " finished", False, error)
        yield 0.01
    finish()
