"""Inspect daylight and the actual links on displaced materials in a C4D document."""
import math
import os

import c4d


def objects(op):
	while op:
		yield op
		yield from objects(op.GetDown())
		op = op.GetNext()


def describe(doc, owner, path, depth=0):
	if depth > 6:
		return
	for key in (2517, 2533, 2539, 2542, 2580, 2050, 1140, 1141, 1110, 1130, 1050):
		data = owner.GetDataInstance()
		if data.GetType(key) != c4d.DA_ALIASLINK:
			continue
		node = data.GetLink(key, doc)
		if not node:
			continue
		name = path + "/" + str(key)
		d = node.GetDataInstance()
		print(name, node.GetTypeName(), end=" ")
		if node.GetType() == 1029508:
			tr = d.GetLink(1110, doc)
			print(d[1100], "power", d[1109], "gamma", d[1102], "scale", tr.GetDataInstance()[1269] if tr else 1)
		elif node.GetType() == 1029513:
			gradient = d[1131]
			print([gradient.GetKnot(i) for i in range(gradient.GetKnotCount())])
		else:
			print()
		describe(doc, node, name, depth + 1)


def steps():
	for path in os.environ["DOCUMENTS"].split(";"):
		doc = c4d.documents.LoadDocument(path, c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
		assert doc
		doc.ExecutePasses(None, True, True, True, c4d.BUILDFLAGS_NONE)
		camera = doc.GetRenderBaseDraw().GetSceneCamera(doc).GetMg()
		print(path, camera)
		for op in objects(doc.GetFirstObject()):
			if op.GetTag(1029754):
				sun = -op.GetMg().v3.GetNormalized()
				print("Sun", sun, "elevation", math.degrees(math.asin(sun.y)),
					"camera right/up/forward", [sun.Dot(v.GetNormalized()) for v in (camera.v1, camera.v2, camera.v3)])
			for tag in op.GetTags():
				if not tag.CheckType(c4d.Ttexture):
					continue
				m = tag[c4d.TEXTURETAG_MATERIAL]
				if not m or not m.CheckType(1029501) or not m.GetDataInstance().GetLink(2580, doc):
					continue
				print(op.GetName(), op.GetMg(), op.GetRad(), tag[c4d.TEXTURETAG_LENGTHX], tag[c4d.TEXTURETAG_LENGTHY])
				mesh = op.GetCache() or op
				if mesh.CheckType(c4d.Opolygon):
					print("Polygons", mesh.GetPolygonCount())
				describe(doc, m, m.GetName())
		yield 0.02
