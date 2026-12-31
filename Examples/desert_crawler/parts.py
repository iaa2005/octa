"""Geometry for the desert crawler: a mesh builder and the parts made with it. Centimetres, y up."""
import math
import random

import c4d

V = c4d.Vector
X, Y, Z = V(1, 0, 0), V(0, 1, 0), V(0, 0, 1)


def frame(axis):
    """Two unit vectors perpendicular to an axis."""
    axis = axis.GetNormalized()
    side = axis.Cross(Y)
    if side.GetLength() < 1e-3:
        side = axis.Cross(X)
    side.Normalize()
    return axis, side, side.Cross(axis).GetNormalized()


class Mesh:
    def __init__(self):
        self.points, self.polygons = [], []

    def quad(self, a, b, c, d, away=None):
        """away: a point inside the part, so that the face looks to the other side."""
        if away is not None:
            normal = (b - a).Cross(c - a) if (b - a).Cross(c - a).GetLength() > 1e-9 else (c - a).Cross(d - a)
            if normal.Dot((a + b + c + d) * 0.25 - away) < 0:
                a, b, c, d = d, c, b, a
        n = len(self.points)
        self.points += [a, b, c, d]
        self.polygons.append((n, n + 1, n + 2, n + 3))

    def hexa(self, p):
        """Eight corners: the bottom ring, then the top ring."""
        middle = sum(p, V()) * (1.0 / 8)
        for face in ((0, 1, 2, 3), (4, 5, 6, 7), (0, 1, 5, 4), (1, 2, 6, 5), (2, 3, 7, 6), (3, 0, 4, 7)):
            self.quad(*(p[i] for i in face), away=middle)

    def box(self, x0, x1, y0, y1, z0, z1):
        self.hexa([V(x0, y0, z0), V(x1, y0, z0), V(x1, y0, z1), V(x0, y0, z1), V(x0, y1, z0), V(x1, y1, z0), V(x1, y1, z1), V(x0, y1, z1)])

    def block(self, centre, u, v, w):
        """A box with three half axes."""
        self.hexa([centre - u - v - w, centre + u - v - w, centre + u - v + w, centre - u - v + w,
                   centre - u + v - w, centre + u + v - w, centre + u + v + w, centre - u + v + w])

    def beam(self, a, b, width, height=None):
        axis, side, up = frame(b - a)
        self.block((a + b) * 0.5, (b - a) * 0.5, up * ((height or width) * 0.5), side * (width * 0.5))

    def loft(self, rings, closed=False, inside=None):
        for i in range(len(rings) - (0 if closed else 1)):
            a, b = rings[i], rings[(i + 1) % len(rings)]
            centre = inside[i] if inside else (sum(a, V()) + sum(b, V())) * (1.0 / (len(a) + len(b)))
            for k in range(len(a)):
                m = (k + 1) % len(a)
                self.quad(a[k], a[m], b[m], b[k], away=centre)

    def cap(self, ring, away):
        centre = sum(ring, V()) * (1.0 / len(ring))
        for k in range(len(ring)):
            m = (k + 1) % len(ring)
            self.quad(ring[k], ring[m], centre, centre, away=away)

    def tube(self, path, radius, sides=8, closed=False):
        rings = []
        up = None
        for i, p in enumerate(path):
            before = path[i - 1] if i or closed else p
            after = path[(i + 1) % len(path)] if i + 1 < len(path) or closed else p
            axis, side, other = frame(after - before)
            if up is not None:
                other = (up - axis * up.Dot(axis)).GetNormalized()
                side = axis.Cross(other)
            up = other
            rings.append([p + (side * math.cos(t) + other * math.sin(t)) * radius for t in (2 * math.pi * k / sides for k in range(sides))])
        self.loft(rings, closed)
        if not closed:
            middle = path[len(path) // 2]
            self.cap(rings[0], middle if len(path) > 2 else (path[0] + path[1]) * 0.5)
            self.cap(rings[-1], middle if len(path) > 2 else (path[0] + path[1]) * 0.5)

    def cylinder(self, a, b, radius, sides=20):
        self.lathe(a, b - a, [(0, 0), (radius, 0), (radius, (b - a).GetLength()), (0, (b - a).GetLength())], sides)

    def lathe(self, origin, axis, profile, sides=24):
        """profile: (radius, distance along the axis)."""
        axis, side, other = frame(axis)
        spokes = [side * math.cos(2 * math.pi * k / sides) + other * math.sin(2 * math.pi * k / sides) for k in range(sides)]
        rings = [[origin + axis * h + s * max(r, 0.01) for s in spokes] for r, h in profile]
        middle = origin + axis * (sum(h for r, h in profile) / len(profile))
        for i in range(len(rings) - 1):
            r0, h0, r1, h1 = *profile[i], *profile[i + 1]
            # The left side of the profile is the outside.
            out_r, out_h = h1 - h0, r0 - r1
            for k in range(sides):
                m = (k + 1) % sides
                centre = (rings[i][k] + rings[i][m] + rings[i + 1][m] + rings[i + 1][k]) * 0.25
                spoke = (spokes[k] + spokes[m]) * 0.5
                self.quad(rings[i][k], rings[i][m], rings[i + 1][m], rings[i + 1][k], away=centre - spoke * out_r - axis * out_h)

    def torus(self, centre, axis, radius, thickness, sides=28, around=10):
        axis, side, other = frame(axis)
        self.tube([centre + (side * math.cos(t) + other * math.sin(t)) * radius for t in (2 * math.pi * k / sides for k in range(sides))], thickness, around, True)

    def corrugated(self, origin, along, up, out, width, height, depth=4.6, period=33.0):
        """A sheet with trapezoidal folds; depth goes inwards from the origin."""
        count = max(1, round(width / period))
        step = width / count
        xs = [(0, 0)]
        for i in range(count):
            for part, d in ((0.26, 0), (0.50, 1), (0.76, 1), (1.0, 0)):
                xs.append(((i + part) * step, d))
        thick = out * -0.6
        line = [origin + along * x - out * (depth * d) for x, d in xs]
        for a, b in zip(line, line[1:]):
            self.quad(a, b, b + up * height, a + up * height, away=(a + b) * 0.5 + up * height * 0.5 + thick)

    def object(self, name, m, parent, smooth=32, position=None, heading=0.0):
        op = c4d.PolygonObject(len(self.points), len(self.polygons))
        op.SetName(name)
        op.SetAllPoints(self.points)
        uvw = c4d.UVWTag(len(self.polygons))
        for i, p in enumerate(self.polygons):
            op.SetPolygon(i, c4d.CPolygon(*p))
            q = [self.points[k] for k in p]
            n = (q[1] - q[0]).Cross(q[2] - q[0])
            if n.GetLength() < 1e-9:
                n = (q[2] - q[0]).Cross(q[3] - q[0])
            n = V(abs(n.x), abs(n.y), abs(n.z))
            # Metres across and ten metres along the height: noise in this space runs down in streaks.
            if n.y > n.x and n.y > n.z:
                uv = [V(k.x / 100, k.z / 100, 0) for k in q]
            elif n.x > n.z:
                uv = [V(k.z / 100, k.y / 1000, 0) for k in q]
            else:
                uv = [V(k.x / 100, k.y / 1000, 0) for k in q]
            uvw.SetSlow(i, *uv)
        op.InsertTag(uvw)
        c4d.utils.SendModelingCommand(c4d.MCOMMAND_OPTIMIZE, [op], c4d.MODELINGCOMMANDMODE_ALL, self.weld())
        phong = op.MakeTag(c4d.Tphong)
        phong[c4d.PHONGTAG_PHONG_ANGLELIMIT] = True
        phong[c4d.PHONGTAG_PHONG_ANGLE] = math.radians(smooth)
        tag = op.MakeTag(c4d.Ttexture)
        tag[c4d.TEXTURETAG_MATERIAL] = m
        tag[c4d.TEXTURETAG_PROJECTION] = c4d.TEXTURETAG_PROJECTION_UVW
        if position is not None:
            op.SetRelPos(position)
        op.SetRelRot(V(math.radians(heading), 0, 0))
        op.Message(c4d.MSG_UPDATE)
        op.InsertUnderLast(parent)
        return op

    @staticmethod
    def weld():
        settings = c4d.BaseContainer()
        settings[c4d.MDATA_OPTIMIZE_TOLERANCE] = 0.02
        settings[c4d.MDATA_OPTIMIZE_POINTS] = True
        settings[c4d.MDATA_OPTIMIZE_POLYGONS] = False
        settings[c4d.MDATA_OPTIMIZE_UNUSEDPOINTS] = True
        return settings


def hang(a, b, sag, steps=16):
    """A rope between two points."""
    return [a + (b - a) * t - Y * (4 * sag * t * (1 - t)) for t in (i / steps for i in range(steps + 1))]


def rail(m, path, height=100, spacing=95, radius=2.0):
    for level in (1.0, 0.52):
        for a, b in zip(path, path[1:]):
            m.beam(a + Y * height * level, b + Y * height * level, radius * 2)
    for a, b in zip(path, path[1:]):
        count = max(1, round((b - a).GetLength() / spacing))
        for i in range(count + 1):
            p = a + (b - a) * (i / count)
            m.beam(p, p + Y * height, radius * 2)


def ladder(m, foot, top, across, width=42, spacing=30):
    for s in (-0.5, 0.5):
        m.beam(foot + across * width * s, top + across * width * s, 4)
    count = int((top - foot).GetLength() / spacing)
    for i in range(1, count):
        p = foot + (top - foot) * (i / count)
        m.beam(p - across * width * 0.5, p + across * width * 0.5, 2.6)


def chain(m, top, bottom, size=9.0):
    axis, side, other = frame(bottom - top)
    count = int((bottom - top).GetLength() / (size * 1.45))
    for i in range(count):
        centre = top + (bottom - top) * ((i + 0.5) / count)
        flat = side if i % 2 else other
        path = []
        for k in range(16):
            t = 2 * math.pi * k / 16
            path.append(centre + flat * math.cos(t) * size * 0.5 + axis * (math.sin(t) * size * 0.5 + math.copysign(size * 0.5, math.sin(t))))
        m.tube(path, size * 0.17, 6, True)


def container(name, length, paint, metal, dark, parent, position, heading=0.0, opening=None, width=244.0, height=259.0, doors=1, upright=False):
    """A shipping container. The origin is the middle of the floor; doors look to +x or, with -1, to -x.
    opening: (x0, x1) in the wall at -z. upright stands it on the end without doors."""
    group = c4d.BaseObject(c4d.Onull)
    group.SetName(name)
    group.InsertUnderLast(parent)
    group.SetRelPos(position)
    group.SetRelRot(V(math.radians(heading), 0, 0))
    a = c4d.BaseObject(c4d.Onull)
    a.SetName("body")
    a.InsertUnder(group)
    if upright:
        a.SetRelRot(V(0, 0, math.radians(90)))
        a.SetRelPos(V(-height * 0.5, length * 0.5, 0))
    h, w, l = height, width * 0.5, length * 0.5
    body = Mesh()
    for sx in (-1, 1):
        for sz in (-1, 1):
            body.box(sx * l - (14 if sx > 0 else 0), sx * l + (0 if sx > 0 else 14), 0, h, sz * w - (14 if sz > 0 else 0), sz * w + (0 if sz > 0 else 14))
            for y in (-0.8, h - 11):
                x0 = sx * l - (17.5 if sx > 0 else 0.6)
                z0 = sz * w - (15.5 if sz > 0 else 0.6)
                body.box(x0, x0 + 18.1, y, y + 11.8, z0, z0 + 16.1)
    for sz in (-1, 1):
        z0 = -w + 1 if sz < 0 else w - 7
        body.box(-l + 14, l - 14, h - 9, h - 0.5, z0, z0 + 6)
        body.box(-l + 14, l - 14, 0, 15, z0, z0 + 6)
        # Pockets for a fork lift.
        spans = [(-l + 14, l - 14)]
        if opening and sz < 0:
            spans = [(-l + 14, opening[0]), (opening[1], l - 14)]
            for x in opening:
                body.box(x - 4, x + 4, 15, h - 9, -w + 0.5, -w + 9)
            body.box(opening[0], opening[1], h - 32, h - 9, -w + 1, -w + 6)
        for x0, x1 in spans:
            body.corrugated(V(x0, 15, sz * (w - 1.5)), X, Y, Z * sz, x1 - x0, h - 24)
    for sx in (-1, 1):
        x0 = l - 8 if sx > 0 else -l + 2
        body.box(x0, x0 + 6, h - 12, h - 0.5, -w + 14, w - 14)
        body.box(x0, x0 + 6, 0, 13, -w + 14, w - 14)
    body.corrugated(V(-doors * (l - 1.5), 13, -w + 14), Z, Y, X * -doors, 2 * w - 28, h - 25, 4.5)
    body.corrugated(V(-l + 6, h - 3, -w + 7), X, Z, Y, length - 12, 2 * w - 14, 1.6, 21)
    body.box(-l + 6, l - 6, 10, 14, -w + 6, w - 6)
    # Doors with stiffened panels.
    d = doors
    for side in (-1, 1):
        z0, z1 = (-w + 15, -0.8) if side < 0 else (0.8, w - 15)
        body.box(min(d * (l - 7), d * (l - 3)), max(d * (l - 7), d * (l - 3)), 14, h - 13, z0, z1)
        for i in range(5):
            y = 26 + i * (h - 58) / 4.55
            body.box(min(d * (l - 3), d * (l - 0.8)), max(d * (l - 3), d * (l - 0.8)), y, y + (h - 58) / 6.3, z0 + 9, z1 - 9)
    body.object("shell", paint, a)
    bars = Mesh()
    for z in (-w * 0.74, -w * 0.27, w * 0.27, w * 0.74):
        x = d * (l + 2.6)
        bars.cylinder(V(x, 6, z), V(x, h - 6, z), 1.9, 10)
        for y in (9, h * 0.33, h * 0.66, h - 13):
            bars.box(x - 3.4, x + 3.4, y, y + 6, z - 5, z + 5)
        bars.beam(V(x + d * 3, h * 0.42, z), V(x + d * 3, h * 0.42 - 3, z + 27 * (1 if z in (-w * 0.74, w * 0.27) else -1)), 2.2, 4)
    for z in (-w + 13, w - 13):
        for i in range(4):
            y = 30 + i * (h - 62) / 3
            bars.box(min(d * (l - 1), d * (l + 2.2)), max(d * (l - 1), d * (l + 2.2)), y, y + 13, z - 6, z + 6)
    bars.object("door gear", metal, a)
    labels = Mesh()
    for y, z, s in ((h * 0.70, w * 0.44, 15), (h * 0.60, w * 0.44, 11), (h * 0.74, -w * 0.52, 10)):
        labels.box(min(d * (l - 0.6), d * (l - 0.2)), max(d * (l - 0.6), d * (l - 0.2)), y, y + s, z - s * 0.5, z + s * 0.5)
    labels.object("labels", dark["label"], a)
    return group


def wheel(m_tyre, m_rim, centre, axis, radius, width):
    axis = axis.GetNormalized()
    r, w = radius, width
    a = centre - axis * (w * 0.5)
    m_tyre.lathe(a, axis, [(r * 0.56, w * 0.12), (r * 0.62, 0), (r * 0.86, 0), (r * 0.97, w * 0.10), (r, w * 0.24), (r, w * 0.76),
                           (r * 0.97, w * 0.90), (r * 0.86, w), (r * 0.62, w), (r * 0.56, w * 0.88), (r * 0.56, w * 0.12)][::-1], 40)
    _, side, other = frame(axis)
    for i in range(26):
        t = 2 * math.pi * i / 26
        spoke, turn = side * math.cos(t) + other * math.sin(t), other * math.cos(t) - side * math.sin(t)
        for s in (-1, 1):
            m_tyre.block(centre + spoke * r * 1.005 + axis * (s * w * 0.25) + turn * (s * r * 0.05), turn * r * 0.075, spoke * r * 0.028, axis * w * 0.21)
    m_rim.lathe(a, axis, [(0, w * 0.40), (r * 0.16, w * 0.40), (r * 0.18, w * 0.50), (r * 0.44, w * 0.36), (r * 0.50, w * 0.10), (r * 0.57, w * 0.08),
                          (r * 0.57, w * 0.92), (r * 0.50, w * 0.90), (r * 0.44, w * 0.64), (r * 0.18, w * 0.60), (0, w * 0.60)][::-1], 32)
    for i in range(8):
        t = 2 * math.pi * i / 8
        p = centre + (side * math.cos(t) + other * math.sin(t)) * r * 0.28
        m_rim.cylinder(p - axis * w * 0.18, p + axis * w * 0.18, r * 0.03, 6)


def hull(points):
    points = sorted(set(points))
    def half(items):
        out = []
        for p in items:
            while len(out) > 1 and (out[-1][0] - out[-2][0]) * (p[1] - out[-2][1]) - (out[-1][1] - out[-2][1]) * (p[0] - out[-2][0]) <= 0:
                out.pop()
            out.append(p)
        return out
    a, b = half(points), half(points[::-1])
    return a[:-1] + b[:-1]


def track(name, z, steel, iron, parent, length=1300.0, width=175.0):
    """One crawler track: shoes around two sprockets and the road wheels."""
    group = c4d.BaseObject(c4d.Onull)
    group.SetName(name)
    group.InsertUnderLast(parent)
    group.SetRelPos(V(0, 0, z))
    end = length * 0.5 - 150
    wheels = [(-end, 190, 118), (end, 190, 118)]
    road = [(x, 80, 52) for x in (-385 + 110 * i for i in range(8))]
    circles = [(x, y, r + 14) for x, y, r in wheels + road]
    outline = hull([(round(x + r * math.cos(t), 3), round(y + r * math.sin(t), 3)) for x, y, r in circles for t in (2 * math.pi * k / 72 for k in range(72))])
    lengths = [math.dist(a, b) for a, b in zip(outline, outline[1:] + outline[:1])]
    total = sum(lengths)
    count = round(total / 37.0)
    def at(s):
        s %= total
        for i, l in enumerate(lengths):
            if s <= l:
                a, b = outline[i], outline[(i + 1) % len(outline)]
                return V(a[0] + (b[0] - a[0]) * s / l, a[1] + (b[1] - a[1]) * s / l, 0)
            s -= l
        return V(*outline[0], 0)
    shoes = Mesh()
    pitch = total / count
    rng = random.Random(3)
    for i in range(count):
        a, b = at(i * pitch), at((i + 1) * pitch)
        t = (b - a).GetNormalized()
        n = V(t.y, -t.x, 0)
        c = (a + b) * 0.5 + n * rng.uniform(-0.6, 0.6)
        shoes.block(c + n * 4, t * pitch * 0.47, n * 4, Z * width * 0.5)
        shoes.block(c + n * 11 - t * pitch * 0.30, t * 3.4, n * 6, Z * width * 0.5)
        shoes.block(c + n * 9.5 + t * pitch * 0.18, t * 2.6, n * 4, Z * width * 0.47)
        for s in (-1, 1):
            shoes.block(c - n * 5 + Z * 26 * s, t * pitch * 0.52, n * 6, Z * 6)
            shoes.block(c + n * 4 + Z * (width * 0.5 + 1.5) * s, t * pitch * 0.2, n * 2.4, Z * 2.5)
    shoes.object("shoes", steel, group, 25)
    gear = Mesh()
    for x, y, r in wheels:
        for s in (-1, 1):
            face = V(x, y, s * 34)
            gear.lathe(face, Z * s, [(r * 0.86, -30), (r, -30), (r, 0), (r * 0.86, 4), (r * 0.80, -6), (r * 0.40, -6), (r * 0.36, 14), (r * 0.16, 18), (0, 18)][::-1], 36)
            for i in range(10):
                t = 2 * math.pi * i / 10
                p = face + V(math.cos(t), math.sin(t), 0) * r * 0.62
                gear.cylinder(p - Z * s * 8, p + Z * s * 1, 6, 8)
        for i in range(18):
            t = 2 * math.pi * i / 18
            gear.block(V(x + math.cos(t) * (r + 4), y + math.sin(t) * (r + 4), 0), V(math.cos(t), math.sin(t), 0) * 8, V(-math.sin(t), math.cos(t), 0) * 7, Z * 14)
    for x, y, r in road:
        for s in (-1, 1):
            gear.lathe(V(x, y, s * 36), Z * s, [(r * 0.9, -28), (r, -26), (r, 14), (r * 0.9, 17), (r * 0.72, 9), (r * 0.42, 9), (r * 0.36, 22), (0, 22)][::-1], 28)
            for i in range(6):
                t = 2 * math.pi * i / 6
                p = V(x + math.cos(t) * r * 0.55, y + math.sin(t) * r * 0.55, s * 45)
                gear.cylinder(p, p + Z * s * 4, 3.4, 6)
    for x in (-260, 0, 260):
        gear.lathe(V(x, 268, -40), Z, [(0, 0), (22, 0), (24, 6), (24, 74), (22, 80), (0, 80)][::-1], 20)
    gear.object("wheels", iron, group, 35)
    side = Mesh()
    for s in (-1, 1):
        z0, z1 = sorted((s * 26, s * 52))
        side.hexa([V(-end + 40, 128, z0), V(end - 40, 128, z0), V(end - 40, 128, z1), V(-end + 40, 128, z1),
                   V(-end + 100, 246, z0), V(end - 100, 246, z0), V(end - 100, 246, z1), V(-end + 100, 246, z1)])
        zf = s * 53
        for i in range(9):
            x = -330 + i * 82
            side.box(x - 3, x + 3, 132, 242, min(zf, zf + s * 5), max(zf, zf + s * 5))
        for i in range(8):
            x = -289 + i * 82
            side.box(x - 26, x + 26, 158, 222, min(zf, zf + s * 3), max(zf, zf + s * 3))
            for dx in (-21, 21):
                for y in (163, 217):
                    side.cylinder(V(x + dx, y, zf), V(x + dx, y, zf + s * 5), 2.4, 6)
        side.tube([V(-340, 236, zf + s * 7), V(-120, 238, zf + s * 8), V(60, 230, zf + s * 8), V(320, 236, zf + s * 7)], 3.2)
        side.tube([V(-340, 226, zf + s * 8), V(-60, 224, zf + s * 9), V(320, 226, zf + s * 8)], 2.4)
    side.object("frame", iron, group, 30)
    return group
