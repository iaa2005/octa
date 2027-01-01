#pragma once
#include "SharedTypes.h"

#ifndef SPK_PMC
#define SPK_PMC 0
#endif

static const float kPi = 3.14159265358979323846;
static const float kInvPi = 0.31830988618379067154;
static const float kTwoPi = 6.28318530717958647693;
static const float kInfinity = 1e30;

// For slab tests. Rays along an axis divide by zero, which not every driver takes for infinity.
float3 inverseDirection(float3 d) { return 1.0 / select(abs(d) < 1e-20, float3(1e-20), d); }

float square(float x) { return x * x; }
float average(float4 v) { return dot(v, float4(0.25)); }
float maxComponent(float4 v) { return max(max(v.x, v.y), max(v.z, v.w)); }
float luminance(float3 c) { return dot(c, float3(0.2126390, 0.7151687, 0.0721923)); }

// PCG32 stream (O'Neill 2014), one independent stream per pixel and sample.
struct Rng
{
	uint state;
#if SPK_PMC
	// Paths of a Metropolis chain read the numbers of the chain, slightly changed or drawn anew.
	float* numbers;
	uint key;
	uint index;             // kPmcNumbers and above: ordinary numbers
	bool independent;

	float proposal(uint i)
	{
		uint h = hash(key ^ hash(i));
		float fresh = float(h >> 8u) * (1.0 / 16777216.0);
		if (independent)
			return fresh;
		float step = 0.015625 * exp(-2.7725887 * fresh);        // 1/64 down to 1/1024
		return frac(numbers[i] + ((h & 1u) != 0u ? step : -step) + 1.0);
	}
#endif

	static uint hash(uint v)
	{
		uint s = v * 747796405u + 2891336453u;
		uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
		return (w >> 22u) ^ w;
	}

	static Rng create(uint pixel, uint sampleIndex, uint seed)
	{
		Rng r;
		r.state = hash(pixel ^ hash(sampleIndex ^ hash(seed)));
#if SPK_PMC
		r.numbers = nullptr;
		r.key = 0u;
		r.index = kPmcNumbers;
		r.independent = true;
#endif
		return r;
	}

	[mutating] uint nextUint()
	{
		state = state * 747796405u + 2891336453u;
		uint w = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
		return (w >> 22u) ^ w;
	}

	// Uniform in [0, 1).
	[mutating] float next()
	{
#if SPK_PMC
		if (index < kPmcNumbers)
			return min(proposal(index++), 0.99999994);
#endif
		return float(nextUint() >> 8u) * (1.0 / 16777216.0);
	}
	[mutating] float2 next2() { float a = next(); return float2(a, next()); }
};

struct Frame
{
	float3 t, b, n;

	// Duff et al. 2017, continuous everywhere except across n.z = 0.
	static Frame fromNormal(float3 n)
	{
		float s = n.z >= 0.0 ? 1.0 : -1.0;
		float a = -1.0 / (s + n.z);
		float c = n.x * n.y * a;
		Frame f;
		f.t = float3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
		f.b = float3(c, s + n.y * n.y * a, -n.y);
		f.n = n;
		return f;
	}

	float3 toLocal(float3 v) { return float3(dot(v, t), dot(v, b), dot(v, n)); }
	float3 toWorld(float3 v) { return t * v.x + b * v.y + n * v.z; }
};

float3 cosineHemisphere(float2 u)
{
	float r = sqrt(u.x);
	float phi = kTwoPi * u.y;
	return float3(r * cos(phi), r * sin(phi), sqrt(max(0.0, 1.0 - u.x)));
}

float powerHeuristic(float a, float b)
{
	// Scaled first so that very peaked densities do not overflow when squared.
	if (a <= 0.0)
		return 0.0;
	float r = b / a;
	return 1.0 / (1.0 + r * r);
}

// Waechter and Binder, "A Fast and Robust Method for Avoiding Self-Intersection".
float3 offsetRayOrigin(float3 p, float3 n)
{
	const float origin = 1.0 / 32.0;
	const float floatScale = 1.0 / 65536.0;
	const float intScale = 256.0;
	int3 o = int3(intScale * n);
	float3 q = asfloat(asint(p) + select(p < 0.0, -o, o));
	return select(abs(p) < origin, p + floatScale * n, q);
}
