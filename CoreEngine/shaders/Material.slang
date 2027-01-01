#pragma once
#include "Scene.slang"

uint kindOf(MaterialRecord m) { return m.kindAndPriority & 255u; }
int priorityOf(MaterialRecord m) { return int(m.kindAndPriority) >> 8; }

// Everything a node graph may read about the shaded point.
struct GraphContext
{
	float3 position;
	float coneWidth;        // footprint of the ray at the surface, world units
	float3 normal;          // shading normal on the viewer's side
	uint objectId;
	float3 geometricNormal;
	uint instanceIndex;
	float3 tangent;
	uint seed;
	float3 bitangent;
	float strand;
	float3 objectPosition;
	float weight;
	float3 objectTangent;   // object space images of the world tangents, for bump offsets
	uint front;
	float3 objectBitangent;
	uint primitive;
	float3 view;
	uint rayKind;           // camera, shadow, diffuse, reflection, refraction, AO, photon
	float3 instanceColor;
	float pad1;
	float3 gradientU;
	float pad2;
	float3 gradientV;
	float pad3;
	float2 uv;
	float2 dx, dy;          // uv derivatives along the footprint axes

	// The same point moved along the surface.
	GraphContext shifted(float alongTangent, float alongBitangent)
	{
		GraphContext c = this;
		float3 d = tangent * alongTangent + bitangent * alongBitangent;
		c.position += d;
		c.objectPosition += objectTangent * alongTangent + objectBitangent * alongBitangent;
		c.uv += float2(dot(gradientU, d), dot(gradientV, d));
		return c;
	}
};

// Callable payload: the graph overwrites the linked parameters of the material.
struct MaterialCall
{
	MaterialRecord material;
	GraphContext context;
	float3 tangentNormal;   // (0, 0, 1) leaves the shading normal unchanged
	float pad0;
	float3 coatNormal;
	float pad1;
};

// Orthonormal tangents that follow the uv chart, or any tangents without one.
void surfaceTangents(float3 n, float3 gradientU, float3 gradientV, out float3 t, out float3 b)
{
	float3 along = cross(gradientV, n);
	along *= dot(along, gradientU) < 0.0 ? -1.0 : 1.0;
	along -= n * dot(n, along);
	float size = dot(along, along);
	if (size < 1e-24)
	{
		Frame f = Frame::fromNormal(n);
		t = f.t;
		b = f.b;
		return;
	}
	t = along / sqrt(size);
	b = cross(n, t);
	if (dot(b, gradientV) < 0.0)
		b = -b;
}

// Texture footprint of a ray cone on the surface (Akenine-Moeller et al. 2021).
void coneFootprint(float3 direction, float3 n, float width, float3 gradientU, float3 gradientV,
	out float2 dx, out float2 dy)
{
	float cosine = max(abs(dot(direction, n)), 0.05);
	float3 major = direction - n * dot(direction, n);
	float size = dot(major, major);
	major = size > 1e-8 ? major / sqrt(size) : Frame::fromNormal(n).t;
	float3 minor = cross(n, major);
	major *= width / cosine;
	minor *= width;
	dx = float2(dot(gradientU, major), dot(gradientV, major));
	dy = float2(dot(gradientU, minor), dot(gradientV, minor));
}

// Mix materials pick one of their inputs at every hit, which blends the reflected light without
// any approximation. The choice depends on the hit and the seed of the ray only: any-hit and
// shading have to agree, or a cut-out input would let the other one shine through.
uint chooseMix(MaterialRecord m, float amount, uint primitive, uint instance, uint seed, uint level)
{
	Rng rng = Rng::create(primitive ^ Rng::hash(instance), seed, 0x6d2b79f5u + level);
	return rng.next() < amount ? m.mixFirst : m.mixSecond;
}

float materialOpacity(MaterialRecord m, float2 uv)
{
	float opacity = m.opacity;
	if (m.opacityTexture != kInvalidIndex)
		opacity *= sampleTextureTop(m.opacityTexture, uv).x;
	return opacity;
}

// Context for the any-hit programs, where only the hit itself is known.
GraphContext anyHitContext(InstanceRecord instance, GeometryRecord g, uint primitive, float3 bary, uint seed)
{
	GraphContext c = {};
	float3 v0 = loadFloat3(g.positions, g.indices[3u * primitive]);
	float3 e1 = loadFloat3(g.positions, g.indices[3u * primitive + 1u]) - v0;
	float3 e2 = loadFloat3(g.positions, g.indices[3u * primitive + 2u]) - v0;
	c.objectPosition = v0 + bary.y * e1 + bary.z * e2;
	c.position = mul(ObjectToWorld3x4(), float4(c.objectPosition, 1.0));
	c.normal = normalize(mul(cross(e1, e2), float3x3(WorldToObject3x4())));
	c.view = -normalize(WorldRayDirection());
	c.front = dot(c.normal, c.view) > 0.0 ? 1u : 0u;
	if (c.front == 0u)
		c.normal = -c.normal;
	c.geometricNormal = c.normal;
	surfaceTangents(c.normal, float3(0.0), float3(0.0), c.tangent, c.bitangent);
	c.objectId = instance.objectId;
	c.instanceIndex = instance.index;
	c.instanceColor = instance.color;
	c.weight = instance.weight;
	c.primitive = primitive;
	c.seed = seed;
	c.uv = triangleUv(g, primitive, bary);
	return c;
}

// Any-hit order is unspecified, so the decision is keyed on the primitive, not on a stream.
bool rejectsHit(float opacity, uint seed)
{
	Rng rng = Rng::create(PrimitiveIndex() ^ Rng::hash(InstanceIndex()), seed, 0x9e3779b9u);
	return rng.next() >= opacity;
}
