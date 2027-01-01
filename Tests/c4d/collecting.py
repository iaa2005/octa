"""Files of a scene end up next to it when it is saved, and are found there when their old place is gone."""
import os
import shutil

import c4d

from testlib import *
import viewer as v


def steps():
    away, home = os.path.join(OUTPUT, "collect_away"), os.path.join(OUTPUT, "collect_scene")
    for folder in (away, home):
        shutil.rmtree(folder, ignore_errors=True)
        os.makedirs(folder)
    made = write_test_picture("collect.png", [[(255, 0, 0)]])
    source = os.path.join(away, "collect picture.png")
    shutil.move(made, source)
    doc = document()
    m = material(doc, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True)
    picture(m, c4d.MATERIAL_LUMINANCE_SHADER, source)
    add(doc, c4d.Osphere, (0, 0, 0), m=m, PRIM_SPHERE_RAD=60.0)
    camera(doc, (0, 0, -300))
    scene = os.path.join(home, "scene.c4d")
    c4d.documents.SaveDocument(doc, scene, c4d.SAVEDOCUMENTFLAGS_DONTADDTORECENTLIST, c4d.FORMAT_C4DEXPORT)
    opened = c4d.documents.LoadDocument(scene, c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
    opened.SetDocumentPath(home)
    opened.SetDocumentName("scene.c4d")
    c4d.documents.InsertBaseDocument(opened)
    c4d.documents.SetActiveDocument(opened)
    c4d.EventAdd()
    yield 0.5
    c4d.CallCommand(v.VIEWER)
    yield from v.settle(4)
    copy = os.path.join(home, "tex", "collect picture.png")
    check("opening a scene copies nothing", not os.path.exists(copy))
    c4d.documents.SaveDocument(opened, scene, c4d.SAVEDOCUMENTFLAGS_DONTADDTORECENTLIST, c4d.FORMAT_C4DEXPORT)
    os.utime(scene)
    for _ in range(40):
        yield 0.1
        if os.path.exists(copy):
            break
    check("saving it copies its picture", os.path.exists(copy), copy)
    v.send(v.STOP)
    yield 0.2
    # Handed on: the old place does not exist there.
    shutil.rmtree(away)
    moved = os.path.join(OUTPUT, "collect_moved")
    shutil.rmtree(moved, ignore_errors=True)
    shutil.copytree(home, moved)
    other = c4d.documents.LoadDocument(os.path.join(moved, "scene.c4d"), c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
    other[c4d.DOCUMENT_COLOR_MANAGEMENT] = c4d.DOCUMENT_COLOR_MANAGEMENT_BASIC
    red, green, blue = render(other, samples=16).mean(28, 28, 36, 36)
    check("the scene finds it on another computer", red > 0.9 and green < 0.05, (red, green, blue))
    finish()
