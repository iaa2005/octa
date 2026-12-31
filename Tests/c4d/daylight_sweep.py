"""Compare sky, sun and Dirt settings in memory. Never save the input document.

Set DOCUMENT to a C4D file and SWEEP to semicolon-separated rows of factors
for daylight power, sun intensity, north offset, Dirt radius and Dirt strength.
"""
import os
import sys

import c4d

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from terrain_probe import objects
from testlib import CLAMP, DENOISER, DEPTH, OUTPUT, check, finish, render


def scale(node, key, factor):
	data = node.GetDataInstance()
	data.SetFloat(key, data.GetFloat(key) * factor)
	node.SetDirty(c4d.DIRTYFLAGS_DATA)


def srgb(value):
	value = min(max(value, 0), 1)
	return round(255 * (12.92 * value if value <= 0.0031308 else 1.055 * value ** (1 / 2.4) - 0.055))


def steps():
	for index, row in enumerate(os.environ["SWEEP"].split(";")):
		sky, sun, north, radius, strength = map(float, row.split(","))
		doc = c4d.documents.LoadDocument(os.environ["DOCUMENT"], c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
		assert doc
		lights = [op.GetTag(1029754) for op in objects(doc.GetFirstObject()) if op.GetTag(1029754)]
		check("document has daylight", bool(lights))
		for tag in lights:
			scale(tag, 1231, sky)
			scale(tag, 1232, north)
		for material in doc.GetMaterials():
			for shader in objects(material.GetFirstShader()):
				if shader.GetType() == 1029975:
					scale(shader, 1242, radius)
					scale(shader, 1240, strength)
		data = doc.GetActiveRenderData()
		w, h = data[c4d.RDATA_XRES], data[c4d.RDATA_YRES]
		k = float(os.environ.get("SIZE", "400")) / max(w, h)
		w, h = int(w * k), int(h * k)
		p = render(doc, w, h, int(os.environ.get("SPP", "24")), {DENOISER: 2, DEPTH: 12, CLAMP: 10.0, 1016: sun})
		check("render " + row, p.result == c4d.RENDERRESULT_OK, p.result)
		out = c4d.bitmaps.BaseBitmap()
		out.Init(w, h, 24)
		for y in range(h):
			for x in range(w):
				out.SetPixel(x, y, *(srgb(v) for v in p.at(x, y)))
		path = os.path.join(OUTPUT, "daylight_%d.png" % index)
		check(path, out.Save(path, c4d.FILTER_PNG) == c4d.IMAGERESULT_OK)
		yield 0.02
	finish()
