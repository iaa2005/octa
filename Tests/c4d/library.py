"""The material library: every recipe becomes a graph, thumbnails appear, materials reach objects."""
import os
import shutil
import time

import c4d
import maxon

from testlib import *

MESSAGES, LIST = 1000005, 1000007
VIEWER, LIBRARY = 1000004, 28
SHOW, ADD, PUBLISH = 200, 201, 202


def send(command, value=0):
    c4d.SpecialEventAdd(MESSAGES, command, value)


def read():
    send(PUBLISH)
    yield 0.2
    return c4d.plugins.GetWorldPluginData(LIST).GetClone(c4d.COPYFLAGS_NONE)


def ports(m):
    """The kinds of nodes in the graph."""
    graph = m.GetNodeMaterialReference().GetGraph(maxon.Id("net.spektra.nodespace"))
    kinds = []
    for kind in ("metallic", "specular", "glossy", "universal", "diffuse", "noise", "gradient", "image"):
        found = []
        maxon.GraphModelHelper.FindNodesByAssetId(graph, "net.spektra.node." + kind, True, found)
        kinds += [kind] * len(found)
    return kinds


PACK = os.path.join(OUTPUT, "plugin", "Release", "spektra", "library", "test_pack")


def write_pack():
    """A set of pictures as ambientcg.com delivers them, with the recipe the download tool writes for it."""
    import importlib.util
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "Tools", "build_library.py")
    spec = importlib.util.spec_from_file_location("build_library", path)
    tool = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tool)
    folder = os.path.join(PACK, "Test001")
    os.makedirs(folder, exist_ok=True)
    files = []
    for part, color in (("Color", (200, 40, 30)), ("Roughness", (90, 90, 90)), ("NormalGL", (128, 128, 255)), ("Displacement", (128, 128, 128))):
        bitmap = c4d.bitmaps.BaseBitmap()
        bitmap.Init(16, 16, 24)
        for y in range(16):
            for x in range(16):
                bitmap.SetPixel(x, y, *color)
        files.append("Test001_1K-JPG_%s.png" % part)
        bitmap.Save(os.path.join(folder, files[-1]), c4d.FILTER_PNG)
    with open(os.path.join(PACK, "materials.txt"), "w", encoding="utf-8") as f:
        f.write(tool.recipe("Photo/Test", "Grün Test (Test001)", "Test001", files) + "\n")


def steps():
    write_pack()
    doc = document()
    ball = add(doc, c4d.Osphere, (0, 0, 0), PRIM_SPHERE_RAD=100.0)
    ball.SetName("Ball")
    camera(doc, (0, 0, -400))
    c4d.documents.InsertBaseDocument(doc)
    c4d.documents.SetActiveDocument(doc)
    c4d.EventAdd()
    yield 0.5
    c4d.CallCommand(VIEWER)
    yield 0.5
    send(LIBRARY)
    yield 1.0
    state = yield from read()
    names = [state[1000 + i] for i in range(state[1])]
    check("the recipes are read", len(names) >= 700, len(names))
    check("there is a tree of categories", state[2] > 30, state[2])
    check("the names are unique", len(set(names)) == len(names))
    check("everything is shown first", state[3] == state[1])
    start = time.time()
    while time.time() - start < 30:
        state = yield from read()
        if state[5] == state[6]:
            break
    check("thumbnails for all that is visible", state[5] == state[6] and state[6] > 10, (state[5], state[6], round(time.time() - start, 1)))
    send(SHOW, 3)
    yield 0.3
    fewer = yield from read()
    check("a category shows less", 0 < fewer[3] < state[3], fewer[3])

    doc.SetActiveObject(ball)
    for name, kinds in (("Grün Test (Test001)", ["universal"] + ["image"] * 4), ("Gold Polished", ["metallic"]), ("Steel Aged", ["metallic", "noise", "gradient", "gradient"]), ("Glass Clear", ["specular"]), ("Marble Carrara Bold", ["glossy", "noise", "gradient"])):
        send(ADD, names.index(name))
        yield 0.4
        m = doc.GetFirstMaterial()
        check("%s is added" % name, m is not None and m.GetName() == name, m)
        check("%s has its nodes" % name, sorted(ports(m)) == sorted(kinds), ports(m))
        if "image" in kinds:
            image = c4d.bitmaps.BaseBitmap()
            path = os.path.join(OUTPUT, "c4d_library.png")
            world = c4d.BaseContainer()
            world[19] = path
            began = time.time()
            # The viewer shows a stand-in until the new graph is compiled.
            while time.time() - began < 15:
                yield 0.5
                c4d.plugins.SetWorldPluginData(VIEWER, world, True)
                send(13)
                yield 0.3
                image.InitWith(path)
                middle = image.GetPixel(image.GetBw() // 2, image.GetBh() // 2)
                if middle[0] > 2 * middle[1]:
                    break
            print("        visible after %.1f s, file %s" % (time.time() - began, m.GetNodeMaterialReference() is not None))
            check("its pictures are found and shown", middle[0] > 2.5 * middle[1] and middle[0] > 60, middle)
        tags = [t for t in ball.GetTags() if t.CheckType(c4d.Ttexture)]
        check("%s is on the selected object" % name, len(tags) == 1 and tags[0].GetMaterial() == m, len(tags))
    shutil.rmtree(PACK)
    count = len(doc.GetMaterials())
    # Looking through the library must not add steps either.
    send(SHOW, 12)
    yield 1.0
    doc.DoUndo()
    yield 0.3
    tags = [t for t in ball.GetTags() if t.CheckType(c4d.Ttexture)]
    check("one undo takes the material away", len(doc.GetMaterials()) == count - 1 and len(tags) == 1 and tags[0].GetMaterial().GetName() == "Glass Clear", len(doc.GetMaterials()))

    # Every recipe has to build. This takes the main thread, so it happens in pieces.
    broken = []
    began = time.time()
    for i in range(0, len(names)):
        send(ADD, i)
        if i % 40 == 39:
            yield 0.05
            for m in doc.GetMaterials():
                m.Remove()
    yield 0.5
    state = yield from read()
    check("no recipe fails", state[4] == 0, state[4])
    for m in doc.GetMaterials():
        m.Remove()
    print("        %d materials were built in %.1f s" % (len(names), time.time() - began))

    if os.environ.get("SPEKTRA_SHOW"):
        send(SHOW, 0)
        yield 6.0
        open(os.path.join(OUTPUT, "c4d_show"), "w").close()
        yield float(os.environ["SPEKTRA_SHOW"])
    send(LIBRARY)
    yield 0.3
    c4d.CallCommand(VIEWER)
    yield 0.3
    finish()
