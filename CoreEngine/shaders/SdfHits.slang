#pragma once
#include "Material.slang"
#include "Sdf.slang"

// Hit programs of distance fields; the engine compiles them again when shapes have code of their own.

void storeObjectTangents(inout SurfacePayload payload)
{
	float3 t, b;
	surfaceTangents(payload.geometricNormal, payload.gradientU, payload.gradientV, t, b);
	float3x3 toObject = float3x3(WorldToObject3x4());
	payload.objectTangent = mul(toObject, t);
	payload.objectBitangent = mul(toObject, b);
}

// ---- Distance fields -------------------------------------------------------------------

struct SdfAttributes { float unused; };

[shader("intersection")]
void sdfIntersection()
{
	InstanceRecord instance = gDispatch.frame.instances[InstanceID()];
	GeometryRecord g = gDispatch.frame.geometries[instance.geometry];
	SdfBounds bounds = loadSdfBounds(g);
	float3 origin = ObjectRayOrigin(), direction = ObjectRayDirection();
	float size = length(direction);
	direction /= size;
	float3 inverse = inverseDirection(direction);
	float3 a = (bounds.lo - origin) * inverse, b = (bounds.hi - origin) * inverse;
	float3 lo = min(a, b), hi = max(a, b);
	float t = max(max(lo.x, lo.y), max(lo.z, RayTMin() * size));
	float end = min(min(hi.x, hi.y), min(hi.z, RayTCurrent() * size));
	if (t >= end)
		return;
	// Rays that leave a surface start on it. They have to get away before they can hit again.
	float d = evaluateSdf(g, origin + t * direction).distance;
	float side = d >= 0.0 ? 1.0 : -1.0;
	bool away = abs(d) > bounds.tolerance;
	float previous = t;
	for (uint i = 0u; i < 512u && t < end; ++i)
	{
		if (away && d * side < 0.5 * bounds.tolerance)
		{
			// Crossed or close enough: a few halvings settle the exact spot.
			float near = d * side < 0.0 ? previous : t, far = t;
			for (uint k = 0u; k < 12u && d * side < 0.0; ++k)
			{
				float middle = 0.5 * (near + far);
				if (evaluateSdf(g, origin + middle * direction).distance * side < 0.0)
					far = middle;
				else
					near = middle;
			}
			SdfAttributes attribute;
			attribute.unused = 0.0;
			ReportHit(near / size, 0u, attribute);
			return;
		}
		if (!away && abs(d) > bounds.tolerance)
		{
			away = true;
			side = d >= 0.0 ? 1.0 : -1.0;
		}
		previous = t;
		t += max(abs(d), bounds.tolerance);
		d = evaluateSdf(g, origin + t * direction).distance;
	}
}

[shader("closesthit")]
void sdfClosestHit(inout SurfacePayload payload, in SdfAttributes a)
{
	InstanceRecord instance = gDispatch.frame.instances[InstanceID()];
	GeometryRecord g = gDispatch.frame.geometries[instance.geometry];
	SdfBounds bounds = loadSdfBounds(g);
	float3 p = ObjectRayOrigin() + RayTCurrent() * ObjectRayDirection();
	float e = 2.0 * bounds.tolerance;
	// Gradient over the corners of a tetrahedron.
	const float2 k = float2(1.0, -1.0);
	float3 normal = k.xyy * evaluateSdf(g, p + k.xyy * e).distance + k.yyx * evaluateSdf(g, p + k.yyx * e).distance
		+ k.yxy * evaluateSdf(g, p + k.yxy * e).distance + k.xxx * evaluateSdf(g, p + k.xxx * e).distance;
	normal = dot(normal, normal) > 0.0 ? normalize(normal) : -normalize(ObjectRayDirection());

	float3x4 toWorld = ObjectToWorld3x4();
	payload.objectPosition = p;
	payload.position = mul(toWorld, float4(p, 1.0));
	payload.distance = RayTCurrent();
	payload.geometricNormal = normalize(mul(normal, float3x3(WorldToObject3x4())));
	payload.shadingNormal = payload.geometricNormal;
	// Texture coordinates from the side that faces the surface, once across the bounds.
	float3 extent = max(bounds.hi - bounds.lo, 1e-20), q = (p - bounds.lo) / extent, n = abs(normal);
	float3 u, v;
	if (n.x >= n.y && n.x >= n.z)
	{
		payload.uv = float2(q.z, 1.0 - q.y);
		u = float3(0.0, 0.0, 1.0 / extent.z);
		v = float3(0.0, -1.0 / extent.y, 0.0);
	}
	else if (n.y >= n.z)
	{
		payload.uv = float2(q.x, q.z);
		u = float3(1.0 / extent.x, 0.0, 0.0);
		v = float3(0.0, 0.0, 1.0 / extent.z);
	}
	else
	{
		payload.uv = float2(q.x, 1.0 - q.y);
		u = float3(1.0 / extent.x, 0.0, 0.0);
		v = float3(0.0, -1.0 / extent.y, 0.0);
	}
	payload.gradientU = mul(u, float3x3(WorldToObject3x4()));
	payload.gradientV = mul(v, float3x3(WorldToObject3x4()));
	payload.gradientU -= payload.geometricNormal * dot(payload.geometricNormal, payload.gradientU);
	payload.gradientV -= payload.geometricNormal * dot(payload.geometricNormal, payload.gradientV);
	storeObjectTangents(payload);
	payload.material = gDispatch.frame.materialTable[instance.materialOffset + evaluateSdf(g, p).slot];
	payload.instance = InstanceID();
	payload.primitive = 0u;
	payload.strand = 0.0;
	payload.curveOffset = 0.25 * bounds.tolerance * length(mul(toWorld, float4(normal, 0.0)));
}
