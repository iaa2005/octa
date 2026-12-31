"""Writes tex/film.cube: contrast, reddish shadows, a cyan sky and warm paint. Input and output are linear."""
import os
import numpy as np

N = 65
t = np.linspace(0, 1, N)
b, g, r = np.meshgrid(t, t, t, indexing="ij")
c = np.stack([r, g, b], -1).reshape(-1, 3) ** (1 / 2.2)
luma = c @ np.array([0.2126, 0.7152, 0.0722])
c = np.clip(c + 0.075 * np.sin(2 * np.pi * (c - 0.5)), 0, 1)
shadow = (1 - luma[:, None]) ** 3
c = c + shadow * np.array([0.055, 0.012, 0.020]) * (0.35 + luma[:, None] * 2.0)
high = luma[:, None] ** 2
c = c * (1 - high * np.array([0.0, 0.012, 0.045]))
blue = np.clip(c[:, 2] - np.maximum(c[:, 0], c[:, 1] * 0.9), 0, 1)[:, None]
c = c + blue * np.array([-0.10, 0.10, 0.02])
warm = np.clip(c[:, 0] - np.maximum(c[:, 1], c[:, 2]), 0, 1)[:, None]
c = c + warm * np.array([0.06, -0.02, -0.05])
c = np.clip(c, 0, 1) ** 2.2
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "tex", "film.cube")
with open(path, "w") as f:
    f.write("LUT_3D_SIZE %d\n" % N)
    f.writelines("%.6f %.6f %.6f\n" % tuple(v) for v in c)
