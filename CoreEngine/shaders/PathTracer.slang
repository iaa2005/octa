// Set by the build, which compiles one program per combination. Specialisation constants are
// not enough: drivers fold them only after deciding what has to survive a trace call.
#ifndef SPK_FEATURES
#define SPK_FEATURES 31
#endif

// Kernels that need another path tracer: 1 photon tracing, 2 Metropolis sampling.
#ifndef SPK_KERNEL
#define SPK_KERNEL 0
#endif
#define SPK_PMC (SPK_KERNEL == 2)
static const bool kPhotons = SPK_KERNEL == 1;

#define SPK_COLOURED_COAT ((SPK_FEATURES & 16) != 0)
#include "Material.slang"
#include "Bsdf.slang"
#include "Hair.slang"

static const uint kFeatures = SPK_FEATURES | ((SPK_FEATURES & 16) != 0 ? kFeatureStage : 0u);

bool uses(uint feature) { return (kFeatures & feature) != 0u; }

struct Ray { float3 origin; float3 direction; };

// ---- Camera ----------------------------------------------------------------------------

float2 sampleAperture(CameraRecord c, inout Rng rng)
{
	float2 aspect = float2(c.apertureAspect, 1.0);
	if (c.apertureTexture != kInvalidIndex)
	{
		// Rejection sampling of the bokeh picture; a black one degenerates to its last try.
		float2 u = float2(0.5);
		for (int i = 0; i < 16; ++i)
		{
			u = rng.next2();
			if (rng.next() < luminance(sampleTextureTop(c.apertureTexture, u).xyz))
				break;
		}
		return (2.0 * u - 1.0) * float2(1.0, -1.0) * aspect;
	}
	float2 u = rng.next2();
	if (c.bladeCount < 3u)
	{
		float r = sqrt(u.x);
		return r * float2(cos(kTwoPi * u.y), sin(kTwoPi * u.y)) * aspect;
	}
	// Pick one triangle of the regular polygon, then a uniform point inside it.
	float n = float(c.bladeCount);
	float sector = min(floor(rng.next() * n), n - 1.0);
	float a0 = kTwoPi * sector / n + c.bladeRotation;
	float a1 = a0 + kTwoPi / n;
	float s = sqrt(u.x);
	return (s * (1.0 - u.y) * float2(cos(a0), sin(a0)) + s * u.y * float2(cos(a1), sin(a1))) * aspect;
}

float tentOffset(float u) { return u < 0.5 ? sqrt(2.0 * u) - 1.0 : 1.0 - sqrt(2.0 - 2.0 * u); }

Ray cameraRay(FrameRecord* frame, float2 filmPosition, float2 lens)
{
	CameraRecord c = frame.camera;
	float2 film = filmPosition / float2(float(frame.width), float(frame.height));
	float2 ndc = float2(2.0 * film.x - 1.0, 1.0 - 2.0 * film.y);
	Ray ray;

	if (c.projection == kCameraSpherical)
	{
		float phi = ndc.x * kPi;
		float theta = ndc.y * 0.5 * kPi;
		ray.origin = c.position;
		ray.direction = normalize(cos(theta) * (sin(phi) * c.right + cos(phi) * c.forward)
			+ sin(theta) * c.up);
		return ray;
	}

	if (c.distortion != 0.0)
	{
		float2 p = ndc * float2(1.0, c.tanHalfFovY / c.tanHalfFovX);
		ndc *= 1.0 + c.distortion * dot(p, p);
	}
	float2 plane = float2(ndc.x + c.shiftX, ndc.y + c.shiftY) * float2(c.tanHalfFovX, c.tanHalfFovY);
	float3 focus;
	if (c.projection == kCameraOrthographic)
	{
		ray.origin = c.position + plane.x * c.right + plane.y * c.up;
		focus = ray.origin + c.focusDistance * c.forward;
	}
	else
	{
		ray.origin = c.position;
		focus = c.position
			+ c.focusDistance * (c.forward + plane.x * c.right + plane.y * c.up);
	}
	ray.origin += c.lensRadius * (lens.x * c.right + lens.y * c.up);
	ray.direction = normalize(focus - ray.origin);
	return ray;
}

void addFloat(uint* target, float value)
{
	uint seen = *target;
	for (uint i = 0u; i < 256u; ++i)
	{
		uint before;
		InterlockedCompareExchange(*target, seen, asuint(asfloat(seen) + value), before);
		if (before == seen)
			return;
		seen = before;
	}
}

// ---- Learned choice of lights ---------------------------------------------------------------

// Lights fall into groups. The usual choice gives every group a fixed probability, its prior. AI light
// multiplies that by odds which depend on the place, so all densities only need the same factor.

static const uint kNoCell = 0xffffffffu;

uint lightCell(FrameRecord* frame, float3 position, float3 n)
{
	if (!uses(kFeatureSpecial) || frame.aiStrength <= 0.0)
		return kNoCell;
	int3 q = int3(floor(position / frame.lightCellSize));
	uint side = (n.x > 0.0 ? 1u : 0u) | (n.y > 0.0 ? 2u : 0u) | (n.z > 0.0 ? 4u : 0u);
	return Rng::hash(uint(q.x) ^ Rng::hash(uint(q.y) ^ Rng::hash(uint(q.z) ^ Rng::hash(side)))) & (kLightCells - 1u);
}

float lightOdds(FrameRecord* frame, uint cell, uint group)
{
	if (!uses(kFeatureSpecial) || cell == kNoCell || group >= frame.lightGroupCount)
		return 1.0;
	float odds = frame.lightOdds[cell * kLightGroups + group];
	return odds > 0.0 ? odds : 1.0;
}

// Whether the light with an id is switched on and reaches an object.
bool lightReaches(FrameRecord* frame, uint exclude, uint id)
{
	return !uses(kFeatureSpecial) || (((exclude | frame.disabledLights) >> id) & 1u) == 0u;
}

// ---- Environment -----------------------------------------------------------------------

float2 environmentUv(FrameRecord* frame, float3 d)
{
	float phi = atan2(d.x, d.z) + frame.environmentRotation;
	return float2(frac(phi / kTwoPi + 0.5), acos(clamp(d.y, -1.0, 1.0)) * kInvPi);
}

float3 environmentRadiance(FrameRecord* frame, float2 uv)
{
	int w = int(frame.environmentWidth), h = int(frame.environmentHeight);
	float2 p = uv * float2(float(w), float(h)) - 0.5;
	int2 base = int2(floor(p));
	float2 f = p - float2(base);
	int x0 = (base.x + w) % w, x1 = (base.x + 1 + w) % w;
	int y0 = clamp(base.y, 0, h - 1), y1 = clamp(base.y + 1, 0, h - 1);
	float3 a = lerp(frame.environment[y0 * w + x0].radiance, frame.environment[y0 * w + x1].radiance, f.x);
	float3 b = lerp(frame.environment[y1 * w + x0].radiance, frame.environment[y1 * w + x1].radiance, f.x);
	return lerp(a, b, f.y);
}

float environmentPdf(FrameRecord* frame, float2 uv)
{
	uint x = min(uint(uv.x * float(frame.environmentWidth)), frame.environmentWidth - 1u);
	uint y = min(uint(uv.y * float(frame.environmentHeight)), frame.environmentHeight - 1u);
	float sine = max(sin(uv.y * kPi), 1e-6);
	return frame.environment[y * frame.environmentWidth + x].pdf / (2.0 * kPi * kPi * sine);
}

// Density of directions towards a random point on the portals. Portals are few, so all are tried.
float portalPdf(FrameRecord* frame, float3 from, float3 d)
{
	float sum = 0.0;
	for (uint i = 0u; i < frame.portalCount; ++i)
	{
		LightTriangle portal = frame.lights[frame.lightCount + i];
		float3 p = cross(d, portal.e2);
		float determinant = dot(portal.e1, p);
		if (abs(determinant) < 1e-12)
			continue;
		float3 o = (from - portal.v0) / determinant;
		float u = dot(o, p);
		float3 q = cross(o, portal.e1);
		float v = dot(d, q), t = dot(portal.e2, q);
		if (u >= 0.0 && v >= 0.0 && u + v <= 1.0 && t > 0.0)
			sum += t * t / max(abs(dot(normalize(cross(portal.e1, portal.e2)), d)), 1e-6);
	}
	return sum * frame.portalAreaInverse;
}

// Density with which sampleLight() picks this direction for the environment.
float environmentDirectionPdf(FrameRecord* frame, float3 from, float3 d, float2 uv)
{
	float pdf = environmentPdf(frame, uv);
	if (uses(kFeatureSpecial) && frame.portalCount > 0u)
		pdf = 0.5 * (pdf + portalPdf(frame, from, d));
	return frame.selectEnvironment * pdf;
}

float distantPdf(FrameRecord* frame, PunctualLight light)
{
	return frame.selectPunctual * light.selection / (kTwoPi * (1.0 - light.cosInner));
}

// ---- Heterogeneous volumes ---------------------------------------------------------------

static const uint kMaxTrackingSteps = 16384u;

// Every medium the segment crosses, with the distances where it begins and ends.
VolumeSpans collectVolumes(FrameRecord* frame, Ray ray, float tMax)
{
	VolumeSpans spans;
	spans.entry = float4(0.0);
	spans.exit = float4(0.0);
	spans.volume = uint4(0u);
	spans.count = 0u;
	RayDesc desc;
	desc.Origin = ray.origin;
	desc.Direction = ray.direction;
	desc.TMin = 0.0;
	desc.TMax = tMax;
	// A query instead of any-hit programs: what those note before they reject a hit is lost on Intel.
	RayQuery<RAY_FLAG_SKIP_TRIANGLES> query;
	query.TraceRayInline(gScene, RAY_FLAG_NONE, kMaskVolume, desc);
	while (query.Proceed())
	{
		float3 o = query.CandidateObjectRayOrigin();
		float3 inverse = inverseDirection(query.CandidateObjectRayDirection());
		float3 a = -o * inverse;
		float3 b = (1.0 - o) * inverse;
		float3 lo = min(a, b);
		float3 hi = max(a, b);
		float enter = max(max(lo.x, lo.y), max(lo.z, 0.0));
		float leave = min(min(hi.x, hi.y), min(hi.z, tMax));
		if (enter >= leave || spans.count >= kMaxVolumeOverlap)
			continue;
		uint i = spans.count++;
		spans.entry[i] = enter;
		spans.exit[i] = leave;
		spans.volume[i] = frame.instances[query.CandidateInstanceID()].volume;
	}
	return spans;
}

void volumeBounds(FrameRecord* frame, VolumeSpans v, out float start, out float end, out float majorant)
{
	start = kInfinity;
	end = 0.0;
	majorant = 0.0;
	for (uint i = 0u; i < v.count; ++i)
	{
		start = min(start, v.entry[i]);
		end = max(end, v.exit[i]);
		majorant += frame.volumes[v.volume[i]].majorant;
	}
}

// Delta tracking through the union of overlapping media.
bool sampleVolumeCollision(FrameRecord* frame, Ray ray, float tMax, inout Rng rng,
	out float distance, out uint volume)
{
	distance = tMax;
	volume = kInvalidIndex;
	VolumeSpans v = collectVolumes(frame, ray, tMax);
	if (v.count == 0u)
		return false;
	float t, end, majorant;
	volumeBounds(frame, v, t, end, majorant);
	if (majorant <= 0.0)
		return false;
	for (uint step = 0u; step < kMaxTrackingSteps; ++step)
	{
		t -= log(1.0 - rng.next()) / majorant;
		if (t >= end)
			return false;
		float3 p = ray.origin + t * ray.direction;
		float pick = rng.next() * majorant;
		for (uint i = 0u; i < v.count; ++i)
		{
			if (t < v.entry[i] || t > v.exit[i])
				continue;
			pick -= volumeDensity(frame.volumes[v.volume[i]], p);
			if (pick < 0.0)
			{
				distance = t;
				volume = v.volume[i];
				return true;
			}
		}
	}
	return false;
}

// Ratio tracking with roulette on the running transmittance.
float volumeTransmittance(FrameRecord* frame, Ray ray, float tMax, inout Rng rng)
{
	VolumeSpans v = collectVolumes(frame, ray, tMax);
	if (v.count == 0u)
		return 1.0;
	float t, end, majorant;
	volumeBounds(frame, v, t, end, majorant);
	if (majorant <= 0.0)
		return 1.0;
	float transmittance = 1.0;
	for (uint step = 0u; step < kMaxTrackingSteps; ++step)
	{
		t -= log(1.0 - rng.next()) / majorant;
		if (t >= end)
			break;
		float3 p = ray.origin + t * ray.direction;
		float sigma = 0.0;
		for (uint i = 0u; i < v.count; ++i)
			if (t >= v.entry[i] && t <= v.exit[i])
				sigma += volumeDensity(frame.volumes[v.volume[i]], p);
		transmittance *= 1.0 - sigma / majorant;
		if (transmittance < 0.1)
		{
			if (rng.next() >= 0.5)
				return 0.0;
			transmittance *= 2.0;
		}
	}
	return transmittance;
}

