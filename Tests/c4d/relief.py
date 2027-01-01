"""Octane relief matrix. Run with SPEKTRA_OCTANE_SCENES as for octane_data.
Clone serialized nodes only. No Octane plugin is needed.
"""
import array
import glob
import os

import c4d
from testlib import *
from octane_data import SCENES, shaders

IMAGE, NOISE, TURB, MARBLE = 1029508, 1033698, 1029522, 1029523
RAMP, CORRECT, MUL, ADD, MIX, INV = 1029513, 1029512, 1029516, 1038877, 1029505, 1029514
TRANSFORM, PROJECT, DISPLACE, RGB = 1030961, 1031460, 1031901, 1029504


def fixtures():
    needed = {IMAGE, NOISE, TURB, MARBLE, RAMP, CORRECT, MUL, ADD, MIX, INV, TRANSFORM, PROJECT, DISPLACE, RGB}
    bank = {}
    owners = []
    for folder in ("direct", "nature", "The*", "../ships", "*"):
        for path in sorted(glob.glob(os.path.join(SCENES, folder, "**", "*.c4d"), recursive=True)):
            doc = c4d.documents.LoadDocument(path, c4d.SCENEFILTER_MATERIALS)
            if not doc:
                continue
            for m in doc.GetMaterials():
                if m.GetType() != 1029501:
                    continue
                for node in shaders(m.GetFirstShader()):
                    if node.GetType() in needed:
                        owners.append(doc)
                        bank[node.GetType()] = node
                        needed.remove(node.GetType())
                        bank[0] = m
            if not needed:
                return owners, bank
    raise RuntimeError("Missing serialized shaders %s" % needed)


def matrix(bank, mode, ramp, normal, linear):
    doc = document()
    camera(doc, (0, 0, -300), parallel_width=80)
    cases = ("flat", "picture", "normal", "bitmap", "linear", "both", NOISE, TURB, MARBLE, RAMP, CORRECT, MUL, ADD, MIX, INV)
    for i, case in enumerate(cases):
        mat = bank[0].GetClone()
        doc.InsertMaterial(mat)
        d = mat.GetDataInstance()
        for key in (2517, 2524, 2533, 2539, 2542, 2545, 2557, 2560, 2580):
            d.RemoveData(key)
        d[2509] = 2510
        d[2569] = d[2570] = d[2578] = True

        def node(kind, values):
            shader = bank[kind].GetClone()
            mat.InsertShader(shader)
            data = shader.GetDataInstance()
            for key, value in values.items():
                if isinstance(value, c4d.BaseShader):
                    data.SetLink(key, value)
                elif value is None:
                    data.RemoveData(key)
                else:
                    data[key] = value
            return shader

        def texture(kind, path=ramp, gamma=1.0):
            tr, proj = {IMAGE: (1110, 1111), NOISE: (1223, 1224), TURB: (1228, 1231), MARBLE: (1130, 1135)}[kind]
            values = {tr: None, proj: None}
            if kind == IMAGE:
                values.update({1100: path, 1102: gamma, 1104: False, 1109: 1.0})
            if mode == "transform":
                values[tr] = node(TRANSFORM, {1269: 0.4, 1275: True, 1268: 30.0})
            if isinstance(mode, int):
                values[proj] = node(PROJECT, {1360: mode, 1361: 1, 1372: 0.15, 1389: True})
            return node(kind, values)

        if case in ("picture", "both"):
            d.SetLink(2539, texture(IMAGE))
        if case in ("normal", "both", "linear"):
            d.SetLink(2542, texture(IMAGE, linear if case == "linear" else normal, 1.0 if case == "linear" else 2.2))
        if case == "bitmap":
            bitmap = c4d.BaseShader(c4d.Xbitmap)
            bitmap[c4d.BITMAPSHADER_FILENAME] = normal
            mat.InsertShader(bitmap)
            d.SetLink(2542, bitmap)
        if isinstance(case, int):
            src = texture(case if case in (TURB, MARBLE) else NOISE)
            if case in (MUL, ADD, MIX):
                half = node(RGB, {1200: c4d.Vector(0.5)})
                src = node(case, {1130: None, 1131: src, 1132: half, 1133: 0.5} if case == MIX else {1140: src, 1141: half})
            elif case in (RAMP, CORRECT, INV):
                src = node(case, {{RAMP: 1130, CORRECT: 1050, INV: 1110}[case]: src})
            d.SetLink(2539, src)
        pos = (20 * (i % 4) - 30, 30 - 20 * (i // 4), 0)
        if mode == "sphere":
            op = add(doc, c4d.Osphere, pos, m=mat, PRIM_SPHERE_RAD=9.5)
        else:
            op = add(doc, c4d.Oplane, pos, m=mat, PRIM_AXIS=c4d.PRIM_AXIS_ZN, PRIM_PLANE_WIDTH=19.0, PRIM_PLANE_HEIGHT=19.0)
        if mode == "tile":
            op.GetTag(c4d.Ttexture)[c4d.TEXTURETAG_LENGTHX] = 0.5
        if mode == "displaced":
            d.SetLink(2580, node(DISPLACE, {2050: texture(IMAGE), 2051: 8, 2052: 0.5}))

    pic = render(doc, 128, 128, 2, {1020: 2, 1026: 11, 1028: True, 1046: False})
    samples = {}
    for i, case in enumerate(cases):
        values = [pic.at(i % 4 * 32 + x, i // 4 * 32 + y) for x in range(8, 24) for y in range(8, 24)]
        samples[case] = values
        # Flat tangent normal encodes as (.5,.5,1). A slope changes at least one lateral component.
        delta = max(abs(c - 0.5) for v in values for c in v[:2])
        check("%s %s" % (mode, case), delta < 1e-5 if case == "flat" else delta > 1e-6, delta)
    for case in ("bitmap", "normal", "linear"):
        near("raw direction " + case, samples[case][0][0], 0.8, 0.01)
    check("both slopes contribute", any(abs(a[0] - b[0]) > 1e-5 for a, b in zip(samples["normal"], samples["both"])))
    return samples


def steps():
    owners, bank = fixtures()
    ramp = write_test_picture("relief_ramp.png", [[(i * 17,) * 3 for i in range(16)]] * 16)
    normal = write_test_picture("relief_normal.png", [[(204, 128, 230)] * 4] * 4)
    linear = os.path.join(OUTPUT, "relief_linear.exr")
    bitmap = c4d.bitmaps.BaseBitmap()
    bitmap.Init(4, 4, 96)
    row = array.array("f", [0.8, 0.5, 0.9] * 4)
    for y in range(4):
        bitmap.SetPixelCnt(0, y, 4, memoryview(row), 12, c4d.COLORMODE_RGBf, c4d.PIXELCNT_NONE)
    check("write linear file", bitmap.Save(linear, c4d.FILTER_EXR) == c4d.IMAGERESULT_OK)
    for mode in ("plane", "sphere", "displaced", "tile", "transform", 0, 1, 2, 3, 4, 5, 6):
        samples = matrix(bank, mode, ramp, normal, linear)
        if mode == "plane":
            baseline = samples
            near("unit ramp over 19 cm", samples["picture"][0][0], 0.5 - 0.5 * 16 / (15 * 19), 0.003)
        elif mode in ("tile", "transform"):
            for key in ("picture", NOISE, MARBLE, TURB):
                change = max(abs(a[0] - b[0]) for a, b in zip(samples[key], baseline[key]))
                check("placement changes %s %s" % (mode, key), change > 1e-4, change)
        yield 0.01
    finish()
