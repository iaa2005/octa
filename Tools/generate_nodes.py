"""Generates the descriptions of the Octa node space from the table below.

    python Tools/generate_nodes.py C4DPlugin/res/nodes C4DPlugin/source/node_table.cpp

Cinema 4D loads the resulting databases when the plugin starts. source/node_materials.cpp
reads the ports by the same identifiers. The second file is the same table for the node editor.
"""
import json
import os
import sys

DATABASE = "net.spektra.nodes"
PREFIX = "net.spektra.node."
VERSION = 11
COLOR, FLOAT = "net.maxon.parametrictype.col<3,float>", "float"
INT, BOOL, URL, ENUM = "int", "bool", "net.maxon.interface.url-C", "net.maxon.datatype.internedid"
TEXT = "net.maxon.interface.string-C"
OSL_CODE = """shader Stripes(
    color colorA = color(0.02, 0.02, 0.02) [[string label = "Color A"]],
    color colorB = color(1, 0.3, 0) [[string label = "Color B"]],
    float scale = 8 [[string label = "Scale", float min = 0, float max = 100]],
    output color c = 0)
{
    float wave = 0.5 + 0.5 * sin((u + v) * scale * M_2PI);
    c = mix(colorA, colorB, smoothstep(0.45, 0.55, wave));
}
"""


def color(id, name, r, g=None, b=None):
    return dict(id=id, name=name, type=COLOR, default=(r, r if g is None else g, r if b is None else b))


def number(id, name, default, low=None, high=None, step=0.01):
    return dict(id=id, name=name, type=FLOAT, default=float(default), low=low, high=high, step=step)


def integer(id, name, default, low=0, high=None):
    return dict(id=id, name=name, type=INT, default=default, low=low, high=high, step=1)


def material(id, name):
    """A port that takes a material."""
    return dict(id=id, name=name, type=COLOR, default=(0.0, 0.0, 0.0), material=True)


def flag(id, name, default=False):
    return dict(id=id, name=name, type=BOOL, default=default)


def choice(id, name, *options):
    return dict(id=id, name=name, type=ENUM, default=options[0][0], options=options)


SURFACE = [
    number("opacity", "Opacity", 1, 0, 1), color("bump", "Bump", 0), number("bumpHeight", "Bump Height", 1, step=0.1),
    color("normal", "Normal", 0.5, 0.5, 1.0), number("normalStrength", "Normal Strength", 1),
    color("displacement", "Displacement", 0), number("displacementHeight", "Displacement Height", 10, step=0.1),
    number("displacementMid", "Displacement Mid Level", 0, 0, 1),
    choice("displacementDetail", "Displacement Level of Detail", ("d256", "256 x 256"), ("d512", "512 x 512"), ("d1024", "1024 x 1024"),
           ("d2048", "2048 x 2048"), ("d4096", "4096 x 4096"), ("d8192", "8192 x 8192"), ("d0", "Points of the mesh only")),
    number("roundRadius", "Round Edges Radius", 0, 0, step=0.1), integer("roundSamples", "Round Edges Samples", 4, 1, 16),
    choice("roundMode", "Round Edges Mode", ("both", "Edges and corners"), ("edges", "Edges only"), ("corners", "Corners only")),
    integer("priority", "Priority", 0, -100, 100),
]
RELIEF = [p for p in SURFACE if p["id"] in ("bump", "bumpHeight", "normal", "normalStrength")]
LAYER_OPACITY = number("opacity", "Layer Opacity", 1, 0, 1)
EMISSION = [color("emission", "Emission", 0), number("emissionPower", "Emission Power", 1, 0, step=0.1),
            flag("doubleSided", "Double Sided Emission", True), flag("transparentEmission", "Transparent Emission")]
FILM = [number("filmWidth", "Film Width (um)", 0, 0), number("filmIndex", "Film Index", 1.45, 1, 8)]
SHEEN = [color("sheen", "Sheen", 0), number("sheenRoughness", "Sheen Roughness", 0.2, 0, 1)]
MEDIUM = [
    flag("medium", "Scattering Medium"), color("mediumColor", "Medium Color", 0.9), color("mediumRadius", "Medium Radius", 1, 0.5, 0.25),
    number("mediumScale", "Medium Scale", 1, 0, step=0.1), number("mediumPhase", "Medium Phase", 0, -1, 1),
]
ABSORPTION = [color("transmissionColor", "Absorption Color", 1), number("transmissionDepth", "Absorption Distance", 0, 0, step=1)]

