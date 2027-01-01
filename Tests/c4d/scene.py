"""Stage 4: lights, sky, instances, hair, splines, volumes, motion blur, tags, textures."""
import math

import os

import c4d
import maxon

from testlib import *

GREY = c4d.Vector(0.735357)     # 0.5 linear


def floor_document():
    doc = document()
    m = material(doc, GREY)
    add(doc, c4d.Oplane, m=m, PRIM_PLANE_WIDTH=4000.0, PRIM_PLANE_HEIGHT=4000.0)
    camera(doc, (0, 100, 0), (0, -90, 0), parallel_width=4)
    return doc


def lights():
    # Floor radiance = albedo / pi * irradiance; 100 percent at the default power of 10 means
    # an intensity of 1e5 per steradian for point lights.
    grey = 0.5 / math.pi
    doc = floor_document()
    omni = add(doc, c4d.Olight, (0, 300, 0), LIGHT_TYPE=c4d.LIGHT_TYPE_OMNI)
    omni_value = render(doc).mean(16, 16, 48, 48)[1]
    near("omni light", omni_value / (grey * 1e5 / 300 ** 2), 1.0, 0.01)
    omni[c4d.LIGHT_TYPE] = c4d.LIGHT_TYPE_DISTANT
    omni.SetRelRot(c4d.Vector(0, math.radians(-90), 0))
    near("infinite light", render(doc).mean(16, 16, 48, 48)[1] / 0.5, 1.0, 0.01)
    omni[c4d.LIGHT_TYPE] = c4d.LIGHT_TYPE_SPOT
    omni[c4d.LIGHT_DETAILS_OUTERANGLE] = math.radians(60)
    omni[c4d.LIGHT_DETAILS_INNERANGLE] = math.radians(30)
    near("spot light on its axis", render(doc).mean(16, 16, 48, 48)[1] / omni_value, 1.0, 0.02)
    omni.SetRelRot(c4d.Vector(0, math.radians(-50), 0))
    near("outside the spot cone", render(doc).mean(16, 16, 48, 48)[1], 0.0, 1e-6)
    omni.SetRelRot(c4d.Vector(0, math.radians(-90), 0))
    omni[c4d.LIGHT_TYPE] = c4d.LIGHT_TYPE_AREA
    omni[c4d.LIGHT_AREADETAILS_SIZEX] = omni[c4d.LIGHT_AREADETAILS_SIZEY] = omni[c4d.LIGHT_AREADETAILS_SIZEZ] = 20.0
    values = {}
    for name, shape, area in (("rectangle", c4d.LIGHT_AREADETAILS_SHAPE_RECTANGLE, 400.0),
                              ("disc", c4d.LIGHT_AREADETAILS_SHAPE_DISC, math.pi * 100),
                              ("sphere", c4d.LIGHT_AREADETAILS_SHAPE_SPHERE, math.pi * 100),
                              ("hemisphere", c4d.LIGHT_AREADETAILS_SHAPE_HEMISPHERE, math.pi * 100),
                              ("cube", c4d.LIGHT_AREADETAILS_SHAPE_CUBE, 400.0 * (300 / 290.0) ** 2),
                              ("cylinder", c4d.LIGHT_AREADETAILS_SHAPE_CYLINDER, math.pi * 100 * (300 / 290.0) ** 2)):
        omni[c4d.LIGHT_AREADETAILS_SHAPE] = shape
        value = render(doc, samples=128).mean(16, 16, 48, 48)[1]
        near("area light, " + name, value / (grey * 10 * area / 300 ** 2), 1.0, 0.03)
    ring = c4d.BaseObject(c4d.Ocube)
    ring[c4d.PRIM_CUBE_LEN] = c4d.Vector(20)
    ring.SetRelPos(c4d.Vector(0, 300, 0))
    ring[c4d.ID_BASEOBJECT_VISIBILITY_RENDER] = c4d.OBJECT_OFF
    doc.InsertObject(ring)
    omni[c4d.LIGHT_AREADETAILS_SHAPE] = c4d.LIGHT_AREADETAILS_SHAPE_OBJECT
    omni[c4d.LIGHT_AREADETAILS_OBJECT] = ring
    value = render(doc, samples=128).mean(16, 16, 48, 48)[1]
    near("area light shaped by an object", value / (grey * 10 * 400 * (300 / 290.0) ** 2 / 300 ** 2), 1.0, 0.03)


