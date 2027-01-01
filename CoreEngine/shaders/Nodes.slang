#pragma once
#include "Material.slang"

// Library behind the node graph compiler. Every node returns a float4; scalars are splatted.

float3 hash3(int3 p)
{
	uint h = Rng::hash(uint(p.x) + Rng::hash(uint(p.y) + Rng::hash(uint(p.z))));
	uint k = Rng::hash(h);
	return float3(float(h & 0xffffu), float(h >> 16u), float(k & 0xffffu)) / 65535.0;
}

// Gradient noise in about [-1, 1].
float perlin(float3 p)
{
	int3 i = int3(floor(p));
	float3 f = p - float3(i);
	float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
	float r[8];
	for (int k = 0; k < 8; ++k)
	{
		int3 o = int3(k & 1, (k >> 1) & 1, k >> 2);
		float3 gradient = hash3(i + o) * 2.0 - 1.0;
		r[k] = dot(gradient, f - float3(o));
	}
	return 1.1547 * lerp(lerp(lerp(r[0], r[1], u.x), lerp(r[2], r[3], u.x), u.y),
		lerp(lerp(r[4], r[5], u.x), lerp(r[6], r[7], u.x), u.y), u.z);
}

float cellular(float3 p)
{
	int3 i = int3(floor(p));
	float best = 8.0;
	for (int z = -1; z <= 1; ++z)
		for (int y = -1; y <= 1; ++y)
			for (int x = -1; x <= 1; ++x)
			{
				int3 cell = i + int3(x, y, z);
				float3 d = float3(cell) + hash3(cell) - p;
				best = min(best, dot(d, d));
			}
	return saturate(sqrt(best));
}

// kind: 0 Perlin, 1 fractal sum, 2 turbulence, 3 ridged, 4 cellular. Result in [0, 1].
float noiseValue(uint kind, float3 p, float octaves, float lacunarity, float gain)
{
	if (kind == 0u)
		return saturate(0.5 + 0.5 * perlin(p));
	if (kind == 4u)
		return cellular(p);
	int count = clamp(int(octaves), 1, 16);
	float sum = 0.0, amplitude = 1.0, total = 0.0;
	for (int i = 0; i < count; ++i)
	{
		float n = perlin(p + float3(17.3 * float(i)));
		if (kind == 2u)
			n = abs(n);
		else if (kind == 3u)
			n = square(1.0 - abs(n));
		sum += amplitude * n;
		total += amplitude;
		amplitude *= gain;
		p *= lacunarity;
	}
	sum /= total;
	return saturate(kind == 1u ? 0.5 + 0.5 * sum : sum);
}

// Projection type + 1 in w (zero keeps the native node coordinates).
// Projection scale is in metres. Transform the projected coordinates separately.
float3 projectPoint(GraphContext c, float4 projection, float4 origin)
{
	float3 p = origin.w == 0.0 ? c.position : origin.w == 1.0 ? c.objectPosition : c.normal;
	p = (p * (origin.w == 2.0 ? 1.0 : 0.01) - origin.xyz) / max(projection.xyz, 1e-6);
	if (projection.w == 1.0 || projection.w == 7.0)
	{
		float3 n = abs(origin.w == 1.0 ? cross(c.objectTangent, c.objectBitangent) : c.normal);
		return float3(n.x > max(n.y, n.z) ? p.zy : n.y > n.z ? p.xz : p.xy, 0.0);
	}
	if (projection.w == 2.0 || projection.w == 5.0)
	{
		float u = atan2(p.x, p.z + 1e-12) / (2.0 * kPi) + 0.5;
		float v = projection.w == 2.0 ? p.y : acos(clamp(p.y / max(length(p), 1e-9), -1.0, 1.0)) / kPi;
		return float3(u, v, 0.0);
	}
	if (projection.w == 4.0)
		return float3(p.xy / max(abs(p.z), 1e-5), 0.0);
	return p;
}

