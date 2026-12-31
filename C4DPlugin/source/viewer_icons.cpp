#include "viewer_icons.h"

namespace spektra
{

namespace
{

// Shapes live in a square from -1 to 1 with y pointing down.
struct Point
{
	Float x, y;
};

struct Paint
{
	Vector color;
	Float alpha = 0.0;
};

Float SegmentDistance(Point p, Point a, Point b)
{
	const Float dx = b.x - a.x, dy = b.y - a.y;
	const Float t = maxon::Clamp01(((p.x - a.x) * dx + (p.y - a.y) * dy) / maxon::Max(dx * dx + dy * dy, 1e-9));
	return Sqrt(Sqr(p.x - a.x - t * dx) + Sqr(p.y - a.y - t * dy));
}

Bool OnLine(Point p, Point a, Point b, Float width) { return SegmentDistance(p, a, b) <= width * 0.5; }

Float RoundedBox(Point p, Float cx, Float cy, Float w, Float h, Float radius)
{
	const Float qx = Abs(p.x - cx) - w + radius, qy = Abs(p.y - cy) - h + radius;
	return Sqrt(Sqr(maxon::Max(qx, 0.0)) + Sqr(maxon::Max(qy, 0.0))) + maxon::Min(maxon::Max(qx, qy), 0.0) - radius;
}

Bool InTriangle(Point p, Point a, Point b, Point c)
{
	auto side = [&p](Point u, Point v) { return (p.x - v.x) * (u.y - v.y) - (u.x - v.x) * (p.y - v.y); };
	const Float d1 = side(a, b), d2 = side(b, c), d3 = side(c, a);
	return !((d1 < 0.0 || d2 < 0.0 || d3 < 0.0) && (d1 > 0.0 || d2 > 0.0 || d3 > 0.0));
}

// Distance to an arc between two angles in degrees, clockwise from the right.
Bool OnArc(Point p, Point center, Float radius, Float from, Float to, Float width)
{
	const Float x = p.x - center.x, y = p.y - center.y;
	if (Abs(Sqrt(x * x + y * y) - radius) > width * 0.5)
		return false;
	Float angle = RadToDeg(ATan2(y, x));
	while (angle < from)
		angle += 360.0;
	return angle <= to;
}

Bool LetterR(Point p, Point c, Float s, Float w)
{
	return OnLine(p, { c.x - 0.6 * s, c.y - s }, { c.x - 0.6 * s, c.y + s }, w) || OnLine(p, { c.x - 0.6 * s, c.y - s }, { c.x + 0.1 * s, c.y - s }, w)
		|| OnLine(p, { c.x - 0.6 * s, c.y + 0.1 * s }, { c.x + 0.1 * s, c.y + 0.1 * s }, w)
		|| (p.x > c.x + 0.1 * s && OnArc(p, { c.x + 0.1 * s, c.y - 0.45 * s }, 0.55 * s, -90.0, 90.0, w))
		|| OnLine(p, { c.x + 0.05 * s, c.y + 0.1 * s }, { c.x + 0.65 * s, c.y + s }, w);
}

Bool LetterF(Point p, Point c, Float s, Float w)
{
	return OnLine(p, { c.x - 0.45 * s, c.y - s }, { c.x - 0.45 * s, c.y + s }, w) || OnLine(p, { c.x - 0.45 * s, c.y - s }, { c.x + 0.6 * s, c.y - s }, w)
		|| OnLine(p, { c.x - 0.45 * s, c.y }, { c.x + 0.4 * s, c.y }, w);
}

Bool LetterM(Point p, Point c, Float s, Float w)
{
	return OnLine(p, { c.x - 0.8 * s, c.y + s }, { c.x - 0.8 * s, c.y - s }, w) || OnLine(p, { c.x - 0.8 * s, c.y - s }, { c.x, c.y + 0.3 * s }, w)
		|| OnLine(p, { c.x, c.y + 0.3 * s }, { c.x + 0.8 * s, c.y - s }, w) || OnLine(p, { c.x + 0.8 * s, c.y - s }, { c.x + 0.8 * s, c.y + s }, w);
}

// A map pin; shrink moves the outline inwards.
Bool InPin(Point p, Float shrink)
{
	const Float cy = -0.2, r = 0.66 - shrink, tip = 0.95 - shrink * 1.6;
	if (Sqr(p.x) + Sqr(p.y - cy) <= r * r)
		return true;
	const Float t = (p.y - cy) / (tip - cy);
	return t > 0.0 && t < 1.0 && Abs(p.x) < r * Pow(1.0 - t, 0.75);
}

Vector Ball(Point p, Float radius, const Vector& color)
{
	const Float x = p.x / radius, y = p.y / radius, z = Sqrt(maxon::Max(0.0, 1.0 - x * x - y * y));
	const Float diffuse = maxon::Max(0.0, -0.5 * x - 0.6 * y + 0.62 * z), shine = Pow(maxon::Max(0.0, -0.36 * x - 0.42 * y + 0.83 * z), 30.0);
	return color * (0.28 + 0.72 * diffuse) + Vector(0.5 * shine);
}

// The ghost of the logo.
Bool InGhost(Point p)
{
	static const Point outline[] = {
		{ 0.919, -0.233 }, { 0.905, -0.368 }, { 0.867, -0.499 }, { 0.805, -0.621 }, { 0.722, -0.729 }, { 0.620, -0.819 }, { 0.504, -0.890 },
		{ 0.376, -0.937 }, { 0.242, -0.960 }, { 0.105, -0.958 }, { -0.028, -0.930 }, { -0.154, -0.878 }, { -0.269, -0.804 }, { -0.367, -0.710 },
		{ -0.447, -0.599 }, { -0.891, 0.176 }, { -0.918, 0.246 }, { -0.919, 0.321 }, { -0.894, 0.392 }, { -0.845, 0.450 }, { -0.780, 0.487 },
		{ -0.706, 0.500 }, { -0.512, 0.500 }, { -0.449, 0.508 }, { -0.400, 0.532 }, { -0.364, 0.569 }, { -0.338, 0.618 }, { -0.320, 0.676 },
		{ -0.299, 0.769 }, { -0.272, 0.846 }, { -0.220, 0.909 }, { -0.148, 0.949 }, { -0.067, 0.960 }, { 0.013, 0.941 }, { 0.081, 0.895 },
		{ 0.199, 0.779 }, { 0.248, 0.742 }, { 0.299, 0.722 }, { 0.351, 0.718 }, { 0.404, 0.729 }, { 0.456, 0.753 }, { 0.601, 0.842 },
		{ 0.670, 0.871 }, { 0.744, 0.873 }, { 0.814, 0.849 }, { 0.871, 0.802 }, { 0.908, 0.737 }, { 0.919, 0.663 }
	};
	constexpr Int32 kCount = SIZEOF(outline) / SIZEOF(Point);
	for (const Float eye : { 0.025, 0.555 })
		if (Sqr((p.x - eye) / 0.188) + Sqr((p.y - -0.064) / 0.271) < 1.0)
			return false;
	Bool inside = false;
	for (Int32 i = 0, j = kCount - 1; i < kCount; j = i++)
		if ((outline[i].y > p.y) != (outline[j].y > p.y) && p.x < (outline[j].x - outline[i].x) * (p.y - outline[i].y) / (outline[j].y - outline[i].y) + outline[i].x)
			inside = !inside;
	return inside;
}

Paint Shade(Icon icon, Int32 state, const Vector& ink, Point p)
{
	Paint result;
	auto fill = [&result](const Vector& color) { result.color = color; result.alpha = 1.0; };
	switch (icon)
	{
		case Icon::SEND:
			if (InTriangle(p, { -0.6, -0.82 }, { 0.86, 0.0 }, { -0.6, 0.82 }))
				fill(Vector(0.2, 0.8, 0.3) * (1.12 - 0.22 * (p.y + 0.82)));
			break;
		case Icon::RESTART:
			if (OnArc(p, { 0.0, 0.0 }, 0.66, 200.0, 325.0, 0.18) || OnArc(p, { 0.0, 0.0 }, 0.66, 20.0, 145.0, 0.18)
				|| InTriangle(p, { 0.3, -0.36 }, { 0.92, -0.28 }, { 0.78, -0.86 }) || InTriangle(p, { -0.3, 0.36 }, { -0.92, 0.28 }, { -0.78, 0.86 }))
				fill(ink);
			break;
		case Icon::PAUSE:
			if (RoundedBox(p, -0.32, 0.0, 0.14, 0.75, 0.06) < 0.0 || RoundedBox(p, 0.32, 0.0, 0.14, 0.75, 0.06) < 0.0)
				fill(ink);
			break;
		case Icon::RESET:
			if (Abs(RoundedBox(p, 0.0, 0.0, 0.74, 0.74, 0.2)) < 0.07 || LetterR(p, { 0.02, 0.0 }, 0.4, 0.15))
				fill(ink);
			break;
		case Icon::SETTINGS:
		{
			const Float r = Sqrt(p.x * p.x + p.y * p.y), tooth = Cos(8.0 * ATan2(p.y, p.x));
			const Float edge = 0.62 + 0.22 * maxon::Clamp01(tooth * 2.5 + 0.5);
			if (r < edge && r > 0.28)
				fill(ink);
			break;
		}
		case Icon::LOCK:
		{
			const Float x = state ? 0.0 : 0.34, y = state ? -0.18 : -0.3;
			if (RoundedBox(p, 0.0, 0.36, 0.56, 0.44, 0.1) < 0.0 || (p.y <= y && OnArc(p, { x, y }, 0.36, -180.0, 0.0, 0.17))
				|| OnLine(p, { x - 0.36, y }, { x - 0.36, state ? 0.0 : -0.12 }, 0.17) || (state && OnLine(p, { 0.36, y }, { 0.36, 0.0 }, 0.17)))
				fill(ink);
			break;
		}
		case Icon::CLAY:
			if (Sqr(p.x) + Sqr(p.y) < 0.6)
				fill(Ball(p, 0.775, state == 0 ? Vector(0.45) : state == 1 ? Vector(0.95) : Vector(1.0, 0.62, 0.3)));
			break;
		case Icon::REGION:
			if (Abs(RoundedBox(p, 0.0, 0.0, 0.76, 0.76, 0.16)) < 0.065 || OnLine(p, { 0.0, 0.32 }, { 0.56, 0.32 }, 0.13) || OnLine(p, { 0.28, 0.04 }, { 0.28, 0.6 }, 0.13))
				fill(ink);
			break;
		case Icon::FILM_REGION:
			if (Abs(RoundedBox(p, 0.0, 0.0, 0.76, 0.76, 0.16)) < 0.065 || Abs(RoundedBox(p, 0.3, 0.3, 0.22, 0.22, 0.05)) < 0.06)
				fill(ink);
			break;
		case Icon::FOCUS:
		case Icon::MATERIAL:
			if ((InPin(p, 0.0) && !InPin(p, 0.13)) || (icon == Icon::FOCUS ? LetterF(p, { 0.0, -0.2 }, 0.26, 0.13) : LetterM(p, { 0.0, -0.2 }, 0.25, 0.12)))
				fill(ink);
			break;
		case Icon::GEOMETRY:
		{
			// A cube seen from a corner.
			const Float ax = Abs(p.x), ay = Abs(p.y);
			if (ax < 0.7 && ay + ax * 0.577 < 0.81)
			{
				const Bool top = p.y < -Abs(p.x) * 0.577 + 0.0 + 0.0;
				fill(ink * (top ? 1.0 : p.x < 0.0 ? 0.72 : 0.5));
			}
			break;
		}
		case Icon::LIGHT:
		{
			const Float r = Sqrt(p.x * p.x + p.y * p.y), ray = Cos(8.0 * ATan2(p.y, p.x));
			if (r < 0.4 || (r > 0.54 && r < 0.86 && ray > 1.0 - 0.11 / (r * r)))
				fill(ink);
			break;
		}
		case Icon::CAMERA:
			if ((RoundedBox(p, -0.2, 0.05, 0.58, 0.42, 0.1) < 0.0 && Sqrt(Sqr(p.x + 0.2) + Sqr(p.y - 0.05)) > 0.2) || InTriangle(p, { 0.42, 0.05 }, { 0.88, -0.35 }, { 0.88, 0.45 }))
				fill(ink);
			break;
		case Icon::SHADER:
			if (Sqr(p.x) + Sqr(p.y) < 0.56)
				fill(Ball(p, 0.75, ink));
			break;
		case Icon::GHOST:
			if (InGhost(p))
				fill(ink);
			break;
	}
	return result;
}

} // namespace

Bool DrawIcon(BaseBitmap* bitmap, Icon icon, Int32 state, Bool active, Int32 size, const Vector& background, Float brightness)
{
	if (!bitmap || size < 4 || bitmap->Init(size, size, 24) != IMAGERESULT::OK)
		return false;
	constexpr Int32 kSamples = 5;
	const Vector ink = active ? Vector(0.35, 0.85, 1.0) : Vector(state ? 0.88 : 0.62);
	for (Int32 y = 0; y < size; ++y)
		for (Int32 x = 0; x < size; ++x)
		{
			Vector color;
			for (Int32 s = 0; s < kSamples * kSamples; ++s)
			{
				const Point p = { ((x + (s % kSamples + 0.5) / kSamples) / size) * 2.0 - 1.0, ((y + (s / kSamples + 0.5) / kSamples) / size) * 2.0 - 1.0 };
				const Paint paint = Shade(icon, state, ink, { p.x * 1.02, p.y * 1.02 });
				color += Blend(background, paint.color * brightness, paint.alpha);
			}
			color *= 1.0 / (kSamples * kSamples);
			auto byte = [](Float v) { return Int32(maxon::Clamp01(v) * 255.0 + 0.5); };
			bitmap->SetPixel(x, y, byte(color.x), byte(color.y), byte(color.z));
		}
	return true;
}

BaseBitmap* CreateIcon(Icon icon, Bool active)
{
	constexpr Int32 kSize = 32;
	AutoAlloc<BaseBitmap> dark, bright;
	BaseBitmap* result = BaseBitmap::Alloc();
	if (!result)
		return nullptr;
	if (!DrawIcon(dark, icon, 1, active, kSize, Vector()) || !DrawIcon(bright, icon, 1, active, kSize, Vector(1.0)) || result->Init(kSize, kSize, 24) != IMAGERESULT::OK)
	{
		BaseBitmap::Free(result);
		return nullptr;
	}
	BaseBitmap* alpha = result->AddChannel(true, true);
	for (Int32 y = 0; y < kSize; ++y)
		for (Int32 x = 0; x < kSize; ++x)
		{
			// What differs between the two backgrounds is transparent.
			UInt16 a[3], b[3];
			dark->GetPixel(x, y, &a[0], &a[1], &a[2]);
			bright->GetPixel(x, y, &b[0], &b[1], &b[2]);
			const Int32 cover = 255 - maxon::ClampValue(Int32(b[1]) - Int32(a[1]), Int32(0), Int32(255));
			auto full = [cover](Int32 v) { return cover > 0 ? maxon::Min(v * 255 / cover, Int32(255)) : Int32(0); };
			result->SetPixel(x, y, full(a[0]), full(a[1]), full(a[2]));
			if (alpha)
				result->SetAlphaPixel(alpha, x, y, cover);
		}
	return result;
}

Bool RegisterCommand(Int32 id, const String& name, const String& help, CommandData* data)
{
	BaseBitmap* logo = CreateIcon(Icon::GHOST, false);      // Cinema 4D copies it
	const Bool done = RegisterCommandPlugin(id, name, PLUGINFLAG_HIDEPLUGINMENU, logo, help, data);
	BaseBitmap::Free(logo);
	return done;
}

} // namespace spektra
