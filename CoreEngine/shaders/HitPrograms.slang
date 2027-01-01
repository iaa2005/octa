#include "Material.slang"
#include "SdfHits.slang"

// Shapes with code of their own exist in generated versions only.
float sdfScript(uint script, float3 p, float4* inputs) { return kInfinity; }

// ---- Triangles -------------------------------------------------------------------------

// Replaced by a generated version when a node graph drives the opacity of some material.
// through: the colour of direct light behind a surface that lets it pass, or 0.
bool isCutOut(float2 attribute, uint seed, out float3 through)
{
	InstanceRecord instance = gDispatch.frame.instances[InstanceID()];
	GeometryRecord g = gDispatch.frame.geometries[instance.geometry];
	MaterialRecord m = gDispatch.frame.materials[resolveMaterial(instance, g, PrimitiveIndex())];
	for (uint level = 0u; (m.flags & kMaterialMix) != 0u && level < kMaxMixDepth; ++level)
		m = gDispatch.frame.materials[m.mixLayer != kLayerNone ? m.mixSecond : chooseMix(m, m.mixAmount, PrimitiveIndex(), InstanceID(), seed, level)];
	float3 bary = float3(1.0 - attribute.x - attribute.y, attribute.x, attribute.y);
	through = (m.flags & kMaterialFakeShadow) != 0u ? m.baseColor : float3(0.0);
	return rejectsHit(materialOpacity(m, triangleUv(g, PrimitiveIndex(), bary)), seed);
}

[shader("anyhit")]
void triangleAnyHit(inout SurfacePayload payload, in BuiltInTriangleIntersectionAttributes a)
{
	float3 through;
	if (isCutOut(a.barycentrics, payload.seed, through))
		IgnoreHit();
}

[shader("anyhit")]
void triangleShadowAnyHit(inout ShadowPayload payload, in BuiltInTriangleIntersectionAttributes a)
{
	float3 through;
	if (isCutOut(a.barycentrics, payload.seed, through))
		IgnoreHit();
	if (any(through > 0.0))
	{
		payload.tint *= through;
		IgnoreHit();
	}
}

[shader("closesthit")]
void triangleClosestHit(inout SurfacePayload payload, in BuiltInTriangleIntersectionAttributes a)
{
	InstanceRecord instance = gDispatch.frame.instances[InstanceID()];
	GeometryRecord g = gDispatch.frame.geometries[instance.geometry];
	uint primitive = PrimitiveIndex();
	float3 bary = float3(1.0 - a.barycentrics.x - a.barycentrics.y, a.barycentrics);

	float3 v0 = loadFloat3(g.positions, g.indices[3u * primitive]);
	float3 e1 = loadFloat3(g.positions, g.indices[3u * primitive + 1u]) - v0;
	float3 e2 = loadFloat3(g.positions, g.indices[3u * primitive + 2u]) - v0;
	float3x4 toWorld = ObjectToWorld3x4();
	float3x3 toObject = float3x3(WorldToObject3x4());

	float3 local = v0 + bary.y * e1 + bary.z * e2;
	payload.position = mul(toWorld, float4(local, 1.0));
	payload.objectPosition = local;
	payload.distance = RayTCurrent();
	// Row vector times the inverse is the inverse transpose, which also handles mirroring.
	payload.geometricNormal = normalize(mul(cross(e1, e2), toObject));
	payload.shadingNormal = payload.geometricNormal;
	if (g.hasNormals != 0u)
	{
		float3 n = bary.x * loadFloat3(g.normals, 3u * primitive)
			+ bary.y * loadFloat3(g.normals, 3u * primitive + 1u)
			+ bary.z * loadFloat3(g.normals, 3u * primitive + 2u);
		if (dot(n, n) > 1e-12)
			payload.shadingNormal = normalize(mul(n, toObject));
	}

	// Gradients of the linear functions u and v over the world space triangle.
	float3 w1 = mul(toWorld, float4(e1, 0.0));
	float3 w2 = mul(toWorld, float4(e2, 0.0));
	float3 normal = cross(w1, w2);
	float inverse = 1.0 / max(dot(normal, normal), 1e-30);
	float2 d1 = float2(1.0, 0.0), d2 = float2(0.0, 1.0);
	if (g.hasUvs != 0u)
	{
		uint b = primitive * 6u;
		d1 = float2(g.uvs[b + 2u] - g.uvs[b], g.uvs[b + 3u] - g.uvs[b + 1u]);
		d2 = float2(g.uvs[b + 4u] - g.uvs[b], g.uvs[b + 5u] - g.uvs[b + 1u]);
	}
	float3 a1 = cross(w2, normal) * inverse;
	float3 a2 = cross(normal, w1) * inverse;
	payload.gradientU = d1.x * a1 + d2.x * a2;
	payload.gradientV = d1.y * a1 + d2.y * a2;
	storeObjectTangents(payload);

	payload.uv = triangleUv(g, primitive, bary);
	payload.material = resolveMaterial(instance, g, primitive);
	payload.instance = InstanceID();
	payload.primitive = primitive;
	payload.curveOffset = 0.0;
	payload.strand = 0.0;
}