// The gap between the two closest sites vanishes at cell boundaries.
float4 voronoi(float3 p, uint mode, float time, bool glossy)
{
	int3 base = int3(floor(p));
	float first = 100.0, second = 100.0;
	float3 colour = 0.0;
	for (int z = -1; z <= 1; ++z)
		for (int y = -1; y <= 1; ++y)
			for (int x = -1; x <= 1; ++x)
			{
				int3 cell = base + int3(x, y, z);
				float3 random = hash3(cell);
				float3 delta = float3(cell) + 0.5 + 0.45 * sin(kTwoPi * random + time) - p;
				float d = dot(delta, delta);
				if (d < first)
				{
					second = first;
					first = d;
					colour = hash3(cell + int3(59, 83, 107));
				}
				else
					second = min(d, second);
			}
	if (mode == 0u)
		return float4(saturate(sqrt(first)));
	if (mode == 1u)
		return float4(colour, 1.0);
	float edge = 1.0 - smoothstep(0.0, 0.2, sqrt(second) - sqrt(first));
	return float4(glossy ? square(edge) : edge);
}

float4 nodeVoronoi(GraphContext c, uint mode, uint space, float4 scale, float4 time, float4 glossy,
	float4 offset, float4 projection, float4 origin)
{
	float3 p = projection.w > 0.0 ? projectPoint(c, projection, origin) : space == 2u ? float3(c.uv, 0.0) : c.objectPosition;
	return voronoi(p * scale.xyz + offset.xyz, mode, time.x, glossy.x > 0.5);
}

// Interpolate adjacent, independently shifted noise volumes for animated 4D samples.
float cinemaBasis(float3 p, float time)
{
	float3 q = p + floor(time) * float3(31, 57, 91);
	return lerp(perlin(q), perlin(q + float3(31, 57, 91)), smoothstep(0.0, 1.0, frac(time)));
}

float4 nodeCinemaNoise(GraphContext c, uint kind, uint space, float4 scale, float4 fractal, float4 options,
	float4 offset, float4 power, float4 projection, float4 origin)
{
	float3 p = projection.w > 0.0 ? projectPoint(c, projection, origin) : space == 2u ? float3(c.uv, 0) : c.objectPosition;
	float sn = sin(offset.w), cs = cos(offset.w);
	p.xy = float2(cs * p.x - sn * p.y, sn * p.x + cs * p.y);
	p = p * scale.xyz + offset.xyz + 97.0 * hash3(int3(int(options.x), 9, 3));
	float time = fractal.w;
	if (options.z < 0.5)
	{
		p.z += time;
		time = 0.0;
	}
	float base = cinemaBasis(p, time);
	if (kind == 6u || kind == 20u || kind == 23u || kind == 30u)
		p += float3(base, cinemaBasis(p.yzx, time), cinemaBasis(p.zxy, time)) * (kind == 20u ? 3.0 : 1.5);
	if (kind == 21u)
		p += sin(p.yzx * 3.0 + time);
	float value = 0.0;
	if (kind >= 22u && kind <= 26u)
	{
		float4 cell = voronoi(p, kind == 22u ? 1u : kind == 25u ? 2u : 0u, time, false);
		if (kind == 22u)
			return cell * power;
		value = kind == 26u ? square(1.0 - cell.x) : cell.x;
	}
	else if (kind == 0u || kind == 3u)
		value = hash3(int3(floor(p * (kind == 0u ? 2.0 : 1.0)))).x;
	else if (kind == 12u)
		value = 0.5 + base;
	else
	{
		float total = 0.0, amplitude = 1.0, footprint = max(0.0, options.w);
		for (int i = 0; i < 16 && float(i) < max(fractal.x, 1.0); ++i)
		{
			float n = cinemaBasis(p, time);
			float weight = amplitude * saturate(max(fractal.x, 1.0) - float(i)) / (1.0 + footprint * footprint);
			if (kind == 19u || kind == 6u || kind == 21u || kind == 28u)
				n = abs(n) * 2.0;
			else if (kind == 31u)
				n = square(1.0 - abs(n));
			else
				n += 0.5;
			value += weight * n;
			total += weight;
			amplitude *= fractal.z;
			p *= fractal.y;
			footprint *= fractal.y;
		}
		value /= max(total, 1e-8);
		float v = value;
		switch (kind)
		{
			case 1: value = abs(2.0 * v - 1.0) + 0.25 * sin(18.0 * v); break;
			case 2: value = smoothstep(0.1, 0.8, v + base); break;
			case 4: value = abs(sin(9.0 * v + base)); break;
			case 5: value = 1.0 - pow(saturate(v), 3.0); break;
			case 8: value = abs(v * 2.0 - 1.0); break;
			case 9: value = sqrt(saturate(v)); break;
			case 10: value = frac(v * 4.0); break;
			case 11: value = 1.0 - abs(sin(v * 5.0)); break;
			case 13: value = square(v + 0.2 * base); break;
			case 14: value = smoothstep(0.25, 0.75, v); break;
			case 15: value = 0.5 + 0.5 * sin(15.0 * v); break;
			case 16: value = 1.0 - abs(v * 2.0 - 1.0); break;
			case 17: value = floor(6.0 * v) / 5.0; break;
			case 18: value = smoothstep(0.45, 0.55, v); break;
			case 27: value = abs(2.0 * base) * v; break;
			case 28: value = smoothstep(0.12, 0.72, v); break;
			case 29: value = exp(-24.0 * abs(v - 0.5)); break;
			case 30: value = smoothstep(0.1, 0.9, v); break;
			case 2026: value = exp(-8.0 * square(cellular(p))); break;
		}
	}
	return float4(saturate(options.y > 0.5 ? abs(2.0 * value - 1.0) : value)) * power;
}

