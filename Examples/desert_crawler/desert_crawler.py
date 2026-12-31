"""Builds the desert crawler scene in Cinema 4D, renders it with Octa and saves the document.

    Tests/c4d/run.ps1 -Folder Examples/desert_crawler -Tests desert_crawler -Seconds 600

CRAWLER_SIZE and CRAWLER_SAMPLES set the picture, CRAWLER_SAVE=1 writes desert_crawler.c4d.
"""
import array
import math
import os
import random
import sys
import time

import c4d
import maxon

HERE = os.environ["SPEKTRA_TEST_FOLDER"]
sys.path.insert(0, os.path.join(HERE, "..", "..", "Tests", "c4d"))
for module in ("parts", "testlib"):
    sys.modules.pop(module, None)
from parts import *
from testlib import *

SUN = V(0.74, 0.66, -0.42).GetNormalized()
rng = random.Random(7)
started = time.time()
doc = document()


def null(name, parent=None, position=None):
    op = c4d.BaseObject(c4d.Onull)
    op.SetName(name)
    if position is not None:
        op.SetRelPos(position)
    if parent:
        op.InsertUnderLast(parent)
    else:
        doc.InsertObject(op)
    return op


# ---- Materials ---------------------------------------------------------------------------------

def rgb(r, g, b):
    """sRGB 0..255 to linear."""
    return maxon.Color(*(((v / 255.0) / 12.92 if v <= 10 else ((v / 255.0 + 0.055) / 1.055) ** 2.4) for v in (r, g, b)))


def named(name):
    m = material(doc)
    m.SetName(name)
    return m


def mask(g, noise, low, contrast):
    """clamp((noise - low) * contrast)"""
    shift = g.add("subtract", input2=maxon.Color(low, low, low))
    g.connect(noise, shift, "input1")
    scale = g.add("multiply", input2=maxon.Color(contrast, contrast, contrast))
    g.connect(shift, scale, "input1")
    clamp = g.add("clamp")
    g.connect(scale, clamp, "input")
    return clamp


def mix(g, amount, first, second):
    node = g.add("mix")
    g.connect(amount, node, "amount")
    for value, port in ((first, "input1"), (second, "input2")):
        if isinstance(value, maxon.Color):
            g.set(node, **{port: value})
        else:
            g.connect(value, node, port)
    return node


def weathered(name, paint, rust=0.5, roughness=0.42, metallic=0.0, seed=0.0, size=70.0, rusty=(98, 48, 24), bump=0.25, grime=(58, 30, 20), stain=1.0):
    """Paint with worn edges, some rust patches, streaks running down and dirt in the seams."""
    m = named(name)
    g = Graph(doc, m, "universal")
    patches = g.add("noise", type="fbm", size=size, octaves=8, omega=0.62, offset=seed, space="object")
    streaks = g.add("noise", type="fbm", size=0.20, octaves=7, omega=0.60, offset=seed + 3.7, space="uv")
    both = g.add("mix", amount=0.5)
    g.connect(patches, both, "input1")
    g.connect(streaks, both, "input2")
    # Edges: rays into the part come out again soon.
    solid = g.add("dirt", radius=7.0, strength=1.0, invert=True)
    edge = g.add("invert")
    g.connect(solid, edge, "input")
    raised = g.add("multiply", input2=maxon.Color(0.17, 0.17, 0.17))
    g.connect(edge, raised, "input1")
    field = g.add("add")
    g.connect(both, field, "input1")
    g.connect(raised, field, "input2")
    worn = mask(g, field, 0.69 - 0.32 * rust, 13.0)
    fade = g.add("noise", type="fbm", size=230.0, octaves=5, offset=seed + 9.1, space="object")
    light = maxon.Color(*(min(c * 1.18 + 0.02, 1.0) for c in (paint.r, paint.g, paint.b)))
    deep = maxon.Color(paint.r * 0.58, paint.g * 0.52, paint.b * 0.50)
    base = mix(g, mask(g, fade, 0.30, 2.4), deep, light)
    grain = g.add("noise", type="fbm", size=9.0, octaves=5, offset=seed + 5.0, space="object")
    rusts = mix(g, mask(g, grain, 0.32, 2.6), rgb(*(int(c * 0.50) for c in rusty)), rgb(*(min(255, int(c * 1.35)) for c in rusty)))
    painted = mix(g, worn, base, rusts)
    # Thin streaks of dirt over everything.
    lines = g.add("noise", type="fbm", size=0.05, octaves=7, omega=0.66, offset=seed + 1.9, space="uv")
    cloudy = g.add("noise", type="fbm", size=95.0, octaves=6, omega=0.6, offset=seed + 6.3, space="object")
    where = g.add("multiply")
    g.connect(mask(g, lines, 0.42, 4.5), where, "input1")
    g.connect(mask(g, cloudy, 0.36, 4.0), where, "input2")
    streaked = mix(g, where, maxon.Color(1, 1, 1), maxon.Color(1 - 0.70 * stain, 1 - 0.80 * stain, 1 - 0.845 * stain))
    dirty = g.add("multiply")
    g.connect(painted, dirty, "input1")
    g.connect(streaked, dirty, "input2")
    seam = g.add("dirt", radius=42.0, strength=1.0)
    dark = rgb(*grime)
    shadow = mix(g, seam, maxon.Color(dark.r * 2.0, dark.g * 2.0, dark.b * 2.0), maxon.Color(1, 1, 1))
    total = g.add("multiply")
    g.connect(dirty, total, "input1")
    g.connect(shadow, total, "input2")
    g.connect(total, g.end, "albedo")
    g.connect(mix(g, worn, maxon.Color(roughness, roughness, roughness), maxon.Color(0.85, 0.85, 0.85)), g.end, "roughness")
    g.connect(field, g.end, "bump")
    g.set(g.end, bumpHeight=bump, metallic=metallic, index=1.45)
    return m


def plain(name, albedo, roughness=0.5, metallic=0.0, **more):
    m = named(name)
    g = Graph(doc, m, "universal")
    g.set(g.end, albedo=albedo, roughness=roughness, metallic=metallic, **more)
    return m