MATERIALS = {
    "universal": ("Universal Material", [
        color("albedo", "Albedo", 0.7), number("metallic", "Metallic", 0, 0, 1), color("specular", "Specular", 1),
        number("roughness", "Roughness", 0.2, 0, 1), number("anisotropy", "Anisotropy", 0, -1, 1), number("rotation", "Rotation", 0),
        number("index", "Index", 1.5, 1, 8), number("abbe", "Abbe Number (0: no dispersion)", 0, 0, step=1),
        number("transmission", "Transmission", 0, 0, 1), *ABSORPTION, flag("thinWall", "Thin Wall"),
        number("diffuseTransmission", "Diffuse Transmission", 0, 0, 1), color("diffuseTransmissionColor", "Diffuse Transmission Color", 1),
        number("coating", "Coating", 0, 0, 1), number("coatingRoughness", "Coating Roughness", 0, 0, 1),
        number("coatingIndex", "Coating Index", 1.5, 1, 8), color("coatingNormal", "Coating Normal", 0.5, 0.5, 1.0), color("coatingColor", "Coating Color", 1),
        *SHEEN, *FILM, *MEDIUM, *EMISSION, *SURFACE]),
    "diffuse": ("Diffuse Material", [
        color("albedo", "Diffuse", 0.7), number("diffuseTransmission", "Transmission", 0, 0, 1),
        color("diffuseTransmissionColor", "Transmission Color", 1), *MEDIUM, *EMISSION, *SURFACE]),
    "glossy": ("Glossy Material", [
        color("albedo", "Diffuse", 0.7), color("specular", "Specular", 1), number("roughness", "Roughness", 0.0632, 0, 1),
        number("anisotropy", "Anisotropy", 0, -1, 1), number("rotation", "Rotation", 0), number("index", "Index", 1.3, 1, 8),
        *SHEEN, *FILM, *SURFACE]),
    "specular": ("Specular Material", [
        color("specular", "Reflection", 1), color("albedo", "Transmission", 1), number("roughness", "Roughness", 0, 0, 1),
        number("index", "Index", 1.3, 1, 8), number("abbe", "Abbe Number (0: no dispersion)", 0, 0, step=1),
        *ABSORPTION, flag("thinWall", "Thin Wall"), *FILM, *MEDIUM, *SURFACE]),
    "metallic": ("Metallic Material", [
        color("albedo", "Specular", 0.9), number("roughness", "Roughness", 0.0632, 0, 1), number("anisotropy", "Anisotropy", 0, -1, 1),
        number("rotation", "Rotation", 0), *SHEEN, *FILM, *SURFACE]),
    "mixmaterial": ("Mix Material", [
        material("material1", "Material 1"), material("material2", "Material 2"), number("amount", "Amount", 0.5, 0, 1)]),
    "standardsurface": ("Standard Surface Material", [
        number("baseWeight", "Base Weight", 1, 0, 1), color("albedo", "Base Color", 0.8), number("metallic", "Metalness", 0, 0, 1),
        number("specularWeight", "Specular Weight", 1, 0, 1), color("specular", "Specular Color", 1), number("roughness", "Specular Roughness", 0.2, 0, 1),
        number("index", "Specular IOR", 1.5, 1, 8), number("anisotropy", "Specular Anisotropy", 0, -1, 1), number("rotation", "Specular Rotation", 0),
        number("transmission", "Transmission Weight", 0, 0, 1), color("transmissionColor", "Transmission Color", 1), number("transmissionDepth", "Transmission Depth", 0, 0, step=1),
        number("abbe", "Dispersion Abbe (0: off)", 0, 0, step=1), flag("thinWall", "Thin Wall"),
        number("subsurface", "Subsurface Weight", 0, 0, 1), color("mediumColor", "Subsurface Color", 1), color("mediumRadius", "Subsurface Radius", 1),
        number("mediumScale", "Subsurface Scale", 1, 0, step=0.1), number("mediumPhase", "Subsurface Anisotropy", 0, -1, 1),
        number("coating", "Coating Weight", 0, 0, 1), color("coatingColor", "Coating Color", 1), number("coatingRoughness", "Coating Roughness", 0.1, 0, 1),
        number("coatingIndex", "Coating IOR", 1.5, 1, 8), color("coatingNormal", "Coating Normal", 0.5, 0.5, 1.0),
        number("sheenWeight", "Sheen Weight", 0, 0, 1), color("sheen", "Sheen Color", 1), number("sheenRoughness", "Sheen Roughness", 0.3, 0, 1),
        number("emissionPower", "Emission Weight", 0, 0, step=0.1), color("emission", "Emission Color", 1), flag("doubleSided", "Double Sided Emission", True),
        *FILM, *SURFACE]),
    "hair": ("Hair Material", [
        choice("mode", "Mode", ("albedo", "Albedo + Specular"), ("melanin", "Melanin + Pheomelanin")),
        color("albedo", "Albedo", 0.45, 0.22, 0.1), color("specular", "Specular", 1), number("melanin", "Melanin", 1, 0, 8), number("pheomelanin", "Pheomelanin", 0.3, 0, 8),
        number("index", "Index of Refraction", 1.55, 1, 3), number("roughness", "Longitudinal Roughness", 0.2, 0, 1),
        number("azimuthalRoughness", "Azimuthal Roughness", 0.2, 0, 1), number("offset", "Offset", 2, -10, 10, step=0.1),
        number("randomIntensity", "Random Intensity", 0, 0, 1), number("randomFrequency", "Random Frequency", 1, 0, step=0.1),
        number("randomOffset", "Random Offset", 0), color("randomAlbedo", "Random Albedo", 0.1, 0.05, 0.02), number("opacity", "Opacity", 1, 0, 1),
        color("emission", "Emission", 0), number("emissionPower", "Emission Power", 1, 0, step=0.1), integer("priority", "Priority", 0, -100, 100)]),
    "toon": ("Toon Material", [
        color("albedo", "Diffuse", 0.7), color("specular", "Specular", 0), number("roughness", "Roughness", 0.3, 0, 1),
        choice("lighting", "Lighting Mode", ("lights", "Toon lights"), ("camera", "Camera light")),
        color("diffuseRamp", "Toon Diffuse Ramp", 0), color("specularRamp", "Toon Specular Ramp", 0),
        color("outlineColor", "Outline Color", 0), number("outlineThickness", "Outline Thickness", 0.2, 0, 1), *SURFACE]),
    "composite": ("Composite Material", [material("material%d" % i, "Material %d" % i) for i in range(1, 9)]),
    "layered": ("Layered Material", [material("base", "Base Material"), *(material("layer%d" % i, "Layer %d" % i) for i in range(1, 9))]),
    "layerdiffuse": ("Diffuse Layer", [color("albedo", "Diffuse", 0.7), LAYER_OPACITY, *RELIEF]),
    "layermetallic": ("Metallic Layer", [
        color("albedo", "Specular", 0.9), number("roughness", "Roughness", 0.1, 0, 1), number("anisotropy", "Anisotropy", 0, -1, 1), number("rotation", "Rotation", 0),
        *FILM, LAYER_OPACITY, *RELIEF]),
    "layerspecular": ("Specular Layer", [
        color("albedo", "Specular", 1), number("roughness", "Roughness", 0.05, 0, 1), number("index", "Index", 1.5, 1, 8), number("anisotropy", "Anisotropy", 0, -1, 1),
        number("rotation", "Rotation", 0), LAYER_OPACITY, *RELIEF]),
    "layersheen": ("Sheen Layer", [color("albedo", "Sheen", 1), number("sheenRoughness", "Roughness", 0.2, 0, 1), LAYER_OPACITY, *RELIEF]),
    "clipping": ("Clipping Material", [flag("enabled", "Enabled", True), material("intersection", "Intersection"), integer("priority", "Priority", 100, -100, 100)]),
    "null": ("Null Material", [number("opacity", "Opacity", 1, 0, 1), *MEDIUM, *ABSORPTION, integer("priority", "Priority", 0, -100, 100)]),
    "portal": ("Portal Material", [flag("enabled", "Enabled", True)]),
    "shadowcatcher": ("Shadow Catcher Material", [flag("enabled", "Enabled", True), number("opacity", "Opacity", 1, 0, 1)]),
}
PLACEMENT = [
    number("scaleX", "Scale U", 1), number("scaleY", "Scale V", 1), number("offsetX", "Offset U", 0), number("offsetY", "Offset V", 0),
    number("rotation", "Rotation", 0),
]
CONVERSIONS = (
    ("none", "No Conversion"), ("tohsv", "RGB to HSV"), ("fromhsv", "HSV to RGB"),
    ("tohsl", "RGB to HSL"), ("fromhsl", "HSL to RGB"), ("tosrgb", "Linear to sRGB"),
    ("fromsrgb", "sRGB to Linear"), ("toxyy", "RGB to xyY"), ("fromxyy", "xyY to RGB"),
    ("toxyz", "RGB to XYZ"), ("fromxyz", "XYZ to RGB"),
)
TEXTURES = {
    "image": ("Image Texture", [
        dict(id="file", name="File", type=URL), color("power", "Power", 1),
        choice("colorspace", "Color Space", ("srgb", "sRGB"), ("linear", "Linear")), flag("invert", "Invert"),
        choice("wrap", "Border Mode", ("repeat", "Repeat"), ("mirror", "Mirror"), ("clamp", "Clamp"), ("black", "Black")), *PLACEMENT]),
    "triplanar": ("Triplanar", [
        dict(id="file", name="File", type=URL), color("power", "Power", 1),
        choice("colorspace", "Color Space", ("srgb", "sRGB"), ("linear", "Linear")),
        number("size", "Size", 100, 0.001, step=1), number("blend", "Blend Sharpness", 4, 1, 64)]),
    "rgb": ("RGB Spectrum", [color("color", "Color", 0.7)]),
    "float": ("Float Texture", [number("value", "Value", 0.5)]),
    "noise": ("Noise", [
        color("power", "Power", 1),
        choice("type", "Type", ("perlin", "Perlin"), ("fbm", "Circular"), ("turbulence", "Turbulence"), ("ridged", "Ridged"), ("cellular", "Chips"), ("marble", "Marble")),
        number("size", "Size", 100, 0.001, step=1), integer("octaves", "Octaves", 5, 1, 16), number("lacunarity", "Lacunarity", 2, 1, 8),
        number("omega", "Omega", 0.5, 0, 1), number("offset", "Offset", 0), number("variance", "Variance (Marble)", 0.2, 0),
        choice("space", "Coordinates", ("object", "Object"), ("world", "World"), ("uv", "UV"))]),
    "checks": ("Checks", [
        color("color1", "Color 1", 0), color("color2", "Color 2", 1), number("scaleX", "Tiles U", 8, 0), number("scaleY", "Tiles V", 8, 0),
        number("offsetX", "Offset U", 0), number("offsetY", "Offset V", 0), number("angle", "Rotation", 0)]),
    "gradient": ("Gradient", [
        color("input", "Input", 0.5), color("start", "Start", 0), color("middle", "Middle", 0.5), number("position", "Middle Position", 0.5, 0, 1),
        color("end", "End", 1), choice("interpolation", "Interpolation", ("linear", "Linear"), ("smooth", "Smooth"), ("constant", "Constant"))]),
    "falloff": ("Falloff Map", [
        number("minimum", "Minimum Value", 0), number("maximum", "Maximum Value", 1), number("skew", "Falloff Skew Factor", 6, 0.01, 16),
        choice("mode", "Mode", ("eye", "Normal vs. Eye Ray"), ("vector90", "Normal vs. Vector 90deg"), ("vector180", "Normal vs. Vector 180deg")),
        number("directionX", "Direction X", 0), number("directionY", "Direction Y", 1), number("directionZ", "Direction Z", 0)]),
    "dirt": ("Dirt", [
        number("strength", "Strength", 1, 0), number("radius", "Radius", 10, 0, step=0.1), number("spread", "Spread", 1, 0, 1),
        flag("invert", "Invert Normal")]),
    "colorcorrection": ("Color Correction", [
        color("input", "Texture", 0.7), number("brightness", "Brightness", 1), number("gamma", "Gamma", 1, 0.01, 8), number("contrast", "Contrast", 1),
        number("hue", "Hue", 0, -1, 1), number("saturation", "Saturation", 1, 0), number("gain", "Gain", 1), flag("invert", "Invert")]),
    "mix": ("Mix Texture", [number("amount", "Amount", 0.5, 0, 1), color("input1", "Texture 1", 0), color("input2", "Texture 2", 1)]),
    "multiply": ("Multiply Texture", [color("input1", "Texture 1", 1), color("input2", "Texture 2", 1)]),
    "add": ("Add Texture", [color("input1", "Texture 1", 0), color("input2", "Texture 2", 0)]),
    "subtract": ("Subtract Texture", [color("input1", "Texture 1", 1), color("input2", "Texture 2", 0)]),
    "clamp": ("Clamp Texture", [color("input", "Input", 0.5), number("minimum", "Minimum", 0), number("maximum", "Maximum", 1)]),
    "invert": ("Invert Texture", [color("input", "Texture", 0)]),
    "random": ("Random Color", [integer("seed", "Random Seed", 0)]),
    "instancecolor": ("Instance Color", []),
    "instancerange": ("Instance Range", [integer("maximum", "Maximum ID", 100, 1)]),
    "instanceweight": ("Instance Weight", []),
    "wcoordinate": ("W Coordinate", [number("translation", "Translation", 0), number("scale", "Scale", 1), integer("border", "Border Mode", 0, 0, 3), flag("invert", "Invert")]),
    "side": ("Polygon Side", [color("front", "Front", 1), color("back", "Back", 0)]),
    "uv": ("UV Coordinates", []),
    # A parameter of the shader takes the port of its number: inputN for colours and vectors, valueN for numbers.
    "osl": ("OSL Texture", [
        dict(id="code", name="Code", type=TEXT, default=OSL_CODE), dict(id="file", name="Image", type=URL),
        choice("colorspace", "Color Space", ("srgb", "sRGB"), ("linear", "Linear")),
        *(p for i in range(1, 9) for p in (color("input%d" % i, "Color %d" % i, *{1: (0.02,), 2: (1, 0.3, 0)}.get(i, (0,))), number("value%d" % i, "Value %d" % i, {3: 8}.get(i, 0), step=0.1)))]),
    "imagetiles": ("Image Tiles", [
        dict(id="file", name="File or Directory", type=URL), dict(id="pattern", name="Pattern (%i, %u, %v or <UDIM>)", type=TEXT, default=""),
        dict(id="files", name="Files (semicolon separated)", type=TEXT, default=""),
        integer("columns", "Columns", 10, 1, 4096), integer("rows", "Rows", 100, 1, 4096),
        integer("first", "First Number", 1001, 0, 999999), integer("digits", "Digits", 4, 1, 12),
        color("empty", "Empty Tile Color", 0), color("power", "Power", 1),
        choice("colorspace", "Color Space", ("srgb", "sRGB"), ("linear", "Linear")), flag("invert", "Invert"), *PLACEMENT]),
    "instancehighlight": ("Instance Highlight", [color("highlight", "Highlight", 1), color("regular", "Regular", 0), integer("instanceId", "Instance ID", 0, 0, 2147483647), flag("invert", "Swap Colors")]),
    "voronoi": ("Voronoi", [choice("mode", "Output", ("distance", "Distance"), ("cell", "Cell Color"), ("edges", "Smooth Contours")),
        number("frequency", "Frequency", 12, 0), number("time", "Time", 0), flag("glossy", "Glossy"), flag("uv", "Mesh UV")]),
    "cinemanoise": ("Cinema 4D Noise", [color("power", "Power", 1), flag("uv", "Mesh UV"),
        choice("type", "Noise", ("noise0", "Box"),
            ("noise1", "Blistered Turbulence"),
            ("noise2", "Buya"),
            ("noise3", "Cell Noise"),
            ("noise4", "Cranal"),
            ("noise5", "Dents"),
            ("noise6", "Displaced Turbulence"),
            ("noise7", "FBM"),
            ("noise8", "Hama"),
            ("noise9", "Luka"),
            ("noise10", "Mod Noise"),
            ("noise11", "Naki"),
            ("noise12", "Noise"),
            ("noise13", "Nutous"),
            ("noise14", "Ober"),
            ("noise15", "Pezo"),
            ("noise16", "Poxo"),
            ("noise17", "Sema"),
            ("noise18", "Stupl"),
            ("noise19", "Turbulence"),
            ("noise20", "VL Noise"),
            ("noise21", "Wavy Turbulence"),
            ("noise22", "Cell Voronoi"),
            ("noise23", "Displaced Voronoi"),
            ("noise24", "Voronoi 1"),
            ("noise25", "Voronoi 2"),
            ("noise26", "Voronoi 3"),
            ("noise27", "Zada"),
            ("noise28", "Fire"),
            ("noise29", "Electric"),
            ("noise30", "Gaseous"),
            ("noise31", "Ridged Multi Fractal"),
            ("noise32", "Sparse Convolution")),
        number("scaleX", "ScaleX", 1),
        number("scaleY", "ScaleY", 1),
        number("scaleZ", "ScaleZ", 1),
        number("octaves", "Octaves", 5),
        number("lacunarity", "Lacunarity", 2.1),
        number("gain", "Gain", 0.25),
        number("time", "Time", 0),
        integer("seed", "Seed", 0, -2147483647, 2147483647),
        flag("absolute", "Absolute"),
        flag("use4d", "Use 4D"),
        number("radius", "Sample Radius", 0),
        number("offsetX", "OffsetX", 0),
        number("offsetY", "OffsetY", 0),
        number("offsetZ", "OffsetZ", 0),
        number("rotation", "Rotation", 0)]),
    "cosinemix": ("Cosine Mix", [color("amount", "Amount", 0.5), color("first", "First", 0), color("second", "Second", 1)]),
    "rayswitch": ("Ray Switch", [color("camera", "Camera", 1), color("shadow", "Shadow", 1), color("diffuse", "Diffuse", 1), color("reflection", "Reflection", 1), color("refraction", "Refraction", 1), color("ao", "AO", 1), color("photon", "Photon", 1)]),
    "channelpick": ("Channel Pick", [color("input", "Input", 0),
        integer("channel", "Channel (0-2)", 0, 0, 2),
        choice("conversion", "Conversion", *CONVERSIONS)]),
    "channelmerge": ("Channel Merge", [color("red", "Red", 0), color("green", "Green", 0), color("blue", "Blue", 0),
        choice("conversion", "Conversion", *CONVERSIONS)]),
    "channelinvert": ("Channel Invert", [color("input", "Input", 0),
        flag("red", "Red"),
        flag("green", "Green"),
        flag("blue", "Blue")]),
    "curvature": ("Curvature", [color("map", "Map", 1),
        number("radius", "Radius", 1),
        number("strength", "Strength", 1),
        number("spread", "Spread", 1),
        integer("mode", "Mode (1 Concave, 2 Convex, 3 Both)", 2, 1, 3),
        number("tolerance", "Tolerance", 0.5),
        number("offset", "Offset", 0.005),
        flag("flip", "Invert Normal")]),
    "sinewave": ("Sine Wave", [color("phase", "Phase", 0),
        number("scaleX", "Scale U", 1),
        number("scaleY", "Scale V", 1),
        number("offsetX", "Offset U", 0),
        number("offsetY", "Offset V", 0),
        flag("circular", "Circular"),
        integer("wave", "Wave (0 Sine, 1 Triangle, 2 Saw)", 0, 0, 2),
        number("angle", "Rotation", 0)]),
    "imageadjustment": ("Image Adjustment", [color("input", "Input", 0), color("tint", "Tint", 1), color("center", "Center", 1, 0.4, 0.3),
        number("strength", "Strength", 1),
        flag("bypass", "Bypass"),
        flag("limitHue", "Limit Hue"),
        number("width", "Hue Width", 10),
        number("brightness", "Brightness", 1),
        number("contrast", "Contrast", 1),
        number("lift", "Lift", 0),
        number("pivot", "Pivot", 0.5),
        number("gamma", "Gamma", 1),
        number("shift", "Hue Shift", 0),
        number("saturation", "Saturation", 100),
        number("tintStrength", "Tint Strength", 0),
        integer("mapR", "Map Red", 0, 0, 9),
        integer("mapG", "Map Green", 1, 0, 9),
        integer("mapB", "Map Blue", 2, 0, 9),
        number("softness", "Hue Softness", 10),
        number("low", "Clamp Low", 0),
        number("high", "Clamp High", 1),
        flag("inverse", "Inverse Gamma"),
        flag("remap", "Channel Mapping", False),
        flag("levels", "Brightness Adjustment", True),
        flag("colorize", "Color Adjustment", False),
        flag("clamp", "Clamp", True),
        flag("negative", "Invert")]),
    "ridgedfractal": ("Ridged Fractal", [color("power", "Power", 1), color("ridge", "Ridge", 0.8), color("lacunarity", "Lacunarity", 0.5),
        number("scaleX", "Scale U", 1),
        number("scaleY", "Scale V", 1),
        number("offsetX", "Offset U", 0),
        number("offsetY", "Offset V", 0),
        number("octaves", "Octaves", 5),
        number("omega", "Omega", 0.5),
        number("angle", "Rotation", 0)]),
    "outputtint": ("Output Tint", [color("input", "Input", 0), color("shadows", "Shadows", 0),
        color("midtones", "Midtones", 0.2), color("highlights", "Highlights", 1),
        number("level", "Midtone Level", 0.2, 0, 1), number("strength", "Strength", 1, 0, 1)]),

}