// space: 0 object position, 1 world position, 2 uv.
float4 nodeNoise(GraphContext c, uint kind, uint space, float4 scale, float4 octaves, float4 lacunarity, float4 gain, float4 offset,
	float4 variation, float4 projection, float4 origin)
{
	float3 p = projection.w > 0.0 ? projectPoint(c, projection, origin) : space == 0u ? c.objectPosition : space == 1u ? c.position : float3(c.uv, 0.0);
	if (space == 2u && projection.w == 0.0 && origin.x != 0.0)
	{
		float s = sin(origin.x), k = cos(origin.x);
		p.xy = float2(k * p.x - s * p.y, s * p.x + k * p.y);
	}
	if (kind == 5u)
	{
		// Layers along y that a fractal sum bends (Pharr et al., Physically Based Rendering).
		p = p * scale.xyz + offset.xyz;
		float3 q = p;
		float sum = 0.0, amplitude = 1.0;
		int count = clamp(int(octaves.x), 1, 16);
		for (int i = 0; i < count; ++i)
		{
			sum += amplitude * perlin(q);
			amplitude *= gain.x;
			q *= lacunarity.x;
		}
		return float4(0.5 + 0.5 * sin(p.y + variation.x * sum));
	}
	return float4(noiseValue(kind, p * scale.xyz + offset.xyz, octaves.x, lacunarity.x, gain.x));
}

float4 nodeImage(GraphContext c, uint texture, float4 multiplier, float4 scaleOffset, float4 rotation, float4 projection, float4 origin, bool invert)
{
	if (texture == kInvalidIndex)
		return multiplier;
	float s = sin(rotation.x), k = cos(rotation.x);
	float2 centered = projection.w > 0.0 ? projectPoint(c, projection, origin).xy : c.uv - 0.5;
	float2 uv = float2(k * centered.x - s * centered.y, s * centered.x + k * centered.y) * scaleOffset.xy + 0.5 + scaleOffset.zw;
	float2 dx = float2(k * c.dx.x - s * c.dx.y, s * c.dx.x + k * c.dx.y) * scaleOffset.xy;
	float2 dy = float2(k * c.dy.x - s * c.dy.y, s * c.dy.x + k * c.dy.y) * scaleOffset.xy;
	// A scalar angle can be splatted. An explicit (angle, 1, 0, 0) asks for
	// bilinear sampling per ray before a nonlinear operation such as normal mapping.
	bool perRay = projection.w > 0.0 || (rotation.y == 1.0 && rotation.z == 0.0);
	float4 value = perRay ? sampleTextureTop(texture, uv) : sampleTexture(texture, uv, dx, dy);
	if (invert)
		value.xyz = 1.0 - value.xyz;
	return value * multiplier;
}

