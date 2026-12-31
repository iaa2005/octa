"""Computes the land of the desert scene: eroded rock, blown sand, wind ripples and dust.

    python make_land.py            writes tex/land_near.raw, land_far.raw, dust.raw and sand_ripples.png

Heights are metres on regular grids over u (along the picture) and w (away from the camera).
"""
import os

import numpy as np
from PIL import Image

HERE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "tex")


def noise(shape, cells, rng):
    """Smooth gradient noise with the given number of cells per axis."""
    ny, nx = shape
    cy, cx = cells
    angle = rng.uniform(0, 2 * np.pi, (cy + 2, cx + 2))
    gy, gx = np.sin(angle), np.cos(angle)
    y, x = np.linspace(0, cy, ny, endpoint=False), np.linspace(0, cx, nx, endpoint=False)
    j, i = y.astype(int), x.astype(int)
    fy, fx = (y - j)[:, None], (x - i)[None, :]
    sy, sx = fy ** 3 * (fy * (fy * 6 - 15) + 10), fx ** 3 * (fx * (fx * 6 - 15) + 10)
    dot = lambda a, b: gy[np.ix_(j + a, i + b)] * (fy - a) + gx[np.ix_(j + a, i + b)] * (fx - b)
    return ((dot(0, 0) * (1 - sx) + dot(0, 1) * sx) * (1 - sy) + (dot(1, 0) * (1 - sx) + dot(1, 1) * sx) * sy) * 1.5


def fbm(shape, cells, octaves, rng, gain=0.5, ridged=False):
    total, weight, amount = np.zeros(shape), 1.0, 0.0
    previous = 1.0
    for o in range(octaves):
        n = noise(shape, (int(cells[0] * 2 ** o), int(cells[1] * 2 ** o)), rng)
        if ridged:
            n = (1 - np.abs(n)) ** 2 * previous
            previous = np.clip(n * 1.6, 0, 1)
        total += n * weight
        amount += weight
        weight *= gain
    return total / amount


def blur(h, passes):
    for _ in range(passes):
        p = np.pad(h, 1, mode="edge")
        h = (p[1:-1, 1:-1] * 4 + p[:-2, 1:-1] + p[2:, 1:-1] + p[1:-1, :-2] + p[1:-1, 2:]) / 8
    return h