def data(kind, value):
    return {"dataType": kind, "content": value}


def ident(value):
    return data("net.maxon.datatype.id", value)


def interned(value):
    return data("net.maxon.datatype.internedid", value)


def text(value):
    return data("net.maxon.interface.string-C", value)


def dictionary(entries):
    flat = []
    for key, value in entries:
        flat += [key, value]
    return {"referenceDataType": "net.maxon.interface.datadictionary-C", "_impl": {"_mode": 1, "_keyType": "net.maxon.datatype.internedid", "_fastData": flat}}


B, D, U, S = "net.maxon.description.base.", "net.maxon.description.data.base.", "net.maxon.description.ui.base.", "net.maxon.description.string.base."


def include(base):
    return dictionary([(B + "command", ident("include")), (B + "identifier", interned(base)), (D + "generateignoreheader", data("bool", True)), (D + "include", ident(base))])


def attribute(identifier, *entries, command="attribute"):
    return dictionary([(B + "command", ident(command)), (B + "identifier", interned(identifier)), *entries])


def definition(info, items):
    return {"referenceClassType": "net.maxon.class.datadescriptiondefinition", "_info": dictionary(info) if info else {}, "_description": items}


def port_data(p):
    kind = p["type"]
    entries = [(D + "classification", ident("input")), (D + "datatype", ident(kind))]
    if kind == COLOR:
        entries.append((D + "defaultvalue", data("net.maxon.parametrictype.col<3,float64>", dict(zip("rgb", map(float, p["default"]))))))
    elif kind in (FLOAT, INT):
        cast = float if kind == FLOAT else int
        raw = "float64" if kind == FLOAT else "int64"
        entries.append((D + "defaultvalue", data(raw, cast(p["default"]))))
        low, high = p["low"], p["high"]
        if low is not None and high is None:
            high = 1000000
        entries.append((D + "limitvalue", ident("none" if low is None and high is None else "both")))
        if high is not None:
            entries.append((D + "maxvalue", data(raw, cast(high))))
        if low is not None:
            entries.append((D + "minvalue", data(raw, cast(low))))
    elif kind == BOOL:
        entries.append((D + "defaultvalue", data("bool", p["default"])))
    elif kind == ENUM:
        entries.append((D + "defaultvalue", interned(p["default"])))
        entries.append((D + "enum", {"dataType": "(net.maxon.datatype.id,net.maxon.datatype.data)", "isArray": True,
                                     "content": [{"_0": o[0], "_1": interned(o[0])} for o in p["options"]]}))
    elif kind == TEXT:
        entries.append((D + "defaultvalue", text(p["default"])))
    if kind in (BOOL, ENUM, URL, INT, TEXT):
        entries.append(("net.maxon.node.attribute.constantparameter", data("bool", True)))
        entries.append(("net.maxon.node.attribute.hideportinnodegraph", data("bool", True)))
    return attribute(p["id"], *entries)


