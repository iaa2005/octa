"""Opens Octane scenes in Cinema 4D and compares with the engine's own import.

Needs room.orbx and room.raw in the output folder:
    spektra_tests "octane round trip"      leaves %TEMP%/spektra_octane_tests/room.orbx
    spektra_octane room.orbx 0 room.raw 256 160
"""
import c4d

from octanelib import *
from testlib import *

doc = open_scene("room.orbx")
if doc:
    names = [o.GetName() for o in doc.GetObjects()]
    check("objects and materials", len(names) == 7 and len(doc.GetMaterials()) == 6, (names, len(doc.GetMaterials())))
    check("materials are nodes", all(m.GetNodeMaterialReference().HasSpace(maxon.Id("net.spektra.nodespace")) for m in doc.GetMaterials()))
    tag = next(o for o in doc.GetObjects() if o.GetType() == c4d.Ocamera).GetTag(CAMERA_TAG)
    near("exposure", tag[CAMERA_EXPOSURE], 1.25, 1e-4)
    tag[CAMERA_IMAGER] = False
    p = render_opened(doc, 160, 100, 256)
    p.save("c4d_octane_room")
    compare("same picture as the engine", p, engine_picture("room.raw", 160), 160, 100, 0.03)
    # Through a Cinema 4D file and back.
    path = os.path.join(OUTPUT, "c4d_octane.c4d")
    c4d.documents.SaveDocument(doc, path, c4d.SAVEDOCUMENTFLAGS_DONTADDTORECENTLIST, c4d.FORMAT_C4DEXPORT)
    again = c4d.documents.LoadDocument(path, c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
    check("saved document opens", again is not None)
    if again:
        compare("node materials survive saving", render_opened(again, 160, 100, 256), engine_picture("room.raw", 160), 160, 100, 0.03)


if doc:
    again = export(doc, "c4d_export_room.orbx")
    if again:
        without_imager(again)
        compare("octane, cinema, octane, cinema", render_opened(again, 160, 100, 256), engine_picture("room.raw", 160), 160, 100, 0.03)

# A scene made in Cinema 4D: generators, a cloner, both kinds of materials, lamps and a picture sky.
pixels = write_test_picture("c4d_export.png", [[(230, 60, 40), (40, 200, 60)], [(50, 70, 220), (230, 210, 50)]])
native = document()
floor = material(native, c4d.Vector(0.7))
picture(floor, c4d.MATERIAL_COLOR_SHADER, pixels)
add(native, c4d.Oplane, (0, 0, 0), m=floor, PRIM_PLANE_WIDTH=600.0, PRIM_PLANE_HEIGHT=600.0)
glass = material(native, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_TRANSPARENCY=True, MATERIAL_TRANSPARENCY_REFRACTION=1.5)
add(native, c4d.Osphere, (-120, 40, -60), m=glass, PRIM_SPHERE_RAD=40.0, PRIM_SPHERE_SUB=48)
cloner = c4d.BaseObject(1018544)
cloner[c4d.ID_MG_MOTIONGENERATOR_MODE] = c4d.ID_MG_MOTIONGENERATOR_MODE_LINEAR
cloner[c4d.MG_LINEAR_COUNT] = 3
cloner[c4d.MG_LINEAR_OBJECT_POSITION] = c4d.Vector(70, 0, 30)
cube = c4d.BaseObject(c4d.Ocube)
cube[c4d.PRIM_CUBE_LEN] = c4d.Vector(40)
cube.InsertUnder(cloner)
cloner.SetRelPos(c4d.Vector(-20, 20, 20))
assign(cloner, material(native, c4d.Vector(0.8, 0.3, 0.1)))
native.InsertObject(cloner)
add(native, c4d.Olight, (150, 200, -100), LIGHT_TYPE=c4d.LIGHT_TYPE_OMNI, LIGHT_BRIGHTNESS=0.6)
panel = add(native, c4d.Olight, (-100, 250, 0), LIGHT_TYPE=c4d.LIGHT_TYPE_AREA, LIGHT_AREADETAILS_SIZEX=100.0, LIGHT_AREADETAILS_SIZEY=60.0, LIGHT_BRIGHTNESS=0.5)
panel.SetRelRot(c4d.Vector(0, math.radians(-90), 0))
sky = material(native, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True, MATERIAL_LUMINANCE_BRIGHTNESS=0.3)
picture(sky, c4d.MATERIAL_LUMINANCE_SHADER, pixels)
add(native, c4d.Osky, m=sky).SetRelRot(c4d.Vector(math.radians(40), 0, 0))
camera(native, (0, 180, -480), (0, -18, 0))
original = render(native, 160, 100, 512)
original.save("c4d_export_original")
copy = export(native, "c4d_export_native.orbx")
if copy:
    without_imager(copy)
    result = render_opened(copy, 160, 100, 512)
    result.save("c4d_export_copy")
    compare("a Cinema 4D scene survives the export", result, original.mean, 160, 100, 0.06)
finish()