// ---- Curves ----------------------------------------------------------------------------

// Reshetov and Luebke 2018, "Phantom Ray-Hair Intersector": iterate the curve parameter by
// intersecting the ray with the cone tangent to the swept surface at that parameter.
struct RayCone
{
	float3 c0, cd;
	float s, dt;

	[mutating] bool intersect(float r, float dr)
	{
		float r2 = r * r;
		float drr = r * dr;
		float ddd = cd.x * cd.x + cd.y * cd.y;
		float dp = c0.x * c0.x + c0.y * c0.y;
		float cdd = c0.x * cd.x + c0.y * cd.y;
		float cxd = c0.x * cd.y - c0.y * cd.x;
		float c = ddd;
		float b = cd.z * (drr - cdd);
		float cdz2 = cd.z * cd.z;
		ddd += cdz2;
		float a = 2.0 * drr * cdd + cxd * cxd - ddd * r2 + dp * cdz2;
		float discriminant = b * b - a * c;
		s = (b - (discriminant > 0.0 ? sqrt(discriminant) : 0.0)) / max(c, 1e-20);
		dt = (s * cd.z - cdd) / max(ddd, 1e-20);
		return discriminant > 0.0;
	}
};

[shader("intersection")]
void curveIntersection()
{
	InstanceRecord instance = gDispatch.frame.instances[InstanceID()];
	GeometryRecord g = gDispatch.frame.geometries[instance.geometry];
	CurveSegment curve = CurveSegment::load(g, PrimitiveIndex());

	float3 origin = ObjectRayOrigin();
	float3 direction = ObjectRayDirection();
	float lengthScale = length(direction);
	direction /= lengthScale;
	// Move the origin next to the segment so that the solve keeps full float precision.
	float shift = dot(curve.at(0.5).xyz - origin, direction);
	origin += shift * direction;
	Frame frame = Frame::fromNormal(direction);

	bool reversed = dot(curve.at(1.0).xyz - curve.at(0.0).xyz, direction) < 0.0;
	float best = kInfinity;
	float bestParameter = 0.0;
	for (int side = 0; side < 2; ++side)
	{
		float t = (side == 0) != reversed ? 0.0 : 1.0;
		float previous = 0.0;
		float dt1 = 0.0, dt2 = 0.0;
		for (int i = 0; i < 40; ++i)
		{
			float4 p = curve.at(t);
			float4 d = curve.derivative(t);
			RayCone cone;
			cone.c0 = frame.toLocal(p.xyz - origin);
			cone.cd = frame.toLocal(d.xyz);
			bool real = cone.intersect(p.w, d.w);
			if (real && abs(cone.dt) < 5e-5)
			{
				float hit = cone.s + cone.c0.z + shift;
				if (hit / lengthScale > RayTMin() && hit < best)
				{
					best = hit;
					bestParameter = t;
				}
				break;
			}
			float dt = clamp(cone.dt, -0.5, 0.5);
			dt1 = dt2;
			dt2 = dt;
			if (dt1 * dt2 < 0.0)
			{
				float next = (i & 3) == 0 ? 0.5 * (previous + t)
					: (dt2 * previous - dt1 * t) / (dt2 - dt1);
				previous = t;
				t = next;
			}
			else
			{
				previous = t;
				t += dt;
			}
			if (t < 0.0 || t > 1.0)
				break;
		}
	}
	if (best < kInfinity)
	{
		CurveAttributes attribute;
		attribute.parameter = bestParameter;
		ReportHit(best / lengthScale, 0u, attribute);
	}
}

