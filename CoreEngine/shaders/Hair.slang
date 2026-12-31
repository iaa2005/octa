#pragma once
#include "Bsdf.slang"

// Light scattering of a hair fibre with Marschner's lobes: reflection (R), transmission (TT),
// one internal reflection (TRT) and the energy of all the others. Longitudinal lobes after
// d'Eon et al. 2011, azimuthal ones after Chiang et al. 2016.
//
// In the shading frame x runs along the hair towards the tip and z is the surface normal.

float besselI0(float x)
{
	float value = 0.0, power = 1.0, factorial = 1.0, scale = 1.0;
	for (int i = 0; i < 10; ++i)
	{
		if (i > 1)
			factorial *= float(i);
		value += power / (scale * square(factorial));
		power *= x * x;
		scale *= 4.0;
	}
	return value;
}

float logBesselI0(float x)
{
	return x > 12.0 ? x + 0.5 * (-log(kTwoPi) + log(1.0 / x) + 1.0 / (8.0 * x)) : log(besselI0(x));
}

float longitudinal(float cosI, float cosO, float sinI, float sinO, float v)
{
	float a = cosI * cosO / v, b = sinI * sinO / v;
	if (v <= 0.1)
		return exp(logBesselI0(a) - b - 1.0 / v + 0.6931 + log(1.0 / (2.0 * v)));
	return exp(-b) * besselI0(a) / (0.5 * (exp(1.0 / v) - exp(-1.0 / v)) * 2.0 * v);
}

float logisticCdf(float x, float s) { return 1.0 / (1.0 + exp(-x / s)); }

// Logistic distribution cut to [-pi, pi].
float azimuthal(float phi, float s)
{
	phi -= kTwoPi * round(phi / kTwoPi);
	float e = exp(-abs(phi) / s);
	return e / (s * square(1.0 + e)) / (logisticCdf(kPi, s) - logisticCdf(-kPi, s));
}

float sampleAzimuthal(float u, float s)
{
	float k = logisticCdf(kPi, s) - logisticCdf(-kPi, s);
	return clamp(-s * log(max(1.0 / max(u * k + logisticCdf(-kPi, s), 1e-9) - 1.0, 1e-9)), -kPi, kPi);
}

struct HairBsdf
{
	float4 absorption;      // per hair radius
	float4 tint;            // of the first reflection
	float ior;
	float4 variance;        // of the longitudinal lobes
	float scale;            // of the azimuthal ones
	float tilt;             // of the cuticle scales

	static HairBsdf create(float roughness, float azimuthalRoughness, float ior, float tilt)
	{
		HairBsdf h;
		float m = max(roughness, 0.05), n = max(azimuthalRoughness, 0.05);
		float v = square(0.726 * m + 0.812 * m * m + 3.7 * pow(m, 20.0));
		h.variance = float4(v, 0.25 * v, 4.0 * v, 4.0 * v);
		h.scale = 0.626657069 * (0.265 * n + 1.194 * n * n + 5.372 * pow(n, 22.0));
		h.ior = ior;
		h.tilt = tilt;
		return h;
	}

	// Absorption that gives hair of the wanted colour under multiple scattering.
	static float4 absorptionOfColor(float4 color, float azimuthalRoughness)
	{
		float n = max(azimuthalRoughness, 0.05), n2 = n * n;
		float4 a = log(clamp(color, 1e-4, 0.9999)) / (5.969 - 0.215 * n + 2.532 * n2 - 10.73 * n2 * n + 5.574 * n2 * n2 + 0.245 * n2 * n2 * n);
		return a * a;
	}

	void attenuation(float cosO, float h, float4 transmittance, out float4 a0, out float4 a1, out float4 a2, out float4 a3)
	{
		float cosGamma = sqrt(max(0.0, 1.0 - h * h));
		float f = fresnelDielectric(cosO * cosGamma, ior);
		a0 = float4(f);
		a1 = square(1.0 - f) * transmittance;
		a2 = a1 * transmittance * f;
		a3 = a2 * f * transmittance / max(1.0 - transmittance * f, 1e-4);
		a0 *= tint;
	}

	struct Setup
	{
		float sinO, cosO, phiO, gammaO, gammaT;
		float4 a0, a1, a2, a3;
		float4 choice;      // probability of each lobe
	};