def port_gui(p):
    gui = {COLOR: "color", FLOAT: "number", INT: "number", BOOL: "bool", URL: "url", ENUM: "enum", TEXT: "string"}[p["type"]]
    entries = [(U + "groupid", interned("net.maxon.node.base.group.inputs")), (U + "guitypeid", ident("net.maxon.ui." + gui))]
    if gui == "number":
        entries.append((U + "addminmax.stepvalue", data("float64", float(p["step"]))))
        if p["type"] == FLOAT and p["low"] in (0, -1) and p["high"] == 1:
            entries.append(("net.maxon.description.ui.net.maxon.ui.number.slider", data("bool", True)))
    return attribute(p["id"], *entries)


# Groups of the node editor, by port. Everything else stands on its own at the top.
GROUPS = {
    "Transmission layer": "transmission transmissionColor transmissionDepth thinWall diffuseTransmission diffuseTransmissionColor",
    "Coating layer": "coating coatingRoughness coatingIndex coatingNormal coatingColor",
    "Sheen layer": "sheen sheenRoughness sheenWeight",
    "Thin film layer": "filmWidth filmIndex",
    "Medium": "subsurface medium mediumColor mediumRadius mediumScale mediumPhase",
    "Emission": "emission emissionPower doubleSided transparentEmission",
    "Geometric properties": "opacity bump bumpHeight normal normalStrength displacement displacementHeight displacementMid displacementDetail roundRadius roundSamples roundMode priority",
    "Randomness": "randomIntensity randomFrequency randomOffset randomAlbedo",
    "Toon": "lighting diffuseRamp specularRamp outlineColor outlineThickness",
    "Transform": "scaleX scaleY offsetX offsetY",
}
CATEGORIES = {
    "MATERIAL": list(MATERIALS),
    "TEXTURE": ["image", "imagetiles", "rgb", "float", "wcoordinate", "uv"],
    "GENERATOR": ["ridgedfractal", "sinewave", "cinemanoise", "voronoi", "instancehighlight", "checks", "dirt", "falloff", "instancecolor", "instancerange", "instanceweight", "noise", "osl", "random", "side"],
    "MAPPING": ["outputtint", "imageadjustment", "curvature", "channelinvert", "channelmerge", "channelpick", "rayswitch", "cosinemix", "add", "clamp", "colorcorrection", "gradient", "invert", "mix", "multiply", "subtract", "triplanar"],
}


