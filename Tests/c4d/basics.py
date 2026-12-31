"""Renders a scene through the plugin inside Cinema 4D and checks the picture.

  c4dpy.exe Tests/c4d_render_test.py g_additionalModulePath=<build>/plugin/Release

Pictures are written to SPEKTRA_TEST_OUTPUT as c4d_test_basic.png and c4d_test_ocio.png.
"""
import os
import sys

import c4d

RENDERER = 1000001
SAMPLES, DEPTH, ENVIRONMENT_POWER = 1000, 1001, 1004
WIDTH, HEIGHT = 640, 360
BAKE_VIEW_TRANSFORM = 5220  # RDATA_BAKE_OCIO_VIEW_TRANSFORM_RENDER


def material(doc, color, transparent=False, luminance=False):
    m = c4d.BaseMaterial(c4d.Mmaterial)
    m[c4d.MATERIAL_COLOR_COLOR] = color
    if transparent:
        m[c4d.MATERIAL_USE_COLOR] = False
        m[c4d.MATERIAL_USE_TRANSPARENCY] = True
        m[c4d.MATERIAL_TRANSPARENCY_REFRACTION] = 1.5
    if luminance:
        m[c4d.MATERIAL_USE_COLOR] = False
        m[c4d.MATERIAL_USE_LUMINANCE] = True
        m[c4d.MATERIAL_LUMINANCE_COLOR] = color
    doc.InsertMaterial(m)
    return m


def assign(op, m, selection=""):
    tag = op.MakeTag(c4d.Ttexture)
    tag[c4d.TEXTURETAG_MATERIAL] = m
    tag[c4d.TEXTURETAG_RESTRICTION] = selection
    return tag


def build(ocio):
    doc = c4d.documents.BaseDocument()
    doc[c4d.DOCUMENT_COLOR_MANAGEMENT] = (
        c4d.DOCUMENT_COLOR_MANAGEMENT_OCIO if ocio else c4d.DOCUMENT_COLOR_MANAGEMENT_BASIC)

    floor = c4d.BaseObject(c4d.Oplane)
    floor[c4d.PRIM_PLANE_WIDTH] = floor[c4d.PRIM_PLANE_HEIGHT] = 3000
    assign(floor, material(doc, c4d.Vector(0.7)))
    doc.InsertObject(floor)

    glass = c4d.BaseObject(c4d.Osphere)
    glass[c4d.PRIM_SPHERE_RAD] = 100
    glass[c4d.PRIM_SPHERE_SUB] = 64
    glass.SetRelPos(c4d.Vector(-240, 100, 0))
    glass.MakeTag(c4d.Tphong)
    assign(glass, material(doc, c4d.Vector(1), transparent=True))
    doc.InsertObject(glass)

    # Editable cube: red, with the polygons of a selection in green.
    cube = c4d.PolygonObject(8, 6)
    s = 90
    cube.SetAllPoints([c4d.Vector(x, y, z) for x, y, z in (
        (-s, -s, -s), (-s, s, -s), (s, s, -s), (s, -s, -s), (-s, -s, s), (-s, s, s), (s, s, s), (s, -s, s))])
    for i, p in enumerate(((0, 1, 2, 3), (3, 2, 6, 7), (7, 6, 5, 4), (4, 5, 1, 0), (1, 5, 6, 2), (4, 0, 3, 7))):
        cube.SetPolygon(i, c4d.CPolygon(*p))
    selection = c4d.SelectionTag(c4d.Tpolygonselection)
    selection.SetName("top")
    selection.GetBaseSelect().Select(4)
    cube.InsertTag(selection)
    # The last tag has priority, and MakeTag inserts in front.
    assign(cube, material(doc, c4d.Vector(0.1, 0.8, 0.1)), "top")
    assign(cube, material(doc, c4d.Vector(0.8, 0.1, 0.1)))
    cube.SetRelPos(c4d.Vector(0, 90, 0))
    cube.Message(c4d.MSG_UPDATE)
    doc.InsertObject(cube)

    # A render instance of the cube and a hidden object that must not show up.
    instance = c4d.BaseObject(c4d.Oinstance)
    instance[c4d.INSTANCEOBJECT_LINK] = cube
    instance[c4d.INSTANCEOBJECT_RENDERINSTANCE_MODE] = c4d.INSTANCEOBJECT_RENDERINSTANCE_MODE_SINGLEINSTANCE
    instance.SetRelPos(c4d.Vector(250, 90, 0))
    doc.InsertObject(instance)
    hidden = c4d.BaseObject(c4d.Ocube)
    hidden.SetRelScale(c4d.Vector(20))
    hidden[c4d.ID_BASEOBJECT_VISIBILITY_RENDER] = c4d.OBJECT_OFF
    doc.InsertObject(hidden)

    light = c4d.BaseObject(c4d.Olight)
    light[c4d.LIGHT_TYPE] = c4d.LIGHT_TYPE_AREA
    light[c4d.LIGHT_AREADETAILS_SHAPE] = c4d.LIGHT_AREADETAILS_SHAPE_RECTANGLE
    light.SetRelPos(c4d.Vector(-150, 500, -300))
    light.SetRelRot(c4d.Vector(0, c4d.utils.DegToRad(-65), 0))
    doc.InsertObject(light)

    camera = c4d.BaseObject(c4d.Ocamera)
    camera.SetRelPos(c4d.Vector(0, 330, -900))
    camera.SetRelRot(c4d.Vector(0, c4d.utils.DegToRad(-15), 0))
    doc.InsertObject(camera)
    doc.GetRenderBaseDraw().SetSceneCamera(camera)

    data = doc.GetActiveRenderData()
    data[c4d.RDATA_XRES], data[c4d.RDATA_YRES] = WIDTH, HEIGHT
    data[c4d.RDATA_FRAMESEQUENCE] = c4d.RDATA_FRAMESEQUENCE_CURRENTFRAME
    data[c4d.RDATA_FORMATDEPTH] = c4d.RDATA_FORMATDEPTH_8
    data[c4d.RDATA_RENDERENGINE] = RENDERER
    if c4d.plugins.FindPlugin(RENDERER, c4d.PLUGINTYPE_VIDEOPOST) is None:
        raise RuntimeError("the Octa renderer is not registered")
    video_post = c4d.documents.BaseVideoPost(RENDERER)
    video_post[SAMPLES] = 96
    video_post[ENVIRONMENT_POWER] = 0.35
    data.InsertVideoPost(video_post)
    return doc, data


