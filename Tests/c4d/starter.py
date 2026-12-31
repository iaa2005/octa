"""OTOY's Universal Material Starter Set, opened in Cinema 4D and compared with the engine's own import.

SPEKTRA_STARTER names a folder with one scene per material, m00.ocs to m77.ocs: the package
"Octane Universal Material Set v02.orbx" unpacked, with the shader ball connected to another
universal material each time. The output folder needs starterNN.raw from
    spektra_octane mNN.ocs 1 starterNN.raw 128 160
"""
import os

import c4d

from octanelib import *
from testlib import *

folder = os.environ["SPEKTRA_STARTER"]
for index, name in ((8, "gold"), (5, "gradient"), (72, "coating"), (57, "scattering")):
    target = c4d.BaseContainer()
    target[1000] = "Render target"
    c4d.plugins.SetWorldPluginData(1000008, target, False)
    doc = c4d.documents.LoadDocument(os.path.join(folder, "m%02d.ocs" % index), c4d.SCENEFILTER_OBJECTS | c4d.SCENEFILTER_MATERIALS)
    check(name + " opens", doc is not None)
    if doc:
        without_imager(doc)
        picture = render_opened(doc, 160, 160, 128)
        picture.save("c4d_starter_" + name)
        compare(name + " looks as in the engine", picture, engine_picture("starter%02d.raw" % index, 160), 160, 160, 0.04)
finish()