float4 nodeTiles(GraphContext c, float4* tiles, uint count, float4 power, float4 placement, float4 rotation,
	float4 projection, float4 origin, float4 grid, float4 empty, bool invert)
{
	float sn = sin(rotation.x), cs = cos(rotation.x);
	float2 p = projection.w > 0.0 ? projectPoint(c, projection, origin).xy : c.uv - 0.5;
	float2 uv = float2(cs * p.x - sn * p.y, sn * p.x + cs * p.y) * placement.xy + 0.5 + placement.zw;
	// Pictures run downwards, UDIM rows grow upwards.
	float2 cell = floor(float2(uv.x, 1.0 - uv.y));
	if (any(cell < 0.0) || any(cell >= grid.xy))
		return empty;
	uint key = uint(cell.y * grid.x + cell.x);
	uint lo = 0, hi = count;
	while (lo < hi)
	{
		uint mid = (lo + hi) / 2;
		if (asuint(tiles[mid].x) < key)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo >= count)
		return empty;
	uint2 found = asuint(tiles[lo].xy);
	if (found.x != key || found.y == kInvalidIndex)
		return empty;
	c.uv = uv - float2(cell.x, -cell.y);
	c.dx = float2(cs * c.dx.x - sn * c.dx.y, sn * c.dx.x + cs * c.dx.y) * placement.xy;
	c.dy = float2(cs * c.dy.x - sn * c.dy.y, sn * c.dy.x + cs * c.dy.y) * placement.xy;
	return nodeImage(c, found.y, power, float4(1, 1, 0, 0), float4(0, rotation.y, 0, 0), 0.0, 0.0, invert);
}

float4 nodeTriplanar(GraphContext c, uint texture, float4 multiplier, float4 scale, float4 sharpness)
{
	if (texture == kInvalidIndex)
		return multiplier;
	// Blend by the object space orientation, recovered from the object space tangents.
	float3 n = abs(normalize(cross(c.objectTangent, c.objectBitangent)));
	float3 w = pow(max(n, 1e-4), max(sharpness.x, 1.0));
	w /= w.x + w.y + w.z;
	float3 p = c.objectPosition * scale.xyz;
	float footprint = c.coneWidth * length(c.objectTangent);
	float2 dx = float2(footprint * scale.x, 0.0), dy = float2(0.0, footprint * scale.y);
	return multiplier * (w.x * sampleTexture(texture, p.zy, dx, dy) + w.y * sampleTexture(texture, p.xz, dx, dy)
		+ w.z * sampleTexture(texture, p.xy, dx, dy));
}

// kind 0: normal against the eye ray, 1: normal against a direction.
// As in Octane: the angle is mapped to 0..1 and raised to the skew factor.
// kind: 0 angle to the eye ray, 1 to a direction over 180 degrees, 2 to a direction over 90 degrees.
float4 nodeFalloff(GraphContext c, uint kind, float4 facing, float4 grazing, float4 skew, float4 direction)
{
	float3 axis = kind == 0u ? c.view : normalize(direction.xyz + float3(0.0, 1e-9, 0.0));
	float angle = acos(clamp(dot(c.normal, axis), -1.0, 1.0)) / (kind == 1u ? kPi : 0.5 * kPi);
	return lerp(facing, grazing, pow(saturate(angle), max(skew.x, 1e-3)));
}