orange = weathered("Orange paint", rgb(228, 74, 14), 0.50, seed=1.0)
teal = weathered("Teal paint", rgb(104, 150, 142), 0.52, seed=2.0)
cream = weathered("Cream paint", rgb(204, 194, 174), 0.56, seed=3.0)
grey = weathered("Grey paint", rgb(126, 130, 140), 0.46, seed=4.0)
green = weathered("Green paint", rgb(92, 148, 112), 0.34, seed=5.0)
red = weathered("Red paint", rgb(196, 46, 24), 0.48, seed=6.0)
redpanel = weathered("Red panel", rgb(222, 52, 16), 0.34, seed=6.5, size=30.0, bump=0.1)
white = weathered("Off-white paint", rgb(206, 202, 200), 0.44, seed=7.0, size=45.0, roughness=0.34, stain=0.45)
steel = weathered("Track steel", rgb(112, 84, 72), 0.62, 0.40, 0.5, seed=8.0, size=26.0, rusty=(104, 52, 36))
iron = weathered("Chassis iron", rgb(118, 72, 54), 0.60, 0.5, 0.2, seed=9.0, size=50.0, rusty=(104, 50, 32))
deck = weathered("Deck steel", rgb(146, 126, 114), 0.62, 0.5, 0.0, seed=10.0, size=60.0, stain=0.55)
rails = weathered("Rail steel", rgb(98, 82, 76), 0.45, 0.45, 0.3, seed=11.0, size=22.0, bump=0.1)
castings = weathered("Cast metal", rgb(170, 164, 160), 0.36, 0.34, 0.8, seed=11.5, size=18.0, bump=0.1)
blue = weathered("Drum paint", rgb(58, 74, 92), 0.40, 0.4, seed=12.0, size=24.0, bump=0.1)
yellow = weathered("Yellow paint", rgb(222, 120, 18), 0.44, seed=13.0, size=22.0, bump=0.1)
trunks = weathered("Trunks", rgb(206, 108, 40), 0.50, 0.6, seed=13.5, size=24.0, bump=0.1)
awning = weathered("Awning", rgb(240, 112, 18), 0.42, seed=14.0, size=30.0, bump=0.1)
bumper = weathered("Bumper", rgb(44, 48, 62), 0.42, 0.35, seed=16.0, size=30.0, bump=0.1)
seats = weathered("Cab interior", rgb(110, 62, 48), 0.55, 0.8, seed=17.0, size=20.0)
letters = weathered("Lettering", rgb(24, 22, 24), 0.10, 0.5, seed=15.0, size=20.0, rusty=(190, 168, 140), bump=0.1, grime=(120, 110, 100))
bright = plain("Bright metal", maxon.Color(0.66, 0.65, 0.66), 0.28, 1.0)
rubber = plain("Rubber", rgb(38, 33, 33), 0.75)
black = plain("Black plastic", rgb(26, 23, 25), 0.38)
crate = plain("Orange plastic", rgb(240, 98, 12), 0.4)
greenbox = plain("Green plastic", rgb(86, 108, 28), 0.45)
bluebox = plain("Blue plastic", rgb(92, 178, 222), 0.35)
bikeblue = plain("Bicycle blue", rgb(58, 78, 190), 0.25, coating=1.0)
bottle = plain("Gas bottle", rgb(236, 62, 28), 0.3, coating=0.6)
paper = plain("Labels", rgb(222, 212, 202), 0.6)
canvas = plain("Canvas", rgb(140, 104, 78), 0.9)
cells = plain("Solar cells", rgb(150, 152, 172), 0.22, 0.0, coating=1.0, coatingRoughness=0.04, index=1.6)
glass = plain("Window glass", maxon.Color(1, 1, 1), 0.0, 0.0, transmission=1.0, index=1.5, thinWall=True)
lamp = plain("Warm lamp", maxon.Color(0, 0, 0), 0.5, 0.0, emission=maxon.Color(1.0, 0.55, 0.22), emissionPower=9.0)
headlight = plain("Headlight", maxon.Color(0.85, 0.83, 0.80), 0.15, 0.0, coating=1.0)
tail = plain("Red lens", rgb(240, 48, 14), 0.12, 0.0, coating=1.0, emission=maxon.Color(1.0, 0.10, 0.02), emissionPower=0.25)
extinguisher = plain("Glossy red", rgb(206, 20, 16), 0.2, 0.0, coating=1.0)

# The windshield: glass under patches of dust.
dusty = named("Dusty windshield")
g = Graph(doc, dusty, "mixmaterial")
film = g.add("universal", albedo=rgb(176, 150, 132), roughness=0.8, opacity=0.9)
clear = g.add("universal", albedo=maxon.Color(1, 1, 1), roughness=0.0, transmission=1.0, index=1.9, thinWall=True)
g.connect(film, g.end, "material1")
g.connect(clear, g.end, "material2")
smear = g.add("noise", type="fbm", size=70.0, octaves=8, omega=0.62, offset=2.2, space="object")
g.connect(mask(g, smear, 0.44, 5.0), g.end, "amount")

sand = named("Sand")
g = Graph(doc, sand, "universal")
bare = g.add("uv")                  # the first coordinate of the land says how bare the rock is
rough = g.add("noise", type="fbm", size=60.0, octaves=8, omega=0.6, space="world")
edge = g.add("add")
g.connect(bare, edge, "input1")
small = g.add("multiply", input2=maxon.Color(0.5, 0.5, 0.5))
g.connect(rough, small, "input1")
g.connect(small, edge, "input2")
rock = mask(g, edge, 0.62, 3.2)
wide = g.add("noise", type="fbm", size=900.0, octaves=6, space="world")
sandy = mix(g, mask(g, wide, 0.30, 2.2), rgb(206, 188, 166), rgb(230, 217, 198))
layers = g.add("noise", type="ridged", size=110.0, octaves=7, space="world")
stony = mix(g, layers, rgb(112, 62, 42), rgb(176, 112, 78))
tint = mix(g, rock, sandy, stony)
speck = g.add("noise", type="fbm", size=2.2, octaves=4, space="world")
shade = mix(g, speck, maxon.Color(0.72, 0.70, 0.68), maxon.Color(1.16, 1.15, 1.14))
crevice = g.add("dirt", radius=70.0, strength=0.8)
deep = mix(g, crevice, maxon.Color(0.42, 0.34, 0.30), maxon.Color(1, 1, 1))
first_product, product = g.add("multiply"), g.add("multiply")
g.connect(tint, first_product, "input1")
g.connect(shade, first_product, "input2")
g.connect(first_product, product, "input1")
g.connect(deep, product, "input2")
g.connect(product, g.end, "albedo")
waves = g.add("triplanar", file=maxon.Url(os.path.join(HERE, "tex", "sand_ripples.png")), colorspace="linear", size=330.0, blend=8.0)
g.connect(mix(g, rock, waves, layers), g.end, "bump")
g.set(g.end, bumpHeight=5.0, roughness=0.92, index=1.25)

common = {"label": paper}
print("materials %.1f s" % (time.time() - started))

# ---- Crawler -----------------------------------------------------------------------------------
# It drives towards +x. The camera sees the front (+x) and the left side (-z) at about 45 degrees.

crawler = null("Crawler")
undercarriage = null("Undercarriage", crawler)
SCALE = 0.76
undercarriage.SetRelScale(V(SCALE))
for name, z in (("Track near", -350), ("Track far", 350)):
    track(name, z, steel, iron, undercarriage, 1240.0, 215.0)
m = Mesh()
m.lathe(V(0, 262, 0), Y, [(230, 0), (244, 6), (244, 40), (214, 44), (214, 92), (262, 96), (262, 128), (150, 132)][::-1], 48)
for x in (-230, 230):
    m.box(x - 42, x + 42, 196, 282, -350, 350)
    for z in (-250, 250):
        m.box(x - 58, x + 58, 176, 300, z - 14, z + 14)
m.object("Turntable", iron, undercarriage)

upper = null("Upper", crawler, V(0, -392 * (1 - SCALE), 0))
LOW, HIGH, L1, L2 = 392, 508, 516.0, 779.0
NEAR, FAR, BACK, FRONT = -640, 640, -350, 250

m = Mesh()
for x in (BACK + 40, -120, 60, FRONT - 20):
    for y in (LOW, HIGH - 9):
        m.box(x - 20, x + 20, y, y + 9, NEAR, FAR)
    m.box(x - 4, x + 4, LOW, HIGH, NEAR, FAR)
for z in range(NEAR, FAR + 1, 160):
    m.box(BACK + 40, FRONT, LOW + 8, HIGH - 8, z - 5, z + 5)
# Lattice below the front walkway and along the near side.
def lattice(a, b, inward, bays):
    down = V(0, LOW + 4 - HIGH, 0) + inward * 52
    m.beam(a, b, 10)
    m.beam(a + down, b + down, 10)
    for i in range(bays):
        p, q = a + (b - a) * (i / bays), a + (b - a) * ((i + 1) / bays)
        half = (p + q) * 0.5
        m.beam(p + down, half, 5.5)
        m.beam(half, q + down, 5.5)
        m.beam(p, p + down, 4)
        if i % 3 == 1:
            m.beam(p + down, p + down + inward * 120, 7)
lattice(V(404, HIGH - 5, -600), V(404, HIGH - 5, 372), V(-1, 0, 0), 12)
lattice(V(-330, HIGH - 5, -704), V(404, HIGH - 5, -704), V(0, 0, 1), 8)
# Hanging brackets.
for x, z in ((330, -540), (330, -180), (330, 180), (-250, -660), (60, -660)):
    m.hexa([V(x - 34, LOW, z - 8), V(x + 34, LOW, z - 8), V(x + 34, LOW, z + 8), V(x - 34, LOW, z + 8),
            V(x - 7, LOW - 58, z - 8), V(x + 7, LOW - 58, z - 8), V(x + 7, LOW - 58, z + 8), V(x - 7, LOW - 58, z + 8)])
m.object("Frame", iron, upper)

m = Mesh()
for x0, x1, y0, y1 in ((-300, -60, 404, 494), (30, 232, 398, 500)):
    m.box(x0, x1, y0, y1, -716, -654)
