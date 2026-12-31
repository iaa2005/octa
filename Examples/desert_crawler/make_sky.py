"""Draws the sky of the desert scene: ray marched cumulus clouds over a hazy blue gradient.

    python make_sky.py tex/desert_sky.hdr [width]

The sun itself is a light of the scene, so it is not in the picture.
"""
import sys
from concurrent.futures import ProcessPoolExecutor

import numpy as np

N = 96                      # size of the tiling noise volume
SUN = np.array([0.74, 0.66, -0.42])            # right, up, away from the viewer
SUN = SUN / np.linalg.norm(SUN)
BASE, TOP = 1500.0, 3900.0
OFFSET = 11.0               # another number gives other clouds


def volume(seed, octaves, billow):
    rng = np.random.default_rng(seed)
    total, weight, size = np.zeros((N, N, N), np.float32), 1.0, octaves[0]
    amount = 0.0
    axis = np.arange(N) / N
    for size in octaves:
        grid = rng.uniform(-1, 1, (size, size, size)).astype(np.float32)
        value = grid
        for d in range(3):
            x = axis * size
            i = np.floor(x).astype(int)
            f = (x - i).astype(np.float32)
            f = f * f * f * (f * (f * 6 - 15) + 10)
            shape = [1, 1, 1]
            shape[d] = N
            f = f.reshape(shape)
            value = np.take(value, i % size, axis=d) * (1 - f) + np.take(value, (i + 1) % size, axis=d) * f
        total += weight * (1 - 2 * np.abs(value) if billow else value)
        amount += weight
        weight *= 0.55
    return total / amount


SHAPE = DETAIL = None


def prepare():
    global SHAPE, DETAIL
    SHAPE = volume(11, (4, 8, 16, 32), False)
    DETAIL = volume(5, (6, 12, 24, 48), True)


def sample(v, x, y, z):
    x, y, z = (np.mod(a, 1.0) * N for a in (x, y, z))
    i, j, k = x.astype(np.int32), y.astype(np.int32), z.astype(np.int32)
    fx, fy, fz = x - i, y - j, z - k
    i, j, k = i % N, j % N, k % N
    a, b, c = (i + 1) % N, (j + 1) % N, (k + 1) % N
    low = (v[i, j, k] * (1 - fx) + v[a, j, k] * fx) * (1 - fy) + (v[i, b, k] * (1 - fx) + v[a, b, k] * fx) * fy
    high = (v[i, j, c] * (1 - fx) + v[a, j, c] * fx) * (1 - fy) + (v[i, b, c] * (1 - fx) + v[a, b, c] * fx) * fy
    return low * (1 - fz) + high * fz


def density(p, fine=True):
    p = np.stack([p[0] + OFFSET * 7919.0, p[1], p[2] + OFFSET * 4637.0])
    h = (p[1] - BASE) / (TOP - BASE)
    cover = sample(SHAPE, p[0] / 26000 + 0.13, np.full_like(h, 0.37), p[2] / 26000 + 0.61)
    shape = sample(SHAPE, p[0] / 9000, p[1] / 9000, p[2] / 9000)
    # Flat bases and rounded tops.
    profile = np.clip(h / 0.08, 0, 1) * np.clip((1 - h) / 0.75, 0, 1) ** 0.6
    d = shape * 0.9 + cover * 1.5 - 0.30 - (1 - profile) * 0.8
    if fine:
        d = d + 0.30 * sample(DETAIL, p[0] / 2300, p[1] / 2300, p[2] / 2300) - 0.10
    return np.where((h > 0) & (h < 1), np.clip(d * 3.0, 0, 1), 0.0).astype(np.float32)