def sky():
    doc = floor_document()
    camera(doc, (0, 100, 0), (0, 80, 0))
    m = material(doc, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    path = write_test_picture("sky_test.png", [[(0, 0, 255)] * 64] * 16 + [[(255, 0, 0)] * 64] * 16)
    picture(m, c4d.MATERIAL_LUMINANCE_SHADER, path)
    add(doc, c4d.Osky, m=m)
    up = render(doc).mean(24, 24, 40, 40)
    check("sky picture is upright", up[2] > 0.9 and up[0] < 0.05, [round(v, 3) for v in up])
    doc = floor_document()
    camera(doc, (0, 100, 0), (0, 80, 0))
    p = render(doc, settings={ENV_MODE: 1, ENV_POWER: 1.0}).mean(24, 24, 40, 40)
    check("daylight sky is blue", p[2] > 1.3 * p[0] > 0.01, [round(v, 3) for v in p])
    physical = c4d.BaseObject(1011146)
    if physical is not None:
        doc.InsertObject(physical)
        p = render(doc, settings={ENV_POWER: 1.0}).mean(24, 24, 40, 40)
        check("physical sky switches to daylight", p[2] > p[0] > 0, [round(v, 3) for v in p])


def textures():
    doc = document()
    path = write_test_picture("quadrants.png", [[(255, 0, 0)] * 32 + [(0, 255, 0)] * 32] * 32 + [[(0, 0, 255)] * 32 + [(255, 255, 255)] * 32] * 32)
    m = material(doc, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    picture(m, c4d.MATERIAL_LUMINANCE_SHADER, path)
    wall = add(doc, c4d.Oplane, m=m, PRIM_AXIS=c4d.PRIM_AXIS_ZN, PRIM_PLANE_WIDTH=100.0, PRIM_PLANE_HEIGHT=100.0)
    camera(doc, (0, 0, -300), parallel_width=100)
    p = render(doc)
    corners = [p.at(12, 12), p.at(52, 12), p.at(12, 52), p.at(52, 52)]
    wanted = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 1)]
    check("picture orientation", all(abs(a - b) < 0.1 for c, w in zip(corners, wanted) for a, b in zip(c, w)),
          [[round(v, 2) for v in c] for c in corners])
    tag = wall.GetTag(c4d.Ttexture)
    tag[c4d.TEXTURETAG_LENGTHX] = 0.5
    p = render(doc)
    check("texture tiling", p.at(4, 12)[0] > 0.9 and p.at(24, 12)[1] > 0.9 and p.at(36, 12)[0] > 0.9 and p.at(56, 12)[1] > 0.9)
    tag[c4d.TEXTURETAG_LENGTHX] = 1.0
    tag[c4d.TEXTURETAG_OFFSETX] = 0.5
    check("texture offset", render(doc).at(12, 12)[1] > 0.9)

    # A channel shader without a translation is baked.
    noise = c4d.BaseShader(c4d.Xcheckerboard)
    noise[c4d.CHECKERBOARDSHADER_COLOR1] = c4d.Vector(1, 0, 0)
    noise[c4d.CHECKERBOARDSHADER_COLOR2] = c4d.Vector(0, 0, 1)
    baked = material(doc, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    baked.InsertShader(noise)
    baked[c4d.MATERIAL_LUMINANCE_SHADER] = noise
    tag[c4d.TEXTURETAG_MATERIAL] = baked
    p = render(doc).mean(0, 0, 64, 64)
    check("other shaders are baked", 0.35 < p[0] < 0.65 and 0.35 < p[2] < 0.65 and p[1] < 0.02, [round(v, 3) for v in p])

    alpha = material(doc, c4d.Vector(0), MATERIAL_USE_ALPHA=True)
    mask = write_test_picture("mask.png", [[(255, 255, 255)] * 32 + [(0, 0, 0)] * 32] * 64)
    picture(alpha, c4d.MATERIAL_ALPHA_SHADER, mask)
    tag[c4d.TEXTURETAG_MATERIAL] = alpha
    tag[c4d.TEXTURETAG_OFFSETX] = 0.0
    p = render(doc, settings={ENV_POWER: 1.0})
    check("alpha channel cuts out", p.at(12, 32)[1] < 0.1 and p.at(52, 32)[1] > 0.95, (p.at(12, 32)[1], p.at(52, 32)[1]))


def instances():
    doc = document()
    m = material(doc, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    cloner = c4d.BaseObject(1018544)
    cloner[c4d.ID_MG_MOTIONGENERATOR_MODE] = 1        # linear
    cloner[c4d.MG_LINEAR_COUNT] = 5
    cloner[c4d.MG_LINEAR_OBJECT_POSITION] = c4d.Vector(0, 40, 0)
    cube = c4d.BaseObject(c4d.Ocube)
    cube[c4d.PRIM_CUBE_LEN] = c4d.Vector(20)
    assign(cube, m)
    cube.InsertUnder(cloner)
    doc.InsertObject(cloner)
    camera(doc, (0, 80, -500), parallel_width=200)
    pictures = {}
    for name, mode in (("instances", 0), ("render instances", 1), ("multi-instances", 2)):
        cloner[c4d.MGCLONER_VOLUMEINSTANCES_MODE] = mode
        p = render(doc)
        pictures[name] = p
        lit = [p.at(32, y)[1] > 0.9 for y in (6, 19, 32, 45, 57)]
        gaps = [p.at(32, y)[1] < 0.1 for y in (12, 25, 38, 51)]
        check("cloner, " + name, all(lit) and all(gaps), (lit, gaps))


def curves():
    doc = document()
    m = material(doc, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    circle = add(doc, c4d.Osplinecircle, m=m, PRIM_CIRCLE_RADIUS=50.0)
    camera(doc, (0, 0, -300), parallel_width=128)
    check("splines are invisible without a tag", render(doc).at(57, 32)[1] < 0.1)
    tag = circle.MakeTag(OBJECT_TAG)
    tag[1100] = True
    tag[1101] = tag[1102] = 4.0
    p = render(doc)
    check("spline renders as a curve", p.at(57, 32)[1] > 0.9 and p.at(32, 7)[1] > 0.9 and p.at(32, 32)[1] < 0.1,
          (p.at(57, 32)[1], p.at(32, 7)[1], p.at(32, 32)[1]))

    doc = document()
    skin = material(doc, c4d.Vector(0))
    ball = c4d.BaseObject(c4d.Osphere)
    ball[c4d.PRIM_SPHERE_RAD] = 50.0
    ball[c4d.PRIM_SPHERE_PERFECT] = False
    assign(ball, skin)
    doc.InsertObject(ball)
    hair = c4d.BaseObject(c4d.Ohair)
    if hair is None:
        print("hair is not available in this edition")
        return
    hair[c4d.HAIRSTYLE_LINK] = ball
    hair[c4d.HAIRSTYLE_HAIR_COUNT] = 4000
    hair[c4d.HAIRSTYLE_LENGTH] = 30.0
    doc.InsertObject(hair)
    camera(doc, (0, 0, -400), parallel_width=200)
    p = render(doc, 128, 128, 16, settings={ENV_POWER: 1.0})
    p.save("c4d_hair")
    inside = p.mean(54, 54, 74, 74)[1]
    # The ring between radius 55 and 75 is only reached by hair.
    ring = p.mean(20, 60, 28, 68)[1]
    check("hair grows beyond the surface", ring < 0.97, ring)
    check("hair covers the black skin", inside > 0.02, inside)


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


def openvdb():
    """Density and temperature in one file, the way Pyro stores a flame."""
    path = os.path.join(OUTPUT, "c4d_flame.vdb")
    volumes = maxon.BaseArray(maxon.frameworks.volume.VolumeRef)
    volumes.Append(grid_volume("density", 1.0))
    volumes.Append(grid_volume("temperature", 6500.0))
    maxon.frameworks.volume.VolumeToolsInterface.SaveVDBFile(maxon.Url(path), 1.0, volumes, maxon.DataDictionary())
    doc = document()
    loader = c4d.BaseObject(c4d.Ovolumeloader)
    loader[c4d.ID_VOLUMESEQUENCE_PATH] = path
    tag = loader.MakeTag(OBJECT_TAG)
    tag[1200] = 0.02
    tag[1201] = c4d.Vector(0)
    tag[1203] = 1.0
    doc.InsertObject(loader)
    camera(doc, (0, 0, -300), parallel_width=200)
    p = render(doc, samples=256)
    # Black body emission 1 at 6500 K through an absorbing cube of optical depth 2.
    near("flame from an OpenVDB file", p.mean(24, 24, 40, 40)[1], 1 - math.exp(-2), 0.05)
    near("darkness around the flame", p.at(8, 32)[1], 0.0, 0.01)


def volumes():
    doc = document()
    smoke = grid("density", 1.0)
    tag = smoke.MakeTag(OBJECT_TAG)
    tag[1200] = 0.02
    tag[1201] = c4d.Vector(0)
    doc.InsertObject(smoke)
    camera(doc, (0, 0, -300), parallel_width=200)
    p = render(doc, samples=256, settings={ENV_POWER: 1.0})
    near("fog volume follows Beer's law", p.mean(24, 24, 40, 40)[1], math.exp(-0.02 * 100), 0.004)
    near("volume edges, left", p.at(18, 32)[1], math.exp(-2), 0.08)
    near("volume edges, right", p.at(46, 32)[1], math.exp(-2), 0.08)
    near("nothing outside the volume", p.at(12, 32)[1], 1.0, 0.03)


def volume_builder():
    doc = document()
    builder = c4d.BaseObject(c4d.Ovolumebuilder)
    builder.SetRelPos(c4d.Vector(30, 0, 0))
    builder[c4d.ID_VOLUMEBUILDER_VOLUMETYPE] = c4d.ID_VOLUMEBUILDER_FOG
    builder[c4d.ID_VOLUMEBUILDER_GRID_SIZE] = 5.0
    cube = c4d.BaseObject(c4d.Ocube)
    cube[c4d.PRIM_CUBE_LEN] = c4d.Vector(100)
    cube.InsertUnder(builder)
    tag = builder.MakeTag(OBJECT_TAG)
    tag[1200] = 0.05
    tag[1201] = c4d.Vector(0)
    doc.InsertObject(builder)
    camera(doc, (0, 0, -300), parallel_width=200)
    p = render(doc, samples=128, settings={ENV_POWER: 1.0})
    # The cube covers x from -20 to 80, pixels 26 to 57.
    check("volume builder fog", p.at(41, 32)[1] < 0.1, p.at(41, 32)[1])
    near("volume builder, left of the cube", p.mean(16, 28, 22, 36)[1], 1.0, 0.03)
    near("volume builder, right of the cube", p.mean(59, 28, 63, 36)[1], 1.0, 0.03)


def motion():
    doc = document()
    m = material(doc, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    card = add(doc, c4d.Oplane, m=m, PRIM_AXIS=c4d.PRIM_AXIS_ZN, PRIM_PLANE_WIDTH=20.0, PRIM_PLANE_HEIGHT=200.0)
    track = c4d.CTrack(card, c4d.DescID(c4d.DescLevel(c4d.ID_BASEOBJECT_REL_POSITION, c4d.DTYPE_VECTOR, 0),
                                       c4d.DescLevel(c4d.VECTOR_X, c4d.DTYPE_REAL, 0)))
    card.InsertTrackSorted(track)
    curve = track.GetCurve()
    for frame, value in ((0, -40.0), (1, 40.0)):
        key = curve.AddKey(c4d.BaseTime(frame, doc.GetFps()))["key"]
        key.SetInterpolation(curve, c4d.CINTERPOLATION_LINEAR)
        key.SetValue(curve, value)
    camera(doc, (0, 0, -300), parallel_width=128)
    sharp = render(doc)
    check("no motion blur by default", sharp.at(12, 32)[1] > 0.95 and sharp.at(32, 32)[1] < 0.05, (sharp.at(12, 32)[1], sharp.at(32, 32)[1]))
    blurred = render(doc, samples=256, settings={MOTION_BLUR: True, SHUTTER: 1.0})
    # A card of width 20 crossing 80 units covers any point in between a quarter of the time.
    near("motion blur coverage", blurred.mean(28, 28, 36, 36)[1], 0.25, 0.03)


def object_tag():
    doc = floor_document()
    camera(doc, (0, 500, 0), (0, -90, 0), parallel_width=400)
    add(doc, c4d.Olight, (300, 300, 0), LIGHT_TYPE=c4d.LIGHT_TYPE_OMNI)
    m = material(doc, c4d.Vector(1, 0, 0))
    cube = add(doc, c4d.Ocube, (0, 50, 0), m=m, PRIM_CUBE_LEN=c4d.Vector(100))
    p = render(doc)
    shadowed, open_floor = p.at(16, 32)[1], p.at(16, 8)[1]
    check("cube is visible and casts a shadow", p.at(32, 32)[0] > 5 * p.at(32, 32)[1] and shadowed < 0.3 * open_floor, (shadowed, open_floor))
    tag = cube.MakeTag(OBJECT_TAG)
    tag[1000] = False
    p = render(doc)
    check("hidden from the camera, shadow stays", p.at(32, 32)[0] < 2 * p.at(32, 32)[1] + 1e-3 and p.at(16, 32)[1] < 0.5 * open_floor)
    tag[1000] = True
    tag[1002] = False
    p = render(doc)
    check("shadow switched off", p.at(16, 32)[1] > 0.6 * open_floor and p.at(32, 32)[0] > 5 * p.at(32, 32)[1], p.at(16, 32)[1])
    tag[1002] = True
    tag[1003] = 7
    p = render(doc, settings={LAYER: 1})
    check("other render layers are hidden", p.at(32, 32)[0] < 2 * p.at(32, 32)[1] + 1e-3)


def camera_tag():
    doc = document()
    m = material(doc, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    add(doc, c4d.Oplane, (100, 0, 0), m=m, PRIM_AXIS=c4d.PRIM_AXIS_ZN, PRIM_PLANE_WIDTH=200.0, PRIM_PLANE_HEIGHT=400.0)
    cam = camera(doc, (0, 0, -400))
    cam[c4d.CAMERAOBJECT_TARGETDISTANCE] = 100.0
    sharp = render(doc)
    tag = cam.MakeTag(CAMERA_TAG)
    tag[1000] = True
    tag[1001] = 0.2
    soft = render(doc, samples=128)
    check("depth of field softens the edge", sharp.at(28, 32)[1] < 0.02 and 0.05 < soft.at(30, 32)[1] < 0.6, (sharp.at(28, 32)[1], soft.at(30, 32)[1]))
    tag[1000] = False
    tag[1101] = 0.25
    near("imager exposure", render(doc).at(50, 32)[1], 0.25, 0.01)
    tag[1101] = 1.0
    tag[1200] = 0.5
    glow = render(doc)
    check("bloom spreads light", glow.at(28, 32)[1] > 0.02, glow.at(28, 32)[1])


def generators():
    # A sphere that a generator works on is not drawn itself, "Render Perfect" or not.
    doc = document()
    camera(doc, (0, 0, -300), parallel_width=200)
    glow = material(doc, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    cut = add(doc, c4d.Oboole, m=glow)
    cut[c4d.BOOLEOBJECT_TYPE] = c4d.BOOLEOBJECT_TYPE_SUBTRACT
    ball, box = c4d.BaseObject(c4d.Osphere), c4d.BaseObject(c4d.Ocube)
    ball[c4d.PRIM_SPHERE_RAD] = 60.0
    box[c4d.PRIM_CUBE_LEN] = c4d.Vector(200)
    box.SetRelPos(c4d.Vector(100, 0, 0))
    box.InsertUnder(cut)
    ball.InsertUnder(cut)
    for perfect in (True, False):
        ball[c4d.PRIM_SPHERE_PERFECT] = perfect
        ball.Message(c4d.MSG_UPDATE)
        name = "perfect" if perfect else "faceted"
        picture = render(doc)
        near("half of a %s sphere is left" % name, picture.mean(20, 28, 28, 36)[1], 1.0, 0.01)
        near("the %s sphere itself is hidden" % name, picture.mean(36, 28, 44, 36)[1], 0.0, 1e-6)


for test in (lights, sky, textures, instances, curves, volumes, openvdb, volume_builder, motion, object_tag, camera_tag, generators):
    print("[%s]" % test.__name__)
    try:
        test()
    except Exception as error:
        import traceback
        traceback.print_exc()
        check(test.__name__ + " finished", False, error)
finish()
