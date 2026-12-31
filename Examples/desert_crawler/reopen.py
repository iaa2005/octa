"""Opens the saved desert crawler again and compares it with the picture of the script."""
import os
import sys

import c4d

HERE = os.environ["SPEKTRA_TEST_FOLDER"]
sys.path.insert(0, os.path.join(HERE, "..", "..", "Tests", "c4d"))
sys.modules.pop("testlib", None)
from testlib import *

doc = c4d.documents.LoadDocument(os.path.join(HERE, "desert_crawler.c4d"), c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
check("the scene opens", doc is not None)
data = doc.GetActiveRenderData()
post = data.GetFirstVideoPost()
while post and post.GetType() != RENDERER:
    post = post.GetNext()
print("settings", [post[k] for k in (SAMPLES, DEPTH, CLAMP, ENV_POWER, DENOISER)])
check("Octa is chosen", data[c4d.RDATA_RENDERENGINE] == RENDERER and post[SAMPLES] == 128, (data[c4d.RDATA_XRES], post[SAMPLES]))
for name in ("Haze", "Dust", "Sky", "Sun", "Desert", "Mountains", "Crawler"):
    check(name + " is there", doc.SearchObject(name) is not None)
data[c4d.RDATA_XRES], data[c4d.RDATA_YRES] = 300, 300
post[SAMPLES] = 32
bitmap = c4d.bitmaps.MultipassBitmap(300, 300, c4d.COLORMODE_RGBf)
result = Picture(bitmap, c4d.documents.RenderDocument(doc, data.GetDataInstance(), bitmap, c4d.RENDERFLAGS_EXTERNAL))
result.save("desert_crawler_reopened")
first = c4d.bitmaps.BaseBitmap()
first.InitWith(os.path.join(OUTPUT, "desert_crawler.png"))
error = total = 0.0
for y in range(0, 300, 6):
    for x in range(0, 300, 6):
        for a, b in zip(result.at(x, y), first.GetPixel(x, y)):
            error += abs(min(max(a, 0), 1) ** (1 / 2.2) - b / 255.0)
            total += b / 255.0
check("the picture is the same", error / total < 0.05, error / total)
finish()
