"""Writes the recipes of the material library. The format is described in C4DPlugin/source/library.h.

    python Tools/build_library.py procedural C4DPlugin/library/procedural
    python Tools/build_library.py ambientcg FOLDER [--limit 1200] [--size 1K-JPG]

The first call needs nothing but this file. The second downloads photo textures from ambientcg.com,
which are free of rights (CC0), about 7 MB each at 1K. It can be interrupted and started again.
FOLDER is a folder below spektra_library in the preferences of Cinema 4D (see "Show Own Library
Folder" in the window).
"""
import argparse
import concurrent.futures
import http.client
import io
import json
import os
import re
import time
import urllib.request
import zipfile


def srgb(linear):
    """Colours in recipes are as seen on the screen."""
    return tuple(12.92 * c if c <= 0.0031308 else 1.055 * min(c, 1.0) ** (1 / 2.4) - 0.055 for c in linear)


def rgb(color):
    return ",".join("%.4g" % c for c in color)


def code(text):
    return tuple(int(text[i:i + 2], 16) / 255 for i in (0, 2, 4))


def scaled(color, factor):
    return tuple(min(c * factor, 1.0) for c in color)


def mixed(a, b, t):
    return tuple(x + (y - x) * t for x, y in zip(a, b))


def node(kind, **values):
    return kind + ":" + ";".join("%s=%s" % (k, rgb(v) if isinstance(v, tuple) else v) for k, v in values.items())


class Library:
    def __init__(self):
        self.lines = []
        self.names = set()

    def add(self, category, name, kind, **fields):
        assert (category, name) not in self.names, (category, name)
        self.names.add((category, name))
        parts = [category, name, kind]
        # Nodes come first, in the order in which they are used.
        nodes = {k: v for k, v in fields.items() if isinstance(v, str) and re.match(r"[a-z]+:", v)}
        for key, value in [*nodes.items(), *((k, v) for k, v in fields.items() if k not in nodes)]:
            parts.append("%s=%s" % (key, rgb(value) if isinstance(value, tuple) else value))
        self.lines.append("\t".join(parts))


# Reflectance at normal incidence, linear.
METALS = {
    "Aluminium": (0.913, 0.922, 0.924), "Gold": (1.0, 0.766, 0.336), "Rose Gold": (0.98, 0.62, 0.48), "White Gold": (0.83, 0.79, 0.69), "Silver": (0.972, 0.960, 0.915),
    "Copper": (0.955, 0.638, 0.538), "Brass": (0.887, 0.789, 0.434), "Bronze": (0.714, 0.428, 0.181), "Iron": (0.562, 0.565, 0.578), "Steel": (0.63, 0.62, 0.60),
    "Titanium": (0.542, 0.497, 0.449), "Chrome": (0.549, 0.556, 0.554), "Nickel": (0.660, 0.609, 0.526), "Platinum": (0.673, 0.637, 0.585), "Cobalt": (0.662, 0.655, 0.634),
    "Tungsten": (0.504, 0.498, 0.478), "Gunmetal": (0.16, 0.17, 0.19), "Black Oxide": (0.045, 0.047, 0.052),
}
ANODIZED = {"Red": "c4161c", "Orange": "e8641b", "Blue": "1b4fd1", "Green": "1c9a4b", "Purple": "6a2bc4", "Pink": "e0509a", "Teal": "149a9a", "Black": "17181b"}
COLORS = {
    "White": "f2f2ef", "Ivory": "efe6cf", "Light Grey": "b9bbbd", "Grey": "7c7f83", "Anthracite": "34373b", "Black": "101113", "Red": "c01b1f", "Crimson": "8c1226",
    "Orange": "e8641b", "Amber": "f2a11c", "Yellow": "f4cf1f", "Lime": "9dcb2b", "Green": "2f9a45", "Forest": "1d4d2b", "Mint": "8fd9bd", "Teal": "13858a",
    "Sky": "62b3e8", "Blue": "1c55c8", "Navy": "142650", "Violet": "6334b8", "Magenta": "c2288f", "Pink": "f19bbd", "Brown": "6a4126", "Beige": "d2b48c",
}
FABRICS = {k: COLORS[k] for k in ("White", "Ivory", "Grey", "Anthracite", "Black", "Red", "Crimson", "Orange", "Amber", "Forest", "Teal", "Sky", "Navy", "Violet", "Pink", "Brown", "Beige")}