// ---- Tracing ---------------------------------------------------------------------------

SurfacePayload traceSurface(Ray ray, uint mask, uint seed, float tMax = kInfinity)
{
	SurfacePayload payload = {};
	payload.distance = -1.0;
	payload.seed = seed;
	RayDesc desc;
	desc.Origin = ray.origin;
	desc.Direction = ray.direction;
	desc.TMin = 0.0;
	desc.TMax = tMax;
	TraceRay(gScene, RAY_FLAG_NONE, mask, kRayRadiance, kRayTypeCount, 0u, desc, payload);
	return payload;
}

// Follows a ray through objects that cut others away. Everything inside them is skipped; where the ray
// leaves them within a cut object, it meets the cut.
SurfacePayload traceClipped(FrameRecord* frame, Ray ray, uint mask, uint seed)
{
	SurfacePayload hit = {};
	int clips = 0, solids = 0;
	int priority = 0;
	uint cover = kInvalidIndex;
	uint solidMaterial = 0u, solidInstance = 0u;
	float travelled = 0.0;
	for (uint i = 0u; i < 128u; ++i)
	{
		hit = traceSurface(ray, mask, seed);
		if (hit.distance < 0.0)
			return hit;
		MaterialRecord m = frame.materials[hit.material];
		bool front = dot(hit.geometricNormal, ray.direction) < 0.0;
		travelled += hit.distance;
		hit.distance = travelled;
		if (kindOf(m) == kKindClipping)
		{
			if (front)
			{
				++clips;
				priority = clips == 1 ? priorityOf(m) : max(priority, priorityOf(m));
				cover = m.mixFirst;
			}
			else if (clips > 0 && --clips == 0)
			{
				if (solids > 0)
				{
					hit.geometricNormal = hit.shadingNormal = -hit.geometricNormal;
					hit.material = cover != kInvalidIndex ? cover : solidMaterial;
					hit.instance = solidInstance;
					return hit;
				}
				solids = 0;
			}
		}
		else if (clips == 0 || priorityOf(m) >= priority)
			return hit;
		else if (front)
		{
			++solids;
			solidMaterial = hit.material;
			solidInstance = hit.instance;
		}
		else
			solids = max(solids - 1, 0);
		float3 side = front ? -hit.geometricNormal : hit.geometricNormal;
		ray.origin = offsetRayOrigin(hit.position, side);
	}
	hit.distance = -1.0;
	return hit;
}

// tint: what the glass on the way with fake shadows leaves of the light.
float traceVisibility(FrameRecord* frame, Ray ray, float tMax, inout Rng rng, out float3 tint)
{
	tint = float3(1.0);
	if (uses(kFeatureSpecial) && (frame.flags & kFrameClipping) != 0u)
	{
		SurfacePayload hit = traceClipped(frame, ray, kMaskShadow, rng.nextUint());
		if (hit.distance >= 0.0 && hit.distance < tMax)
			return 0.0;
		return uses(kFeatureVolumes) && frame.volumeCount > 0u ? volumeTransmittance(frame, ray, tMax, rng) : 1.0;
	}
	ShadowPayload payload;
	payload.visible = 0u;
	payload.tint = float3(1.0);
	payload.seed = rng.nextUint();
	RayDesc desc;
	desc.Origin = ray.origin;
	desc.Direction = ray.direction;
	desc.TMin = 0.0;
	desc.TMax = tMax;
	TraceRay(gScene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER,
		kMaskShadow, kRayShadow, kRayTypeCount, 1u, desc, payload);
	if (payload.visible == 0u)
		return 0.0;
	tint = payload.tint;
	return uses(kFeatureVolumes) && frame.volumeCount > 0u ? volumeTransmittance(frame, ray, tMax, rng) : 1.0;
}

float traceVisibility(FrameRecord* frame, Ray ray, float tMax, inout Rng rng)
{
	float3 tint;
	float visibility = traceVisibility(frame, ray, tMax, rng, tint);
	return visibility * luminance(tint);
}

// ---- Lights ----------------------------------------------------------------------------

struct LightSample
{
	float3 direction;
	float distance;
	float3 radiance;        // for point and spot lights already divided by distance^2
	float pdf;              // solid angle, includes the light type selection
	bool delta;             // cannot be hit by scattered rays
	uint id;
	uint group;
};

// How much of its intensity a point light sends into a direction.
float falloff(PunctualLight light, float3 d)
{
	float value = 1.0, cosine = dot(d, light.direction);
	if (light.type == kLightSpot)
	{
		float t = saturate((cosine - light.cosOuter) / max(light.cosInner - light.cosOuter, 1e-5));
		value = t * t * (3.0 - 2.0 * t);
	}
	if (light.iesTexture != kInvalidIndex)
	{
		float azimuth = atan2(dot(d, cross(light.direction, light.tangent)), dot(d, light.tangent));
		value *= sampleTextureTop(light.iesTexture, float2(acos(clamp(cosine, -1.0, 1.0)) * kInvPi, frac(azimuth / kTwoPi + 1.0))).x;
	}
	return value;
}

float3 sampleSun(PunctualLight light, float2 u)
{
	float cosine = 1.0 - u.x * (1.0 - light.cosInner);
	float sine = sqrt(max(0.0, 1.0 - cosine * cosine));
	return normalize(Frame::fromNormal(-light.direction).toWorld(float3(sine * cos(kTwoPi * u.y), sine * sin(kTwoPi * u.y), cosine)));
}

LightSample sampleLight(FrameRecord* frame, float3 from, uint cell, inout Rng rng)
{
	LightSample s;
	s.pdf = 0.0;
	s.id = 0u;
	s.group = kInvalidIndex;
	s.direction = float3(0.0, 1.0, 0.0);
	s.distance = 0.0;
	s.radiance = float3(0.0);
	s.delta = false;
	float kind = rng.next();
	float pick = rng.next();
	float coin = rng.next();
	float2 u = rng.next2();
	uint firstTriangle = 0u, triangleCount = frame.lightCount, firstPunctual = 0u, punctualCount = frame.punctualCount;
	float odds = 1.0;
	if (uses(kFeatureSpecial) && frame.aiStrength > 0.0)
	{
		// The group is chosen first, by its prior and what was learned here.
		uint chosen = frame.lightGroupCount - 1u;
		for (uint g = 0u; g < frame.lightGroupCount; ++g)
		{
			kind -= frame.lightGroups[g].prior * lightOdds(frame, cell, g);
			if (kind < 0.0)
			{
				chosen = g;
				break;
			}
		}
		LightGroup group = frame.lightGroups[chosen];
		s.group = chosen;
		odds = lightOdds(frame, cell, chosen);
		// The branches below take their share of [0, 1).
		kind = group.kind == kGroupTriangles ? -1.0 : group.kind == kGroupPunctual ? frame.selectTriangles : 2.0;
		if (group.kind == kGroupTriangles)
		{
			firstTriangle = group.first;
			triangleCount = group.count;
		}
		else if (group.kind == kGroupPunctual)
		{
			firstPunctual = group.first;
			punctualCount = group.count;
		}
	}

	if (kind < frame.selectTriangles)
	{
		uint index = firstTriangle + min(uint(pick * float(triangleCount)), triangleCount - 1u);
		LightTriangle light = frame.lights[index];
		if (coin >= light.aliasProbability)
			light = frame.lights[light.aliasIndex];
		float r = sqrt(u.x);
		float3 p = light.v0 + r * (1.0 - u.y) * light.e1 + r * u.y * light.e2;
		float3 d = p - from;
		float distance2 = dot(d, d);
		float distance = sqrt(distance2);
		if (distance <= 0.0)
			return s;
		s.direction = d / distance;
		float side = dot(normalize(cross(light.e1, light.e2)), s.direction);
		float cosine = abs(side);
		s.id = light.material >> 24u;
		MaterialRecord material = frame.materials[light.material & 0xffffffu];
		if (cosine < 1e-6 || (side > 0.0 && (material.flags & kMaterialEmitFront) != 0u))
			return s;
		s.radiance = material.emission;
		s.delta = (material.flags & kMaterialInvisibleLight) != 0u;     // rays pass through it
		s.distance = distance * (1.0 - 1e-4);
		s.pdf = odds * frame.selectTriangles * luminance(s.radiance) * frame.lightPowerInverse
			* distance2 / cosine;
		return s;
	}

	if (kind < frame.selectTriangles + frame.selectPunctual)
	{
		uint index = firstPunctual + min(uint(pick * float(punctualCount)), punctualCount - 1u);
		PunctualLight light = frame.punctual[index];
		if (coin >= light.aliasProbability)
			light = frame.punctual[light.aliasIndex];
		s.radiance = light.intensity;
		s.id = light.idAndGroup & 255u;
		if (light.type == kLightDistant)
		{
			s.direction = sampleSun(light, u);
			s.distance = kInfinity;
			s.pdf = odds * distantPdf(frame, light);
			return s;
		}
		float3 d = light.position - from;
		float distance2 = dot(d, d);
		if (distance2 <= 0.0)
			return s;
		float distance = sqrt(distance2);
		s.direction = d / distance;
		s.distance = distance * (1.0 - 1e-4);
		s.radiance /= distance2;
		s.delta = true;
		s.radiance *= falloff(light, -s.direction);
		s.pdf = odds * frame.selectPunctual * light.selection;
		if (all(s.radiance <= 0.0))
			s.pdf = 0.0;
		return s;
	}

	uint group = s.group;
	s = sampleEnvironment(frame, from, pick, coin, u);
	s.group = group;
	s.pdf *= odds;
	return s;
}

LightSample sampleEnvironment(FrameRecord* frame, float3 from, float pick, float coin, float2 u)
{
	LightSample s;
	s.pdf = 0.0;
	s.direction = float3(0.0, 1.0, 0.0);
	s.distance = 0.0;
	s.radiance = float3(0.0);
	s.delta = false;
	s.id = kLightIdEnvironment;
	s.group = kInvalidIndex;
	uint count = frame.environmentWidth * frame.environmentHeight;
	if (count == 0u)
		return s;
	if (uses(kFeatureSpecial) && frame.portalCount > 0u)
	{
		// One half of the samples goes through the portals, the other one follows the brightness.
		if (pick < 0.5)
		{
			uint index = min(uint(2.0 * pick * float(frame.portalCount)), frame.portalCount - 1u);
			LightTriangle portal = frame.lights[frame.lightCount + index];
			if (coin >= portal.aliasProbability)
				portal = frame.lights[frame.lightCount + portal.aliasIndex];
			float r = sqrt(u.x);
			float3 d = portal.v0 + r * (1.0 - u.y) * portal.e1 + r * u.y * portal.e2 - from;
			if (dot(d, d) <= 0.0)
				return s;
			s.direction = normalize(d);
			s.distance = kInfinity;
			float2 uv = environmentUv(frame, s.direction);
			s.radiance = environmentRadiance(frame, uv);
			s.pdf = environmentDirectionPdf(frame, from, s.direction, uv);
			return s;
		}
		pick = 2.0 * pick - 1.0;
	}
	uint index = min(uint(pick * float(count)), count - 1u);
	if (coin >= frame.environment[index].aliasProbability)
		index = frame.environment[index].aliasIndex;
	float2 uv = (float2(float(index % frame.environmentWidth), float(index / frame.environmentWidth)) + u)
		/ float2(float(frame.environmentWidth), float(frame.environmentHeight));
	float phi = (uv.x - 0.5) * kTwoPi - frame.environmentRotation;
	float theta = uv.y * kPi;
	s.direction = float3(sin(theta) * sin(phi), cos(theta), sin(theta) * cos(phi));
	s.distance = kInfinity;
	s.radiance = environmentRadiance(frame, uv);
	s.pdf = environmentDirectionPdf(frame, from, s.direction, uv);
	return s;
}

// ---- Film ------------------------------------------------------------------------------

struct Film
{
	FrameRecord* frame;
	uint pixel;
	float3 sum;
#if SPK_PMC
	bool chained;                       // a path of a chain: data layers belong to the ordinary ones
	float3 parts[kAovLightCount];
#endif

	bool records()
	{
#if SPK_PMC
		return !chained;
#else
		return true;
#endif
	}

	void layer(uint aov, float4 value)
	{
		if (!records())
			return;
		uint index = frame.aovLayer[aov];
		if (index != kInvalidIndex)
			frame.aovs[index * frame.width * frame.height + pixel] += value;
	}

	// Light is converted at once with the wavelengths in flight, so render layers add up to the
	// picture exactly even after a dispersive event drops wavelengths.
	[mutating] void add(SpectralSampler spectrum, Wavelengths wavelengths, float4 light, uint aov, bool indirect)
	{
		float3 xyz = spectrum.toXyz(light, wavelengths);
		if (!all(isfinite(xyz)))
			return;
		if (indirect && frame.sampleClamp > 0.0)
			xyz *= min(1.0, frame.sampleClamp / max(abs(xyz.y), 1e-6));
		sum += xyz;
#if SPK_PMC
		parts[aov] += xyz;
#else
		layer(aov, float4(xyz, 0.0));
#endif
	}
};