for z0, z1 in ((-560, -392), (-330, -214), (110, 236)):
    m.box(300, 414, 404, 492, z0, z1)
for y, z in ((420, -100), (432, -84), (412, -60)):
    m.tube([V(352, y, -600), V(356, y + 3, z - 60), V(372, y - 8, z), V(366, y - 4, 366)], 4.5, 10)
m.cylinder(V(372, 446, -186), V(372, 446, 90), 33, 28)
m.object("Girder boxes", deck, upper)
m = Mesh()
def slot(a, across, up, out, w, h):
    m.lathe(a, out, [(0, 0), (h, 0), (h, 1.0), (0, 1.0)][::-1], 18)
    m.lathe(a + across * w, out, [(0, 0), (h, 0), (h, 1.0), (0, 1.0)][::-1], 18)
    m.block(a + across * (w * 0.5) + out * 0.5, across * (w * 0.5), up * h, out * 0.5)
for x in (-262, -150, 62, 156):
    slot(V(x, 452, -716), X, Y, -Z, 38, 17)
for z in (-530, -462, -300, 140):
    slot(V(414, 450, z), Z, Y, X, 30, 15)
m.object("Openings", black, upper)

m = Mesh()
m.box(BACK, FRONT + 6, 508, 516, NEAR + 10, FAR)
m.box(FRONT, 404, 498, 507, -610, 372)
m.box(-330, 404, 498, 507, -712, -610)
for i in range(33):
    z = -604 + i * 30
    m.box(FRONT, 404, 507, 510, z, z + 5)
m.box(402, 409, 494, 512, -712, 372)
m.box(-330, 404, 494, 512, -718, -711)
m.object("Deck", deck, upper)
m = Mesh()
rail(m, [V(400, 509, 366), V(400, 509, -706), V(-60, 509, -706)], 98, 92, 2.0)
m.object("Walkway rails", rails, upper)

# ---- Containers --------------------------------------------------------------------------------

boxes = null("Containers", upper)
container("Teal 40 ft", 1219, teal, rails, common, boxes, V(128, L1, 0), heading=90, opening=(-330, -70), doors=-1)
container("Red 40 ft", 1219, red, rails, common, boxes, V(-122, L1, -34), heading=90, doors=-1)
container("Cream 20 ft", 640, cream, rails, common, boxes, V(-62, L2, -430), doors=-1)
container("Orange 20 ft", 700, orange, rails, common, boxes, V(-126, L2 + 268, -400), heading=-5, doors=-1, height=275)
container("Grey container", 440, grey, rails, common, boxes, V(112, L2 + 2, -174), doors=1, height=420)
container("Green container", 520, green, rails, common, boxes, V(-20, L2, 96), doors=-1, height=372)

# The end of the cream container is a cooling unit.
E, C = 258.5, -430.0
m = Mesh()
m.box(E, E + 6, L2 + 2, L2 + 256, C - 120, C - 104)
m.box(E, E + 6, L2 + 2, L2 + 256, C + 104, C + 120)
m.box(E, E + 6, L2 + 2, L2 + 40, C - 120, C + 120)
m.box(E, E + 6, L2 + 246, L2 + 257, C - 120, C + 120)
m.object("Cooling unit frame", white, boxes)
m = Mesh()
m.box(E - 2, E + 3, L2 + 128, L2 + 247, C - 105, C + 105)
m.box(E - 2, E + 3, L2 + 40, L2 + 52, C - 105, C + 105)
for z0, z1 in ((-98, -34), (-26, 40), (48, 98)):
    m.box(E + 3, E + 5, L2 + 176, L2 + 240, C + z0, C + z1)
m.beam(V(E + 5, L2 + 60, C - 96), V(E + 5, L2 + 100, C - 40), 6)
m.beam(V(E + 5, L2 + 60, C + 96), V(E + 5, L2 + 100, C + 40), 6)
m.beam(V(E + 5, L2 + 58, C - 100), V(E + 5, L2 + 58, C + 100), 8)
m.beam(V(E + 4, L2 + 124, C - 100), V(E + 4, L2 + 124, C + 100), 7)
m.object("Cooling unit panels", redpanel, boxes)
m = Mesh()
m.box(E - 1, E + 1, L2 + 50, L2 + 130, C - 105, C + 105)
m.lathe(V(E + 3, L2 + 150, C - 24), X, [(0, 0), (23, 0), (23, 3), (0, 3)][::-1], 26)
m.box(E + 3, E + 8, L2 + 136, L2 + 170, C + 34, C + 66)
m.object("Cooling unit recess", black, boxes)
m = Mesh()
for z, y, w, h in ((-70, 72, 26, 30), (-30, 66, 34, 22), (20, 70, 24, 34), (58, 64, 30, 26)):
    m.box(E + 1, E + 14, L2 + y, L2 + y + h, C + z, C + z + w)
m.cylinder(V(E + 8, L2 + 106, C - 90), V(E + 8, L2 + 106, C + 20), 6, 14)
m.torus(V(E + 7, L2 + 150, C - 24), X, 23, 1.6, 26, 6)
for i in range(4):
    t = math.pi * i / 4
    d = V(0, math.cos(t), math.sin(t)) * 22
    m.beam(V(E + 7, L2 + 150, C - 24) - d, V(E + 7, L2 + 150, C - 24) + d, 1.2)
m.object("Cooling unit machinery", bright, boxes)
m = Mesh()
m.box(E + 5, E + 6.2, L2 + 192, L2 + 226, C + 58, C + 90)
m.box(E + 5, E + 6.2, L2 + 140, L2 + 164, C + 74, C + 98)
m.box(E + 5, E + 6.2, L2 + 196, L2 + 212, C - 88, C - 62)
m.object("Cooling unit labels", paper, boxes)
m = Mesh()
p = [V(E + 6.8, L2 + 9, C + 6), V(E + 6.8, L2 + 9, C + 34), V(E + 6.8, L2 + 33, C + 20)]
m.quad(p[0], p[1], p[2], p[2])
m.object("Warning triangle", crate, boxes)

def label(words, size, origin, heading, paint, name=None, align=1, depth=0.8, stretch=1.0):
    """Lettering in front of a wall; heading 0 is read from -z, 90 from +x."""
    spline = c4d.BaseObject(c4d.Osplinetext)
    spline[c4d.PRIM_TEXT_TEXT] = words
    spline[c4d.PRIM_TEXT_HEIGHT] = float(size)
    spline[c4d.PRIM_TEXT_ALIGN] = (c4d.PRIM_TEXT_ALIGN_LEFT, c4d.PRIM_TEXT_ALIGN_MIDDLE, c4d.PRIM_TEXT_ALIGN_RIGHT)[align]
    e = c4d.BaseObject(c4d.Oextrude)
    e.SetName(name or words)
    e[c4d.EXTRUDEOBJECT_EXTRUSIONOFFSET] = float(depth)
    spline.InsertUnder(e)
    e.SetRelPos(origin)
    e.SetRelRot(V(math.radians(heading), 0, 0))
    e.SetRelScale(V(stretch, 1, 1))
    assign(e, paint)
    e.InsertUnderLast(boxes)
    return e

label("OCTA", 172, V(-58, L2 + 88, C - 121.2), 0, letters, depth=5.0)
label("SPKU 295674 0", 15, V(150, L2 + 214, C - 121.2), 0, letters, depth=5.0)
label("22G1", 15, V(178, L2 + 194, C - 121.2), 0, letters, depth=5.0)
for text, y in (("SPKU 896061 0", 226), ("HK  2210", 206), ("MAX GROSS 30480 KG", 190)):
    label(text, 14, V(60, L2 + 268 + y, -400 - 120.4 - 16.4), -5, letters, depth=1.0)
label("SPKU 895649", 17, V(228, L2 + 268 + 236, -486), 85, letters, depth=1.0)
for text, z, y, s in (("SPKU 389542 1", -120, 366, 11), ("45G1", -120, 350, 11), ("MAX GROSS 32500 KG", -122, 252, 7), ("TARE 3940 KG", -122, 242, 7), ("NET 28560 KG", -122, 232, 7),
                      ("CU.CAP 76.4 CU.M", -122, 222, 7)):
    label(text, s, V(333.6, L2 + 2 + y, z), 90, paper if s < 10 else letters, depth=0.4)