def procedural(folder):
    lib = Library()
    grain = lambda size, octaves=3, **more: node("noise", type="fbm", size=size, octaves=octaves, **more)
    ramp = lambda source, a, b, middle=None, **more: node("gradient", input=source, start=a, middle=middle or mixed(a, b, 0.5), end=b, **more)
    level = lambda v: srgb((v, v, v))       # an amount, not a colour

    for name, linear in METALS.items():
        c, path = srgb(linear), "Metal/" + name
        lib.add(path, name + " Polished", "metallic", albedo=c, roughness=0.02)
        lib.add(path, name + " Satin", "metallic", albedo=c, roughness=0.22)
        lib.add(path, name + " Brushed", "metallic", albedo=c, roughness=0.28, anisotropy=0.75)
        lib.add(path, name + " Blasted", "metallic", albedo=c, roughness=0.48, n=grain(1.2), bump="#n", bumpHeight=0.05)
        lib.add(path, name + " Hammered", "metallic", albedo=c, roughness=0.14, n=node("noise", type="cellular", size=22, octaves=1), bump="#n", bumpHeight=2.5)
        lib.add(path, name + " Fingerprints", "metallic", albedo=c, n=grain(28, 6), r=ramp("#n", level(0.12), level(0.55)), roughness="#r")
        dark = scaled(c, 0.35)
        lib.add(path, name + " Aged", "metallic", n=grain(45, 7), t=ramp("#n", dark, c), albedo="#t", r=ramp("#n", level(0.75), level(0.35)), roughness="#r", bump="#n", bumpHeight=0.4)
        lib.add(path, name + " Cast", "metallic", albedo=scaled(c, 0.85), roughness=0.42, n=grain(7, 5), bump="#n", bumpHeight=0.9)
    for name, value in ANODIZED.items():
        lib.add("Metal/Anodized", "Anodized %s Gloss" % name, "metallic", albedo=code(value), roughness=0.1)
        lib.add("Metal/Anodized", "Anodized %s Matte" % name, "metallic", albedo=code(value), roughness=0.36, anisotropy=0.3)
    for name, tone in (("Light", 0.9), ("Medium", 0.65), ("Heavy", 0.4)):
        lib.add("Metal/Rust", "Rust " + name, "universal", n=node("noise", type="fbm", size=40, octaves=8), t=ramp("#n", code("4a1f0c"), code("8a8d90"), code("a4521f"), position=tone * 0.7),
                albedo="#t", m=ramp("#n", level(0.0), level(1.0), level(0.05), position=tone * 0.8), metallic="#m", roughness=0.62, bump="#n", bumpHeight=0.8)

    for name, value in COLORS.items():
        c = code(value)
        lib.add("Plastic/Glossy", "Plastic %s Glossy" % name, "glossy", albedo=c, roughness=0.03, index=1.5)
        lib.add("Plastic/Satin", "Plastic %s Satin" % name, "glossy", albedo=c, roughness=0.25, index=1.5)
        lib.add("Plastic/Matte", "Plastic %s Matte" % name, "glossy", albedo=c, roughness=0.55, index=1.5)
        lib.add("Plastic/Grained", "Plastic %s Grained" % name, "glossy", albedo=c, roughness=0.35, index=1.5, n=grain(3.5, 2), bump="#n", bumpHeight=0.25)
        lib.add("Plastic/Rubber", "Rubber " + name, "glossy", albedo=scaled(c, 0.8), roughness=0.7, index=1.4, n=grain(2, 2), bump="#n", bumpHeight=0.08)
        lib.add("Plastic/Translucent", "Plastic %s Translucent" % name, "universal", albedo=c, roughness=0.2, medium=1, mediumColor=c, mediumRadius=(1.0, 0.9, 0.8), mediumScale=6)
        lib.add("Paint/Car Paint", "Car Paint " + name, "universal", albedo=c, metallic=0.0, roughness=0.35, coating=1, coatingRoughness=0.01)
        lib.add("Paint/Car Paint Metallic", "Car Paint %s Metallic" % name, "universal", f=node("noise", type="cellular", size=0.7, octaves=1), t=ramp("#f", scaled(c, 0.55), c), albedo="#t",
                metallic=0.7, roughness=0.32, coating=1, coatingRoughness=0.01)
        lib.add("Paint/Wall", "Wall Paint " + name, "diffuse", albedo=c, n=grain(9, 4), bump="#n", bumpHeight=0.25)
        lib.add("Paint/Lacquer", "Lacquer " + name, "universal", albedo=c, roughness=0.5, coating=1, coatingRoughness=0.03, n=grain(60, 2), coatingNormal=(0.5, 0.5, 1.0))
        lib.add("Ceramic/Glazed", "Ceramic " + name, "universal", albedo=c, roughness=0.4, coating=1, coatingRoughness=0.0, coatingIndex=1.55)
        lib.add("Ceramic/Clay", "Clay " + name, "diffuse", n=grain(25, 6), t=ramp("#n", scaled(c, 0.82), c), albedo="#t", bump="#n", bumpHeight=0.5)

    glass = {"Clear": (1.0, 1.0, 1.0), "Green": code("bfe8cc"), "Bottle Green": code("2f8a4e"), "Amber": code("d98a2b"), "Blue": code("5b9bea"), "Cobalt": code("1c3fb8"),
             "Red": code("d0242b"), "Smoke": code("6d7278"), "Pink": code("f3b4c8"), "Violet": code("9a6fe0"), "Aqua": code("8adfe6"), "Yellow": code("f2dc6a")}
    for name, c in glass.items():
        lib.add("Glass/Clear", "Glass " + name, "specular", albedo=c, roughness=0.0, index=1.52)
        lib.add("Glass/Frosted", "Glass %s Frosted" % name, "specular", albedo=c, roughness=0.3, index=1.52)
        lib.add("Glass/Thin", "Glass %s Pane" % name, "specular", albedo=c, roughness=0.0, index=1.52, thinWall=1)
        lib.add("Glass/Structured", "Glass %s Rippled" % name, "specular", albedo=c, roughness=0.0, index=1.52, n=grain(25, 2), bump="#n", bumpHeight=2.0)
        lib.add("Glass/Tinted", "Glass %s Solid Tint" % name, "specular", albedo=(1.0, 1.0, 1.0), roughness=0.0, index=1.52, transmissionColor=scaled(c, 0.98), transmissionDepth=30)
    for name, index, abbe, tint in (("Diamond", 2.417, 55, "ffffff"), ("Sapphire", 1.77, 72, "2a4fc4"), ("Ruby", 1.77, 72, "c4122f"), ("Emerald", 1.58, 45, "1f9c5a"), ("Amethyst", 1.55, 70, "9a5fd0"),
                                    ("Topaz", 1.62, 60, "f0b04a"), ("Aquamarine", 1.57, 60, "9adfe8"), ("Citrine", 1.55, 70, "f3cf55"), ("Zircon", 1.92, 48, "cfe8f3"), ("Quartz", 1.544, 70, "fbfbfb"),
                                    ("Peridot", 1.67, 50, "a9c93b"), ("Garnet", 1.79, 50, "8a1626"), ("Crystal Glass", 1.62, 36, "ffffff"), ("Flint Glass", 1.75, 27, "ffffff")):
        lib.add("Glass/Gems", name, "specular", albedo=code(tint), roughness=0.0, index=index, abbe=abbe)

    for name, value in FABRICS.items():
        c = code(value)
        lib.add("Cloth/Velvet", "Velvet " + name, "universal", albedo=scaled(c, 0.6), specular=(0.1, 0.1, 0.1), roughness=0.8, sheen=mixed(c, (1.0, 1.0, 1.0), 0.4), sheenRoughness=0.35)
        lib.add("Cloth/Cotton", "Cotton " + name, "universal", albedo=c, specular=(0.2, 0.2, 0.2), roughness=0.85, sheen=scaled(c, 0.4), sheenRoughness=0.6, n=grain(1.5, 2), bump="#n", bumpHeight=0.12)
        lib.add("Cloth/Silk", "Silk " + name, "universal", albedo=c, roughness=0.32, anisotropy=0.6, sheen=mixed(c, (1.0, 1.0, 1.0), 0.6), sheenRoughness=0.2)
        lib.add("Cloth/Felt", "Felt " + name, "universal", n=grain(4, 6), t=ramp("#n", scaled(c, 0.7), c), albedo="#t", specular=(0.0, 0.0, 0.0), roughness=1.0, sheen=scaled(c, 0.7), sheenRoughness=0.8,
                bump="#n", bumpHeight=0.5)
        lib.add("Cloth/Leather", "Leather " + name, "glossy", albedo=scaled(c, 0.75), roughness=0.38, index=1.45, n=node("noise", type="cellular", size=5, octaves=3), bump="#n", bumpHeight=0.35)

    marble = {"Carrara": ("eceae6", "8d9196"), "Nero Marquina": ("121214", "d8d6d0"), "Verde": ("1f3b2c", "a8c4ae"), "Rosso": ("7a2a22", "e2c1b2"), "Crema": ("e6d6b8", "b3946a"),
              "Emperador": ("4a3022", "c0a083"), "Blue Bahia": ("2c4f7d", "cfd9e2"), "Grey": ("8b8d90", "dcdcda"), "Statuario": ("f4f3f0", "6f7378"), "Onyx": ("d9a05c", "f5e2bd")}
    for name, (base, vein) in marble.items():
        for style, size, middle in (("Fine", 45, 0.82), ("Bold", 110, 0.74)):
            lib.add("Stone/Marble", "Marble %s %s" % (name, style), "glossy", n=node("noise", type="ridged", size=size, octaves=7),
                    t=ramp("#n", code(base), code(vein), mixed(code(base), code(vein), 0.12), position=middle), albedo="#t", roughness=0.06, index=1.55)
            lib.add("Stone/Marble Honed", "Marble %s %s Honed" % (name, style), "glossy", n=node("noise", type="ridged", size=size, octaves=7),
                    t=ramp("#n", code(base), code(vein), mixed(code(base), code(vein), 0.12), position=middle), albedo="#t", roughness=0.42, index=1.5)
    granite = {"Black": ("0d0e10", "6d7175"), "Grey": ("4c4e52", "c9c9c7"), "Red": ("4a1d17", "c98a74"), "Pink": ("7b5550", "e6c3b6"), "Green": ("1c2a22", "7e9a88"), "White": ("8f8f8c", "f2f1ed"),
               "Blue": ("1b2a40", "8ea6c0"), "Brown": ("2f2019", "b08a68")}
    for name, (a, b) in granite.items():
        for finish, roughness in (("Polished", 0.05), ("Rough", 0.6)):
            lib.add("Stone/Granite", "Granite %s %s" % (name, finish), "glossy", n=node("noise", type="cellular", size=4, octaves=4), t=ramp("#n", code(a), code(b)), albedo="#t", roughness=roughness,
                    **({} if roughness < 0.1 else dict(bump="#n", bumpHeight=0.6)))
    rough = {"Sandstone": ("b98d5c", "dcbd8c", 20), "Limestone": ("b6ad99", "e0d9c8", 30), "Slate": ("2c3136", "5a636b", 35), "Basalt": ("1c1d1f", "48494c", 15), "Terracotta": ("9c4a2c", "cf7a52", 40),
             "Concrete": ("7e7d7a", "aeaca7", 50), "Concrete Dark": ("46474a", "74757a", 50), "Plaster": ("d6d3cb", "f1efe9", 60), "Asphalt": ("1a1b1c", "4b4c4e", 5), "Chalk": ("e4e4df", "fbfbf8", 25),
             "Lava": ("120f0e", "3a302c", 18), "Travertine": ("c4ae8a", "e8dcc3", 45), "Brick Red": ("6e2b1c", "a8492f", 22), "Adobe": ("9a7048", "c79a68", 45), "Pumice": ("9d9b96", "cfcdc7", 8)}
    for name, (a, b, size) in rough.items():
        for style, height in (("Smooth", 0.3), ("Weathered", 1.6)):
            lib.add("Stone/Rough", "%s %s" % (name, style), "diffuse", n=node("noise", type="fbm", size=size, octaves=9), t=ramp("#n", code(a), code(b)), albedo="#t", bump="#n", bumpHeight=height)
    ground = {"Sand Desert": ("b98a52", "e2bd85", 6), "Sand Beach": ("c9b48f", "eadfc6", 5), "Sand Red": ("8a3f22", "c66f41", 6), "Soil": ("2b1c12", "5f4430", 12), "Mud": ("33241a", "5a4433", 30),
              "Snow": ("dfe7ef", "fdfeff", 40), "Ash": ("4a4a4b", "8f8f90", 14), "Moss": ("1f3312", "5f7f2b", 9), "Gravel": ("55524d", "a8a39a", 9), "Salt": ("d9d8d4", "ffffff", 4), "Moon Dust": ("4c4b49", "85837f", 25),
              "Mars Dust": ("6d2f1a", "b9643b", 25)}
    for name, (a, b, size) in ground.items():
        for style, height in (("Fine", 0.4), ("Coarse", 2.0)):
            lib.add("Ground", "%s %s" % (name, style), "diffuse", n=node("noise", type="turbulence" if "Gravel" in name else "fbm", size=size, octaves=8), t=ramp("#n", code(a), code(b)), albedo="#t",
                    bump="#n", bumpHeight=height)

    for name, c, distance, index in (("Water", "f4fbff", 400, 1.333), ("Sea Water", "7fc4c0", 200, 1.34), ("Ice", "dff2fa", 150, 1.31), ("Whisky", "d9862c", 25, 1.36), ("Red Wine", "6d0f22", 8, 1.35),
                                     ("White Wine", "f0e2a0", 40, 1.35), ("Beer", "e0a030", 30, 1.34), ("Olive Oil", "c9b93a", 20, 1.47), ("Honey", "dc8f1e", 12, 1.49), ("Cola", "4a1d0c", 6, 1.34),
                                     ("Tea", "b5561c", 18, 1.33), ("Perfume", "f3d9a8", 40, 1.38), ("Antifreeze", "4fe0a0", 25, 1.43), ("Ink", "10173a", 2, 1.35)):
        lib.add("Liquids", name, "specular", albedo=(1.0, 1.0, 1.0), transmissionColor=code(c), transmissionDepth=distance, index=index, roughness=0.12 if name == "Ice" else 0.0)
    for name, c, radius, scale, roughness in (("Milk", "fbf8f0", (1.0, 0.85, 0.7), 5, 0.05), ("Skin Light", "e8b89c", (1.0, 0.35, 0.18), 3, 0.42), ("Skin Dark", "6e4530", (1.0, 0.4, 0.22), 2, 0.42),
                                              ("Wax White", "f3ecdc", (1.0, 0.8, 0.55), 8, 0.35), ("Wax Red", "b8202a", (1.0, 0.2, 0.15), 6, 0.35), ("Jade", "5fa37a", (0.4, 1.0, 0.6), 6, 0.12),
                                              ("Soap", "f0dfe6", (1.0, 0.75, 0.8), 7, 0.3), ("Cheese", "f0c75a", (1.0, 0.7, 0.3), 5, 0.4), ("Butter", "f6e08e", (1.0, 0.8, 0.4), 5, 0.3),
                                              ("Chocolate", "3d2012", (1.0, 0.45, 0.25), 1, 0.25), ("Ketchup", "a8180e", (1.0, 0.15, 0.08), 1.5, 0.15), ("Alabaster", "efe8dc", (1.0, 0.9, 0.75), 10, 0.2),
                                              ("Porcelain", "f6f6f4", (1.0, 0.95, 0.9), 1.5, 0.04), ("Marshmallow", "fbeef0", (1.0, 0.8, 0.8), 6, 0.7)):
        lib.add("Organic", name, "universal", albedo=code(c), roughness=roughness, medium=1, mediumColor=code(c), mediumRadius=radius, mediumScale=scale, index=1.4)
    for name, width in (("Thin", 0.25), ("Medium", 0.42), ("Thick", 0.7)):
        lib.add("Effects/Iridescent", "Soap Film " + name, "specular", albedo=(1.0, 1.0, 1.0), thinWall=1, filmWidth=width, filmIndex=1.33, index=1.1)
        lib.add("Effects/Iridescent", "Heated Steel " + name, "metallic", albedo=srgb(METALS["Steel"]), roughness=0.15, filmWidth=width, filmIndex=2.2)
        lib.add("Effects/Iridescent", "Pearl " + name, "universal", albedo=code("efe9e2"), roughness=0.25, coating=1, filmWidth=width, filmIndex=1.6)
        lib.add("Effects/Iridescent", "Beetle " + name, "metallic", albedo=code("1f5a34"), roughness=0.2, filmWidth=width, filmIndex=1.7)

    def kelvin(t):
        """Colour of a black body (approximation by Tanner Helland), as seen on the screen."""
        import math
        t /= 100
        r = 255 if t <= 66 else 329.7 * (t - 60) ** -0.1332
        g = 99.47 * math.log(t) - 161.12 if t <= 66 else 288.12 * (t - 60) ** -0.0755
        b = 255 if t >= 66 else 0 if t <= 19 else 138.52 * math.log(t - 10) - 305.04
        return tuple(min(max(v, 0), 255) / 255 for v in (r, g, b))
    for t in (1800, 2200, 2700, 3000, 3500, 4000, 5000, 5600, 6500, 8000, 10000):
        for label, power in (("Soft", 2), ("Bright", 10)):
            lib.add("Emission/Temperature", "Light %d K %s" % (t, label), "diffuse", albedo=(0.0, 0.0, 0.0), emission=kelvin(t), emissionPower=power)
    for name in ("Red", "Orange", "Amber", "Yellow", "Lime", "Green", "Teal", "Sky", "Blue", "Violet", "Magenta", "Pink"):
        lib.add("Emission/Neon", "Neon " + name, "diffuse", albedo=(0.0, 0.0, 0.0), emission=code(COLORS[name]), emissionPower=6)
    for name, a, b in (("Lava Glow", "050202", "ff5a10"), ("Embers", "080303", "ff2a08"), ("Plasma", "080418", "7a5cff"), ("Toxic", "020803", "48ff5a")):
        lib.add("Emission/Effects", name, "diffuse", albedo=(0.02, 0.02, 0.02), n=node("noise", type="ridged", size=35, octaves=6), t=ramp("#n", code(a), code(b), position=0.65), emission="#t", emissionPower=5)

    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "materials.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("// Written by Tools/build_library.py\n" + "\n".join(lib.lines) + "\n")
    print(len(lib.lines), "materials")