void addCrypto(CryptoSlot* slots, uint pixel, uint id)
{
	uint base = pixel * kCryptoSlots;
	for (uint i = 0u; i < kCryptoSlots; ++i)
	{
		CryptoSlot slot = slots[base + i];
		if (slot.weight == 0.0 || slot.id == id)
		{
			slot.id = id;
			slot.weight += 1.0;
			slots[base + i] = slot;
			return;
		}
	}
}

// Adds the mean of n samples to every sum of the film.
void repeatMean(FrameRecord* frame, uint pixel, uint n)
{
	float scale = float(n + 1u) / float(max(n, 1u));
	frame.film[pixel] *= scale;
	frame.albedoAov[pixel] *= scale;
	frame.normalAov[pixel] *= scale;
	uint pixels = frame.width * frame.height;
	for (uint i = 0u; i < kAovCount; ++i)
		if (frame.aovLayer[i] != kInvalidIndex)
			frame.aovs[frame.aovLayer[i] * pixels + pixel] *= scale;
	for (uint i = 0u; i < frame.deepSlots; ++i)
		frame.deep[pixel * frame.deepSlots + i].light *= scale;
	if (frame.cryptomatte != 0u)
		for (uint i = 0u; i < kCryptoSlots; ++i)
		{
			frame.cryptoObject[pixel * kCryptoSlots + i].weight *= scale;
			frame.cryptoMaterial[pixel * kCryptoSlots + i].weight *= scale;
		}
}

// ---- Path tracing ------------------------------------------------------------------------

struct Surface
{
	bool hair;
	HairBsdf fibre;
	float3 position;
	float3 normal;          // geometric normal on the side of the incoming ray
	Frame frame;
	Bsdf bsdf;
	float offset;

	BsdfValue eval(float3 wo, float3 wi)
	{
		if (uses(kFeatureSpecial) && hair)
			return fibre.eval(wo, wi);
		return bsdf.eval(wo, wi);
	}

	bool sample(float3 wo, inout Rng rng, out float3 wi)
	{
		if (uses(kFeatureSpecial) && hair)
			return fibre.sample(wo, rng, wi);
		return bsdf.sample(wo, rng, wi);
	}

	Ray spawn(float3 direction)
	{
		if (uses(kFeatureSpecial) && hair && dot(direction, normal) < 0.0)
		{
			// The model covers the way through the fibre, so light goes on behind it.
			float radius = offset / 2e-3;
			float3 across = direction - dot(direction, frame.t) * frame.t;
			Ray behind;
			behind.origin = position + direction * (-2.0 * radius * dot(direction, normal) / max(dot(across, across), 1e-4) + offset);
			if (radius <= 0.0)
				behind.origin = offsetRayOrigin(position, -normal);
			behind.direction = direction;
			return behind;
		}
		float3 n = dot(direction, normal) >= 0.0 ? normal : -normal;
		Ray r;
		r.origin = offsetRayOrigin(position, n) + offset * n;
		r.direction = direction;
		return r;
	}

	// Rejects directions on which the shading and the geometric hemispheres disagree.
	bool consistent(float3 world, float3 local)
	{
		if (uses(kFeatureSpecial) && hair)
			return true;
		return (dot(world, normal) > 0.0) == (local.z > 0.0);
	}
};

// Homogeneous interior of a scattering material, entered and left by transmission.
struct Interior
{
	bool active;
	float4 sigmaT;
	float4 albedo;
	float4 absorption;
	float anisotropy;
	// Weights are balanced over the whole walk: value holds the product of the path functions
	// per wavelength and density the probability with which each wavelength would have made
	// the same walk. A step-wise balance has unbounded weights for differing extinctions.
	int channel;
	float4 value;
	float4 density;

	float4 weight(float4 alive) { return value * dot(alive, float4(1.0)) / max(dot(density, alive), 1e-30); }
};

// Shading normals must not point away from the viewer.
float3 faceViewer(float3 n, float3 view)
{
	float facing = dot(n, view);
	return facing < 1e-3 ? normalize(n + (1e-3 - facing) * view) : n;
}

float3 applyTangentNormal(float3 tangentNormal, float3 n, float3 t, float3 b)
{
	return normalize(tangentNormal.x * t + tangentNormal.y * b + max(tangentNormal.z, 1e-3) * n);
}

float4 absorptionOf(SpectralSampler spectrum, MaterialRecord m)
{
	if (m.transmissionDepth <= 0.0)
		return float4(0.0);
	return -log(max(spectrum.reflectance(m.transmissionColor), 1e-4)) / m.transmissionDepth;
}

void applyClay(uint mode, inout MaterialRecord m)
{
	if (mode == 0u)
		return;
	if ((mode & kFrameClayWhite) != 0u)
		m.baseColor = float3(0.7);
	if (kindOf(m) == kKindHair || kindOf(m) == kKindToon)
		m.kindAndPriority = kKindUniversal;
	m.metallic = 0.0;
	m.roughness = 0.6;
	m.specularColor = float3(1.0);
	m.transmission = 0.0;
	m.diffuseTransmission = 0.0;
	m.coat = 0.0;
	m.sheenColor = float3(0.0);
	m.filmThickness = 0.0;
	m.anisotropy = 0.0;
	m.flags &= kMaterialEmitFront | kMaterialNotSampled;
}

// Share of the light that a layer keeps from what lies below it.
float layerCover(FrameRecord* frame, MaterialRecord mix, float cosine)
{
	MaterialRecord top = frame.materials[mix.mixFirst];
	if (mix.mixLayer == kLayerSheen)
		return saturate(tableAlbedo(frame.sheenTable, cosine, saturate(top.sheenRoughness)) * max(max(top.baseColor.x, top.baseColor.y), top.baseColor.z));
	return saturate(interfaceAlbedo(frame.interfaceTable, max(top.ior, 1.0001), saturate(top.roughness), cosine));
}

// Runs the node graph and reads the textures of the material that was hit. Mixes are resolved.
void evaluateMaterial(FrameRecord* frame, SurfacePayload hit, InstanceRecord instance, float3 wo, bool front, float coneWidth, float2 dx, float2 dy,
	uint hitSeed, uint rayKind, inout Rng rng, inout MaterialRecord material, inout MaterialCall call)
{
	float3 tangentNormal = float3(0.0, 0.0, 1.0);
	float3 coatNormal = float3(0.0, 0.0, 1.0);
	// Mixes run through this loop once per level, everything else once.
	uint mixLevel = 0u;
	for (;;)
	{
		if (uses(kFeatureGraphs) && material.graph != kInvalidIndex)
		{
			call.material = material;
			call.tangentNormal = tangentNormal;
			call.coatNormal = coatNormal;
			call.context.position = hit.position;
			call.context.coneWidth = coneWidth;
			call.context.normal = front ? hit.shadingNormal : -hit.shadingNormal;
			call.context.geometricNormal = front ? hit.geometricNormal : -hit.geometricNormal;
			surfaceTangents(hit.geometricNormal, hit.gradientU, hit.gradientV,
				call.context.tangent, call.context.bitangent);
			call.context.objectTangent = hit.objectTangent;
			call.context.objectBitangent = hit.objectBitangent;
			call.context.objectPosition = hit.objectPosition;
			call.context.gradientU = hit.gradientU;
			call.context.gradientV = hit.gradientV;
			call.context.uv = hit.uv;
			call.context.dx = dx;
			call.context.dy = dy;
			call.context.view = wo;
			call.context.rayKind = rayKind;
			call.context.front = front ? 1u : 0u;
			call.context.objectId = instance.objectId;
			call.context.instanceIndex = instance.index;
			call.context.instanceColor = instance.color;
			call.context.weight = instance.weight;
			call.context.primitive = hit.primitive;
			call.context.strand = hit.strand;
			call.context.seed = rng.nextUint();
			CallShader(material.graph, call);
			material = call.material;
			tangentNormal = call.tangentNormal;
			coatNormal = call.coatNormal;
		}
		if (!uses(kFeatureGraphs) || (material.flags & kMaterialMix) == 0u || mixLevel >= kMaxMixDepth)
			break;
		float amount = material.mixAmount;
		if (uses(kFeatureSpecial) && material.mixLayer > kLayerOpaque)
			amount *= layerCover(frame, material, abs(dot(hit.shadingNormal, wo)));
		material = frame.materials[chooseMix(material, amount, hit.primitive, hit.instance, hitSeed, mixLevel)];
		++mixLevel;
	}
	if (material.baseColorTexture != kInvalidIndex)
		material.baseColor *= sampleTexture(material.baseColorTexture, hit.uv, dx, dy).xyz;
	if (material.roughnessTexture != kInvalidIndex)
		material.roughness *= sampleTexture(material.roughnessTexture, hit.uv, dx, dy).x;
	if (material.emissionTexture != kInvalidIndex)
		material.emission *= sampleTexture(material.emissionTexture, hit.uv, dx, dy).xyz;
	if (material.normalTexture != kInvalidIndex)
	{
		tangentNormal = sampleTexture(material.normalTexture, hit.uv, dx, dy).xyz * 2.0 - 1.0;
		tangentNormal.xy *= material.normalScale;
	}
	if (material.coatNormalTexture != kInvalidIndex)
	{
		coatNormal = sampleTexture(material.coatNormalTexture, hit.uv, dx, dy).xyz * 2.0 - 1.0;
		coatNormal.xy *= material.coatNormalScale;
	}
	call.tangentNormal = tangentNormal;
	call.coatNormal = coatNormal;
}

// Bends the normal near edges as if they were rounded: the mean normal of the surfaces inside a small
// ball. Probes go through the ball along three axes and are weighted for all of them.
void roundEdges(FrameRecord* frame, MaterialRecord material, bool front, inout SurfacePayload hit, inout Rng rng)
{
	if (!uses(kFeatureSpecial) || (material.flags & kMaterialRoundEdges) == 0u)
		return;
	float4 row = frame.graphParameters[material.graphParameters - 1u];
	float radius = row.x;
	uint samples = uint(row.y), mode = uint(row.z);
	Frame f = Frame::fromNormal(hit.geometricNormal);
	float3 sum = float3(0.0);
	for (uint i = 0u; i < samples; ++i)
	{
		float pick = rng.next();
		float2 u = rng.next2();
		float3 axis = f.n, a = f.t, b = f.b;
		if (pick >= 0.75)
		{
			axis = f.b;
			b = f.n;
		}
		else if (pick >= 0.5)
		{
			axis = f.t;
			a = f.n;
		}
		float r = radius * sqrt(u.x), h = sqrt(max(radius * radius - r * r, 0.0));
		Ray probe;
		probe.origin = hit.position + r * (cos(kTwoPi * u.y) * a + sin(kTwoPi * u.y) * b) + h * axis;
		probe.direction = -axis;
		float left = 2.0 * h;
		for (uint k = 0u; k < 4u && left > 0.0; ++k)
		{
			SurfacePayload near = traceSurface(probe, kMaskSurface | kMaskCamera, rng.nextUint(), left);
			if (near.distance < 0.0)
				break;
			left -= near.distance + 1e-4 * radius;
			probe.origin = near.position + probe.direction * (1e-4 * radius);
			if (near.instance != hit.instance)
				continue;
			// Edges stick out, corners go in.
			float height = dot(near.position - hit.position, hit.geometricNormal) * (front ? 1.0 : -1.0);
			bool apart = dot(near.geometricNormal, hit.geometricNormal) < 0.9999;
			if (apart && ((mode == 1u && height > 1e-4 * radius) || (mode == 2u && height < -1e-4 * radius)))
				continue;
			float density = 0.5 * abs(dot(near.geometricNormal, f.n)) + 0.25 * abs(dot(near.geometricNormal, f.t)) + 0.25 * abs(dot(near.geometricNormal, f.b));
			sum += near.shadingNormal / max(density, 1e-3);
		}
	}
	if (dot(sum, sum) > 1e-12)
		hit.shadingNormal = normalize(sum);
}

// A path adds its light to the depth it met first. Depths that are close together share a slot.
void addDeep(FrameRecord* frame, uint pixel, float depth, float3 light)
{
	// Indices instead of a pointer to the first slot: the compiler in Intel's driver crashes on that.
	uint first = pixel * frame.deepSlots;
	uint best = 0u;
	float nearest = kInfinity;
	for (uint i = 0u; i < frame.deepSlots; ++i)
	{
		DeepSlot slot = frame.deep[first + i];
		if (slot.light.w == 0.0)
		{
			slot.light = float4(light, 1.0);
			slot.front = slot.back = depth;
			frame.deep[first + i] = slot;
			return;
		}
		float gap = max(slot.front - depth, depth - slot.back);
		if (gap < nearest)
		{
			nearest = gap;
			best = i;
		}
		if (gap <= frame.deepTolerance * depth)
			break;
	}
	// Close enough, or everything is taken: the nearest one grows.
	DeepSlot slot = frame.deep[first + best];
	slot.light += float4(light, 1.0);
	slot.front = min(slot.front, depth);
	slot.back = max(slot.back, depth);
	frame.deep[first + best] = slot;
}