for text, y, s in (("SPKU 291444 3", 226, 13), ("2210", 206, 13), ("MAX GROSS", 126, 9), ("TARE", 112, 9), ("NET", 98, 9)):
    label(text, s, V(-72, L1 + y, -34 - 612), 0, paper, depth=0.4)
for text, y in (("MAX GROSS 32500 KG", 196), ("TARE 3700 KG", 180), ("NET 28800 KG", 164), ("CU.CAP 67.7 CU.M", 148)):
    label(text, 9, V(196, L1 + y, -612), 0, paper, depth=0.4)

# Behind the opening: a workshop.
m = Mesh()
for y in (610, 668, 716):
    m.box(30, 66, y, y + 4, -320, -90)
m.object("Workshop shelves", deck, boxes)
m = Mesh()
for y in (532, 614, 672, 720):
    z = -316
    while z < -110:
        w, h = rng.uniform(14, 34), rng.uniform(14, 40)
        m.box(34, 64, y, y + h, z, z + w)
        z += w + rng.uniform(3, 12)
m.object("Workshop boxes", canvas, boxes)
m = Mesh()
m.cylinder(V(120, 748, -290), V(120, 748, -210), 2.6, 12)
m.object("Workshop lamp", lamp, boxes)
m = Mesh()
m.corrugated(V(252, 772, -350), Z, V(112, -50, 0).GetNormalized(), V(50, 112, 0).GetNormalized(), 300, 122, 5, 15)
m.object("Awning", awning, boxes)
m = Mesh()
for z in (-338, -62):
    m.beam(V(360, 720, z), V(253, 664, z), 3.2)
m.beam(V(360, 719, -350), V(360, 719, -50), 4)
m.object("Awning struts", rails, boxes)

# ---- Cab ---------------------------------------------------------------------------------------
# Local axes: +x is the front, z from -W to W. The near side is open, as if the door had been lost.

cab = null("Cab", upper, V(-392, 26, 512))
W = 132.0
m = Mesh()
m.box(660, 1010, 412, 424, -W, W)
m.box(660, 670, 424, 772, -W, W)
m.box(660, 1010, 424, 574, W - 8, W)
m.hexa([V(972, 424, -W), V(1010, 424, -W), V(1010, 424, -W + 9), V(972, 424, -W + 9), V(996, 574, -W), V(1044, 574, -W), V(1044, 574, -W + 9), V(996, 574, -W + 9)])
m.hexa([V(1004, 424, -W), V(1012, 424, -W), V(1012, 424, W), V(1004, 424, W), V(1040, 566, -W), V(1054, 562, -W), V(1054, 562, W), V(1040, 566, W)])
for z in (-74, 0, 74):
    m.block(V(1035, 496, z), V(2.4, 0, 0), V(20, 66, 0), Z * 1.4)
m.hexa([V(1036, 562, -W), V(1056, 562, -W), V(1056, 562, W), V(1036, 562, W), V(1032, 578, -W), V(1050, 576, -W), V(1050, 576, W), V(1032, 578, W)])
m.hexa([V(656, 768, -W - 4), V(972, 768, -W - 4), V(972, 768, W + 4), V(656, 768, W + 4), V(664, 784, -W + 6), V(956, 784, -W + 6), V(956, 784, W - 6), V(664, 784, W - 6)])
m.beam(V(1042, 574, -W + 6), V(960, 770, -W + 6), 13, 16)
m.beam(V(1042, 574, W - 6), V(960, 770, W - 6), 13, 16)
m.beam(V(668, 424, -W + 6), V(668, 770, -W + 6), 13, 18)
m.beam(V(668, 764, -W + 6), V(964, 764, -W + 6), 12, 12)
m.beam(V(668, 574, W - 6), V(1040, 574, W - 6), 11)
m.beam(V(840, 574, W - 6), V(840, 768, W - 6), 11)
m.beam(V(962, 768, -W), V(962, 768, W), 13, 13)
m.object("Cab body", white, cab, 28)
m = Mesh()
m.quad(V(1040, 580, -W + 12), V(1040, 580, W - 12), V(964, 762, W - 12), V(964, 762, -W + 12))
m.object("Windshield", dusty, cab)
m = Mesh()
m.quad(V(676, 580, W - 6), V(836, 580, W - 6), V(836, 762, W - 6), V(676, 762, W - 6))
m.object("Side window", glass, cab)
m = Mesh()
m.box(1000, 1066, 392, 440, -W - 12, W + 12)
m.box(930, 1004, 396, 436, -W - 12, -W + 2)
m.box(930, 1004, 396, 436, W - 2, W + 12)
m.box(1066, 1070, 404, 428, -30, 30)
for a in (-1, 1):
    m.beam(V(1058, 598, 54 * a + 20), V(1032, 652, 54 * a - 56), 2.6)
    m.beam(V(1062, 592, 54 * a + 22), V(1050, 592, 54 * a + 18), 5)
    m.beam(V(1000, 690, a * W), V(1040, 704, a * (W + 30)), 3.2)
    m.block(V(1040, 690, a * (W + 34)), X * 3, Y * 26, Z * 11)
m.box(1000, 1036, 574, 604, -W + 14, W - 14)
m.object("Bumper and trim", bumper, cab, 25)
m = Mesh()
for a in (-1, 1):
    m.box(1064, 1069, 402, 430, a * 92 - 22, a * 92 + 22)
m.object("Headlights", headlight, cab)
m = Mesh()
m.box(1064, 1069, 402, 430, -W - 9, -W + 14)
m.box(1064, 1069, 402, 430, W - 14, W + 9)
m.box(958, 1000, 402, 430, -W - 15, -W - 11)
m.object("Turn signals", tail, cab)
m = Mesh()
for a in (-1, 1):
    m.box(770, 838, 470, 560, a * 66 - 32, a * 66 + 32)
    m.block(V(762, 616, a * 66), V(7, -1, 0), V(-7, 62, 0), Z * 31)
    m.block(V(750, 698, a * 66), X * 7, Y * 15, Z * 17)
m.box(690, 758, 424, 520, -W + 16, -W + 92)
m.box(700, 750, 520, 566, -W + 24, -W + 74)
m.object("Seats", seats, cab)
m = Mesh()
m.torus(V(966, 640, -66), V(-0.75, 0.65, 0), 23, 2.0, 28, 8)
m.beam(V(966, 640, -66), V(1004, 598, -66), 5)
m.beam(V(966, 640, -88), V(966, 640, -44), 3)
m.object("Steering wheel", black, cab)
m = Mesh()
for z in (-96, 96):
    m.beam(V(1030, 396, z), V(1112, 348, z), 12)
    m.beam(V(960, 396, z), V(1112, 348, z), 8)
m.beam(V(1114, 346, -176), V(1114, 346, 176), 15)
m.beam(V(700, 404, -60), V(560, 380, -60), 14)
m.object("Bull bar", bumper, cab)
m = Mesh()
for a, b, sag in ((V(1112, 342, 20), V(1112, 342, 130), 74), (V(1112, 342, 60), V(1112, 342, 124), 40)):
    path = hang(a, b, sag, 8)
    for p, q in zip(path, path[1:]):
        chain(m, p, q, 9)
m.object("Bumper chain", rails, cab)
m = Mesh()
for a, b in ((V(694, 412, -W - 4), V(790, 330, -W - 64)), (V(694, 412, -W + 60), V(790, 330, -W))):
    m.beam(a, b, 5, 13)
for i in range(5):
    t = (i + 0.5) / 5
    m.block(V(694 + 96 * t, 412 - 82 * t, -W + 28 - 60 * t), X * 9, Y * 1.5, Z * 32)
m.object("Cab steps", rails, cab)