[shader("closesthit")]
void curveClosestHit(inout SurfacePayload payload, in CurveAttributes a)
{
	InstanceRecord instance = gDispatch.frame.instances[InstanceID()];
	GeometryRecord g = gDispatch.frame.geometries[instance.geometry];
	CurveSegment curve = CurveSegment::load(g, PrimitiveIndex());
	float4 center = curve.at(a.parameter);
	float4 derivative = curve.derivative(a.parameter);

	float3 p = ObjectRayOrigin() + RayTCurrent() * ObjectRayDirection();
	float dd = max(dot(derivative.xyz, derivative.xyz), 1e-20);
	float3 radial = p - center.xyz;
	radial -= dot(radial, derivative.xyz) / dd * derivative.xyz;
	radial *= center.w / max(length(radial), 1e-20);
	float3 normal = dd * radial - derivative.w * center.w * derivative.xyz;

	float3x4 toWorld = ObjectToWorld3x4();
	payload.objectPosition = center.xyz + radial;
	payload.position = mul(toWorld, float4(payload.objectPosition, 1.0));
	payload.distance = RayTCurrent();
	payload.geometricNormal = normalize(mul(normal, float3x3(WorldToObject3x4())));
	payload.shadingNormal = payload.geometricNormal;
	// u runs along the strand and v around it.
	float segments = float(max(g.segmentsPerStrand, 1u));
	payload.strand = (float(PrimitiveIndex() % max(g.segmentsPerStrand, 1u)) + a.parameter) / segments;
	float3 along = mul(toWorld, float4(derivative.xyz, 0.0));
	payload.gradientU = along / max(dot(along, along), 1e-20) / segments;
	float radius = length(mul(toWorld, float4(radial, 0.0)));
	payload.gradientV = normalize(cross(payload.geometricNormal, along)) / max(kTwoPi * radius, 1e-20);
	storeObjectTangents(payload);
	payload.uv = float2(payload.strand, 0.0);
	payload.material = resolveMaterial(instance, g, PrimitiveIndex());
	payload.instance = InstanceID();
	payload.primitive = PrimitiveIndex();
	payload.curveOffset = 2e-3 * radius;
}

// ---- Volumes ---------------------------------------------------------------------------

// Volume bounds are never "hit": the any-hit program records every overlapped interval and
// rejects the intersection, so one trace returns all media crossed by the segment.
[shader("intersection")]
void volumeIntersection()
{
	float3 o = ObjectRayOrigin();
	float3 inverse = 1.0 / ObjectRayDirection();
	float3 a = -o * inverse;
	float3 b = (1.0 - o) * inverse;
	float3 lo = min(a, b);
	float3 hi = max(a, b);
	VolumeAttributes attribute;
	attribute.range.x = max(max(lo.x, lo.y), max(lo.z, RayTMin()));
	attribute.range.y = min(min(hi.x, hi.y), min(hi.z, RayTCurrent()));
	if (attribute.range.x < attribute.range.y)
		ReportHit(attribute.range.x, 0u, attribute);
}

[shader("anyhit")]
void volumeAnyHit(inout VolumePayload payload, in VolumeAttributes a)
{
	if (payload.count < kMaxVolumeOverlap)
	{
		uint i = payload.count++;
		payload.entry[i] = a.range.x;
		payload.exit[i] = a.range.y;
		payload.volume[i] = gDispatch.frame.instances[InstanceID()].volume;
	}
	IgnoreHit();
}

// ---- Miss ------------------------------------------------------------------------------

[shader("miss")]
void surfaceMiss(inout SurfacePayload payload) { payload.distance = -1.0; }

[shader("miss")]
void shadowMiss(inout ShadowPayload payload) { payload.visible = 1u; }

[shader("miss")]
void volumeMiss(inout VolumePayload payload) {}