def write_table(path):
    """The nodes and their ports as C++."""
    kinds = {COLOR: "COLOR", FLOAT: "NUMBER", INT: "INTEGER", BOOL: "FLAG", URL: "FILE", ENUM: "CHOICE", TEXT: "TEXT"}
    groups = {port: name for name, ports in GROUPS.items() for port in ports.split()}
    quote = lambda value: '"%s"' % value
    lines = ["// Generated by Tools/generate_nodes.py", '#include "node_table.h"', "", "namespace spektra", "{", "", "namespace", "{", ""]
    table = []
    for category, keys in CATEGORIES.items():
        for key in keys:
            name, ports = (MATERIALS.get(key) or TEXTURES[key])
            rows = []
            for p in ports:
                options = "nullptr, 0"
                if p["type"] == ENUM:
                    lines.append("const NodeOption g_%s_%s[] = { %s };" % (key, p["id"], ", ".join("{ %s, %s }" % (quote(o[0]), quote(o[1])) for o in p["options"])))
                    options = "g_%s_%s, %d" % (key, p["id"], len(p["options"]))
                default = p.get("default", 0)
                values = [float(v) for v in default] if p["type"] == COLOR else [float(default)] * 3 if p["type"] in (FLOAT, INT, BOOL) else [0.0] * 3
                low, high = p.get("low"), p.get("high")
                group = "nullptr" if key in ("mixmaterial", "clipping", "null", "shadowcatcher") or key.startswith("layer") or p["id"] not in groups or (key not in MATERIALS and groups[p["id"]] != "Transform") or key == "checks" else quote(groups[p["id"]])
                material = p.get("material")
                rows.append("	{ %s, %s, NodePort::%s, { %s }, %s, %s, %s, %s, %s }," % (
                    quote(p["id"]), quote(p["name"]), "MATERIAL" if material else kinds[p["type"]], ", ".join(map(repr, values)),
                    repr(float(low)) if low is not None else "-1e9", repr(float(high)) if high is not None else "1e9", repr(float(p.get("step", 1))), group, options))
            if rows:
                lines += ["const NodePortInfo g_%s[] = {" % key, *rows, "};"]
            table.append("	{ %s, %s, NodeCategory::%s, %s, %d }," % (quote(PREFIX + key), quote(name), category, "g_" + key if rows else "nullptr", len(rows)))
    assert sorted(k for keys in CATEGORIES.values() for k in keys) == sorted([*MATERIALS, *TEXTURES])
    lines += ["", "const NodeInfo g_nodes[] = {", *table, "};", "", "} // namespace", "",
              "const NodeInfo* GetNodeTable(Int32& count)", "{", "	count = Int32(sizeof(g_nodes) / sizeof(g_nodes[0]));", "	return g_nodes;", "}", "", "} // namespace spektra", ""]
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))


