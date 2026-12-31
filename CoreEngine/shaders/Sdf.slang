#pragma once
#include "Scene.slang"

// Solids described by distances (Vectron). A geometry holds a small program for a stack machine:
// primitives push a distance, operators combine the top of the stack, domains bend the space of what
// follows until they end.

struct SdfNode
{
	uint op;
	uint slot;              // material of a primitive
	uint mode;
	float scale;            // of the matrix, for distances
	float4 a;
	float4 row0, row1, row2;    // from the space of the parent to that of the node
};

struct SdfValue
{
	float distance;
	uint slot;
};

SdfNode loadSdfNode(GeometryRecord g, uint i)
{
	SdfNode* nodes = (SdfNode*)g.positions;
	return nodes[i + 1u];
}

float smoothMin(float a, float b, float k, out float blend)
{
	if (k <= 0.0)
	{
		blend = a < b ? 1.0 : 0.0;
		return min(a, b);
	}
	blend = saturate(0.5 + 0.5 * (b - a) / k);
	return lerp(b, a, blend) - k * blend * (1.0 - blend);
}

float sdfNoise(float3 p)
{
	float3 c = floor(p), f = p - c;
	f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
	float sum = 0.0;
	for (uint i = 0u; i < 8u; ++i)
	{
		uint3 o = uint3(i & 1u, (i >> 1u) & 1u, i >> 2u);
		int3 q = int3(c) + int3(o);
		uint h = Rng::hash(uint(q.x) ^ Rng::hash(uint(q.y) ^ Rng::hash(uint(q.z))));
		float3 w = select(o == 1u, f, 1.0 - f);
		sum += w.x * w.y * w.z * float(h >> 8u) * (1.0 / 16777216.0);
	}
	return sum;
}

// Height of a picture on a solid, 0..1.
float sdfPicture(SdfNode n, float3 p)
{
	uint texture = asuint(n.a.z);
	float2 size = float2(n.a.w);
	switch (n.mode)
	{
		case 1u:
		{
			float3 d = normalize(p + float3(0.0, 1e-20, 0.0));
			return luminance(sampleTextureTop(texture, float2(atan2(d.z, d.x) / kTwoPi + 0.5, acos(clamp(d.y, -1.0, 1.0)) / kPi) * size).xyz);
		}
		case 2u: return luminance(sampleTextureTop(texture, float2((atan2(p.z, p.x) / kTwoPi + 0.5) * size.x, -p.y)).xyz);
		case 3u: return luminance(sampleTextureTop(texture, float2(p.x, p.z) + 0.5).xyz);
	}
	// Three projections, weighted by the place on a sphere: there is no normal yet.
	float3 w = pow(abs(normalize(p + 1e-20)), float3(4.0));
	w /= w.x + w.y + w.z;
	return w.x * luminance(sampleTextureTop(texture, float2(p.z, -p.y) + 0.5).xyz) + w.y * luminance(sampleTextureTop(texture, float2(p.x, p.z) + 0.5).xyz)
		+ w.z * luminance(sampleTextureTop(texture, float2(p.x, -p.y) + 0.5).xyz);
}

float sdfPrimitive(SdfNode n, float3 p)
{
	switch (n.op)
	{
		case kSdfBox:
		{
			// Half extents and the radius of the edges.
			float3 q = abs(p) - n.a.xyz + n.a.w;
			return length(max(q, 0.0)) + min(max(q.x, max(q.y, q.z)), 0.0) - n.a.w;
		}
		case kSdfSphere: return length(p) - n.a.x;
		case kSdfCapsule: return length(float3(p.x, p.y - clamp(p.y, -n.a.y, n.a.y), p.z)) - n.a.x;
		case kSdfCylinder:
		{
			float2 q = float2(length(p.xz) - n.a.x, abs(p.y) - n.a.y) + n.a.w;
			return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - n.a.w;
		}
		case kSdfTube:
		{
			float middle = 0.5 * (n.a.x + n.a.z);
			float2 q = float2(abs(length(p.xz) - middle) - 0.5 * (n.a.x - n.a.z), abs(p.y) - n.a.y) + n.a.w;
			return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - n.a.w;
		}
		case kSdfPrism:
		{
			// Regular polygon with n.a.z sides around y.
			float sector = kTwoPi / max(n.a.z, 3.0);
			float angle = atan2(p.z, p.x);
			angle = angle - sector * round(angle / sector);
			float r = length(p.xz), inner = n.a.x * cos(0.5 * sector) - n.a.w, half = inner * tan(0.5 * sector);
			float2 e = r * float2(cos(angle), abs(sin(angle)));
			float2 d = float2(e.x - inner, e.y - half);
			float flat = d.x <= 0.0 ? d.x : d.y > 0.0 ? length(d) : d.x;
			float2 q = float2(flat, abs(p.y) - n.a.y + n.a.w);
			return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - n.a.w;
		}
		case kSdfTorus: return length(float2(length(p.xz) - n.a.x, p.y)) - n.a.y;
	}
	return kInfinity;
}