def rows(job):
    global OFFSET
    first, last, width, height, OFFSET = job
    if SHAPE is None:
        prepare()
    elevation = (0.5 - (np.arange(first, last) + 0.5) / height) * np.pi
    azimuth = ((np.arange(width) + 0.5) / width - 0.5) * 2 * np.pi
    e, a = np.meshgrid(elevation, azimuth, indexing="ij")
    d = np.stack([np.cos(e) * np.sin(a), np.sin(e), np.cos(e) * np.cos(a)]).reshape(3, -1).astype(np.float32)
    up = np.maximum(d[1], 0.0)
    zenith, middle, horizon = (np.array(c, np.float32)[:, None] for c in ((0.012, 0.20, 0.44), (0.045, 0.36, 0.62), (0.60, 0.62, 0.70)))
    t = up ** 0.55
    sky = horizon * np.clip(1 - t / 0.42, 0, 1) ** 1.6 + middle * (1 - np.clip(1 - t / 0.42, 0, 1) ** 1.6)
    sky = sky * (1 - np.clip((t - 0.35) / 0.65, 0, 1)) + zenith * np.clip((t - 0.35) / 0.65, 0, 1)
    toward = np.clip((d * SUN[:, None].astype(np.float32)).sum(0), -1, 1)
    sky = sky * (0.92 + 0.35 * np.clip(toward, 0, 1) ** 6)
    seen = d[1] > 0.022
    out = sky.copy()
    if seen.any():
        r = d[:, seen]
        start, stop = BASE / r[1], np.minimum(TOP / r[1], BASE / r[1] + 14000)
        steps = 56
        step = (stop - start) / steps
        rng = np.random.default_rng(first)
        jitter = rng.random(r.shape[1], np.float32)
        through = np.ones(r.shape[1], np.float32)
        light = np.zeros(r.shape[1], np.float32)
        shade = np.zeros(r.shape[1], np.float32)
        phase = 0.65 + 0.9 * np.clip(toward[seen], 0, 1) ** 8
        for i in range(steps):
            distance = start + (i + jitter) * step
            p = r * distance
            rho = density(p)
            busy = (rho > 0.003) & (through > 0.01)
            if not busy.any():
                continue
            q = p[:, busy]
            depth = np.zeros(q.shape[1], np.float32)
            for reach, length in ((90, 160), (320, 300), (800, 600), (1600, 900)):
                depth += density(q + SUN[:, None].astype(np.float32) * reach, reach < 500) * length
            alpha = 1 - np.exp(-rho[busy] * step[busy] * 0.0065)
            # Several scattering events soften the shadows.
            lit = 0.62 * np.exp(-depth * 0.0052) + 0.30 * np.exp(-depth * 0.0012)
            height = np.clip((q[1] - BASE) / (TOP - BASE), 0, 1)
            light[busy] += through[busy] * alpha * lit * phase[busy]
            shade[busy] += through[busy] * alpha * (0.45 + 0.55 * height)
            through[busy] *= 1 - alpha
        cloud = np.array((1.75, 1.62, 1.45), np.float32)[:, None] * light + np.array((0.33, 0.42, 0.55), np.float32)[:, None] * shade
        haze = np.exp(-start / 30000)
        out[:, seen] = sky[:, seen] * (through + (1 - through) * (1 - haze)) + cloud * haze
    # Below the horizon: the colour of distant sand, for reflections.
    ground = np.clip(-d[1] / 0.03, 0, 1)
    out = out * (1 - ground) + np.array((0.55, 0.42, 0.28), np.float32)[:, None] * ground
    return first, out.reshape(3, last - first, width).transpose(1, 2, 0).astype(np.float32)


def save_hdr(path, image):
    peak = image.max(axis=2)
    mantissa, exponent = np.frexp(np.maximum(peak, 1e-30))
    scale = np.where(peak > 1e-20, mantissa * 256.0 / np.maximum(peak, 1e-30), 0)
    data = np.zeros(image.shape[:2] + (4,), np.uint8)
    data[..., :3] = np.clip(image * scale[..., None], 0, 255)
    data[..., 3] = np.where(peak > 1e-20, exponent + 128, 0)
    with open(path, "wb") as f:
        f.write(b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y %d +X %d\n" % image.shape[:2])
        f.write(data.tobytes())


if __name__ == "__main__":
    width = int(sys.argv[2]) if len(sys.argv) > 2 else 4096
    height = width // 2
    offset = float(sys.argv[3]) if len(sys.argv) > 3 else OFFSET
    jobs = [(y, min(y + 32, height), width, height, offset) for y in range(0, height, 32)]
    image = np.zeros((height, width, 3), np.float32)
    with ProcessPoolExecutor(10) as pool:
        for first, part in pool.map(rows, jobs):
            image[first:first + part.shape[0]] = part
    save_hdr(sys.argv[1], image)
    from PIL import Image
    small = np.clip(image[::max(1, width // 1536), ::max(1, width // 1536)], 0, 1) ** (1 / 2.2)
    Image.fromarray((small * 255).astype(np.uint8)).save(sys.argv[1].replace(".hdr", "_preview.png"))