// Ambient occlusion within a radius: 1 is open, 0 is fully enclosed. One ray per evaluation;
// the average over samples converges. invert looks inwards and finds worn edges instead.
float4 nodeDirt(GraphContext c, float4 radius, float4 strength, float4 spread, bool invert)
{
	Rng rng = Rng::create(c.seed, c.primitive, 0x51f1u);
	float3 n = invert ? -c.geometricNormal : c.geometricNormal;
	float3 d = lerp(float3(0.0, 0.0, 1.0), cosineHemisphere(rng.next2()), saturate(spread.x));
	RayDesc ray;
	ray.Origin = offsetRayOrigin(c.position, n);
	ray.Direction = normalize(Frame::fromNormal(n).toWorld(d));
	ray.TMin = 0.0;
	ray.TMax = max(radius.x, 1e-6);
	RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
	query.TraceRayInline(gScene, RAY_FLAG_NONE, kMaskShadow, ray);
	query.Proceed();
	float open = 1.0;
	if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
		open = saturate(query.CommittedRayT() / ray.TMax);
	return float4(lerp(1.0, open, saturate(strength.x)));
}

float4 nodeColorCorrection(float4 value, float4 brightness, float4 gamma, float4 contrast, float4 hue,
	float4 saturation, float4 gain, bool invert)
{
	float3 v = max(value.xyz, 0.0);
	if (invert)
		v = max(1.0 - v, 0.0);
	v = pow(v * brightness.x, 1.0 / max(gamma.x, 1e-3));
	v = max((v - 0.18) * contrast.x + 0.18, 0.0);
	if (hue.x != 0.0)
	{
		// Rotation about the grey axis.
		float s = sin(hue.x * kTwoPi), k = cos(hue.x * kTwoPi);
		const float3 axis = float3(0.57735027);
		v = max(v * k + cross(axis, v) * s + axis * dot(axis, v) * (1.0 - k), 0.0);
	}
	v = max(lerp(float3(luminance(v)), v, saturation.x), 0.0);
	return float4(v * gain.x, value.w);
}

// stops: x position, yzw colour, sorted. mode: 0 linear, 1 smooth, 2 constant.
float4 nodeGradient(float4* stops, uint count, uint mode, float4 input)
{
	float x = input.x;
	if (count == 0u)
		return input;
	if (x <= stops[0].x)
		return float4(stops[0].yzw, 1.0);
	for (uint i = 1u; i < count; ++i)
	{
		float4 a = stops[i - 1u], b = stops[i];
		if (x > b.x)
			continue;
		float t = saturate((x - a.x) / max(b.x - a.x, 1e-6));
		t = mode == 1u ? t * t * (3.0 - 2.0 * t) : mode == 2u ? 0.0 : t;
		return float4(lerp(a.yzw, b.yzw, t), 1.0);
	}
	return float4(stops[count - 1u].yzw, 1.0);
}

float4 nodeRandomColor(GraphContext c, float4 seed)
{
	return float4(hash3(int3(int(c.objectId), int(seed.x), 77)), 1.0);
}

float4 nodeRaySwitch(GraphContext c, float4 camera, float4 shadow, float4 diffuse, float4 reflection,
	float4 refraction, float4 ao, float4 photon)
{
	switch (c.rayKind)
	{
		case 1: return shadow;
		case 2: return diffuse;
		case 3: return reflection;
		case 4: return refraction;
		case 5: return ao;
		case 6: return photon;
		default: return camera;
	}
}