# ---- Photo textures ----------------------------------------------------------------------------

AGENT = {"User-Agent": "Mozilla/5.0"}


def fetch(url):
    for attempt in range(4):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers=AGENT), timeout=60) as reply:
                return reply.read()
        except (OSError, http.client.HTTPException):
            if attempt == 3:
                raise
            time.sleep(5 * (attempt + 1))


def recipe(category, name, folder, files):
    """The line for a set of pictures named like Bricks001_1K-JPG_Color.jpg."""
    find = lambda part: next((folder + "/" + f for f in files if f.rsplit(".", 1)[0].endswith("_" + part)), None)
    color, rough, normal, metal, height, opacity = map(find, ("Color", "Roughness", "NormalGL", "Metalness", "Displacement", "Opacity"))
    if not color:
        return None
    # Each picture is a node of its own: file, colour space.
    fields = ["c=image:file=@%s;colorspace=srgb" % color, "albedo=#c"]
    for key, port, path in (("r", "roughness", rough), ("n", "normal", normal), ("m", "metallic", metal), ("o", "opacity", opacity)):
        if path:
            fields = ["%s=image:file=@%s;colorspace=linear" % (key, path), *fields, "%s=#%s" % (port, key)]
    if height:
        # Off until its height is raised: displacement takes memory.
        fields = ["d=image:file=@%s;colorspace=linear" % height, *fields, "displacement=#d", "displacementHeight=0"]
    return "\t".join([category, name, "universal", *fields])