# On the roof: an open drum, sacks and a chain.
m = Mesh()
m.lathe(V(742, 822, 40), V(1, 0, 0.35), [(0, 6), (33, 6), (33, 0), (36, 0), (36, 50), (38, 52), (36, 54), (36, 104), (38, 106), (36, 108), (36, 160), (33.5, 160), (33.5, 8), (0, 8)][::-1], 36)
m.object("Roof drum", yellow, cab)
m = Mesh()
chain(m, V(836, 862, 60), V(872, 790, 128), 9)
chain(m, V(836, 862, 60), V(800, 790, 20), 9)
m.object("Roof chain", rails, cab)
m = Mesh()
for x, z, r in ((742, -84, 34), (812, -46, 38), (716, -20, 30)):
    m.lathe(V(x, 784, z), V(rng.uniform(-0.15, 0.15), 1, rng.uniform(-0.15, 0.15)), [(0, 0), (r, 2), (r * 1.14, r * 0.6), (r * 0.86, r * 1.25), (r * 0.24, r * 1.6), (r * 0.4, r * 2.0), (0, r * 1.95)][::-1], 14)
m.object("Sacks", canvas, cab)

# ---- Equipment ---------------------------------------------------------------------------------

things = null("Equipment", upper)

def drum(m, x, y, z, r=29, h=88):
    m.lathe(V(x, y, z), Y, [(0, 3), (r - 2, 3), (r, 0), (r, h * 0.31), (r + 2, h * 0.33), (r, h * 0.35), (r, h * 0.64), (r + 2, h * 0.66), (r, h * 0.68), (r, h), (r - 2, h - 3), (0, h - 3)][::-1], 30)

def cooler(name, c, out, scale=1.0, face_right=False):
    across = V(out.z, 0, -out.x) * (1 if face_right else -1)
    m = Mesh()
    m.block(c, across * 46 * scale, Y * 33 * scale, out * 17)
    for i in range(7):
        m.block(c + out * 17.5 + across * 33 * scale + Y * (-24 + i * 8) * scale, across * 10 * scale, Y * 1.6, out * 1.2)
    m.object(name, white, things)
    f = c + out * 18 - across * 12 * scale
    m = Mesh()
    m.cylinder(f, f + out, 27 * scale, 30)
    m.object(name + " recess", black, things)
    m = Mesh()
    for r in (8, 14, 20, 26):
        m.torus(f + out * 3, out, r * scale, 0.7, 28, 6)
    for i in range(8):
        t = math.pi * i / 8
        d = across * math.cos(t) + Y * math.sin(t)
        m.beam(f + out * 3.6 - d * 27 * scale, f + out * 3.6 + d * 27 * scale, 1)
    m.object(name + " grille", rails, things)

# Left: a balcony with drums on the orange container.
O3 = L2 + 268
m = Mesh()
x0, x1, z0, z1 = -498, -262, -626, -504
m.box(x0, x1, O3 + 6, O3 + 14, z0, z1)
for x in (x0 + 10, x1 - 10):
    m.beam(V(x, O3 + 6, z0 + 6), V(x, O3 - 70, z1), 6)
rail(m, [V(x0 + 2, O3 + 14, z1), V(x0 + 2, O3 + 14, z0 + 2), V(x1 - 2, O3 + 14, z0 + 2), V(x1 - 2, O3 + 14, z1)], 78, 80, 2.0)
m.object("Drum balcony", rails, things)
m = Mesh()
for x in (-458, -392, -326):
    drum(m, x, O3 + 14, -566, 31, 100)
m.object("Drums", blue, things)
m = Mesh()
m.tube(hang(V(-498, O3 + 20, -622), V(-420, O3 + 20, -630), 96), 4.2, 10)
m.object("Red hose", extinguisher, things)

# Roof of the orange container.
R3 = O3 + 277
tyres, rims = Mesh(), Mesh()
for i in range(2):
    wheel(tyres, rims, V(-70 + 5 * i, R3 + 21 + 38 * i, -440 + 4 * i), Y, 58, 38)
wheel(tyres, rims, V(-150, R3 + 42, -492), V(0.5, 0.75, 0.6), 56, 36)
wheel(tyres, rims, V(308, L1 + 172, 214), X, 74, 48)
tyres.object("Tyres", rubber, things, 35)
rims.object("Rims", castings, things, 35)
m = Mesh()
m.beam(V(256, L1 + 172, 214), V(300, L1 + 172, 214), 22)
m.beam(V(270, L1 + 172, 236), V(262, L1 + 172, 330), 16)
m.beam(V(262, L1 + 160, 330), V(330, L2 + 60, 250), 9)
m.object("Spare wheel arm", iron, things)
m = Mesh()
for x, z, w, h, d, turn in ((-400, -500, 74, 66, 62, 0), (-324, -506, 66, 100, 60, 0), (-258, -470, 60, 48, 56, 0)):
    m.box(x, x + w, R3, R3 + h, z, z + d)
    m.box(x - 1.5, x + w + 1.5, R3 + h - 8, R3 + h + 1, z - 1.5, z + d + 1.5)
m.object("Roof trunks", trunks, things)
m = Mesh()
m.box(20, 138, R3, R3 + 62, -482, -396)
for x in (20, 134):
    m.box(x - 1, x + 5, R3, R3 + 64, -484, -478)
m.object("Equipment case", white, things)
m = Mesh()
for i in range(3):
    m.box(30 + i * 36, 58 + i * 36, R3 + 12, R3 + 50, -484, -482)
m.object("Case panels", black, things)

def dish(name, base, aim, radius, height):
    aim = aim.GetNormalized()
    m = Mesh()
    curve = [(radius * i / 9, radius * 0.3 * (i / 9) ** 2) for i in range(10)]
    m.lathe(base, aim, curve[::-1] + [(r, h - 1.6) for r, h in curve], 36)
    m.object(name, white, things)
    m = Mesh()
    _, s, o = frame(aim)
    focus = base + aim * radius * 0.85
    for t in (0.3, 2.4, 4.5):
        m.beam(base + (s * math.cos(t) + o * math.sin(t)) * radius * 0.9 + aim * radius * 0.26, focus, 1.8)
    m.cylinder(focus - aim * 6, focus + aim * 8, 5, 12)
    m.beam(base - aim * 2, base - aim * 16, 8)
    foot = base - aim * 14
    m.beam(foot, foot - Y * height, 7)
    for a in (0.4, 2.5, 4.6):
        m.beam(foot - Y * height * 0.45, foot + V(math.cos(a), 0, math.sin(a)) * 30 - Y * height, 3)
    m.object(name + " mount", rails, things)

dish("Dish large", V(86, R3 + 130, -440), V(0.55, 0.55, -0.62), 50, 58)
dish("Dish small", V(-306, L1 + 218, -700), V(-0.35, 0.55, -0.75), 40, 66)

# Left end of the deck: coolers on a rack.
for i, x in enumerate((-286, -188)):
    cooler("Deck cooler %d" % (i + 1), V(x, L1 + 40, -676), -Z, 1.05, True)
for i, x in enumerate((-286, -188)):
    cooler("Deck cooler %d" % (i + 3), V(x, L1 + 113, -676), -Z, 1.05, True)
m = Mesh()
for x in (-338, -238, -138):
    m.beam(V(x, 508, -660), V(x, L1 + 152, -660), 5)
for y in (L1 + 76, L1 + 150):
    m.beam(V(-338, y, -694), V(-138, y, -694), 4)
    m.beam(V(-338, y, -660), V(-138, y, -660), 4)
m.beam(V(-130, 508, -700), V(-240, L1 + 140, -698), 6)
m.object("Cooler rack", rails, things)

# On the red container: a tape recorder and cans.
T1 = L1 + 262
m = Mesh()
m.box(-238, -118, T1, T1 + 62, -636, -600)
m.beam(V(-226, T1 + 74, -618), V(-130, T1 + 74, -618), 4)
for x in (-226, -130):
    m.beam(V(x, T1 + 60, -618), V(x, T1 + 76, -618), 4)
m.object("Tape recorder", bright, things)
m = Mesh()
for x in (-210, -146):
    m.cylinder(V(x, T1 + 26, -637), V(x, T1 + 26, -640), 21, 26)
m.box(-192, -164, T1 + 34, T1 + 54, -638, -636)
m.object("Speakers", black, things)
m = Mesh()
for x in (-210, -146):
    m.torus(V(x, T1 + 26, -640), Z, 21, 1.6, 28, 6)
    m.torus(V(x, T1 + 26, -640), Z, 9, 1.2, 20, 6)