float3 channelConvert(float3 v, int mode)
{
	if (mode == 1 || mode == 3)
	{
		float hi = max(v.x, max(v.y, v.z)), lo = min(v.x, min(v.y, v.z)), range = hi - lo;
		float h = hi == v.x ? v.y - v.z : hi == v.y ? v.z - v.x + 2.0 * range : v.x - v.y + 4.0 * range;
		float l = (hi + lo) * 0.5;
		return float3(frac(h / max(6.0 * range, 1e-8)), range / max(mode == 1 ? hi : 1.0 - abs(2.0 * l - 1.0), 1e-8), mode == 1 ? hi : l);
	}
	if (mode == 2 || mode == 4)
	{
		float3 hue = saturate(abs(frac(v.x + float3(0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
		return mode == 2 ? lerp(float3(1), hue, v.y) * v.z : v.z + (hue - 0.5) * (1.0 - abs(2.0 * v.z - 1.0)) * v.y;
	}
	if (mode == 5 || mode == 6)
	{
		for (int i = 0; i < 3; ++i)
		{
			float x = v[i];
			v[i] = mode == 5 ? (x <= 0.0031308 ? 12.92 * x : 1.055 * pow(x, 1.0 / 2.4) - 0.055)
				: (x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4));
		}
	}
	if (mode == 7 || mode == 9)
	{
		float3 xyz = mul(float3x3(0.412456, 0.357576, 0.180438, 0.212673, 0.715152, 0.072175, 0.019334, 0.119192, 0.950304), v);
		return mode == 9 ? xyz : float3(xyz.xy / max(xyz.x + xyz.y + xyz.z, 1e-8), xyz.y);
	}
	if (mode == 8 || mode == 10)
	{
		if (mode == 8)
			v = float3(v.x, v.y, 1.0 - v.x - v.y) * v.z / max(v.y, 1e-8);
		return mul(float3x3(3.240454, -1.537138, -0.498531, -0.969266, 1.876011, 0.041556, 0.055643, -0.204026, 1.057225), v);
	}
	return v;
}

float channelMap(float3 value, int channel)
{
	if (channel < 3) return value[max(channel, 0)];
	if (channel < 6) return 1.0 - value[channel - 3];
	if (channel == 6) return luminance(value);
	if (channel == 7) return 1.0 - luminance(value);
	return channel == 9 ? 1.0 : 0.0;
}

float4 nodeOutputTint(float4 source, float4 shadows, float4 midtones, float4 highlights, float4 level, float4 strength)
{
	float pivot = clamp(level.x, 1e-5, 1.0 - 1e-5);
	float y = saturate(luminance(source.xyz));
	float4 mapped = y < pivot ? lerp(shadows, midtones, y / pivot) : lerp(midtones, highlights, (y - pivot) / (1.0 - pivot));
	return lerp(source, mapped, saturate(strength.x));
}

float4 nodeAdjust(uint flags, float4 source, float4 tint, float4 centre, float4 options, float4 levels,
	float4 colour, float4 mapping, float4 limits)
{
	if (options.y > 0.5)
		return source;
	float3 v = source.xyz;
	float amount = options.x;
	if (options.z > 0.5)
	{
		float d = abs(frac(channelConvert(v, 1).x - channelConvert(centre.xyz, 1).x + 0.5) - 0.5) * 360.0;
		amount *= 1.0 - smoothstep(options.w, options.w + max(mapping.w, 1e-5), d);
	}
	if ((flags & 1u) != 0u)
		v = float3(channelMap(v, int(mapping.x)), channelMap(v, int(mapping.y)), channelMap(v, int(mapping.z)));
	if ((flags & 2u) != 0u)
	{
		if (limits.w > 0.5) v = 1.0 - v;
		v = (v * levels.x - levels.w) * levels.y + levels.w + levels.z;
		v = pow(max(v, 0.0), limits.z > 0.5 ? colour.x : 1.0 / max(colour.x, 1e-5));
	}
	if ((flags & 4u) != 0u)
	{
		float3 hsv = channelConvert(v, 1);
		hsv.x += colour.y / 360.0;
		hsv.y *= colour.z * 0.01;
		v = channelConvert(hsv, 2) * lerp(float3(1), tint.xyz, colour.w);
	}
	if ((flags & 8u) != 0u)
		v = clamp(v, limits.x, limits.y);
	return float4(lerp(source.xyz, v, saturate(amount)), source.w);
}

float4 nodeChannelPick(float4 input, float4 options)
{
	return float4(channelConvert(input.xyz, int(options.y))[clamp(int(options.x), 0, 2)]);
}

float4 nodeChannelMerge(float4 r, float4 g, float4 b, float4 conversion)
{
	return float4(channelConvert(float3(r.x, g.x, b.x), int(conversion.x)), 1.0);
}

float4 nodeCurvature(GraphContext c, float4 map, float4 params, float4 options)
{
	// Sample both sides of the tangent plane for concave and convex features.
	float radius = max(params.x * map.x, 1e-6);
	float4 reach = float4(radius);
	float4 spread = float4(params.z);
	bool flip = options.z > 0.5;
	c.position += c.geometricNormal * options.y * radius * (flip ? -1.0 : 1.0);
	float concave = params.w == 2.0 ? 0.0 : 1.0 - nodeDirt(c, reach, 1.0, spread, flip).x;
	c.position -= c.geometricNormal * 2.0 * options.y * radius * (flip ? -1.0 : 1.0);
	float convex = params.w == 1.0 ? 0.0 : 1.0 - nodeDirt(c, reach, 1.0, spread, !flip).x;
	return float4(saturate(params.y * max(concave, convex) / max(1.0 - options.x, 0.001)));
}

float2 patternUV(GraphContext c, float4 placement, float angle, float4 projection, float4 origin)
{
	float2 p = projection.w > 0.0 ? projectPoint(c, projection, origin).xy : c.uv - 0.5;
	float sn = sin(angle), cs = cos(angle);
	return float2(cs * p.x - sn * p.y, sn * p.x + cs * p.y) * placement.xy + placement.zw + 0.5;
}

float4 nodeRidged(GraphContext c, float4 power, float4 offset, float4 lacunarity, float4 placement,
	float4 params, float4 projection, float4 origin)
{
	float3 p = float3(patternUV(c, placement, params.z, projection, origin), 0);
	float sum = 0, total = 0, weight = 1;
	for (int i = 0; i < clamp(int(params.x), 1, 16); ++i)
	{
		sum += weight * square(offset.x - abs(perlin(p)));
		total += weight;
		weight *= params.y;
		p *= 1.0 / max(lacunarity.x, 0.01);
	}
	return power * (sum / max(total, 1e-6));
}

float4 nodeWave(GraphContext c, float4 phase, float4 placement, float4 options, float4 projection, float4 origin)
{
	float2 uv = patternUV(c, placement, options.z, projection, origin);
	float u = (options.x > 0.5 ? length(uv - 0.5) : uv.x) + phase.x;
	return float4(options.y == 1.0 ? 1.0 - abs(2.0 * frac(u) - 1.0) : options.y == 2.0 ? frac(u) : 0.5 + 0.5 * sin(u * kTwoPi));
}

float4 nodeChecks(GraphContext c, float4 a, float4 b, float4 scale, float4 angle, float4 projection, float4 origin)
{
	int2 p = int2(floor(patternUV(c, float4(1, 1, scale.zw), angle.x, projection, origin) * scale.xy));
	return ((p.x ^ p.y) & 1) != 0 ? b : a;
}

float4 nodeStrand(GraphContext c, float4 translation, float4 scale, float4 border, bool invert)
{
	float w = c.strand * scale.x + translation.x;
	if (border.x == 1) w = frac(w);
	if (border.x == 2) w = 1.0 - abs(frac(w * 0.5) * 2.0 - 1.0);
	if (border.x == 3) w = saturate(w);
	return float4(invert ? 1.0 - w : w);
}

float4 nodeSide(GraphContext c, float4 front, float4 back) { return c.front != 0u ? front : back; }
float4 nodeInstanceRange(GraphContext c, float4 maximum) { return float4(float(c.instanceIndex) / max(maximum.x, 1.0)); }

// Tangent space normal from three height samples in world units.
float3 bumpNormal(float h, float hT, float hB, float step)
{
	return normalize(float3((h - hT) / step, (h - hB) / step, 1.0));
}

// A bump map and a normal map on the same surface: the slopes add up.
float3 joinNormals(float3 a, float3 b)
{
	return a.x == 0.0 && a.y == 0.0 ? b : normalize(float3(a.xy * b.z + b.xy * a.z, a.z * b.z));
}

float bumpStep(GraphContext c)
{
	float extent = max(max(abs(c.position.x), abs(c.position.y)), abs(c.position.z));
	return max(0.5 * c.coneWidth, 1e-5 * extent + 1e-6);
}