def download(folder, name, link, size):
    """The pictures of one material, stored in a folder of its own; returns their names."""
    data = fetch(link)
    if size and len(data) != size:
        raise OSError("%d bytes instead of %d" % (len(data), size))
    files = []
    os.makedirs(os.path.join(folder, name), exist_ok=True)
    with zipfile.ZipFile(io.BytesIO(data)) as pack:
        for entry in pack.namelist():
            plain = os.path.basename(entry)
            if re.search(r"_(Color|Roughness|NormalGL|Metalness|Displacement|Opacity)\.(jpg|png)$", plain):
                with open(os.path.join(folder, name, plain), "wb") as out:
                    out.write(pack.read(entry))
                files.append(plain)
    return files


def ambientcg(folder, limit, size):
    os.makedirs(folder, exist_ok=True)
    index = os.path.join(folder, "materials.txt")
    lines = open(index, encoding="utf-8").read().splitlines() if os.path.exists(index) else ["// Textures from ambientcg.com, CC0 1.0"]
    known = {line.split("\t")[1] for line in lines if "\t" in line}
    offset, failed = 0, []
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        while len(known) < limit:
            page = json.loads(fetch("https://ambientcg.com/api/v2/full_json?type=Material&sort=Popular&limit=100&offset=%d&include=downloadData,displayData" % offset))
            assets = page["foundAssets"]
            if not assets:
                break
            offset += len(assets)
            jobs = []
            for asset in assets:
                name = asset["assetId"]
                title = "%s (%s)" % (asset.get("displayName") or name, name)
                links = [z for f in asset.get("downloadFolders", {}).values() for g in f.get("downloadFiletypeCategories", {}).values() for z in g.get("downloads", []) if z["attribute"] == size]
                # The name becomes a folder and the address is fetched: nothing but what is expected.
                if title in known or not links or not re.fullmatch(r"\w+", name) or not links[0]["downloadLink"].startswith("https://ambientcg.com/"):
                    continue
                if len(known) + len(jobs) < limit:
                    category = "Photo/" + re.sub(r"[/\t\n]", " ", asset.get("displayCategory") or "Other")
                    jobs.append((category, re.sub(r"[\t\n]", " ", title), name, pool.submit(download, folder, name, links[0]["downloadLink"], int(links[0].get("size") or 0))))
            for category, title, name, job in jobs:
                try:
                    line = recipe(category, title, name, job.result())
                except (OSError, http.client.HTTPException, zipfile.BadZipFile) as error:
                    failed.append(name)
                    print("failed", name, error, flush=True)
                    continue
                if line:
                    known.add(title)
                    lines.append(line)
                    with open(index, "w", encoding="utf-8", newline="\n") as f:
                        f.write("\n".join(lines) + "\n")
                    print(len(known), title, flush=True)
                else:
                    print("no colour picture", name, flush=True)
    print("done:", len(known), "materials,", len(failed), "failed", *failed)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("what", choices=("procedural", "ambientcg"))
    parser.add_argument("folder")
    parser.add_argument("--limit", type=int, default=1200)
    parser.add_argument("--size", default="1K-JPG")
    options = parser.parse_args()
    if options.what == "procedural":
        procedural(options.folder)
    else:
        ambientcg(options.folder, options.limit, options.size)
