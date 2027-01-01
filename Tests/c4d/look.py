"""Look is opt-in and composes with the camera imager."""
import c4d
from testlib import *


def steps():
    doc = document()
    cam = camera(doc, (0, 0, -300))
    tag = cam.MakeTag(CAMERA_TAG)
    tag[1101] = 0.5
    add(doc, c4d.Osphere, m=material(doc, c4d.Vector(0.5)), PRIM_SPHERE_RAD=50.0)

    def swatch(options):
        pic = render(doc, 32, 32, 8, {ENV_POWER: 0.5, ENV_COLOR: c4d.Vector(1.0), **options})
        return pic.mean(0, 0, 4, 4)

    plain = swatch({})
    near("camera exposure", plain[1], 0.25, 0.005)
    near("off ignores values", swatch({1152: 2.0})[1], plain[1], 0.001)
    near("neutral", swatch({1151: True})[1], plain[1], 0.001)
    near("one stop", swatch({1151: True, 1152: 1.0})[1], plain[1] * 2, 0.002)
    near("contrast pivots at 18 percent", swatch({1151: True, 1153: 2.0})[1], plain[1] ** 2 / 0.18, 0.002)
    tinted = swatch({1151: True, 1154: c4d.Vector(1, 0, 0)})
    check("red tint", tinted[0] > 0.2 and max(tinted[1:]) < 0.001, tinted)
    yield 0.01
    finish()