float3 sdfTransform(SdfNode n, float3 p)
{
	float4 h = float4(p, 1.0);
	return float3(dot(n.row0, h), dot(n.row1, h), dot(n.row2, h));
}

SdfValue evaluateSdf(GeometryRecord g, float3 p)
{
	SdfValue stack[kSdfStack];
	float3 points[kSdfDomains];
	float scales[kSdfDomains];
	uint top = 0u, domain = 0u;
	float scale = 1.0;
	for (uint i = 0u; i < g.gridX; ++i)
	{
		SdfNode n = loadSdfNode(g, i);
		if (n.op < kSdfUnion || n.op == kSdfScript)
		{
			SdfValue v;
			float3 q = sdfTransform(n, p);
			// a: number of the script, first row of its inputs, share of the distance that is safe to step.
			v.distance = (n.op == kSdfScript ? sdfScript(asuint(n.a.x), q, (float4*)g.positions + asuint(n.a.y)) * n.a.z : sdfPrimitive(n, q)) * n.scale * scale;
			v.slot = n.slot;
			stack[top++] = v;
			continue;
		}
		if (n.op == kSdfDomain)
		{
			points[domain] = p;
			scales[domain++] = scale;
			p = sdfTransform(n, p);
			scale *= n.scale;
			if ((n.mode & 1u) != 0u) p.x = abs(p.x);
			if ((n.mode & 2u) != 0u) p.y = abs(p.y);
			if ((n.mode & 4u) != 0u) p.z = abs(p.z);
			// Copies side by side: a holds the distances, its last value how many to each side.
			for (uint k = 0u; k < 3u; ++k)
				if (n.a[k] > 0.0)
					p[k] -= n.a[k] * clamp(round(p[k] / n.a[k]), -n.a.w, n.a.w);
			continue;
		}
		if (n.op == kSdfDomainEnd)
		{
			p = points[--domain];
			scale = scales[domain];
			continue;
		}
		SdfValue b = stack[top - 1u];
		float radius = n.a.x * scale;
		if (n.op <= kSdfInk)
		{
			SdfValue a = stack[top - 2u];
			--top;
			float blend;
			if (n.op == kSdfUnion)
			{
				a.distance = smoothMin(a.distance, b.distance, radius, blend);
				a.slot = blend >= 0.5 ? a.slot : b.slot;
			}
			else if (n.op == kSdfIntersect)
			{
				a.distance = -smoothMin(-a.distance, -b.distance, radius, blend);
				a.slot = blend >= 0.5 ? a.slot : b.slot;
			}
			else if (n.op == kSdfSubtract)
			{
				a.distance = -smoothMin(-a.distance, b.distance, radius, blend);
				a.slot = blend >= 0.5 ? a.slot : b.slot;
			}
			else if (b.distance < radius)
				a.slot = b.slot;        // ink: the second solid colours the first one
			stack[top - 1u] = a;
			continue;
		}
		switch (n.op)
		{
			case kSdfOffset: b.distance -= radius; break;
			case kSdfShell: b.distance = abs(b.distance + 0.5 * radius) - 0.5 * radius; break;
			case kSdfClip: b.distance = max(b.distance, sdfTransform(n, p).y * n.scale * scale); break;
			case kSdfRelief:
			{
				// a: height, height of black, picture, repetitions
				float reach = scale * (abs(n.a.x) + abs(n.a.y));
				if (abs(b.distance) < 2.0 * reach)
					b.distance -= scale * (n.a.x * sdfPicture(n, sdfTransform(n, p)) + n.a.y);
				else
					b.distance -= sign(b.distance) * reach;
				b.distance *= 0.5;
				break;
			}
			case kSdfDisplace:
			{
				// a: height, offset, frequency, octaves. Slopes stretch distances, so steps get shorter.
				float sum = 0.0, weight = 1.0, total = 0.0;
				float3 q = p * n.a.z;
				if (abs(b.distance) < 2.0 * scale * (abs(n.a.x) + abs(n.a.y)))
				{
					for (float o = 0.0; o < n.a.w; o += 1.0)
					{
						sum += weight * sdfNoise(q);
						total += weight;
						weight *= 0.5;
						q *= 2.0;
					}
					b.distance -= scale * (n.a.x * sum / max(total, 1e-6) + n.a.y);
				}
				else
					b.distance -= sign(b.distance) * scale * (abs(n.a.x) + abs(n.a.y));
				b.distance /= 1.0 + 2.0 * abs(n.a.x) * n.a.z;
				break;
			}
		}
		stack[top - 1u] = b;
	}
	return stack[0];
}

struct SdfBounds
{
	float3 lo, hi;
	float tolerance;        // a distance this small is the surface
};

SdfBounds loadSdfBounds(GeometryRecord g)
{
	SdfBounds b;
	b.lo = float3(g.positions[0], g.positions[1], g.positions[2]);
	b.hi = float3(g.positions[4], g.positions[5], g.positions[6]);
	b.tolerance = g.positions[3];
	return b;
}
