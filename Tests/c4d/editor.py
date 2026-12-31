"""The node editor: changes of the graph, undo, previews and the layout it keeps."""
import os
import re

import c4d

from testlib import *

VIEWER, MESSAGES, LIST = 1000004, 1000005, 1000006
NODE_EDITOR, CREATE_MATERIAL = 27, 15
ADD, LINK, UNLINK, SELECT, REMOVE, DUPLICATE, DETACH, CHANGE_TYPE, INSERT, ARRANGE, PUBLISH, FOLD, SET = range(100, 113)
# The order of Tools/generate_nodes.py
def read_table():
    """Kinds of nodes in the order of the plugin's own table."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "C4DPlugin", "source", "node_table.cpp")
    with open(path, encoding="utf-8") as f:
        return re.findall(r'\{ "net\.spektra\.node\.(\w+)", ', f.read())


TABLE = read_table()


def send(command, value=0):
    c4d.SpecialEventAdd(MESSAGES, command, value)


class Node:
    def __init__(self, bc):
        self.kind = bc[1].rsplit(".", 1)[-1] if bc[1] else ""
        self.name, self.x, self.y, self.height, self.folded = bc[2], bc[3], bc[4], bc[5], bc[6]
        self.screen, self.zoom, self.preview = (bc[7], bc[8]), bc[9], bc[10]
        self.ports = {}
        self.order = []
        i = 100
        while bc.GetContainerInstance(i):
            p = bc.GetContainerInstance(i)
            self.ports[p[1]] = dict(source=p[2], value=p[3], option=p[4], file=p[5])
            self.order.append(p[1])
            i += 1


def read():
    send(PUBLISH)
    yield 0.25
    bc = c4d.plugins.GetWorldPluginData(LIST).GetClone(c4d.COPYFLAGS_NONE)
    nodes = [Node(bc.GetContainerInstance(100 + i)) for i in range(bc[1])]
    return nodes, bc[2], bc[4]


def add(kind, x=0, y=0):
    send(ADD, TABLE.index(kind) | (x // 10 + 2048) << 8 | (y // 10 + 2048) << 20)


def index(nodes, kind):
    return next((i for i, n in enumerate(nodes) if n.kind == kind), None)


def link(nodes, source, target, port):
    s, t = index(nodes, source), index(nodes, target)
    send(LINK, s | t << 8 | nodes[t].order.index(port) << 16)


def show(nodes, when):
    """Time for a picture of the window from outside."""
    if os.environ.get("SPEKTRA_SHOW_WHEN", "again") != when or not os.environ.get("SPEKTRA_SHOW"):
        return
    for i, n in enumerate(nodes):
        if n.folded:
            send(FOLD, i)
    send(SELECT, index(nodes, "glossy"))
    yield 2.0
    open(os.path.join(OUTPUT, "c4d_show"), "w").close()
    yield float(os.environ["SPEKTRA_SHOW"])


def steps():
    doc = c4d.documents.BaseDocument()
    c4d.documents.InsertBaseDocument(doc)
    c4d.documents.SetActiveDocument(doc)
    c4d.EventAdd()
    yield 0.5
    c4d.CallCommand(VIEWER)
    yield 0.5
    send(CREATE_MATERIAL, 4)
    yield 0.5
    send(NODE_EDITOR)
    yield 1.0
    nodes, active, _ = yield from read()
    check("shows the new material", len(nodes) == 1 and nodes[0].kind == "universal" and active == 0, [n.kind for n in nodes])

    add("noise", -400, 0)
    yield 0.3
    nodes, active, _ = yield from read()
    check("adds a node", len(nodes) == 2 and index(nodes, "noise") == active, [n.kind for n in nodes])
    n = nodes[index(nodes, "noise")]
    check("where it was dropped", (round(n.x), round(n.y)) == (-400, 0), (n.x, n.y))

    link(nodes, "noise", "universal", "albedo")
    yield 0.3
    nodes, _, _ = yield from read()
    check("links it to the albedo", nodes[index(nodes, "universal")].ports["albedo"]["source"] == index(nodes, "noise"))

    # A colour correction goes into the link.
    add("colorcorrection", -200, 100)
    yield 0.3
    nodes, _, _ = yield from read()
    end = index(nodes, "universal")
    send(INSERT, index(nodes, "colorcorrection") | end << 8 | nodes[end].order.index("albedo") << 16)
    yield 0.3
    nodes, _, _ = yield from read()
    check("inserts into a link", nodes[index(nodes, "universal")].ports["albedo"]["source"] == index(nodes, "colorcorrection")
          and nodes[index(nodes, "colorcorrection")].ports["input"]["source"] == index(nodes, "noise"))

    # A circle must be refused.
    link(nodes, "colorcorrection", "noise", "power")
    yield 0.3
    nodes, _, _ = yield from read()
    check("refuses a circle", nodes[index(nodes, "noise")].ports["power"]["source"] == -1)
    # So must a texture for the materials of a mix, and a material as a texture.
    link(nodes, "universal", "noise", "power")
    yield 0.3
    nodes, _, _ = yield from read()
    check("refuses a material as a texture", nodes[index(nodes, "noise")].ports["power"]["source"] == -1)

    end = index(nodes, "universal")
    send(SET, end | nodes[end].order.index("roughness") << 8 | 65 << 16)
    yield 0.3
    nodes, _, _ = yield from read()
    check("sets a value", abs(nodes[index(nodes, "universal")].ports["roughness"]["value"].x - 0.65) < 1e-5, nodes[index(nodes, "universal")].ports["roughness"])
    doc.DoUndo()
    c4d.EventAdd()
    yield 0.4
    nodes, _, _ = yield from read()
    check("undo restores the value", abs(nodes[index(nodes, "universal")].ports["roughness"]["value"].x - 0.2) < 1e-5, nodes[index(nodes, "universal")].ports["roughness"])
    doc.DoRedo()
    c4d.EventAdd()
    yield 0.4
    nodes, _, _ = yield from read()
    check("redo sets it again", abs(nodes[index(nodes, "universal")].ports["roughness"]["value"].x - 0.65) < 1e-5)

    # Colours go to the screen and back unchanged.
    end = index(nodes, "universal")
    send(SET, end | nodes[end].order.index("specular") << 8 | 50 << 16)
    yield 0.3
    nodes, _, _ = yield from read()
    check("keeps a colour", abs(nodes[index(nodes, "universal")].ports["specular"]["value"].x - 0.5) < 1e-4, nodes[index(nodes, "universal")].ports["specular"]["value"])

    send(SELECT, index(nodes, "colorcorrection"))
    send(DETACH)
    yield 0.4
    nodes, _, _ = yield from read()
    check("detach closes the gap", nodes[index(nodes, "universal")].ports["albedo"]["source"] == index(nodes, "noise")
          and nodes[index(nodes, "colorcorrection")].ports["input"]["source"] == -1)

    send(SELECT, index(nodes, "noise"))
    send(DUPLICATE)
    yield 0.4
    nodes, _, _ = yield from read()
    check("duplicates", sum(n.kind == "noise" for n in nodes) == 2, [n.kind for n in nodes])
    send(REMOVE)
    yield 0.4
    nodes, _, _ = yield from read()
    check("removes the copy", sum(n.kind == "noise" for n in nodes) == 1 and nodes[index(nodes, "universal")].ports["albedo"]["source"] == index(nodes, "noise"))
    send(SELECT, index(nodes, "universal"))
    send(REMOVE)
    yield 0.4
    nodes, _, _ = yield from read()
    check("the material itself stays", index(nodes, "universal") is not None)

    send(CHANGE_TYPE, index(nodes, "universal") | TABLE.index("glossy") << 8)
    yield 0.5
    nodes, _, _ = yield from read()
    g = index(nodes, "glossy")
    check("changes the type", g is not None and index(nodes, "universal") is None, [n.kind for n in nodes])
    if g is not None:
        check("keeps links and values", nodes[g].ports["albedo"]["source"] == index(nodes, "noise") and abs(nodes[g].ports["roughness"]["value"].x - 0.65) < 1e-5,
              nodes[g].ports["roughness"])

    for wait in range(40):
        nodes, _, finished = yield from read()
        if all(n.preview for n in nodes):
            break
    check("every node has a preview", all(n.preview for n in nodes), [(n.kind, n.preview) for n in nodes])

    add("checks", -700, 200)
    add("mix", -500, -300)
    yield 0.4
    send(FOLD, 0)
    yield 0.2
    send(ARRANGE)
    yield 0.5
    nodes, _, _ = yield from read()
    boxes = [(n.x, n.y, n.x + 190, n.y + n.height) for n in nodes]
    apart = all(a[2] <= b[0] or b[2] <= a[0] or a[3] <= b[1] or b[3] <= a[1] for i, a in enumerate(boxes) for b in boxes[:i])
    check("arranged nodes do not overlap", apart, boxes)

    yield from show(nodes, "first")
    nodes, _, _ = yield from read()
    widths = set()
    for i in range(len(nodes)):
        send(SELECT, i)
        yield 0.2
        yield from read()
        widths.add(c4d.plugins.GetWorldPluginData(LIST)[6])
    check("the canvas keeps its size when another node is selected", len(widths) == 1, widths)

    # The layout belongs to the material and survives in a file.
    path = os.path.join(OUTPUT, "c4d_editor.c4d")
    c4d.documents.SaveDocument(doc, path, c4d.SAVEDOCUMENTFLAGS_DONTADDTORECENTLIST, c4d.FORMAT_C4DEXPORT)
    before = sorted((n.kind, round(n.x), round(n.y), bool(n.folded)) for n in nodes)
    send(NODE_EDITOR)
    yield 0.4
    c4d.documents.LoadFile(path)
    yield 1.0
    loaded = c4d.documents.GetActiveDocument()
    loaded.SetActiveMaterial(loaded.GetFirstMaterial())
    c4d.EventAdd()
    send(NODE_EDITOR)
    yield 1.0
    nodes, _, _ = yield from read()
    after = sorted((n.kind, round(n.x), round(n.y), bool(n.folded)) for n in nodes)
    check("the layout is saved", before == after, (before, after))

    yield from show(nodes, "again")
    send(NODE_EDITOR)
    yield 0.3
    c4d.CallCommand(VIEWER)
    yield 0.3
    finish()