def polygons_face_outwards():
    """The engine takes cross(b - a, c - a) as the front side; Cinema 4D has to agree."""
    doc = c4d.documents.BaseDocument()
    cube = c4d.BaseObject(c4d.Ocube)
    doc.InsertObject(cube)
    doc.ExecutePasses(None, True, True, True, c4d.BUILDFLAGS_NONE)
    mesh = cube.GetCache()
    points = mesh.GetAllPoints()
    return all((points[p.b] - points[p.a]).Cross(points[p.c] - points[p.a]).Dot(points[p.a] + points[p.c]) > 0
               for p in mesh.GetAllPolygons())


def flat_colour(ocio, engine, deep, bake):
    """Pixel of a self-illuminated wall, which every renderer has to reproduce identically."""
    doc = c4d.documents.BaseDocument()
    doc[c4d.DOCUMENT_COLOR_MANAGEMENT] = (
        c4d.DOCUMENT_COLOR_MANAGEMENT_OCIO if ocio else c4d.DOCUMENT_COLOR_MANAGEMENT_BASIC)
    wall = c4d.BaseObject(c4d.Oplane)
    wall[c4d.PRIM_AXIS] = c4d.PRIM_AXIS_ZN
    wall[c4d.PRIM_PLANE_WIDTH] = wall[c4d.PRIM_PLANE_HEIGHT] = 5000
    paint = material(doc, c4d.Vector(0.6, 0.4, 0.25), luminance=True)
    paint[c4d.MATERIAL_USE_REFLECTION] = False
    assign(wall, paint)
    doc.InsertObject(wall)
    camera = c4d.BaseObject(c4d.Ocamera)
    camera.SetRelPos(c4d.Vector(0, 0, -500))
    doc.InsertObject(camera)
    doc.GetRenderBaseDraw().SetSceneCamera(camera)
    data = doc.GetActiveRenderData()
    data[c4d.RDATA_XRES] = data[c4d.RDATA_YRES] = 64
    data[c4d.RDATA_FRAMESEQUENCE] = c4d.RDATA_FRAMESEQUENCE_CURRENTFRAME
    data[c4d.RDATA_RENDERENGINE] = engine
    if bake is not None:
        data.GetDataInstance()[BAKE_VIEW_TRANSFORM] = bake
    data[c4d.RDATA_FORMATDEPTH] = c4d.RDATA_FORMATDEPTH_32 if deep else c4d.RDATA_FORMATDEPTH_8
    if engine == RENDERER:
        video_post = c4d.documents.BaseVideoPost(RENDERER)
        video_post[SAMPLES] = 512
        video_post[ENVIRONMENT_POWER] = 0.0
        data.InsertVideoPost(video_post)
    bitmap = c4d.bitmaps.MultipassBitmap(64, 64, c4d.COLORMODE_RGBf if deep else c4d.COLORMODE_RGB)
    c4d.documents.RenderDocument(doc, data.GetDataInstance(), bitmap, c4d.RENDERFLAGS_EXTERNAL)
    pixels = [bitmap.GetPixel(x, y) for x in range(8, 56) for y in range(8, 56)]
    return [sum(p[c] for p in pixels) / len(pixels) for c in range(3)]