void showIrradiance(inout MaterialRecord m)
{
	m.baseColor = float3(1.0);
	m.kindAndPriority = kKindUniversal;
	m.metallic = m.transmission = m.diffuseTransmission = m.coat = m.filmThickness = 0.0;
	m.specularColor = m.sheenColor = float3(0.0);
	m.flags &= kMaterialEmitFront | kMaterialNotSampled;
}

void shadingFrame(SurfacePayload hit, MaterialRecord material, MaterialCall call, bool front, float3 wo, out Surface surface, out float3 smooth, out float3 t, out float3 b)
{
	surface = {};
	surface.position = hit.position;
	surface.normal = front ? hit.geometricNormal : -hit.geometricNormal;
	surface.offset = hit.curveOffset;
	smooth = front ? hit.shadingNormal : -hit.shadingNormal;
	surfaceTangents(smooth, hit.gradientU, hit.gradientV, t, b);
	float3 n = faceViewer(applyTangentNormal(call.tangentNormal, smooth, t, b), wo);
	if (material.anisotropy != 0.0)
	{
		float3 along = cos(material.rotation) * t + sin(material.rotation) * b;
		surface.frame.t = normalize(along - n * dot(n, along));
		surface.frame.b = cross(n, surface.frame.t);
		surface.frame.n = n;
	}
	else
		surface.frame = Frame::fromNormal(n);
}

// Closed dielectric shells, in crossing order. An air gap empties the
// stack. Reflections, thin sheets and opacity skips never change it.
struct Boundaries
{
	uint4 objects;
	float4 indices;
	uint count;

	float outside(uint object, bool front)
	{
		if (front)
			return count > 0u ? indices[count - 1u] : 1.0;
		return count > 1u && objects[count - 1u] == object ? indices[count - 2u] : 1.0;
	}

	[mutating]
	void crossSurface(uint object, bool front, float ior)
	{
		if (front)
		{
			if (count < 4u)
			{
				objects[count] = object;
				indices[count] = ior;
				++count;
			}
			return;
		}
		// If solids overlap, remove only the boundary that was crossed.
		for (uint i = count; i > 0u; --i)
		{
			if (objects[i - 1u] != object)
				continue;
			for (uint j = i; j < count; ++j)
			{
				objects[j - 1u] = objects[j];
				indices[j - 1u] = indices[j];
			}
			--count;
			break;
		}
	}
};

// Prepares the scattering of light at a surface and returns the view in its frame. Dispersion leaves
// one wavelength.
float3 scatteringModel(FrameRecord* frame, SurfacePayload hit, MaterialRecord material, MaterialCall call, bool front, float3 wo, float3 smooth, float3 t, float3 b,
	SpectralSampler spectrum, inout Wavelengths wavelengths, inout Surface surface)
{
	float3 n = surface.frame.n;
	bool thinWall = (material.flags & kMaterialThinWall) != 0u;
	bool inside = !front && !thinWall && material.transmission > 0.0;
	float ior = max(material.ior, 1.0001);
	if (material.dispersion > 0.0 && material.transmission > 0.0 && !thinWall && material.metallic < 1.0)
	{
		wavelengths.terminateSecondary();
		ior = cauchyIor(ior, material.dispersion, wavelengths.lambda.x);
	}
	Bsdf bsdf;
	bsdf.baseColor = spectrum.reflectance(material.baseColor);
	bsdf.specularColor = spectrum.reflectance(material.specularColor);
	bsdf.sheenColor = spectrum.reflectance(material.sheenColor);
	bsdf.diffuseTransmissionColor = spectrum.reflectance(material.diffuseTransmissionColor);
	bsdf.metallic = saturate(material.metallic);
	bsdf.transmission = saturate(material.transmission);
	bool layers = uses(kFeatureLayers);
	bsdf.diffuseTransmission = layers ? saturate(material.diffuseTransmission) : 0.0;
	bsdf.interior = inside;
	bsdf.ior = ior;
	bsdf.eta = inside ? 1.0 / ior : ior;
	bsdf.thinWall = thinWall;
	bsdf.tint = (material.flags & kMaterialTint) != 0u;
	bsdf.clearGrazing = (material.flags & kMaterialClearGrazing) != 0u && !inside;
	float roughness = saturate(material.roughness);
	bsdf.base = Ggx::create(roughness, material.anisotropy);
	bsdf.coat = inside || !layers ? 0.0 : saturate(material.coat);
	bsdf.coatLobe = Ggx::create(saturate(material.coatRoughness), 0.0);
	bsdf.coatEta = max(material.coatIor, 1.0001);
	bsdf.coatFiltered = uses(kFeatureSpecial) && layers && bsdf.coat > 0.0 && any(material.coatColor < 1.0);
	bsdf.coatFilter = bsdf.coatFiltered ? lerp(float4(1.0), spectrum.reflectance(material.coatColor), bsdf.coat) : float4(1.0);
	bsdf.coatFrame.t = float3(1.0, 0.0, 0.0);
	bsdf.coatFrame.b = float3(0.0, 1.0, 0.0);
	bsdf.coatFrame.n = float3(0.0, 0.0, 1.0);
	if (bsdf.coat > 0.0 && any(call.coatNormal != call.tangentNormal))
	{
		float3 coatN = faceViewer(applyTangentNormal(call.coatNormal, smooth, t, b), wo);
		bsdf.coatFrame = Frame::fromNormal(normalize(surface.frame.toLocal(coatN)));
	}
	bsdf.sheenRoughness = saturate(material.sheenRoughness);
	bsdf.sheenStrength = inside || !layers ? 0.0 : maxComponent(bsdf.sheenColor);
	bsdf.sheenTable = frame.sheenTable;
	bsdf.interfaceTable = frame.interfaceTable;
	bsdf.roughness = roughness;
	bsdf.film.thickness = layers ? material.filmThickness : 0.0;
	bsdf.film.ior = max(material.filmIor, 1.0001);
	bsdf.film.lambda = wavelengths.lambda;
	float3 localWo = surface.frame.toLocal(wo);
	bsdf.metalAlbedo = 1.0;
	if (bsdf.metallic > 0.0 || bsdf.clearGrazing)
		bsdf.metalAlbedo = max(material.anisotropy == 0.0 ? tableAlbedo(frame.energyTable, localWo.z, roughness)
			: 0.5 * (tableAlbedo(frame.energyTable, localWo.z, sqrt(bsdf.base.ax)) + tableAlbedo(frame.energyTable, localWo.z, sqrt(bsdf.base.ay))), 0.05);
	surface.bsdf = bsdf;
	surface.hair = uses(kFeatureSpecial) && kindOf(material) == kKindHair;
	if (surface.hair)
	{
		// The gradient of u leads along the fibre.
		float3 along = hit.gradientU - n * dot(n, hit.gradientU);
		surface.frame.t = dot(along, along) > 1e-24 ? normalize(along) : Frame::fromNormal(n).t;
		surface.frame.b = cross(n, surface.frame.t);
		surface.frame.n = n;
		localWo = surface.frame.toLocal(wo);
		surface.fibre = HairBsdf::create(roughness, saturate(material.coatRoughness), ior, material.rotation);
		surface.fibre.tint = bsdf.specularColor;
		if (material.sheenRoughness < 0.0 && material.coat < 0.0)
			surface.fibre.absorption = HairBsdf::absorptionOfColor(bsdf.baseColor, saturate(material.coatRoughness));
		else
		{
			float3 pigments = max(material.sheenRoughness, 0.0) * float3(0.419, 0.697, 1.37) + max(material.coat, 0.0) * float3(0.187, 0.4, 1.05);
			surface.fibre.absorption = -log(max(spectrum.reflectance(exp(-pigments)), 1e-4));
		}
	}
	return localWo;
}

#if SPK_KERNEL == 1

// Glass and metal that are smooth enough to focus light.
bool castsCaustics(MaterialRecord m)
{
	return max(m.metallic, m.transmission) > 0.5 && m.roughness < 0.5 && kindOf(m) == kKindUniversal && (m.flags & kMaterialScatter) == 0u;
}

// All paths of a sample share their wavelengths, or photons would not fit the camera paths.
float photonWavelength(FrameRecord* frame)
{
	Rng shift = Rng::create(0x51ed270bu, 0u, frame.seed);
	return frac(shift.next() + float(reversebits(gDispatch.sampleIndex) >> 8u) * (1.0 / 16777216.0));
}

// Shrinks slowly enough that blur and noise both vanish (Knaus and Zwicker 2011, alpha 0.7).
float gatherRadius(FrameRecord* frame) { return frame.photonRadius * pow(float(gDispatch.sampleIndex) + 1.0, -0.15); }

uint photonBucket(FrameRecord* frame, int3 cell)
{
	return Rng::hash(uint(cell.x) ^ Rng::hash(uint(cell.y) ^ Rng::hash(uint(cell.z)))) & frame.photonMask;
}

void gatherPhotons(FrameRecord* frame, Surface surface, uint exclude, float3 localWo, float4 throughput, SpectralSampler spectrum, Wavelengths wavelengths, inout Film film, uint depth,
	bool diffuseOver, bool specularOver)
{
	float radius = gatherRadius(frame);
	float density = kInvPi / (radius * radius * float(frame.photonCount));
	int3 base = int3(floor(surface.position / (2.0 * radius) - 0.5));
	float4 sum = float4(0.0), single = float4(0.0);
	for (int c = 0; c < 8; ++c)
	{
		int3 cell = base + int3(c & 1, (c >> 1) & 1, c >> 2);
		uint index = frame.photonHeads[photonBucket(frame, cell)];
		for (uint steps = 0u; index != kInvalidIndex && steps < 8192u; ++steps)
		{
			PhotonRecord photon = frame.photons[index];
			index = photon.next;
			float3 d = photon.position - surface.position;
			if (!lightReaches(frame, exclude, photon.lightId))
				continue;
			if (dot(d, d) >= radius * radius || photon.cellX != cell.x || photon.cellY != cell.y || photon.cellZ != cell.z)
				continue;
			float3 wi = surface.frame.toLocal(-photon.direction);
			BsdfValue value = surface.eval(localWo, wi);
			value.limit(diffuseOver, specularOver);
			if (!surface.consistent(-photon.direction, wi))
				continue;
			float4 light = value.total() / max(abs(wi.z), 0.02) * photon.flux;
			if (photon.single != 0u)
				single += light;
			else
				sum += light;
		}
	}
	uint aov = kAovDiffuseIndirect;
	film.add(spectrum, wavelengths, throughput * sum * density, aov, true);
	Wavelengths hero = wavelengths;
	hero.terminateSecondary();
	film.add(spectrum, hero, throughput * single * density, aov, true);
}

#else
bool castsCaustics(MaterialRecord m) { return false; }
float photonWavelength(FrameRecord* frame) { return 0.0; }
void gatherPhotons(FrameRecord* frame, Surface surface, uint exclude, float3 localWo, float4 throughput, SpectralSampler spectrum, Wavelengths wavelengths, inout Film film, uint depth,
	bool diffuseOver, bool specularOver) { }
#endif

// Light of a drawing: the angles to the light run through ramps, and the rim gets an outline.
// The parameters are where SharedTypes.h says.
float3 shadeToon(FrameRecord* frame, MaterialRecord m, float3 position, float3 geometric, float3 n, float3 wo, inout Rng rng)
{
	if (dot(n, wo) < m.sheenRoughness)
		return m.sheenColor;
	float exponent = 2.0 / max(square(square(saturate(m.roughness))), 1e-4) - 2.0;
	float3 sum = float3(0.0);
	uint count = m.mixLayer != 0u ? frame.toonCount : 1u;
	for (uint i = 0u; i < count; ++i)
	{
		float3 d = wo, light = float3(1.0);
		float distance = 0.0;
		if (m.mixLayer != 0u)
		{
			PunctualLight source = frame.punctual[frame.punctualCount + i];
			light = source.intensity;
			d = -source.direction;
			distance = kInfinity;
			if (source.type == kLightToonPoint)
			{
				d = source.position - position;
				distance = length(d) * (1.0 - 1e-4);
				d = normalize(d);
			}
		}
		float cosine = saturate(dot(n, d));
		if (distance > 0.0 && cosine > 0.0)
		{
			Ray shadow;
			shadow.origin = offsetRayOrigin(position, dot(d, geometric) >= 0.0 ? geometric : -geometric);
			shadow.direction = d;
			light *= lerp(frame.toonAmbient, float3(1.0), traceVisibility(frame, shadow, distance, rng));
		}
		float gloss = cosine > 0.0 ? pow(saturate(dot(n, normalize(d + wo))), exponent) : 0.0;
		float3 diffuse = m.mixFirst != kInvalidIndex ? sampleTextureTop(m.mixFirst, float2(clamp(cosine, 0.002, 0.998), 0.5)).xyz : float3(cosine);
		float3 specular = m.mixSecond != kInvalidIndex ? sampleTextureTop(m.mixSecond, float2(clamp(gloss, 0.002, 0.998), 0.5)).xyz : float3(gloss);
		sum += light * (m.baseColor * diffuse + m.specularColor * specular);
	}
	return sum;
}