m.object("Speaker rings", bright, things)

def canister(m, x, z, y, w=36, h=48, d=20, along=X):
    across = V(along.z, 0, -along.x)
    c = V(x, y + h * 0.5, z)
    m.block(c, along * w * 0.5, Y * h * 0.5, across * d * 0.5)
    m.block(c + Y * (h * 0.5 + 3), along * w * 0.36, Y * 3, across * d * 0.36)
    m.beam(c + along * w * 0.34 + Y * h * 0.5, c + along * w * 0.34 + Y * (h * 0.5 + 12), 5)
    m.beam(c - along * w * 0.3 + Y * h * 0.5, c - along * w * 0.3 + Y * (h * 0.5 + 11), 3.4)
    m.beam(c - along * w * 0.3 + Y * (h * 0.5 + 10), c + along * w * 0.1 + Y * (h * 0.5 + 10), 3.4)

m = Mesh()
canister(m, -88, -618, T1, 30, 36, 30)
m.object("Green can", greenbox, things)
m = Mesh()
m.box(-62, 2, T1, T1 + 40, -640, -596)
m.object("Yellow box", yellow, things)
m = Mesh()
canister(m, 232, -560, L2, 58, 50, 30, Z)
m.object("Red can", extinguisher, things)

def crates(m, x, y, z, w, h, d, bars=5):
    t = 1.6
    m.box(x, x + w, y, y + t, z, z + d)
    for i in range(bars):
        a = y + 3 + i * (h - 6) / bars
        for z0 in (z, z + d - t):
            m.box(x, x + w, a, a + (h - 6) / bars * 0.62, z0, z0 + t)
        for x0 in (x, x + w - t):
            m.box(x0, x0 + t, a, a + (h - 6) / bars * 0.62, z, z + d)
    for x0 in (x - 0.4, x + w - 2.6):
        for z0 in (z - 0.4, z + d * 0.5 - 1.5, z + d - 2.6):
            m.box(x0, x0 + 3, y, y + h, z0, z0 + 3)

G = L2 + 424
m = Mesh()
crates(m, 252, G, -284, 52, 44, 74)
m.object("Green crate", greenbox, things)
m = Mesh()
crates(m, 258, G, -204, 46, 40, 42)
m.object("Dark crate", black, things)
m = Mesh()
canister(m, 292, -128, G, 58, 62, 34, Z)
m.object("Water can", bluebox, things)

# Walkway: crate, gas bottle, extinguisher, bicycle.
m = Mesh()
for i in range(3):
    crates(m, 306, 509 + i * 29, -40, 50, 28, 66)
m.object("Orange crates", crate, things)
m = Mesh()
m.lathe(V(336, 509, 54), Y, [(0, 0), (20, 0), (22, 5), (22, 58), (15, 71), (6, 74), (6, 80), (10, 81), (10, 88), (0, 88)][::-1], 26)
m.object("Gas bottle", bottle, things)
m = Mesh()
m.lathe(V(268, L1 + 112, 20), Y, [(0, 0), (11, 1), (12, 6), (12, 60), (7, 71), (4, 73), (4, 80), (0, 80)][::-1], 22)
m.object("Extinguisher", extinguisher, things)
m = Mesh()
m.tube(hang(V(268, L1 + 190, 20), V(281, L1 + 128, 28), 8), 1.6)
m.box(262, 284, L1 + 190, L1 + 196, 16, 24)
m.box(253, 258, L1 + 136, L1 + 146, 6, 34)
m.object("Extinguisher hose", black, things)

def bicycle(name, x, z, paint):
    """Stands along z."""
    y = 509 + 34
    tyre, metal, body = Mesh(), Mesh(), Mesh()
    a, b = V(x, y, z), V(x, y, z + 106)
    for c in (a, b):
        tyre.torus(c, X, 32, 2.2, 36, 8)
        metal.torus(c, X, 29.5, 0.9, 36, 6)
        body.tube([c + V(0, math.sin(t), math.cos(t)) * 36 for t in (0.3 + 0.25 * i for i in range(9))], 1.6, 6)
        for i in range(14):
            t = math.pi * i / 14
            d = V(0, math.sin(t), math.cos(t)) * 29
            metal.beam(c - d, c + d, 0.4)
    crank, seat, head = V(x, y - 3, z + 45), V(x, y + 50, z + 33), V(x, y + 52, z + 90)
    for p, q in ((a, crank), (crank, seat), (seat, head), (crank, head), (a, seat), (head, b)):
        body.beam(p, q, 3.4)
    metal.torus(crank, X, 9, 1.0, 20, 6)
    metal.beam(crank - X * 9 + Y * 14, crank + X * 9 - Y * 14, 2)
    metal.beam(head, head + V(0, 15, -3), 2.4)
    metal.tube([head + V(-25, 15, 8), head + V(-12, 16, -3), head + V(12, 16, -3), head + V(25, 15, 8)], 1.3)
    metal.beam(seat, seat + V(0, 10, -2), 2.2)
    tyre.block(seat + V(0, 12, -2), Z * 13, Y * 2.6, X * 6)
    group = null(name, things)
    for part, p in ((tyre, rubber), (metal, bright), (body, paint)):
        part.object(name + " part", p, group)

bicycle("Bicycle 1", 340, 116, bikeblue)
bicycle("Bicycle 2", 306, 148, bikeblue)

m = Mesh()
ladder(m, V(196, 509, -634), V(196, L2 + 4, -624), X, 50, 28)
ladder(m, V(120, L1, -630), V(120, L1 + 262, -620), X, 40, 28)
ladder(m, V(-352, L2 - 4, -566), V(-352, O3 + 10, -560), X, 44, 28)
m.object("Ladders", rails, things)

# Hoist: chain and hook in front of the orange and the cream container.
HZ, HX = -470.0, 330.0
m = Mesh()
m.beam(V(120, R3 + 12, HZ), V(HX + 14, R3 + 12, HZ), 14, 20)
m.box(HX - 14, HX + 12, R3 - 14, R3 + 8, HZ - 13, HZ + 13)
m.object("Hoist beam", iron, things)
m = Mesh()
chain(m, V(HX, R3 - 14, HZ), V(HX, L2 + 226, HZ), 19)
m.object("Hoist chain", castings, things)
m = Mesh()
m.hexa([V(HX - 13, L2 + 160, HZ - 24), V(HX + 13, L2 + 160, HZ - 24), V(HX + 13, L2 + 160, HZ + 24), V(HX - 13, L2 + 160, HZ + 24),
        V(HX - 11, L2 + 226, HZ - 19), V(HX + 11, L2 + 226, HZ - 19), V(HX + 11, L2 + 226, HZ + 19), V(HX - 11, L2 + 226, HZ + 19)])
m.object("Hook block", deck, things)
m = Mesh()
m.tube([V(HX, L2 + 160, HZ)] + [V(HX, L2 + 122 + 21 * math.sin(t), HZ + 21 * math.cos(t)) for t in (1.57 - 0.4 * i for i in range(12))], 6, 12)
m.object("Hook", iron, things)
# Lashing around the orange container.
m = Mesh()
turn = c4d.utils.HPBToMatrix(V(math.radians(-5), 0, 0))
corner = [V(-126, 0, -400) + turn * p for p in (V(-350, 0, -127), V(355, 0, -127), V(355, 0, 128))]
for y0, y1 in ((150, 172), (128, 156)):
    a, b, c = corner[0] + Y * (O3 + y0 - 26), corner[1] + Y * (O3 + y1), corner[2] + Y * (O3 + y1 - 12)
    path = hang(a, b, 12, 6) + hang(b, c, 9, 3)[1:]
    for p, q in zip(path, path[1:]):
        chain(m, p, q, 8)
m.object("Lashing chain", rails, things)

# Pipes under the orange container.
m = Mesh()
for i in range(3):
    y, z = L2 + 246 - i * 12, C - 131 - i * 3
    m.tube([V(-10 + i * 40, y, z), V(236, y, z), V(262 + i * 9, y - 4, z + 10), V(272 + i * 9, y - 6, z + 40), V(262, y - 6, z + 60)], 5.0, 12)
    m.torus(V(150, y, z), X, 6.4, 1.6, 16, 6)
