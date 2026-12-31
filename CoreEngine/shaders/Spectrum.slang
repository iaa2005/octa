#pragma once
#include "Common.slang"

// Hero wavelength sampling (Wilkie et al. 2014) over 380-780 nm. Four wavelengths are
// stratified and drawn from p(l) ~ sech^2(0.0072 (l - 538)), which follows the combined
// response of the eye and keeps colour noise low.
static const float kLambdaMin = 380.0;
static const float kLambdaMax = 780.0;
static const float kLambdaStep = 5.0;

struct Wavelengths
{
	float4 lambda;
	float4 pdf;

	static Wavelengths sample(float u)
	{
		const float a = 0.0072;
		const float center = 538.0;
		const float lo = tanh(a * (kLambdaMin - center));
		const float hi = tanh(a * (kLambdaMax - center));
		float4 s = frac(u + float4(0.0, 0.25, 0.5, 0.75));
		float4 t = lerp(float4(lo), float4(hi), s);
		Wavelengths w;
		// atanh(t) written out; the density follows from 1 - t^2 = sech^2.
		w.lambda = clamp(center + 0.5 / a * log((1.0 + t) / (1.0 - t)), kLambdaMin, kLambdaMax);
		w.pdf = a / (hi - lo) * (1.0 - t * t);
		return w;
	}

	// After a wavelength dependent direction only the hero wavelength can continue. Its
	// density is divided by four because the estimator still averages four terms.
	[mutating] void terminateSecondary()
	{
		if (pdf.y == 0.0)
			return;
		pdf = float4(pdf.x * 0.25, 0.0, 0.0, 0.0);
	}
};

struct SpectralSampler
{
	// Table rows interpolated at the four wavelengths.
	float4 x, y, z, illuminant;
	float4 red, green, blue;

	static SpectralSampler create(SpectralNode* nodes, Wavelengths w)
	{
		SpectralSampler s;
		for (int i = 0; i < 4; ++i)
		{
			float position = (w.lambda[i] - kLambdaMin) / kLambdaStep;
			uint index = min(uint(position), kSpectralNodeCount - 2u);
			float f = position - float(index);
			SpectralNode a = nodes[index];
			SpectralNode b = nodes[index + 1u];
			float4 c = lerp(a.cmfAndIlluminant, b.cmfAndIlluminant, f);
			float4 r = lerp(a.basis, b.basis, f);
			s.x[i] = c.x; s.y[i] = c.y; s.z[i] = c.z; s.illuminant[i] = c.w;
			s.red[i] = r.x; s.green[i] = r.y; s.blue[i] = r.z;
		}
		return s;
	}

	float4 reflectance(float3 rgb)
	{
		rgb = saturate(rgb);
		return rgb.x * red + rgb.y * green + rgb.z * blue;
	}

	// RGB light: (1, 1, 1) is D65 at unit luminance.
	float4 emission(float3 rgb)
	{
		rgb = max(rgb, 0.0);
		return (rgb.x * red + rgb.y * green + rgb.z * blue) * illuminant;
	}

	float3 toXyz(float4 radiance, Wavelengths w)
	{
		float4 v = select(w.pdf > 0.0, radiance / max(w.pdf, 1e-20), float4(0.0));
		return 0.25 * float3(dot(v, x), dot(v, y), dot(v, z));
	}
};

// Two-term Cauchy equation anchored so that ior(587.6 nm) equals the user value.
float cauchyIor(float iorD, float b, float lambdaNm)
{
	float um = lambdaNm * 1e-3;
	return max(iorD + b * (1.0 / (um * um) - 1.0 / (0.5876 * 0.5876)), 1.0001);
}