// Whether this sample falls into the shadow on an otherwise invisible surface. One of several light samples
// is kept in proportion to the light it would bring, so shadows come out as the missing share of light.
bool catchesShadow(FrameRecord* frame, float3 position, float3 geometric, float3 n, inout Rng rng)
{
	float total = 0.0;
	LightSample kept;
	kept.distance = 0.0;
	kept.direction = n;
	for (int i = 0; i < 8; ++i)
	{
		LightSample light = sampleLight(frame, position, kNoCell, rng);
		float amount = light.pdf > 0.0 ? luminance(light.radiance) * max(dot(light.direction, n), 0.0) / light.pdf : 0.0;
		if (dot(light.direction, geometric) <= 0.0)
			amount = 0.0;
		total += amount;
		if (amount > 0.0 && rng.next() * total < amount)
			kept = light;
	}
	if (total <= 0.0)
		return false;
	Ray shadow;
	shadow.origin = offsetRayOrigin(position, geometric);
	shadow.direction = kept.direction;
	return rng.next() >= traceVisibility(frame, shadow, kept.distance, rng);
}

#if SPK_PMC

void clearParts(inout Film film)
{
	for (uint i = 0u; i < kAovLightCount; ++i)
		film.parts[i] = float3(0.0);
}

// What the camera sees directly and direct light have little noise and stay with ordinary paths.
bool chainable(uint aov)
{
	return aov == kAovDiffuseIndirect || aov == kAovReflectionIndirect || aov == kAovRefraction || aov == kAovSubsurface || aov == kAovVolume;
}

float chainableBrightness(Film film)
{
	float3 sum = float3(0.0);
	for (uint i = 0u; i < kAovLightCount; ++i)
		if (chainable(i))
			sum += film.parts[i];
	return (abs(sum.x) + abs(sum.y) + abs(sum.z)) / 3.0;
}

// The light of every path is divided at a threshold. Ordinary paths carry what lies below, which bounds
// their noise, and the chains only what is above. The sum is exact for any threshold.
float plainShare(FrameRecord* frame, float brightness) { return brightness > 0.0 ? min(1.0, frame.chainSums[1] / brightness) : 1.0; }

uint splatPicture(FrameRecord* frame, uint picture) { return picture * frame.width * frame.height; }

void keepPlainLight(inout Film film)
{
	FrameRecord* frame = film.frame;
	float share = plainShare(frame, chainableBrightness(film));
	float3 sum = float3(0.0);
	for (uint i = 0u; i < kAovLightCount; ++i)
	{
		float3 light = film.parts[i] * (chainable(i) ? share : 1.0);
		sum += light;
		if (frame.aovLayer[i] != kInvalidIndex)
			frame.splats[splatPicture(frame, 2u + 2u * frame.aovLayer[i]) + film.pixel].xyz += light;
	}
	frame.splats[film.pixel].xyz += sum;
	film.sum = sum;
}

#endif

struct PathResult
{
	float coverage;
	float depth;            // of the first surface or particle along the view; negative: nothing
	float3 albedo;
	float4 normal;
};