m.object("Pipes", deck, things)

# Right: balcony, cooler and machinery on the green container.
B = L2 + 50
m = Mesh()
x0, x1, z0, z1 = 240, 372, -36, 300
m.box(x0, x1, B - 8, B - 3, z0, z1)
for i in range(int((z1 - z0) / 15) + 1):
    z = z0 + i * 15
    m.box(x0, x1, B - 3, B, z - 1.5, z + 1.5)
for x in (x0 + 4, x1 - 4):
    m.beam(V(x, B - 8, z0), V(x, B - 8, z1), 8)
rail(m, [V(x0 + 4, B, z1 - 2), V(x1 - 2, B, z1 - 2), V(x1 - 2, B, 80)], 84, 70, 2.0)
rail(m, [V(x1 - 2, B, 80), V(x1 - 2, B, z0 + 2)], 172, 58, 2.0)
for z in (30, 270):
    m.beam(V(x1 - 6, B - 10, z), V(250, L2 - 78, z - 20), 9)
m.object("Balcony", rails, things)
m = Mesh()
m.cylinder(V(268, B + 64, 14), V(330, B + 64, 14), 34, 28)
m.box(262, 338, B, B + 26, -14, 44)
m.box(270, 330, B, B + 76, 120, 166)
m.box(282, 326, B + 76, B + 94, 128, 158)
m.box(266, 318, B, B + 48, 186, 226)
m.object("Balcony machinery", black, things)
m = Mesh()
m.box(300, 334, B, B + 40, 246, 282)
m.object("Balcony box", white, things)
cooler("Wall cooler", V(262, L2 + 262, 166), X, 1.15, False)
m = Mesh()
m.tube([V(250, L2 + 296, 122), V(247, L2 + 330, 118), V(247, L2 + 368, 116)], 3, 8)
m.object("Cooler pipe", rails, things)

# Antennas.
m = Mesh()
base = V(356, B, 292)
m.beam(base, base + Y * 214, 5)
for h, a in ((120, 0.9), (166, -0.5), (204, 0.3)):
    d = V(math.sin(a), 0, math.cos(a))
    s = V(d.z, 0, -d.x)
    p = base + Y * h
    m.beam(p - d * 24, p + d * 92 + Y * 14, 3.4)
    for i in range(9):
        q = p + d * (6 + i * 10) + Y * (1 + i * 1.6)
        m.beam(q - s * (15 - i * 0.7) - Y * 3, q + s * (15 - i * 0.7) + Y * 3, 1.3)
roof = V(150, L2 + 374, 176)
m.lathe(roof, Y, [(0, 0), (34, 0), (34, 6), (22, 12), (22, 26), (9, 30), (9, 62), (14, 64), (14, 72), (6, 74), (6, 176), (0, 176)][::-1], 20)
m.beam(roof + Y * 118, roof + V(60, 128, 0), 6)
m.beam(roof + Y * 96, roof + V(-10, 120, -66), 8)
m.beam(roof + V(-10, 120, -66), roof + V(0, 168, -96), 7)
for h in (94, 134):
    m.beam(roof + Y * h - Z * 22, roof + Y * h + Z * 22, 3)
m.object("Antennas", white, things)

# Solar panels lean over the grey and the green container.
frames, panes = Mesh(), Mesh()
normal = V(0.62, 0.42, -0.62).GetNormalized()
right = V(0.64, 0, 0.60)
right = (right - normal * right.Dot(normal)).GetNormalized()
high = right.Cross(normal).GetNormalized()
if high.y < 0:
    high = high * -1
corner = V(-24, G + 62, -272)
for i in range(4):
    o = corner + right * (i * 101)
    for a, b in ((o, o + high * 300), (o + right * 96, o + right * 96 + high * 300), (o, o + right * 96), (o + high * 300, o + high * 300 + right * 96)):
        frames.beam(a, b, 4.6, 6)
    frames.quad(o - normal * 1.4, o + right * 96 - normal * 1.4, o + right * 96 + high * 300 - normal * 1.4, o + high * 300 - normal * 1.4)
    for r in range(15):
        for c in range(6):
            p = o + right * (3 + c * 15.1) + high * (4 + r * 19.5) + normal * 0.6
            panes.quad(p, p + right * 14.3, p + right * 14.3 + high * 18.7, p + high * 18.7, away=p - normal)
for t in (0.4, 2.0, 3.6):
    top = corner + right * (t * 101) + high * 180 - normal * 5
    frames.beam(top, V(top.x, G - 40, top.z), 8)
    low = corner + right * (t * 101) + high * 12 - normal * 5
    frames.beam(low, V(low.x, G - 50, low.z), 8)
    frames.beam(low, V(top.x, G + 10, top.z), 5)
for h in (30, 200):
    frames.beam(corner + high * h - normal * 4, corner + high * h + right * 400 - normal * 4, 6)
panels = null("Solar array", things)
frames.object("Panel frames", castings, panels)
panes.object("Panel cells", cells, panels)

m = Mesh()
for a, b, sag in ((V(334, G - 6, -130), V(334, G - 10, -86), 92), (V(334, G - 6, -118), V(334, G - 10, -78), 70), (V(256, L2 + 250, -300), V(256, L2 + 330, -20), 30),
                  (V(256, L1 + 250, 120), V(256, L1 + 246, 360), 24), (V(-300, L1 + 240, -652), V(0, L1 + 250, -650), 20), (V(E + 12, L2 + 60, C + 80), V(E + 8, L1 + 230, C + 70), 6)):
    m.tube(hang(a, b, sag), 2.1, 8)
m.object("Cables", rubber, things)
print("crawler %.1f s" % (time.time() - started))

# ---- Desert ------------------------------------------------------------------------------------

class Land:
    """Heights and bare rock on a regular grid, both computed by make_land.py. Metres in, centimetres out."""

    def __init__(self, name, columns, rows, u0, w0, cell):
        self.data = array.array("f")
        with open(os.path.join(HERE, "tex", name + ".raw"), "rb") as f:
            self.data.frombytes(f.read())
        self.columns, self.rows, self.u0, self.w0, self.cell = columns, rows, u0, w0, cell

    def at(self, u, w):
        x = min(max((u / 100 - self.u0) / self.cell, 0), self.columns - 1.001)
        y = min(max((w / 100 - self.w0) / self.cell, 0), self.rows - 1.001)
        i, j = int(x), int(y)
        fx, fy = x - i, y - j
        out = []
        for layer in (0, self.columns * self.rows):
            k = layer + j * self.columns + i
            d = self.data
            out.append((d[k] * (1 - fx) + d[k + 1] * fx) * (1 - fy) + (d[k + self.columns] * (1 - fx) + d[k + self.columns + 1] * fx) * fy)
        return out[0] * 100, out[1]


def turned(u, w):
    """Along the picture and away from the camera, which looks along (-1, 0, 1)."""
    return (u - w) * 0.70711, (u + w) * 0.70711


near_land = Land("land_near", 1200, 1200, -60, -35, 0.1)
far_land = Land("land_far", 1500, 700, -750, 80, 1.0)


def near_height(u, w):
    y, open_rock = near_land.at(u, w)
    x, z = turned(u, w)
    # Prints behind the crawler.
    for centre in (-266, 266):
        inside = 1 - min(abs(z - centre) / 84, 1.0) ** 8
        if inside > 0 and x < 420:
            y -= inside * (7 + 3.0 * math.sin(x * 2 * math.pi / 28))
    return y - 2, open_rock


def ground(x, z):
    return near_height((x + z) * 0.70711, (z - x) * 0.70711)[0]