def main(folder):
    descriptions, guis, strings = [], [], []
    for table, material in ((MATERIALS, True), (TEXTURES, False)):
        for key, (name, ports) in table.items():
            identifier = PREFIX + key
            assert len({p["id"] for p in ports}) == len(ports), identifier
            info = [("net.maxon.description.data.info.classification", ident("node")),
                    ("net.maxon.description.data.info.processor", ident("net.spektra.nodespace.descriptionprocessor"))]
            output = attribute("result", (D + "classification", ident("output")), (D + "datatype", ident(COLOR)),
                               ("net.maxon.node.attribute.ispreviewport", data("bool", True)))
            descriptions += [identifier, definition(info, [include("net.maxon.node.base"), *map(port_data, ports), output])]
            output = attribute("result", (U + "groupid", interned("net.maxon.node.base.group.outputs")), (U + "guitypeid", ident("")))
            guis += [identifier, definition([("net.maxon.description.ui.info.menucategory", ident("net.maxon.assetcategory.uncategorized"))], [include("net.maxon.node.base"), *map(port_gui, ports), output])]
            lines = [include("net.maxon.node.base")]
            for p in [*ports, dict(id="result", name="Material" if material else "Result", type=COLOR)]:
                lines.append(attribute(p["id"], (S + "translatedstring", text(p["name"]))))
                for option, label in p.get("options", ()):
                    lines.append(attribute(p["id"] + "#enum#" + option, (S + "translatedstring", text(label)), command="string"))
            lines.append(attribute("net.maxon.object.base.name", (S + "translatedstring", text(name)), command="exportedstring"))
            strings += [identifier, definition([], lines)]
    space = "net.spektra.nodespace.spektra"
    descriptions += [space, definition([], [include("net.maxon.nodespace.base")])]
    strings += [space, definition([], [include("net.maxon.nodespace.base"),
                attribute("net.maxon.object.base.name", (S + "translatedstring", text("Octa")), command="exportedstring")])]
    os.makedirs(folder, exist_ok=True)

    def write(name, identification, content):
        with open(os.path.join(folder, name), "w", encoding="utf-8", newline="\n") as f:
            json.dump({"identification": identification, "content": content}, f, indent=1, ensure_ascii=False)
            f.write("\n")

    write(DATABASE + ".db.json", "net.maxon.fileid.descriptiondefinition",
          {"_descriptionsVersion": VERSION, "_descriptions": descriptions, "_guiDescriptionsVersion": VERSION, "_guiDescriptions": guis})
    write(DATABASE + ".db.en-US.json", "net.maxon.fileid.descriptiondefinition", {"_dbVersion": VERSION, "_db": strings})


if __name__ == "__main__":
    main(sys.argv[1])
    if len(sys.argv) > 2:
        write_table(sys.argv[2])