// Follows one path from the camera; its light goes to film.
PathResult tracePath(FrameRecord* frame, inout Rng rng, inout Film film, float hero, float2 position)
{
	uint pixelIndex = film.pixel;
	Wavelengths wavelengths = Wavelengths::sample(hero);
	SpectralSampler spectrum = SpectralSampler::create(frame.spectrum, wavelengths);
	float2 lens = frame.camera.lensRadius > 0.0 ? sampleAperture(frame.camera, rng) : float2(0.0);
	Ray ray = cameraRay(frame, position, lens);

	float4 throughput = float4(1.0);
	uint rayKind = 0u;
	float previousPdf = 0.0;        // 0: the next emitter counts fully
	float coverage = 0.0;
	float firstDepth = -1.0;
	float3 albedoAov = float3(0.0);
	float4 normalAov = float4(0.0);
	float coneWidth = 0.0;
	float coneSpread = frame.camera.projection == kCameraPerspective
		? 2.0 * frame.camera.tanHalfFovY / float(frame.height) : 0.0;
	if (frame.camera.projection == kCameraOrthographic)
		coneWidth = 2.0 * frame.camera.tanHalfFovY / float(frame.height);

	// Render layers: how the light after the first scattering event splits into its kinds.
	float3 split = float3(0.0);     // diffuse, glossy, transmitted
	uint transmittedLayer = kAovRefraction;
	uint fixedLayer = kInvalidIndex;

	Interior interior = {};
	Boundaries boundaries = {};
	uint depth = 0u;                // scattering events so far, not counting those inside media
	uint walk = 0u;
	uint diffuseEvents = 0u, specularEvents = 0u, scatterEvents = 0u;
	bool afterDiffuse = false;      // the last event was diffuse
	bool caustic = false;           // it met glass after a matte surface, which direct lighting does not follow to lights
	float passed = 0.0;             // length of the ray in front of surfaces that let it through
	bool passedThrough = false;     // it went into or out of a surface
	// Photon tracing: light that met only casters since the last other surface comes from the photons.
	bool shown = false, cast = false;
	uint previousCell = kNoCell;    // where the last surface learned about lights
	uint previousExclude = 0u;      // lights that do not reach the last surface

	for (;;)
	{
		uint hitSeed = rng.nextUint();
		uint mask = depth == 0u ? kMaskCamera : kMaskSurface;
		SurfacePayload hit;
		if (uses(kFeatureSpecial) && (frame.flags & kFrameClipping) != 0u)
			hit = traceClipped(frame, ray, mask, hitSeed);
		else
			hit = traceSurface(ray, mask, hitSeed);
		bool missed = hit.distance < 0.0;
		float reach = missed ? kInfinity : hit.distance;

		if (uses(kFeatureMedia) && interior.active)
		{
			// The wavelength picked on entry chooses all distances of this walk.
			float4 alive = select(wavelengths.pdf > 0.0, float4(1.0), float4(0.0));
			float t = -log(1.0 - rng.next()) / interior.sigmaT[interior.channel];
			bool scattered = t < reach;
			float travelled = scattered ? t : reach;
			float4 transmittance = exp(-min(interior.sigmaT * travelled, 80.0));
			float4 density = scattered ? interior.sigmaT * transmittance : transmittance;
			interior.density *= density;
			interior.value *= density * exp(-min(interior.absorption * travelled, 80.0));
			if (scattered)
				interior.value *= interior.albedo;
			float scale = maxComponent(interior.density * alive);
			if (scale <= 0.0)
				break;
			interior.density /= scale;
			interior.value /= scale;
			if (scattered)
			{
				ray.origin += t * ray.direction;
				ray.direction = sampleHg(ray.direction, interior.anisotropy, rng.next2());
				previousPdf = 0.0;          // the boundary hides lights, so none were sampled
				if (++walk > 16u)
				{
					float survive = min(maxComponent(throughput * interior.weight(alive) * alive), 0.99);
					if (walk > 4096u || rng.next() >= survive)
						break;
					interior.value /= survive;
				}
				continue;
			}
			throughput *= interior.weight(alive);
			interior.value = interior.density = float4(1.0);
			interior.channel = wavelengths.pdf.y > 0.0 ? min(int(rng.next() * 4.0), 3) : 0;
		}
		else if (uses(kFeatureVolumes) && frame.volumeCount > 0u)
		{
			float distance;
			uint volumeIndex;
			if (sampleVolumeCollision(frame, ray, reach, rng, distance, volumeIndex))
			{
				if (depth == 0u)
				{
					coverage = 1.0;
					fixedLayer = kAovVolume;
				}
				VolumeRecord volume = frame.volumes[volumeIndex];
				ray.origin += distance * ray.direction;
				if (depth == 0u)
					firstDepth = dot(ray.origin - frame.camera.position, frame.camera.forward);
				float4 albedo = spectrum.reflectance(volume.albedo);
				uint layer = fixedLayer != kInvalidIndex ? fixedLayer : kAovVolume;
				if (volume.emissionScale > 0.0)
				{
					float kelvin = sampleGrid(frame.geometries[volume.geometry], worldToGrid(volume, ray.origin)).y;
					film.add(spectrum, wavelengths, throughput * (1.0 - albedo) * volume.emissionScale
						* blackBody(wavelengths.lambda, kelvin), layer, depth > 0u);
				}
				if (depth >= frame.maxDepth || scatterEvents >= frame.scatterDepth)
					break;
				++scatterEvents;
				throughput *= albedo;

				if (uses(kFeatureSpecial))
				{
					previousCell = lightCell(frame, ray.origin, float3(0.0));
					previousExclude = 0u;
				}
				LightSample light = sampleLight(frame, ray.origin, previousCell, rng);
				if (light.pdf > 0.0 && lightReaches(frame, 0u, light.id))
				{
					float phase = phaseHg(dot(ray.direction, light.direction), volume.anisotropy);
					Ray shadow;
					shadow.origin = ray.origin;
					shadow.direction = light.direction;
					float visibility = traceVisibility(frame, shadow, light.distance, rng);
					float weight = light.delta ? 1.0 : powerHeuristic(light.pdf, phase);
					film.add(spectrum, wavelengths, throughput * spectrum.emission(light.radiance)
						* (visibility * phase / light.pdf * weight), layer, depth > 0u);
				}
				float3 next = sampleHg(ray.direction, volume.anisotropy, rng.next2());
				rayKind = 2u;
				previousPdf = phaseHg(dot(ray.direction, next), volume.anisotropy);
				ray.direction = next;
				coneSpread = 0.3;
				afterDiffuse = shown = cast = false;

				if (depth >= frame.rouletteDepth)
				{
					float survive = min(maxComponent(throughput), 0.98);
					if (rng.next() >= survive)
						break;
					throughput /= survive;
				}
				++depth;
				continue;
			}
		}

		// Emitted light is split over the layers in the proportions of the first event.
		float4 found = float4(0.0);
		// Ambient occlusion: what is far away lets the environment through.
		if (uses(kFeatureSpecial) && !missed && afterDiffuse && frame.kernel == kKernelDirectLighting && frame.giMode == kGiAmbientOcclusion && hit.distance + passed > frame.aoDistance)
		{
			missed = true;
			previousPdf = 0.0;      // light samples do not find this light
			if (frame.environmentWidth > 0u)
				found = throughput * spectrum.emission(environmentRadiance(frame, environmentUv(frame, ray.direction)));
		}
		else if (missed && depth == 0u && (frame.flags & kFrameHideEnvironment) != 0u)
			break;
		else if (missed && kPhotons && shown && cast)
			break;
		else if (missed && frame.backplate != kInvalidIndex && (depth == 0u || (uses(kFeatureSpecial) && diffuseEvents == 0u && (frame.backplateUse & (passedThrough ? 2u : 1u)) != 0u)))
		{
			float phi = atan2(ray.direction.x, ray.direction.z) + frame.backplateRotation;
			float2 uv = float2(phi / kTwoPi + 0.5, acos(clamp(ray.direction.y, -1.0, 1.0)) * kInvPi + frame.backplateOffset);
			found = throughput * spectrum.emission(frame.backplateColor * sampleTextureTop(frame.backplate, uv).xyz);
		}
		else if (missed)
		{
			if (frame.environmentWidth > 0u && lightReaches(frame, previousExclude, kLightIdEnvironment))
			{
				float2 uv = environmentUv(frame, ray.direction);
				float weight = previousPdf > 0.0 ? powerHeuristic(previousPdf,
					lightOdds(frame, previousCell, frame.lightGroupCount - 1u) * environmentDirectionPdf(frame, ray.origin, ray.direction, uv)) : 1.0;
				found += throughput * spectrum.emission(environmentRadiance(frame, uv)) * weight;
			}
			for (uint i = 0u; i < frame.distantCount; ++i)
			{
				PunctualLight light = frame.punctual[i];
				if (-dot(ray.direction, light.direction) <= light.cosInner || !lightReaches(frame, previousExclude, light.idAndGroup & 255u))
					continue;
				float weight = previousPdf > 0.0 ? powerHeuristic(previousPdf, lightOdds(frame, previousCell, light.idAndGroup >> 8u) * distantPdf(frame, light)) : 1.0;
				found += throughput * spectrum.emission(light.intensity) * weight;
			}
		}

		InstanceRecord instance = {};
		MaterialRecord material = {};
		MaterialCall call = {};
		float3 wo = -ray.direction;
		bool front = true;
		float sampledPower = 0.0;       // luminance the light list knows this surface by
		if (!missed)
		{
			coneWidth += coneSpread * hit.distance;
			instance = frame.instances[hit.instance];
			material = frame.materials[hit.material];
			front = dot(hit.geometricNormal, wo) > 0.0;
			float2 dx, dy;
			coneFootprint(ray.direction, hit.geometricNormal, coneWidth, hit.gradientU, hit.gradientV, dx, dy);
			if ((material.flags & kMaterialNotSampled) == 0u)
				sampledPower = luminance(material.emission);
			evaluateMaterial(frame, hit, instance, wo, front, coneWidth, dx, dy, hitSeed, rayKind, rng, material, call);
			if (uses(kFeatureSpecial) && depth == 0u && (frame.flags & kFrameIrradiance) != 0u && kindOf(material) != kKindShadowCatcher)
				showIrradiance(material);
			if (uses(kFeatureSpecial) && (material.flags & kMaterialSeenOnly) != 0u && diffuseEvents > 0u)
				material.emission = float3(0.0);
			applyClay(frame.flags & (kFrameClayWhite | kFrameClayColored), material);
			roundEdges(frame, material, front, hit, rng);
			if (uses(kFeatureStage) && frame.causticBlur > 0.0 && diffuseEvents > 0u)
				material.roughness = max(material.roughness, frame.causticBlur);
			if (uses(kFeatureStage) && afterDiffuse && (material.flags & kMaterialFakeShadow) != 0u)
			{
				// Light samples went straight through here, and so does the path that stands in for them.
				if (++walk > 64u)
					break;
				throughput *= spectrum.reflectance(material.baseColor);
				passed += hit.distance;
				ray.origin = offsetRayOrigin(hit.position, front ? -hit.geometricNormal : hit.geometricNormal);
				continue;
			}
			if (uses(kFeatureSpecial) && frame.kernel == kKernelDirectLighting && diffuseEvents > 0u && material.transmission > 0.5)
				caustic = true;
			if (uses(kFeatureStage) && kindOf(material) == kKindShadowCatcher)
			{
				float3 side = front ? hit.geometricNormal : -hit.geometricNormal;
				if (depth == 0u && catchesShadow(frame, hit.position, side, front ? hit.shadingNormal : -hit.shadingNormal, rng))
				{
					coverage = 1.0;
					firstDepth = dot(hit.position - frame.camera.position, frame.camera.forward);
					break;
				}
				if (++walk > 64u)
					break;
				ray.origin = offsetRayOrigin(hit.position, -side);
				continue;
			}
			bool inside = !front && (material.flags & kMaterialThinWall) == 0u && material.transmission > 0.0;
			if (inside && !interior.active)
				throughput *= exp(-min(absorptionOf(spectrum, material) * hit.distance, 80.0));

			if (any(material.emission > 0.0) && (front || (material.flags & kMaterialEmitFront) == 0u)
				&& lightReaches(frame, previousExclude, (instance.flags >> kInstanceLightIdShift) & 31u)
				&& !(kPhotons && shown && cast && sampledPower > 0.0 && (instance.flags & kInstanceNotSampled) == 0u))
			{
				float weight = 1.0;
				if (previousPdf > 0.0 && frame.lightCount > 0u && (instance.flags & kInstanceNotSampled) == 0u && sampledPower > 0.0)
				{
					float pdf = lightOdds(frame, previousCell, instance.lightGroup) * frame.selectTriangles * sampledPower * frame.lightPowerInverse
						* square(hit.distance + passed) / max(abs(dot(hit.geometricNormal, wo)), 1e-6);
					weight = powerHeuristic(previousPdf, pdf);
				}
				found += throughput * spectrum.emission(material.emission) * weight;
			}
		}

		if (caustic)
			found = float4(0.0);
		if (any(found != 0.0))
		{
			if (depth == 0u)
				film.add(spectrum, wavelengths, found, missed ? kAovEnvironment : kAovEmission, false);
			else if (fixedLayer != kInvalidIndex)
				film.add(spectrum, wavelengths, found, fixedLayer, depth > 1u);
			else
			{
				bool direct = depth == 1u && walk == 0u;
				film.add(spectrum, wavelengths, found * split.x, direct ? kAovDiffuseDirect : kAovDiffuseIndirect, !direct);
				film.add(spectrum, wavelengths, found * split.y, direct ? kAovReflectionDirect : kAovReflectionIndirect, !direct);
				film.add(spectrum, wavelengths, found * split.z, transmittedLayer, !direct);
			}
		}
		if (missed)
			break;

		// ---- Shading frame -------------------------------------------------------------------
		Surface surface;
		float3 smooth, t, b;
		shadingFrame(hit, material, call, front, wo, surface, smooth, t, b);
		float3 n = surface.frame.n;

		if (depth == 0u)
		{
			coverage = 1.0;
			firstDepth = dot(hit.position - frame.camera.position, frame.camera.forward);
			albedoAov = material.transmission > 0.0 ? lerp(material.baseColor, float3(1.0), material.transmission) : material.baseColor;
			// Dividing emitters by their own emission keeps them from bleeding through the denoiser.
			if (any(material.emission > 0.0) && (front || (material.flags & kMaterialEmitFront) == 0u))
				albedoAov = max(material.emission, albedoAov);
			normalAov = float4(n, hit.distance);
			film.layer(kAovUv, float4(hit.uv, 0.0, 1.0));
			film.layer(kAovPosition, float4(hit.position, 1.0));
			film.layer(kAovGeometricNormal, float4(surface.normal, 1.0));
			if (frame.cryptomatte != 0u && film.records())
			{
				addCrypto(frame.cryptoObject, pixelIndex, instance.objectId);
				addCrypto(frame.cryptoMaterial, pixelIndex, hit.material);
			}
		}
		if (uses(kFeatureSpecial) && kindOf(material) == kKindToon)
		{
			float3 drawn = shadeToon(frame, material, hit.position, surface.normal, n, wo, rng);
			film.add(spectrum, wavelengths, throughput * spectrum.emission(drawn), depth == 0u ? kAovEmission : fixedLayer != kInvalidIndex ? fixedLayer
				: split.z > 0.5 ? transmittedLayer : split.y > 0.5 ? kAovReflectionIndirect : kAovDiffuseIndirect, depth > 0u);
			break;
		}
		if (depth >= frame.maxDepth)
			break;
		// Direct lighting ends at the surface that light from the first diffuse ones reaches.
		if (uses(kFeatureSpecial) && frame.kernel == kKernelDirectLighting && diffuseEvents >= (frame.giMode == kGiDiffuse ? frame.diffuseDepth : 1u))
			break;

		bool thinWall = (material.flags & kMaterialThinWall) != 0u;
		float3 localWo = scatteringModel(frame, hit, material, call, front, wo, smooth, t, b, spectrum, wavelengths, surface);
		bool boundary = (frame.flags & kFrameSeparateGlass) == 0u && material.transmission > 0.0 && (material.flags & kMaterialThinWall) == 0u;
		if (boundary)
		{
			float outside = boundaries.outside(hit.instance, front);
			float ratio = surface.bsdf.ior / outside;
			// Exactly matched indices make the microfacet half vector singular.
			if (abs(ratio - 1.0) < 1e-5)
				ratio = 1.00001;
			surface.bsdf.eta = front ? ratio : 1.0 / ratio;
		}
		float roughness = surface.bsdf.roughness;
		// Depths per kind of event only count where they end a path before maxDepth does.
		bool diffuseOver = uses(kFeatureSpecial) && diffuseEvents >= frame.diffuseDepth, specularOver = uses(kFeatureSpecial) && specularEvents >= frame.specularDepth;

		// ---- Direct light ----------------------------------------------------------------------
		bool entersMedium = uses(kFeatureMedia) && (material.flags & kMaterialScatter) != 0u && !thinWall;
		if (depth == 0u)
			transmittedLayer = entersMedium ? kAovSubsurface : kAovRefraction;
		bool caster = kPhotons && castsCaustics(material);
		if (kPhotons && !caster)
			gatherPhotons(frame, surface, instance.lightExclude, localWo, throughput, spectrum, wavelengths, film, depth, diffuseOver, specularOver);
		if (uses(kFeatureSpecial))
		{
			previousCell = lightCell(frame, surface.position, surface.normal);
			previousExclude = instance.lightExclude;
		}
		LightSample light = sampleLight(frame, surface.position, previousCell, rng);
		if (light.pdf > 0.0 && !(caster && shown) && lightReaches(frame, previousExclude, light.id))
		{
			float3 local = surface.frame.toLocal(light.direction);
			// Light cannot reach the far side of a scattering body without entering it.
			bool blocked = local.z < 0.0 && entersMedium && !interior.active;
			BsdfValue value = surface.eval(localWo, local);
			if (uses(kFeatureSpecial))
				value.limit(diffuseOver, specularOver);
			if (!blocked && value.pdf > 0.0 && surface.consistent(light.direction, local))
			{
				float3 tint;
				float visibility = traceVisibility(frame, surface.spawn(light.direction), light.distance, rng, tint);
				if (visibility > 0.0)
				{
					float weight = light.delta ? 1.0 : powerHeuristic(light.pdf, value.pdf);
					float4 arriving = throughput * spectrum.emission(light.radiance) * (visibility / light.pdf * weight);
					if (uses(kFeatureStage) && any(tint != 1.0))
						arriving *= spectrum.reflectance(tint);
					if (uses(kFeatureSpecial) && previousCell != kNoCell && light.group < kLightGroups)
						addFloat(frame.lightWeights + previousCell * kLightGroups + light.group, luminance(light.radiance) * average(value.total()) * visibility / light.pdf);
					if (depth == 0u)
					{
						film.add(spectrum, wavelengths, arriving * value.diffuse, kAovDiffuseDirect, false);
						film.add(spectrum, wavelengths, arriving * value.glossy, kAovReflectionDirect, false);
						film.add(spectrum, wavelengths, arriving * value.transmitted, transmittedLayer, false);
					}
					else if (fixedLayer != kInvalidIndex)
						film.add(spectrum, wavelengths, arriving * value.total(), fixedLayer, true);
					else
					{
						float4 sum = arriving * value.total();
						film.add(spectrum, wavelengths, sum * split.x, kAovDiffuseIndirect, true);
						film.add(spectrum, wavelengths, sum * split.y, kAovReflectionIndirect, true);
						film.add(spectrum, wavelengths, sum * split.z, transmittedLayer, true);
					}
				}
			}
		}

		// ---- Next direction --------------------------------------------------------------------
		float3 localWi;
		if (!surface.sample(localWo, rng, localWi))
			break;
		float3 wi = normalize(surface.frame.toWorld(localWi));
		BsdfValue value = surface.eval(localWo, localWi);
		if (uses(kFeatureStage))
		{
			afterDiffuse = average(value.diffuse) > average(value.glossy) + average(value.transmitted);
			passedThrough = average(value.transmitted) > average(value.glossy);
			value.limit(diffuseOver, specularOver);
			if (afterDiffuse)
				++diffuseEvents;
			else
				++specularEvents;
		}
		if (value.pdf <= 0.0 || !surface.consistent(wi, localWi))
			break;
		float4 total = value.total();
		if (depth == 0u)
		{
			float sum = max(average(total), 1e-20);
			split = float3(average(value.diffuse), average(value.glossy), average(value.transmitted)) / sum;
		}
		throughput *= total / value.pdf;
		rayKind = average(value.diffuse) > average(value.glossy) + average(value.transmitted) ? 2u
			: average(value.transmitted) > average(value.glossy) ? 4u : 3u;
		previousPdf = value.pdf;
		if (kPhotons)
		{
			cast = caster;
			shown = shown || !caster;
		}
		if (boundary && localWi.z < 0.0 && average(value.transmitted) > 0.0)
			boundaries.crossSurface(hit.instance, front, surface.bsdf.ior);
		ray = surface.spawn(wi);
		passed = 0.0;
		// Wider lobes look at blurrier textures; the exact growth is not critical.
		coneSpread = max(coneSpread, localWi.z > 0.0 && average(value.glossy) > average(value.diffuse)
			? 0.25 * roughness * roughness : average(value.transmitted) > 0.0 ? 0.25 * roughness * roughness : 0.2);

		if (localWi.z < 0.0 && uses(kFeatureMedia) && (material.flags & kMaterialScatter) != 0u && !thinWall)
		{
			interior.active = !interior.active;
			shown = false;      // no photons are kept inside media
			if (interior.active)
			{
				float4 radius = max(spectrum.reflectance(saturate(material.mediumRadius
					/ max(max(material.mediumRadius.x, material.mediumRadius.y), max(material.mediumRadius.z, 1e-12)))), 1e-3)
					* max(max(material.mediumRadius.x, material.mediumRadius.y), max(material.mediumRadius.z, 1e-12));
				interior.sigmaT = 1.0 / radius;
				interior.albedo = spectrum.reflectance(material.mediumAlbedo);
				interior.absorption = absorptionOf(spectrum, material);
				interior.anisotropy = clamp(material.mediumAnisotropy, -0.95, 0.95);
				interior.value = interior.density = float4(1.0);
				interior.channel = wavelengths.pdf.y > 0.0 ? min(int(rng.next() * 4.0), 3) : 0;
			}
		}

		if (depth >= frame.rouletteDepth)
		{
			float survive = min(maxComponent(select(wavelengths.pdf > 0.0, throughput, float4(0.0))), 0.98);
			if (rng.next() >= survive)
				break;
			throughput /= survive;
		}
		++depth;
	}

	PathResult result;
	result.coverage = coverage;
	result.depth = firstDepth;
	result.albedo = albedoAov;
	result.normal = normalAov;
	return result;
}

