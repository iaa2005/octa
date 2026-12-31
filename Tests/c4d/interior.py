"""End to end: the OctaneBench interior, opened and rendered in Cinema 4D. Path in SPEKTRA_OCTANE_BENCH."""
import os
import time

import c4d

from testlib import *

target = c4d.BaseContainer()
target[1000] = "Interior PT"
c4d.plugins.SetWorldPluginData(1000008, target, False)
start = time.time()
doc = c4d.documents.LoadDocument(os.environ["SPEKTRA_OCTANE_BENCH"], c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
check("scene opens", doc is not None)
c4d.plugins.SetWorldPluginData(1000008, c4d.BaseContainer(), False)
print("opened in %.1f s, %d objects, %d materials" % (time.time() - start, len(doc.GetObjects()), len(doc.GetMaterials())))
data = doc.GetActiveRenderData()
width, height, samples = 960, 540, int(os.environ.get("SPEKTRA_FINAL_SAMPLES", "32"))
data[c4d.RDATA_XRES], data[c4d.RDATA_YRES] = width, height
data[c4d.RDATA_FRAMESEQUENCE] = c4d.RDATA_FRAMESEQUENCE_CURRENTFRAME
data[c4d.RDATA_FORMATDEPTH] = c4d.RDATA_FORMATDEPTH_32
post = data.GetFirstVideoPost()
while post.GetType() != RENDERER:
    post = post.GetNext()
post[SAMPLES], post[DENOISER] = samples, 2
bitmap = c4d.bitmaps.MultipassBitmap(width, height, c4d.COLORMODE_RGBf)
start = time.time()
result = c4d.documents.RenderDocument(doc, data.GetDataInstance(), bitmap, c4d.RENDERFLAGS_EXTERNAL)
check("renders", result == c4d.RENDERRESULT_OK, result)
print("rendered in %.1f s" % (time.time() - start))
p = Picture(bitmap, result)
p.save("c4d_interior")
finish()