def render(ocio):
    doc, data = build(ocio)
    bitmap = c4d.bitmaps.MultipassBitmap(WIDTH, HEIGHT, c4d.COLORMODE_RGB)
    result = c4d.documents.RenderDocument(doc, data.GetDataInstance(), bitmap, c4d.RENDERFLAGS_EXTERNAL)
    path = os.path.join(os.environ.get("SPEKTRA_TEST_OUTPUT", os.getcwd()), "c4d_test_%s.png" % ("ocio" if ocio else "basic"))
    bitmap.Save(path, c4d.FILTER_PNG)
    return result, lambda x, y: bitmap.GetPixel(x, y)


def main():
    checks = {"polygons face outwards": polygons_face_outwards()}
    for ocio in (False, True):
        for deep, bake in ((False, None), (True, None), (False, False), (True, True)):
            reference = flat_colour(ocio, c4d.RDATA_RENDERENGINE_STANDARD, deep, bake)
            ours = flat_colour(ocio, RENDERER, deep, bake)
            print("flat colour, Standard:", reference, "Octa:", ours)
            checks["%s, %d bit, bake %s: colour matches Standard" % ("ocio" if ocio else "basic", 32 if deep else 8, bake)] = (
                sum(reference) > 30 and max(abs(a - b) for a, b in zip(reference, ours)) < 3)
        result, pixel = render(ocio)
        # Cinema 4D's own renderer leaves the background black and shows a dark sphere.
        sky, glass, beside_glass = pixel(20, 40), pixel(157, 215), pixel(40, 215)
        floor, front, top, instance = pixel(560, 340), pixel(320, 200), pixel(320, 120), pixel(500, 200)
        name = "ocio: " if ocio else "basic: "
        print(name, "sky", sky, "glass", glass, "beside", beside_glass, "floor", floor, "front", front, "top", top, "instance", instance)
        checks[name + "render succeeds"] = result == c4d.RENDERRESULT_OK
        checks[name + "environment is visible"] = max(sky) - min(sky) < 12 and min(sky) > 60
        # A solid glass ball shows the bright sky upside down, in front of the darker floor.
        checks[name + "glass shows the inverted sky"] = sum(glass) > 1.2 * sum(beside_glass)
        checks[name + "cube front is red"] = front[0] > 2 * front[1]
        checks[name + "selection on top is green"] = top[1] > 1.5 * top[0]
        checks[name + "instance front is red"] = instance[0] > 2 * instance[1]
        checks[name + "floor is grey"] = max(floor) - min(floor) < 40
    for name, passed in checks.items():
        print(("ok      " if passed else "FAILED  ") + name)
    print("RESULT", "PASSED" if all(checks.values()) else "FAILED")


if __name__ == "__main__":
    main()