def erode(h, cell, drops, rng, steps=70, batch=24000, capacity=7.0, take=0.32, give=0.28):
    """Many drops at a time run downhill, carry rock away and leave it where they slow down."""
    ny, nx = h.shape
    h = h / cell
    for _ in range(max(1, drops // batch)):
        x, y = rng.uniform(1, nx - 3, batch), rng.uniform(1, ny - 3, batch)
        dx, dy = np.zeros(batch), np.zeros(batch)
        speed, water, load = np.ones(batch), np.ones(batch), np.zeros(batch)
        change = np.zeros(ny * nx)
        for step in range(steps):
            i, j = x.astype(int), y.astype(int)
            fx, fy = x - i, y - j
            a, b, c, d = h[j, i], h[j, i + 1], h[j + 1, i], h[j + 1, i + 1]
            gx, gy = (b - a) * (1 - fy) + (d - c) * fy, (c - a) * (1 - fx) + (d - b) * fx
            here = (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy
            dx, dy = dx * 0.35 - gx * 0.65, dy * 0.35 - gy * 0.65
            length = np.hypot(dx, dy) + 1e-9
            dx, dy = dx / length, dy / length
            nxp, nyp = np.clip(x + dx, 1, nx - 3), np.clip(y + dy, 1, ny - 3)
            k, l = nxp.astype(int), nyp.astype(int)
            qx, qy = nxp - k, nyp - l
            there = (h[l, k] * (1 - qx) + h[l, k + 1] * qx) * (1 - qy) + (h[l + 1, k] * (1 - qx) + h[l + 1, k + 1] * qx) * qy
            fall = there - here
            limit = np.maximum(-fall, 0.008) * speed * water * capacity
            deposit = np.where(fall > 0, np.minimum(fall, load), np.where(load > limit, (load - limit) * give, 0))
            remove = np.where((fall <= 0) & (load <= limit), np.minimum((limit - load) * take, -fall), 0)
            amount = (deposit - remove) * 0.5
            base = j * nx + i
            for offset, w in ((0, (1 - fx) * (1 - fy)), (1, fx * (1 - fy)), (nx, (1 - fx) * fy), (nx + 1, fx * fy)):
                np.add.at(change, base + offset, amount * w)
            load += remove - deposit
            speed = np.sqrt(np.maximum(speed * speed - fall * 1.6, 0.02)).clip(0, 4)
            water *= 0.975
            x, y = nxp, nyp
            if step % 10 == 9:
                h += np.clip(change.reshape(ny, nx), -0.25, 0.25)
                change[:] = 0
    return h * cell


def land(shape, extent, make, drops, sand_level, soft, rng):
    """Rock after erosion, covered by sand up to a gently rolling level. Returns height and bare rock 0..1."""
    cell = extent[1] / shape[1]
    rock = blur(erode(make, cell, drops, rng), 1)
    k = soft
    top = k * np.logaddexp(rock / k, sand_level / k)
    bare = np.clip((rock - sand_level) / (3.0 * k) + 0.25, 0, 1)
    return top, bare


def near(rng):
    shape = (1200, 1200)                    # 120 m x 120 m; w starts at -35 m
    u = np.linspace(-60, 60, shape[1])[None, :]
    w = np.linspace(-35, 85, shape[0])[:, None]
    away = np.hypot(u, w)
    clear = np.clip((away - 9.5) / 5, 0, 1)
    clear = clear * clear * (3 - 2 * clear)
    # Nothing in front of the lens, which is 27 m away and 1.4 m high.
    eye = np.clip((np.hypot(u - 3.4, w + 27.4) - 3.0) / 5, 0, 1)
    where = np.clip(fbm(shape, (5, 5), 3, rng) * 2.0 + 0.16, 0, 1)
    # Small mounds where the picture needs them: u, w, radius, strength.
    bend = fbm(shape, (12, 12), 4, rng) * 1.6
    for a, b, r, strength in ((-7.6, -15.5, 3.4, 0.95), (6.2, -17.5, 2.6, 0.80), (-1.4, -19.5, 2.0, 0.60), (11.5, -10.0, 3.6, 0.85), (-13.5, -7.0, 4.2, 0.9),
                              (1.8, -13.2, 1.8, 0.55), (17.0, 1.0, 4.5, 0.9), (-19.0, 6.0, 5.0, 0.9), (22.0, 13.0, 6.0, 0.9), (-4.5, -21.3, 1.3, 0.5), (8.6, -13.4, 1.7, 0.6)):
        d = np.hypot((u - a) / 1.5, w - b) / r + bend * 0.35
        where = np.maximum(where, strength * np.clip(1.25 - d, 0, 1))
    where = where * where * (3 - 2 * where)
    rough = fbm(shape, (9, 9), 7, rng, 0.52, True)
    rock = where * (rough * 2.5 + 0.35) * (0.50 + 0.95 * np.clip(away / 60, 0, 1.4)) * clear * eye - 0.42
    level = fbm(shape, (4, 4), 3, rng) * 0.30 + fbm(shape, (13, 11), 3, rng) * 0.07
    top, bare = land(shape, (120, 120), rock, 900000, level, 0.09, rng)
    # The crawler stands on level ground, with its prints behind.
    flat = np.clip((away - 7.5) / 6, 0, 1)
    return np.stack([top * flat, bare * flat]).astype(np.float32)


def far(rng):
    shape = (700, 1500)                     # 1500 m x 700 m; w starts at 80 m
    u = np.linspace(-750, 750, shape[1])[None, :]
    w = np.linspace(80, 780, shape[0])[:, None]
    rise = np.clip((w - 95) / 330, 0, 1)
    where = np.clip(fbm(shape, (4, 8), 3, rng) * 1.8 + 0.22, 0, 1)
    rock = where * fbm(shape, (6, 13), 7, rng, 0.5, True) * 40 * rise ** 1.2 - 3.4
    level = fbm(shape, (6, 12), 4, rng) * 2.2 * np.clip((w - 80) / 60, 0, 1)
    top, bare = land(shape, (700, 1500), rock, 900000, level, 1.1, rng)
    return np.stack([top, bare]).astype(np.float32)


def ripples(rng, size=1024):
    """A tile of wind ripples: waves bent by noise, steeper on the lee side."""
    t = np.arange(size) / size
    y, x = np.meshgrid(t, t, indexing="ij")
    def tile(cells, amount):
        out = np.zeros((size, size))
        for _ in range(cells):
            a, b = rng.integers(-3, 4), rng.integers(-3, 4)
            out += np.sin(2 * np.pi * (a * x + b * y) + rng.uniform(0, 7)) / (1 + np.hypot(a, b))
        return out * amount
    phase = 2 * np.pi * (17 * y + 3 * x) + tile(16, 0.75)
    wave = 0.5 + 0.5 * np.sin(phase + 0.55 * np.sin(phase))
    wave = wave * (0.55 + 0.45 * np.tanh(tile(12, 0.5) + 0.3))
    grain = rng.normal(0, 1, (size, size))
    f = np.fft.fft2(grain)
    k = np.hypot(np.fft.fftfreq(size)[:, None], np.fft.fftfreq(size)[None, :])
    grain = np.real(np.fft.ifft2(f * np.exp(-(k / 0.16) ** 2)))
    h = wave * 0.8 + 0.2 + grain / grain.std() * 0.035
    h = (h - h.min()) / (h.max() - h.min())
    Image.fromarray((h * 255).astype(np.uint8)).convert("RGB").save(os.path.join(HERE, "sand_ripples.png"))


def dust(rng):
    """Dust thrown up by the tracks, 150 x 40 x 130 cells of 16 cm; x forwards, z to the right."""
    nx, ny, nz = 150, 40, 130
    x = (np.arange(nx) - 105)[:, None, None] * 0.16         # -16.8 .. 7 m
    y = np.arange(ny)[None, :, None] * 0.16
    z = (np.arange(nz) - nz / 2)[None, None, :] * 0.16
    total = np.zeros((nx, ny, nz))
    weight = 1.0
    for cells in (4, 8, 16, 32):
        g = rng.uniform(0, 1, (cells + 2, cells + 2, cells + 2))
        px, py, pz = (np.arange(n) / 150 * cells for n in (nx, ny, nz))
        def lerp(a, p, axis):
            i = p.astype(int)
            f = p - i
            f = f * f * (3 - 2 * f)
            s = [1, 1, 1]
            s[axis] = -1
            return np.take(a, i, axis) * (1 - f.reshape(s)) + np.take(a, i + 1, axis) * f.reshape(s)
        total += lerp(lerp(lerp(g, px, 0), py, 1), pz, 2) * weight
        weight *= 0.55
    total /= total.max()
    # Thicker and higher behind the tracks.
    behind = np.clip((3.5 - x) / 14, 0, 1)
    height = 0.55 + 2.5 * behind
    lanes = np.exp(-((np.abs(z) - 2.7) / (1.1 + 2.6 * behind)) ** 2)
    ends = np.clip((x + 16.8) / 5, 0, 1) * np.clip((6.6 - x) / 2.5, 0, 1) * np.clip((9.6 - np.abs(z)) / 2, 0, 1)
    d = np.clip(total * 2.4 - 0.85, 0, 1) * np.exp(-(y / height) ** 1.5) * lanes * ends
    d.astype(np.float32).tofile(os.path.join(HERE, "dust.raw"))


if __name__ == "__main__":
    parts = {"land_near": near(np.random.default_rng(12)), "land_far": far(np.random.default_rng(5))}
    for name, part in parts.items():
        part.tofile(os.path.join(HERE, name + ".raw"))
    ripples(np.random.default_rng(3))
    dust(np.random.default_rng(4))
    for name, cell in (("land_near", 0.1), ("land_far", 1.0)):
        h, bare = parts[name]
        gy, gx = np.gradient(h, cell)
        light = np.clip((0.55 - gx * 0.55 + gy * 0.45) / np.sqrt(1 + gx ** 2 + gy ** 2), 0, 1.2)
        color = np.array((0.80, 0.70, 0.56)) * (1 - bare[..., None]) + np.array((0.42, 0.22, 0.14)) * bare[..., None]
        Image.fromarray((np.clip(light[..., None] * color * 1.3, 0, 1) ** (1 / 1.6) * 255).astype(np.uint8)[::-1]).save(os.path.join(HERE, "..", "..", "..", "build", name + ".png"))
        print(name, h.min(), h.max(), bare.mean())