[shader("raygeneration")]
void pathTraceRaygen()
{
	FrameRecord* frame = gDispatch.frame;
	uint2 pixel = DispatchRaysIndex().xy + uint2(frame.regionX, frame.regionY + gDispatch.rowOffset);
	uint pixelIndex = pixel.y * frame.width + pixel.x;
	if (frame.noiseThreshold > 0.0)
	{
		uint state = frame.adaptive[pixelIndex]++;
		if ((state & kAdaptiveConverged) != 0u)
		{
			// A pixel that is done goes on with its mean, so that everything that reads the film
			// can divide by the number of samples as before.
			repeatMean(frame, pixelIndex, state & ~kAdaptiveConverged);
			return;
		}
	}
	Rng rng = Rng::create(pixelIndex, gDispatch.sampleIndex, frame.seed);
	Film film;
	film.frame = frame;
	film.pixel = pixelIndex;
	film.sum = float3(0.0);
	float hero = rng.next();
	if (kPhotons)
		hero = photonWavelength(frame);
	float2 jitter = rng.next2();
#if SPK_PMC
	film.chained = false;
	clearParts(film);
#endif
	PathResult path = tracePath(frame, rng, film, hero, float2(pixel) + 0.5 + frame.filterRadius * float2(tentOffset(jitter.x), tentOffset(jitter.y)));
#if SPK_PMC
	keepPlainLight(film);
	frame.film[pixelIndex].w += path.coverage;
#else
	frame.film[pixelIndex] += float4(film.sum, path.coverage);
	if (frame.deepSlots > 0u && path.depth >= 0.0)
		addDeep(frame, pixelIndex, path.depth, film.sum);
#endif
	frame.albedoAov[pixelIndex] += float4(path.albedo, film.sum.y * film.sum.y);
	frame.normalAov[pixelIndex] += path.normal;
}

// Reports what lies under one pixel, for the material and focus pickers.
[shader("raygeneration")]
void pickRaygen()
{
	FrameRecord* frame = gDispatch.frame;
	float2 pixel = float2(float(frame.pickPixel & 0xffffu), float(frame.pickPixel >> 16u)) + 0.5;
	SurfacePayload hit = traceSurface(cameraRay(frame, pixel, float2(0.0)), kMaskCamera, 0u);
	PickResult result = {};
	result.distance = hit.distance;
	if (hit.distance >= 0.0)
	{
		result.position = hit.position;
		result.objectId = frame.instances[hit.instance].objectId;
		result.material = hit.material;
		result.primitive = hit.primitive;
	}
	frame.pick[0] = result;
}

#if SPK_FEATURES == 31 && SPK_KERNEL == 0

// Finds the groups of pixels whose noise is below the threshold. Runs between samples, when nothing else
// touches the film.
[shader("raygeneration")]
void adaptRaygen()
{
	FrameRecord* frame = gDispatch.frame;
	uint group = max(frame.adaptiveGroup, 1u);
	uint2 local = DispatchRaysIndex().xy * group;
	bool done = true;
	for (uint pass = 0u; pass < 2u; ++pass)
	{
		for (uint y = 0u; y < group; ++y)
			for (uint x = 0u; x < group; ++x)
			{
				uint2 at = local + uint2(x, y);
				if (at.x >= frame.regionWidth || at.y >= frame.regionHeight)
					continue;
				uint pixel = (at.y + frame.regionY) * frame.width + at.x + frame.regionX;
				if (pass == 1u)
				{
					frame.adaptive[pixel] |= kAdaptiveConverged;
					continue;
				}
				uint state = frame.adaptive[pixel];
				if ((state & kAdaptiveConverged) != 0u)
					return;     // the group stopped earlier
				float n = float(state);
				float mean = frame.film[pixel].y / n;
				float variance = max(frame.albedoAov[pixel].w / n - mean * mean, 0.0) / max(n - 1.0, 1.0);
				// Seen through a curve that compresses bright light like a display does.
				float exposed = max(mean, 0.0) * frame.adaptiveExposure;
				float error = sqrt(variance) * frame.adaptiveExposure / (2.0 * sqrt(exposed + 0.01) * (1.0 + exposed));
				done = done && error < frame.noiseThreshold;
			}
		// The second pass marks the group.
		if (pass == 1u)
			InterlockedAdd(frame.pick[1].objectId, group * group);
		if (pass == 0u && !done)
			return;
	}
}

// Turns what was found so far into probabilities, one cell per invocation.
[shader("raygeneration")]
void learnLightsRaygen()
{
	FrameRecord* frame = gDispatch.frame;
	uint first = (DispatchRaysIndex().y * DispatchRaysDimensions().x + DispatchRaysIndex().x) * kLightGroups;
	float total = 0.0;
	for (uint g = 0u; g < frame.lightGroupCount; ++g)
		total += asfloat(frame.lightWeights[first + g]);
	if (total <= 0.0)
		return;
	for (uint g = 0u; g < frame.lightGroupCount; ++g)
		frame.lightOdds[first + g] = 1.0 - frame.aiStrength
			+ frame.aiStrength * asfloat(frame.lightWeights[first + g]) / (total * max(frame.lightGroups[g].prior, 1e-9));
}

float3 rgbToXyz(float3 c)
{
	return float3(dot(float3(0.4123908, 0.3575843, 0.1804808), c), dot(float3(0.2126390, 0.7151687, 0.0721923), c),
		dot(float3(0.0193308, 0.1191948, 0.9505322), c));
}

float3 colorOfId(uint id)
{
	uint h = Rng::hash(id + 1u);
	return 0.15 + 0.85 * float3(float(h & 255u), float((h >> 8u) & 255u), float((h >> 16u) & 255u)) / 255.0;
}

// Shows what the renderer knows about the surfaces instead of their light.
[shader("raygeneration")]
void infoRaygen()
{
	FrameRecord* frame = gDispatch.frame;
	uint2 pixel = DispatchRaysIndex().xy + uint2(frame.regionX, frame.regionY + gDispatch.rowOffset);
	uint pixelIndex = pixel.y * frame.width + pixel.x;
	Rng rng = Rng::create(pixelIndex, gDispatch.sampleIndex, frame.seed);
	float2 jitter = rng.next2();
	float2 lens = frame.camera.lensRadius > 0.0 ? sampleAperture(frame.camera, rng) : float2(0.0);
	Ray ray = cameraRay(frame, float2(pixel) + 0.5 + frame.filterRadius * float2(tentOffset(jitter.x), tentOffset(jitter.y)), lens);
	uint hitSeed = rng.nextUint();
	SurfacePayload hit;
	if ((frame.flags & kFrameClipping) != 0u)
		hit = traceClipped(frame, ray, kMaskCamera, hitSeed);
	else
		hit = traceSurface(ray, kMaskCamera, hitSeed);
	if (hit.distance < 0.0)
		return;
	InstanceRecord instance = frame.instances[hit.instance];
	MaterialRecord material = frame.materials[hit.material];
	MaterialCall call = {};
	float3 wo = -ray.direction;
	bool front = dot(hit.geometricNormal, wo) > 0.0;
	float coneWidth = frame.camera.projection == kCameraPerspective ? 2.0 * frame.camera.tanHalfFovY / float(frame.height) * hit.distance
		: 2.0 * frame.camera.tanHalfFovY / float(frame.height);
	float2 dx, dy;
	coneFootprint(ray.direction, hit.geometricNormal, coneWidth, hit.gradientU, hit.gradientV, dx, dy);
	evaluateMaterial(frame, hit, instance, wo, front, coneWidth, dx, dy, hitSeed, 0u, rng, material, call);
	if ((frame.flags & kFrameInfoBump) != 0u)
		roundEdges(frame, material, front, hit, rng);
	float3 geometric = front ? hit.geometricNormal : -hit.geometricNormal;
	float3 smooth = front ? hit.shadingNormal : -hit.shadingNormal;
	float3 t, b;
	surfaceTangents(smooth, hit.gradientU, hit.gradientV, t, b);
	float3 bent = (frame.flags & kFrameInfoBump) != 0u ? applyTangentNormal(call.tangentNormal, smooth, t, b) : smooth;
	float scale = 1.0 / max(frame.infoScale, 1e-12);

	float3 c = float3(0.0);
	switch (frame.infoChannel)
	{
		case 0u: c = geometric * 0.5 + 0.5; break;
		case 1u: c = bent * 0.5 + 0.5; break;
		case 2u: c = hit.position * scale; break;
		case 3u: c = float3(saturate(dot(hit.position - frame.camera.position, frame.camera.forward) * scale)); break;
		case 4u: c = colorOfId(hit.material); break;
		case 5u: c = float3(frac(hit.uv * scale), 0.0); break;
		case 6u: c = t * 0.5 + 0.5; break;
		case 7u:
		{
			// Distance to the nearest edge in pixels.
			GeometryRecord g = frame.geometries[instance.geometry];
			float edge = 1.0;
			if (g.curveDegree == 0u && g.gridX == 0u)
			{
				float3 p0 = loadFloat3(g.positions, g.indices[3u * hit.primitive]);
				float3 p1 = loadFloat3(g.positions, g.indices[3u * hit.primitive + 1u]);
				float3 p2 = loadFloat3(g.positions, g.indices[3u * hit.primitive + 2u]);
				float3 p = hit.objectPosition;
				float size = length(hit.objectTangent) * coneWidth;
				float d = min(min(length(cross(p - p0, p1 - p0)) / length(p1 - p0), length(cross(p - p1, p2 - p1)) / length(p2 - p1)),
					length(cross(p - p2, p0 - p2)) / length(p0 - p2));
				edge = saturate(d / max(size, 1e-20) - 0.5);
			}
			c = lerp(front ? float3(0.0) : float3(0.6, 0.0, 0.0), float3(0.75) * (0.4 + 0.6 * abs(dot(hit.geometricNormal, ray.direction))), edge);
			break;
		}
		case 8u: c = smooth * 0.5 + 0.5; break;
		case 9u: c = colorOfId(instance.objectId); break;
		case 10u:
		{
			Ray probe;
			probe.origin = offsetRayOrigin(hit.position, geometric) + hit.curveOffset * geometric;
			probe.direction = normalize(Frame::fromNormal(faceViewer(bent, wo)).toWorld(cosineHemisphere(rng.next2())));
			c = float3(dot(probe.direction, geometric) > 0.0 ? traceVisibility(frame, probe, frame.aoDistance, rng) : 1.0);
			break;
		}
		case 11u: c = normalize(call.tangentNormal) * 0.5 + 0.5; break;
		case 12u: c = float3(1.0); break;       // cut-out surfaces let rays through, which averages to their opacity
		case 13u: c = float3(saturate(material.roughness)); break;
		case 14u: c = float3(material.ior * 0.5 * scale); break;
		case 15u: c = material.metallic < 1.0 && material.transmission < 1.0 ? material.baseColor * (1.0 - material.metallic) : float3(0.0); break;
		case 16u: c = lerp(material.specularColor, material.baseColor, material.metallic); break;
		case 17u: c = material.transmission * ((material.flags & kMaterialTint) != 0u ? material.baseColor : material.transmissionColor); break;
		case 18u: c = material.diffuseTransmission * material.diffuseTransmissionColor; break;
		case 19u: c = instance.color; break;
	}
	frame.film[pixelIndex] += float4(rgbToXyz(c), 1.0);
	frame.albedoAov[pixelIndex] += float4(0.0);
	frame.normalAov[pixelIndex] += float4(bent, hit.distance);
}

#endif

#if SPK_KERNEL == 1

// Direction from a light towards the casters; outside their cone nothing can be hit.
float3 aimAtCasters(FrameRecord* frame, float3 from, float2 u, out float pdf)
{
	float3 d = frame.casterCenter - from;
	float distance2 = dot(d, d), sine2 = square(frame.casterRadius) / max(distance2, 1e-20);
	float cone = sine2 < 1.0 ? sqrt(1.0 - sine2) : -1.0;
	float cosine = 1.0 - u.x * (1.0 - cone), sine = sqrt(max(0.0, 1.0 - cosine * cosine));
	pdf = 1.0 / (kTwoPi * max(1.0 - cone, 1e-7));
	return normalize(Frame::fromNormal(distance2 > 0.0 ? normalize(d) : float3(0.0, 1.0, 0.0)).toWorld(float3(sine * cos(kTwoPi * u.y), sine * sin(kTwoPi * u.y), cosine)));
}

