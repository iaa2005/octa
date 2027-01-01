#pragma once
#include "Common.slang"
#include "Spectrum.slang"

[[vk::binding(0, 0)]] RaytracingAccelerationStructure gScene;
[[vk::binding(1, 0)]] Sampler2D gTextures[];
[[vk::push_constant]] ConstantBuffer<DispatchConstants> gDispatch;

struct SurfacePayload
{
	float3 position;
	float distance;         // negative on miss
	float3 geometricNormal;
	uint material;
	float3 shadingNormal;
	uint instance;
	float3 gradientU;       // world space gradient of u and v across the surface
	float curveOffset;      // additional ray offset for numerically solved curves
	float3 gradientV;
	uint seed;
	float3 objectPosition;
	float strand;           // 0..1 along a curve, otherwise 0
	float3 objectTangent;   // object space images of surfaceTangents(geometricNormal, ...)
	float3 objectBitangent;
	float2 uv;
	uint primitive;
};

struct ShadowPayload
{
	uint visible;
	uint seed;
	float3 tint;            // of the surfaces that let direct light through
};

struct VolumePayload
{
	float4 entry;
	float4 exit;
	uint4 volume;
	uint count;
};

struct CurveAttributes { float parameter; };
struct VolumeAttributes { float2 range; };

float3 loadFloat3(float* p, uint i) { return float3(p[3u * i], p[3u * i + 1u], p[3u * i + 2u]); }

uint resolveMaterial(InstanceRecord instance, GeometryRecord g, uint primitive)
{
	uint slot = g.hasMaterialSlots != 0u ? g.materialSlots[primitive] : 0u;
	return gDispatch.frame.materialTable[instance.materialOffset + slot];
}

float2 triangleUv(GeometryRecord g, uint primitive, float3 bary)
{
	if (g.hasUvs == 0u)
		return bary.yz;
	uint b = primitive * 6u;
	return bary.x * float2(g.uvs[b], g.uvs[b + 1u]) + bary.y * float2(g.uvs[b + 2u], g.uvs[b + 3u])
		+ bary.z * float2(g.uvs[b + 4u], g.uvs[b + 5u]);
}

float4 sampleTexture(uint index, float2 uv, float2 dx, float2 dy)
{
	return gTextures[NonUniformResourceIndex(index)].SampleGrad(uv, dx, dy);
}

float4 sampleTextureTop(uint index, float2 uv)
{
	return gTextures[NonUniformResourceIndex(index)].SampleLevel(uv, 0.0);
}

// Uniform-knot B-spline segment expressed through its control points (xyz + radius).
struct CurveSegment
{
	float4 c0, c1, c2, c3;  // power basis: c0 + t (c1 + t (c2 + t c3))

	static CurveSegment load(GeometryRecord g, uint primitive)
	{
		uint first = g.indices[primitive];
		float4 p[4];
		for (uint i = 0u; i < 4u; ++i)
		{
			uint k = 4u * (first + min(i, g.curveDegree));
			p[i] = float4(g.positions[k], g.positions[k + 1u], g.positions[k + 2u],
				g.positions[k + 3u]);
		}
		CurveSegment s;
		s.c2 = float4(0.0);
		s.c3 = float4(0.0);
		if (g.curveDegree == 1u)
		{
			s.c0 = p[0];
			s.c1 = p[1] - p[0];
		}
		else if (g.curveDegree == 2u)
		{
			s.c0 = 0.5 * (p[0] + p[1]);
			s.c1 = p[1] - p[0];
			s.c2 = 0.5 * (p[0] - 2.0 * p[1] + p[2]);
		}
		else
		{
			s.c0 = (p[0] + 4.0 * p[1] + p[2]) / 6.0;
			s.c1 = 0.5 * (p[2] - p[0]);
			s.c2 = 0.5 * (p[0] - 2.0 * p[1] + p[2]);
			s.c3 = (p[3] - p[0] + 3.0 * (p[1] - p[2])) / 6.0;
		}
		return s;
	}

	float4 at(float t) { return c0 + t * (c1 + t * (c2 + t * c3)); }
	float4 derivative(float t) { return c1 + t * (2.0 * c2 + 3.0 * t * c3); }
};

// Trilinear lookup of (density, temperature); zero outside the grid.
float2 sampleGrid(GeometryRecord g, float3 q)
{
	if (any(q < 0.0) || any(q > 1.0))
		return float2(0.0);
	int3 size = int3(int(g.gridX), int(g.gridY), int(g.gridZ));
	float3 x = q * float3(size) - 0.5;
	int3 base = int3(floor(x));
	float3 f = x - float3(base);
	float2 sum = float2(0.0);
	for (int i = 0; i < 8; ++i)
	{
		int3 o = int3(i & 1, (i >> 1) & 1, i >> 2);
		int3 c = clamp(base + o, int3(0), size - 1);
		float3 w = select(o == 1, f, 1.0 - f);
		int index = (c.z * size.y + c.y) * size.x + c.x;
		float weight = w.x * w.y * w.z;
		sum.x += weight * g.density[index];
		if (g.hasTemperature != 0u)
			sum.y += weight * g.temperature[index];
	}
	return sum;
}

float3 worldToGrid(VolumeRecord v, float3 world)
{
	float4 p = float4(world, 1.0);
	return float3(dot(v.worldToGrid0, p), dot(v.worldToGrid1, p), dot(v.worldToGrid2, p));
}

float volumeDensity(VolumeRecord v, float3 world)
{
	return sampleGrid(gDispatch.frame.geometries[v.geometry], worldToGrid(v, world)).x * v.densityScale;
}

// Planck radiance relative to 6500 K at 560 nm.
float4 blackBody(float4 lambdaNm, float kelvin)
{
	if (kelvin < 300.0)
		return float4(0.0);
	const float c2 = 1.438776877e7;     // hc/k in nm K
	float reference = exp(c2 / (560.0 * 6500.0)) - 1.0;
	float4 r = 560.0 / lambdaNm;
	return r * r * r * r * r * reference / (exp(min(c2 / (lambdaNm * kelvin), 80.0)) - 1.0);
}