	Setup setup(float3 wo)
	{
		Setup s;
		s.sinO = clamp(wo.x, -0.9999, 0.9999);
		s.cosO = sqrt(1.0 - s.sinO * s.sinO);
		s.phiO = atan2(wo.z, wo.y);
		float h = clamp(-wo.y / max(s.cosO, 1e-6), -0.9999, 0.9999);
		s.gammaO = asin(h);
		float bent = sqrt(max(ior * ior - s.sinO * s.sinO, 1e-6)) / s.cosO;
		float sinT = clamp(h / bent, -1.0, 1.0);
		s.gammaT = asin(sinT);
		float cosThetaT = sqrt(1.0 - square(s.sinO / ior));
		float4 transmittance = exp(-min(absorption * (2.0 * sqrt(1.0 - sinT * sinT) / cosThetaT), 80.0));
		attenuation(s.cosO, h, transmittance, s.a0, s.a1, s.a2, s.a3);
		s.choice = float4(average(s.a0), average(s.a1), average(s.a2), average(s.a3));
		s.choice /= max(dot(s.choice, float4(1.0)), 1e-6);
		return s;
	}

	// Scales tilt the lobes by a, -a/2 and -3a/2 (written for the outgoing side).
	void tilted(Setup s, uint p, out float sine, out float cosine)
	{
		float angle = p == 0u ? 2.0 * tilt : p == 1u ? -tilt : p == 2u ? -4.0 * tilt : 0.0;
		float c = cos(angle), k = sin(angle);
		sine = s.sinO * c - s.cosO * k;
		cosine = abs(s.cosO * c + s.sinO * k);
	}

	float exitAngle(Setup s, uint p) { return 2.0 * float(p) * s.gammaT - 2.0 * s.gammaO + float(p) * kPi; }

	// Values include the cosine at the fibre, as those of Bsdf.eval().
	BsdfValue eval(float3 wo, float3 wi)
	{
		BsdfValue r;
		Setup s = setup(wo);
		float sinI = clamp(wi.x, -0.9999, 0.9999), cosI = sqrt(1.0 - sinI * sinI);
		float phi = atan2(wi.z, wi.y) - s.phiO;
		float sine, cosine;
		tilted(s, 0u, sine, cosine);
		float lobe = longitudinal(cosI, cosine, sinI, sine, variance.x) * azimuthal(phi - exitAngle(s, 0u), scale);
		r.glossy = s.a0 * lobe;
		r.pdf = s.choice.x * lobe;
		tilted(s, 1u, sine, cosine);
		lobe = longitudinal(cosI, cosine, sinI, sine, variance.y) * azimuthal(phi - exitAngle(s, 1u), scale);
		r.diffuse = s.a1 * lobe;
		r.pdf += s.choice.y * lobe;
		tilted(s, 2u, sine, cosine);
		lobe = longitudinal(cosI, cosine, sinI, sine, variance.z) * azimuthal(phi - exitAngle(s, 2u), scale);
		r.diffuse += s.a2 * lobe;
		r.pdf += s.choice.z * lobe;
		lobe = longitudinal(cosI, s.cosO, sinI, s.sinO, variance.w) / kTwoPi;
		r.diffuse += s.a3 * lobe;
		r.pdf += s.choice.w * lobe;
		r.transmitted = float4(0.0);
		return r;
	}

	bool sample(float3 wo, inout Rng rng, out float3 wi)
	{
		Setup s = setup(wo);
		float pick = rng.next();
		uint p = 0u;
		while (p < 3u && pick >= s.choice[p])
			pick -= s.choice[p++];
		float sine, cosine;
		tilted(s, p, sine, cosine);
		float v = variance[p];
		float u = max(rng.next(), 1e-5);
		float c = 1.0 + v * log(u + (1.0 - u) * exp(-2.0 / v));
		float k = sqrt(max(0.0, 1.0 - c * c)) * cos(kTwoPi * rng.next());
		float sinI = clamp(-c * sine + k * cosine, -1.0, 1.0);
		float cosI = sqrt(1.0 - sinI * sinI);
		float around = rng.next();
		float phi = s.phiO + (p < 3u ? exitAngle(s, p) + sampleAzimuthal(around, scale) : kTwoPi * around);
		wi = float3(sinI, cosI * cos(phi), cosI * sin(phi));
		return true;
	}
};