// Sends one photon through glass and metal to the surface where it is kept.
[shader("raygeneration")]
void photonRaygen()
{
	FrameRecord* frame = gDispatch.frame;
	uint index = DispatchRaysIndex().y * DispatchRaysDimensions().x + DispatchRaysIndex().x;
	Rng rng = Rng::create(index, gDispatch.sampleIndex, frame.seed ^ 0x9d2c5680u);
	Wavelengths wavelengths = Wavelengths::sample(photonWavelength(frame));
	SpectralSampler spectrum = SpectralSampler::create(frame.spectrum, wavelengths);

	float kind = rng.next(), pick = rng.next(), coin = rng.next();
	float2 u = rng.next2(), v = rng.next2();
	Ray ray;
	float3 radiance = float3(0.0);
	float pdf = 0.0, scale = 1.0;
	bool parallel = false;
	uint lightId = kLightIdEnvironment;
	if (kind < frame.selectTriangles)
	{
		uint i = min(uint(pick * float(frame.lightCount)), frame.lightCount - 1u);
		LightTriangle light = frame.lights[i];
		if (coin >= light.aliasProbability)
			light = frame.lights[light.aliasIndex];
		float r = sqrt(u.x);
		float3 p = light.v0 + r * (1.0 - u.y) * light.e1 + r * u.y * light.e2;
		float3 n = normalize(cross(light.e1, light.e2));
		MaterialRecord material = frame.materials[light.material & 0xffffffu];
		lightId = light.material >> 24u;
		ray.direction = aimAtCasters(frame, p, v, pdf);
		float cosine = dot(n, ray.direction);
		if (cosine < 0.0 && (material.flags & kMaterialEmitFront) != 0u)
			return;
		ray.origin = offsetRayOrigin(p, cosine >= 0.0 ? n : -n);
		radiance = material.emission;
		scale = abs(cosine);
		pdf *= frame.selectTriangles * luminance(radiance) * frame.lightPowerInverse;
	}
	else if (kind < frame.selectTriangles + frame.selectPunctual)
	{
		uint i = min(uint(pick * float(frame.punctualCount)), frame.punctualCount - 1u);
		PunctualLight light = frame.punctual[i];
		if (coin >= light.aliasProbability)
			light = frame.punctual[light.aliasIndex];
		radiance = light.intensity;
		lightId = light.idAndGroup & 255u;
		if (light.type == kLightDistant)
		{
			ray.direction = -sampleSun(light, u);
			pdf = distantPdf(frame, light);
			parallel = true;
		}
		else
		{
			ray.origin = light.position;
			ray.direction = aimAtCasters(frame, light.position, v, pdf);
			scale = falloff(light, ray.direction);
			pdf *= frame.selectPunctual * light.selection;
		}
	}
	else
	{
		LightSample light = sampleEnvironment(frame, frame.casterCenter, pick, coin, u);
		ray.direction = -light.direction;
		radiance = light.radiance;
		pdf = light.pdf;
		parallel = true;
	}
	if (parallel)
	{
		float r = frame.casterRadius * sqrt(v.x);
		Frame f = Frame::fromNormal(ray.direction);
		ray.origin = frame.casterCenter - ray.direction * (frame.sceneReach * 1.01) + r * (cos(kTwoPi * v.y) * f.t + sin(kTwoPi * v.y) * f.b);
		pdf /= kPi * square(frame.casterRadius);
	}
	if (pdf <= 0.0 || all(radiance <= 0.0) || scale <= 0.0)
		return;
	float4 flux = spectrum.emission(radiance) * (scale / pdf);
	Boundaries boundaries = {};

	for (uint depth = 0u; depth <= frame.photonDepth; ++depth)
	{
		uint hitSeed = rng.nextUint();
		// Light starts at what blocks light; later it meets everything.
		uint mask = depth == 0u ? kMaskShadow : kMaskSurface;
		SurfacePayload hit;
		if ((frame.flags & kFrameClipping) != 0u)
			hit = traceClipped(frame, ray, mask, hitSeed);
		else
			hit = traceSurface(ray, mask, hitSeed);
		if (hit.distance < 0.0)
			return;
		if (frame.volumeCount > 0u)
			flux *= volumeTransmittance(frame, ray, hit.distance, rng);
		MaterialRecord material = frame.materials[hit.material];
		MaterialCall call = {};
		float3 wo = -ray.direction;
		bool front = dot(hit.geometricNormal, wo) > 0.0;
		evaluateMaterial(frame, hit, frame.instances[hit.instance], wo, front, 0.0, float2(0.0), float2(0.0), hitSeed, 6u, rng, material, call);
		applyClay(frame.flags & (kFrameClayWhite | kFrameClayColored), material);
		if (!front && (material.flags & kMaterialThinWall) == 0u && material.transmission > 0.0)
			flux *= exp(-min(absorptionOf(spectrum, material) * hit.distance, 80.0));
		if (!castsCaustics(material))
		{
			if (depth == 0u || !all(isfinite(flux)))
				return;
			PhotonRecord photon;
			photon.position = hit.position;
			photon.direction = ray.direction;
			photon.flux = flux;
			photon.single = wavelengths.pdf.y > 0.0 ? 0u : 1u;
			int3 cell = int3(floor(hit.position / (2.0 * gatherRadius(frame))));
			photon.cellX = cell.x;
			photon.cellY = cell.y;
			photon.cellZ = cell.z;
			photon.lightId = lightId;
			uint before;
			InterlockedExchange(frame.photonHeads[photonBucket(frame, cell)], index, before);
			photon.next = before;
			frame.photons[index] = photon;
			return;
		}
		Surface surface;
		float3 smooth, t, b;
		shadingFrame(hit, material, call, front, wo, surface, smooth, t, b);
		float3 localWo = scatteringModel(frame, hit, material, call, front, wo, smooth, t, b, spectrum, wavelengths, surface);
		bool boundary = (frame.flags & kFrameSeparateGlass) == 0u && material.transmission > 0.0 && (material.flags & kMaterialThinWall) == 0u;
		if (boundary)
		{
			float outside = boundaries.outside(hit.instance, front);
			float ratio = surface.bsdf.ior / outside;
			// Exactly matched indices make the microfacet half vector singular.
			if (abs(ratio - 1.0) < 1e-5)
				ratio = 1.00001;
			surface.bsdf.eta = front ? ratio : 1.0 / ratio;
		}
		float3 localWi;
		if (!surface.sample(localWo, rng, localWi))
			return;
		float3 wi = normalize(surface.frame.toWorld(localWi));
		BsdfValue value = surface.eval(localWo, localWi);
		if (value.pdf <= 0.0 || !surface.consistent(wi, localWi))
			return;
		float4 share = value.total() / value.pdf;
		float survive = min(maxComponent(select(wavelengths.pdf > 0.0, share, float4(0.0))), 1.0);
		if (rng.next() >= survive)
			return;
		flux *= share / survive;
		if (boundary && localWi.z < 0.0 && average(value.transmitted) > 0.0)
			boundaries.crossSurface(hit.instance, front, surface.bsdf.ior);
		ray = surface.spawn(wi);
	}
}

#endif

#if SPK_KERNEL == 2

// Metropolis light transport in the space of random numbers (Kelemen et al. 2002).

void splat(FrameRecord* frame, uint picture, uint pixel, float3 value)
{
	uint* target = (uint*)(frame.splats + splatPicture(frame, picture) + pixel);
	for (uint c = 0u; c < 3u; ++c)
		if (value[c] != 0.0)
			addFloat(target + c, value[c]);
}

void splatPart(FrameRecord* frame, uint aov, uint pixel, float3 value)
{
	splat(frame, 1u, pixel, value);
	if (frame.aovLayer[aov] != kInvalidIndex)
		splat(frame, 3u + 2u * frame.aovLayer[aov], pixel, value);
}

[shader("raygeneration")]
void pmcRaygen()
{
	FrameRecord* frame = gDispatch.frame;
	uint chain = DispatchRaysIndex().y * DispatchRaysDimensions().x + DispatchRaysIndex().x;
	if (chain >= frame.chainCount)
		return;
	bool measure = (gDispatch.rowOffset & kPmcMeasure) != 0u;
	bool warmup = (gDispatch.rowOffset & kPmcWarmup) != 0u;
	float* state = frame.chains + chain * kPmcStride;
	float* kept = state + kPmcNumbers;      // brightness, pixel, whether the chain has begun, light

	Rng rng = Rng::create(chain, gDispatch.sampleIndex ^ Rng::hash(gDispatch.rowOffset + 77u), frame.seed);
	Rng decision = rng;
	bool begun = kept[2] != 0.0;
	bool independent = !begun || warmup || measure || decision.next() < frame.exploration;
	rng.numbers = state;
	rng.key = decision.nextUint();
	rng.independent = independent;
	rng.index = 0u;
	rng.state = decision.nextUint();
	Rng proposal = rng;

	float hero = rng.next();
	float2 region = float2(float(frame.regionWidth), float(frame.regionHeight));
	float2 at = rng.next2() * region;
	uint2 pixel = min(uint2(at), uint2(frame.regionWidth, frame.regionHeight) - 1u) + uint2(frame.regionX, frame.regionY);
	float2 jitter = rng.next2();
	Film film;
	film.frame = frame;
	film.pixel = pixel.y * frame.width + pixel.x;
	film.sum = float3(0.0);
	film.chained = true;
	clearParts(film);
	tracePath(frame, rng, film, hero, at + float2(float(frame.regionX), float(frame.regionY)) + frame.filterRadius * float2(tentOffset(jitter.x), tentOffset(jitter.y)));

	float total = chainableBrightness(film);
	uint* sums = (uint*)(frame.chainSums + 2u * (1u + chain % (kPmcSums - 1u)));
	if (independent)
		addFloat(sums + 1, 1.0);
	if (measure)
	{
		addFloat(sums, total);
		return;
	}
	float excess = 1.0 - plainShare(frame, total);
	float brightness = total * excess;
	if (independent)
		addFloat(sums, brightness);
	float before = kept[0];
	float accept = before > 0.0 ? min(brightness / before, 1.0) : 1.0;
	bool drawsNew = !warmup && brightness > 0.0, drawsOld = !warmup && before > 0.0 && accept < 1.0;
	if (!warmup && (brightness > 0.0 || before > 0.0))
		addFloat((uint*)(frame.chainSums + 2u * kPmcSums + 1u + chain % (kPmcSums - 1u)), 1.0);
	bool accepted = decision.next() < accept;
	for (uint i = 0u; i < kAovLightCount; ++i)
	{
		if (!chainable(i))
			continue;
		float* light = kept + 3u + 3u * i;
		float3 part = film.parts[i] * excess;
		if (drawsOld)
			splatPart(frame, i, asuint(kept[1]), float3(light[0], light[1], light[2]) * ((1.0 - accept) / before));
		if (drawsNew)
			splatPart(frame, i, film.pixel, part * (accept / brightness));
		if (accepted)
		{
			light[0] = part.x;
			light[1] = part.y;
			light[2] = part.z;
		}
	}
	if (accepted)
	{
		for (uint i = 0u; i < kPmcNumbers; ++i)
			state[i] = proposal.proposal(i);
		kept[0] = brightness;
		kept[1] = asfloat(film.pixel);
	}
	kept[2] = 1.0;
}

// Mean brightness of all paths that did not depend on earlier ones.
[shader("raygeneration")]
void pmcSumRaygen()
{
	FrameRecord* frame = gDispatch.frame;
	bool measure = (gDispatch.rowOffset & kPmcMeasure) != 0u;
	float brightness = 0.0, count = 0.0, drawn = 0.0;
	for (uint i = 1u; i < kPmcSums; ++i)
	{
		drawn += frame.chainSums[2u * kPmcSums + i];
		brightness += frame.chainSums[2u * i];
		count += frame.chainSums[2u * i + 1u];
		if (measure)
			frame.chainSums[2u * i] = frame.chainSums[2u * i + 1u] = 0.0;
	}
	float mean = brightness / max(count, 1.0);
	if (measure)
		frame.chainSums[1] = 64.0 * mean;    // paths brighter than this are left to the chains
	else
	{
		frame.chainSums[0] = mean;
		frame.chainSums[2u * kPmcSums] = drawn;
	}
}

[shader("raygeneration")]
void pmcResolveRaygen()
{
	FrameRecord* frame = gDispatch.frame;
	uint2 pixel = DispatchRaysIndex().xy + uint2(frame.regionX, frame.regionY);
	uint i = pixel.y * frame.width + pixel.x;
	// Chains that have not found light yet draw nothing, so they must not count.
	float samples = float(gDispatch.rowOffset);
	float scale = samples * frame.chainSums[0] * frame.splatScale / max(frame.chainSums[2u * kPmcSums], 1.0);
	float3 light = frame.splats[i].xyz + scale * frame.splats[splatPicture(frame, 1u) + i].xyz;
	frame.film[i].xyz = light;
	uint pixels = frame.width * frame.height;
	for (uint aov = 0u; aov < kAovLightCount; ++aov)
	{
		uint layer = frame.aovLayer[aov];
		if (layer != kInvalidIndex)
			frame.aovs[layer * pixels + i].xyz = frame.splats[splatPicture(frame, 2u + 2u * layer) + i].xyz
				+ scale * frame.splats[splatPicture(frame, 3u + 2u * layer) + i].xyz;
	}
}

#endif