def grid(us, ws, name, m, height):
    op = c4d.PolygonObject(len(us) * len(ws), (len(us) - 1) * (len(ws) - 1))
    op.SetName(name)
    points, bareness = [], []
    for w in ws:
        for u in us:
            y, open_rock = height(u, w)
            x, z = turned(u, w)
            points.append(V(x, y, z))
            bareness.append(V(open_rock, 0, 0))
    op.SetAllPoints(points)
    uvw = c4d.UVWTag(op.GetPolygonCount())
    n = len(us)
    for j in range(len(ws) - 1):
        for i in range(n - 1):
            a = j * n + i
            op.SetPolygon(j * (n - 1) + i, c4d.CPolygon(a, a + n, a + n + 1, a + 1))
            uvw.SetSlow(j * (n - 1) + i, bareness[a], bareness[a + n], bareness[a + n + 1], bareness[a + 1])
    op.InsertTag(uvw)
    phong = op.MakeTag(c4d.Tphong)
    phong[c4d.PHONGTAG_PHONG_ANGLELIMIT] = True
    phong[c4d.PHONGTAG_PHONG_ANGLE] = math.radians(70)
    assign(op, m)
    op.Message(c4d.MSG_UPDATE)
    doc.InsertObject(op)
    return op


def spread(low, middle, high, count, power=2.2):
    """Positions that are dense around the middle."""
    out = []
    for i in range(count):
        t = 2 * i / (count - 1) - 1
        out.append(middle + math.copysign(abs(t) ** power, t) * ((high - middle) if t > 0 else (middle - low)))
    return out


fine = int(os.environ.get("CRAWLER_GROUND", "760"))
grid(spread(-5990, 300, 5990, fine, 1.5), spread(-3490, -1500, 8490, fine, 1.7), "Desert", sand, near_height)
grid([-52000 + 104000 * i / 899 for i in range(900)], [8470 + 69000 * (i / 499) ** 1.25 for i in range(500)], "Mountains", sand, lambda u, w: far_land.at(u, w))

# Air: haze that thins out with the height, and dust behind the tracks.
def volume(name, size, place, step, values, density, albedo, forward):
    v = maxon.frameworks.volume.VolumeToolsInterface.CreateNewFloat32Volume(0.0)
    v.SetGridClass(c4d.GRIDCLASS_FOG)
    v.SetGridName("density")
    m = maxon.Matrix(maxon.Vector(0), maxon.Vector(step[0], 0, 0), maxon.Vector(0, step[1], 0), maxon.Vector(0, 0, step[2]))
    m.off = maxon.Vector(*place)
    v.SetGridTransform(m)
    access = maxon.frameworks.volume.GridAccessorInterface.Create(maxon.Float32)
    access.InitWithWriteAccess(v)
    k = 0
    for x in range(size[0]):
        for y in range(size[1]):
            for z in range(size[2]):
                if values[k] > 0.002:
                    access.SetValue(maxon.IntVector32(x, y, z), values[k])
                k += 1
    op = c4d.BaseObject(c4d.Ovolume)
    op.SetName(name)
    op.SetVolume(v)
    op[c4d.ID_BASEOBJECT_VISIBILITY_EDITOR] = c4d.OBJECT_OFF       # its points would cover the viewport
    tag = op.MakeTag(OBJECT_TAG)
    tag[1200], tag[1201], tag[1202] = density, albedo, forward
    doc.InsertObject(op)
    return op


haze = float(os.environ.get("CRAWLER_HAZE", "1.35"))
if haze > 0:
    size = (12, 20, 12)
    volume("Haze", size, (-77000, -300, -77000), (14000, 350, 14000),
           [math.exp(-max(y * 350 - 300, 0) / 1500) for x in range(size[0]) for y in range(size[1]) for z in range(size[2])], 1.5e-5 * haze, V(0.96, 0.93, 0.90), 0.45)
    cloud = array.array("f")
    with open(os.path.join(HERE, "tex", "dust.raw"), "rb") as f:
        cloud.frombytes(f.read())
    volume("Dust", (150, 40, 130), (-1680, -4, -1040), (16, 16, 16), cloud, 0.0056 * haze, V(0.90, 0.80, 0.68), 0.35)

stones = Mesh()
for i in range(150):
    x, z = turned(rng.uniform(-2600, 2600), rng.uniform(-2300, 4200))
    if abs(z) < 430 and abs(x) < 620:
        continue
    r = 2.0 + 13 * rng.random() ** 5
    rings = []
    for k in range(6):
        t = math.pi * k / 5
        ring = []
        for q in range(9):
            a = 2 * math.pi * q / 9
            s = r * rng.uniform(0.75, 1.15)
            ring.append(V(x + math.cos(a) * math.sin(t) * s, ground(x, z) + r * 0.25 + math.cos(t) * s * 0.62, z + math.sin(a) * math.sin(t) * s * 0.85))
        rings.append(ring)
    stones.loft(rings, inside=[V(x, ground(x, z) + r * 0.25, z)] * 6)
holder = null("Stones")
stones.object("Stones", plain("Stone", rgb(138, 104, 78), 0.9), holder, 40)

# ---- Light and camera ----------------------------------------------------------------------------

sky_material = material(doc, None, MATERIAL_USE_COLOR=False, MATERIAL_USE_LUMINANCE=True, MATERIAL_LUMINANCE_BRIGHTNESS=1.0)
sky_material.SetName("Sky")
picture(sky_material, c4d.MATERIAL_LUMINANCE_SHADER, os.path.join(HERE, "tex", "desert_sky.hdr"))
sky = add(doc, c4d.Osky, m=sky_material)
sky.SetName("Sky")
sky.SetRelRot(V(math.radians(float(os.environ.get("CRAWLER_SKY", "14"))), 0, 0))

sun = add(doc, c4d.Olight, (0, 4000, -4000), LIGHT_TYPE=c4d.LIGHT_TYPE_DISTANT, LIGHT_COLOR=V(1.0, 0.90, 0.74), LIGHT_BRIGHTNESS=float(os.environ.get("CRAWLER_SUN", "3.4")))
sun.SetName("Sun")
_, side_axis, up_axis = frame(-SUN)
matrix = c4d.Matrix(V(0, 4000, -4000), up_axis.Cross(-SUN), up_axis, -SUN)
sun.SetMg(matrix)

eye, target = V(2180, 140, -1700), V(52, 838, 30)
view = (target - eye).GetNormalized()
eyepoint = camera(doc, (eye.x, eye.y, eye.z), (math.degrees(-math.atan2(view.x, view.z)), math.degrees(math.asin(view.y)), 0))
eyepoint.SetName("Camera")
eyepoint[c4d.CAMERAOBJECT_FOV] = math.radians(float(os.environ.get("CRAWLER_FOV", "40")))
tag = eyepoint.MakeTag(CAMERA_TAG)
for key, value in ((1000, False), (1100, True), (1101, float(os.environ.get("CRAWLER_EXPOSURE", "1.0"))), (1102, 0.35), (1104, 1.05), (1105, 1.12), (1106, 0.35), (1200, 0.03), (1107, os.path.join(HERE, "tex", "film.cube")), (1108, 1.0)):
    tag[key] = value

size, samples = int(os.environ.get("CRAWLER_SIZE", "700")), int(os.environ.get("CRAWLER_SAMPLES", "32"))
settings = {ENV_POWER: 1.0, DEPTH: 8, CLAMP: 12.0, DENOISER: 2}
check("the scene fits the memory", sum(o.GetPolygonCount() for o in crawler.GetDown().GetChildren() if o.CheckType(c4d.Opolygon)) >= 0)
before = time.time()
result = render(doc, size, size, samples, settings)
print("render %.1f s, result %s" % (time.time() - before, result.result))
result.save("desert_crawler")
if os.environ.get("CRAWLER_SAVE"):
    path = os.path.join(HERE, "desert_crawler.c4d")
    sky_material[c4d.MATERIAL_LUMINANCE_SHADER][c4d.BITMAPSHADER_FILENAME] = "desert_sky.hdr"
    data = doc.GetActiveRenderData()
    data[c4d.RDATA_XRES], data[c4d.RDATA_YRES] = 1200, 1200
    data.GetFirstVideoPost()[SAMPLES] = 128
    doc.SetDocumentName("desert_crawler.c4d")
    check("document is saved", c4d.documents.SaveDocument(doc, path, c4d.SAVEDOCUMENTFLAGS_DONTADDTORECENTLIST, c4d.FORMAT_C4DEXPORT))
finish()
