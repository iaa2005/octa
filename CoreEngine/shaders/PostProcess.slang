#include "Common.slang"

// Image pipeline after the film: a spatiotemporal variance guided filter (Schied et al. 2017),
// bloom and glare, and the camera imager. Images are plain float4 arrays.

[[vk::push_constant]] ConstantBuffer<PostDispatch> gPost;

float3 xyzToRgb(float3 c)
{
	return float3(dot(float3(3.2409699, -1.5373832, -0.4986108), c), dot(float3(-0.9692436, 1.8759675, 0.0415551), c),
		dot(float3(0.0556301, -0.2039770, 1.0569715), c));
}

struct Pass
{
	PostConstants* k;
	int2 size;

	bool contains(int2 p) { return all(p >= 0) && all(p < size); }
	uint at(int2 p) { p = clamp(p, int2(0), size - 1); return uint(p.y * size.x + p.x); }

	// Light divided by this keeps texture detail out of the filter. Uncovered parts count as white.
	float3 modulation(uint i)
	{
		float coverage = saturate(k.film[i].w / k.samples);
		// The constant stands for the interface reflection, which does not scale with the albedo;
		// without it dark texture details would be washed out.
		return k.albedo[i].xyz / k.samples + (1.0 - coverage) + 0.05;
	}

	float3 light(uint i) { return max(xyzToRgb(k.film[i].xyz / k.samples), 0.0) / modulation(i); }

	float4 prepare(int2 p)
	{
		uint i = at(p);
		float3 value = light(i);
		float brightest = 0.0;
		float sum = 0.0, squares = 0.0, count = 0.0;
		float4 n = k.normal[i];
		for (int y = -2; y <= 2; ++y)
			for (int x = -2; x <= 2; ++x)
			{
				uint j = at(p + int2(x, y));
				float l = luminance(light(j));
				if ((x != 0 || y != 0) && max(abs(x), abs(y)) == 1)
					brightest = max(brightest, l);
				// Only the same surface says something about the noise here.
				if (dot(normalize(n.xyz + 1e-6), normalize(k.normal[j].xyz + 1e-6)) < 0.9 && k.film[i].w > 0.0)
					continue;
				sum += l;
				squares += l * l;
				count += 1.0;
			}
		// A pixel brighter than its whole neighbourhood is a firefly.
		float own = luminance(value);
		if (own > brightest)
			value *= brightest / max(own, 1e-6);

		float m = luminance(modulation(i));
		float mean = k.film[i].y / k.samples;
		float measured = k.samples > 1.5
			? max(k.albedo[i].w / k.samples - mean * mean, 0.0) / (k.samples - 1.0) / (m * m) : 0.0;
		float spatial = count > 1.0 ? max(squares / count - square(sum / count), 0.0) : 0.0;
		// Few samples estimate their own variance badly; trust the neighbourhood until then.
		return float4(value, lerp(max(measured, spatial), measured, saturate((k.samples - 4.0) / 12.0)));
	}

	float4 temporal(int2 p)
	{
		uint i = at(p);
		float4 current = k.source[i];
		float4 n = k.normal[i] / k.samples;
		float weight = saturate(1.0 - k.samples / 32.0);
		if (n.w <= 0.0 || weight <= 0.0 || k.film[i].w < 0.5 * k.samples || k.camera.projection != kCameraPerspective
			|| k.previousCamera.projection != kCameraPerspective)
			return current;
		float2 ndc = (float2(p) + 0.5) / float2(size) * float2(2.0, -2.0) + float2(-1.0, 1.0);
		CameraRecord c = k.camera, q = k.previousCamera;
		float3 d = normalize(c.forward + (ndc.x + c.shiftX) * c.tanHalfFovX * c.right + (ndc.y + c.shiftY) * c.tanHalfFovY * c.up);
		float3 v = c.position + n.w * d - q.position;
		float z = dot(v, q.forward);
		if (z <= 0.0)
			return current;
		float2 before = float2(dot(v, q.right) / (z * q.tanHalfFovX) - q.shiftX, dot(v, q.up) / (z * q.tanHalfFovY) - q.shiftY);
		float2 position = (before * float2(0.5, -0.5) + 0.5) * float2(size) - 0.5;
		int2 base = int2(floor(position));
		float2 f = position - float2(base);
		float expected = length(v);
		float4 sum = float4(0.0);
		float total = 0.0, samples = 0.0;
		for (int o = 0; o < 4; ++o)
		{
			int2 s = base + int2(o & 1, o >> 1);
			if (!contains(s))
				continue;
			float4 hn = k.historyNormal[at(s)];
			float length2 = length(hn.xyz);
			if (length2 <= 0.0 || abs(hn.w - expected) > 0.02 * expected || dot(hn.xyz / length2, normalize(n.xyz)) < 0.9)
				continue;
			float w = ((o & 1) != 0 ? f.x : 1.0 - f.x) * ((o >> 1) != 0 ? f.y : 1.0 - f.y);
			sum += w * k.history[at(s)];
			samples += w * length2;
			total += w;
		}
		if (total < 0.05)
			return current;
		sum /= total;
		// The history counts like that many samples; it fades out as the new view converges.
		float credit = min(samples / total, 16.0) * weight;
		float a = k.samples / (k.samples + credit);
		return float4(lerp(sum.xyz, current.xyz, a), a * a * current.w + (1.0 - a) * (1.0 - a) * sum.w);
	}

	float4 atrous(int2 p)
	{
		uint i = at(p);
		float4 center = k.source[i];
		float4 n = k.normal[i];
		bool surface = k.film[i].w > 0.0;
		float3 normal = normalize(n.xyz + 1e-6);
		float depth = n.w / k.samples;
		float gradient = 0.5 * max(abs(k.normal[at(p + int2(1, 0))].w - k.normal[at(p - int2(1, 0))].w),
			abs(k.normal[at(p + int2(0, 1))].w - k.normal[at(p - int2(0, 1))].w)) / k.samples;
		// Blurred variance is a steadier guide than the raw one.
		float variance = 0.0;
		const float gauss[2] = { 0.5, 0.25 };
		for (int y = -1; y <= 1; ++y)
			for (int x = -1; x <= 1; ++x)
				variance += gauss[abs(x)] * gauss[abs(y)] * k.source[at(p + int2(x, y))].w;
		float sigma = 4.0 * sqrt(max(variance, 0.0)) + 1e-4;
		float own = luminance(center.xyz);

		const float kernel[3] = { 0.375, 0.25, 0.0625 };
		float3 sum = float3(0.0);
		float sumVariance = 0.0, total = 0.0;
		// Pixels on geometric edges blend several normals and match none of their neighbours.
		// They fall back to the direct neighbourhood, guided by colour alone.
		float4 loose = float4(0.0);
		float looseTotal = 0.0;
		for (int y = -2; y <= 2; ++y)
			for (int x = -2; x <= 2; ++x)
			{
				int2 q = p + int2(x, y) * int(k.step);
				if (!contains(q))
					continue;
				uint j = at(q);
				if ((k.film[j].w > 0.0) != surface)
					continue;
				float4 value = k.source[j];
				float w = kernel[abs(x)] * kernel[abs(y)] * exp(-abs(luminance(value.xyz) - own) / sigma);
				if (k.step == 1u && max(abs(x), abs(y)) <= 1)
				{
					loose += float4(w * value.xyz, w * w * value.w);
					looseTotal += w;
				}
				if (surface)
				{
					float4 m = k.normal[j];
					w *= pow(max(dot(normal, normalize(m.xyz + 1e-6)), 0.0), 128.0);
					w *= exp(-abs(m.w / k.samples - depth) / (gradient * float(k.step) * length(float2(float(x), float(y))) + 1e-3 * depth + 1e-6));
				}
				sum += w * value.xyz;
				sumVariance += w * w * value.w;
				total += w;
			}
		if (k.step == 1u && total < 0.3)
		{
			sum += (0.3 - total) * loose.xyz;
			sumVariance += square(0.3 - total) * loose.w;
			total += (0.3 - total) * looseTotal;
		}
		return total > 0.0 ? float4(sum / total, sumVariance / (total * total)) : center;
	}

	// What is bright enough to be spread.
	float4 bright(float4 value)
	{
		return k.glowCutoff > 0.0 ? value * smoothstep(0.7 * k.glowCutoff, 1.1 * k.glowCutoff, max(max(value.x, value.y), value.z)) : value;
	}

	float4 sampleSource(float2 uv) { return sampleLevel(k.source, uv); }

	float4 sampleLevel(float4* level, float2 uv)
	{
		int2 size2 = int2(int(k.sourceWidth), int(k.sourceHeight));
		float2 x = uv * float2(size2) - 0.5;
		int2 base = int2(floor(x));
		float2 f = x - float2(base);
		float4 r = float4(0.0);
		for (int o = 0; o < 4; ++o)
		{
			int2 s = clamp(base + int2(o & 1, o >> 1), int2(0), size2 - 1);
			float4 value = level[s.y * size2.x + s.x];
			if (k.mode == kPostDown)
				value = bright(value);
			r += ((o & 1) != 0 ? f.x : 1.0 - f.x) * ((o >> 1) != 0 ? f.y : 1.0 - f.y) * value;
		}
		return r;
	}

	// Tent of twice the target pixel, used in both directions of the pyramid.
	float4 tent(int2 p)
	{
		float2 texel = 1.0 / float2(size);
		float2 uv = (float2(p) + 0.5) * texel;
		float2 o = k.mode == kPostDown ? 0.5 * texel : 1.0 / float2(float(k.sourceWidth), float(k.sourceHeight));
		float4 r = 4.0 * sampleSource(uv);
		for (int i = 0; i < 4; ++i)
		{
			float s = (i & 1) != 0 ? 1.0 : -1.0;
			r += 2.0 * sampleSource(uv + (i < 2 ? float2(s * o.x, 0.0) : float2(0.0, s * o.y)));
			r += sampleSource(uv + float2(s * o.x, i < 2 ? o.y : -o.y));
		}
		return r / 16.0;
	}

	float4 streak(int2 p)
	{
		float4 sum = float4(0.0);
		float total = 0.0;
		for (int i = 0; i < 4; ++i)
		{
			float w = pow(0.92, float(i) * float(k.step));
			float2 q = float2(p) + float(i) * float(k.step) * float2(k.directionX, k.directionY);
			sum += w * sampleSource((q + 0.5) / float2(size));
			total += w;
		}
		return sum / total;
	}

	float3 lookup(float3 c)
	{
		float last = float(k.lutSize - 1u);
		float3 x = saturate(c) * last;
		int3 base = min(int3(x), int3(int(k.lutSize) - 2));
		float3 f = x - float3(base);
		float3 r = float3(0.0);
		for (int o = 0; o < 8; ++o)
		{
			int3 s = base + int3(o & 1, (o >> 1) & 1, o >> 2);
			float3 w = float3((o & 1) != 0 ? f.x : 1.0 - f.x, (o & 2) != 0 ? f.y : 1.0 - f.y, (o & 4) != 0 ? f.z : 1.0 - f.z);
			r += w.x * w.y * w.z * k.lut[(s.z * int(k.lutSize) + s.y) * int(k.lutSize) + s.x].xyz;
		}
		return r;
	}

	float filmCurve(float x)
	{
		float t = sqrt(saturate(x)) * 20.0;
		uint i = min(uint(t), 19u);
		return lerp(k.filmCurve[i >> 2u][i & 3u], k.filmCurve[(i + 1u) >> 2u][(i + 1u) & 3u], t - float(i));
	}

	float4 imager(int2 p)
	{
		uint i = at(p);
		float4 value = k.source[i];
		float3 c = value.xyz;
		float3 glow = k.glowStrength > 0.0 ? k.glowStrength * k.glow[i].xyz : float3(0.0);
		if (k.veilStrength > 0.0)
		{
			// The mean of the coarsest level, a few dozen values.
			float3 sum = float3(0.0);
			uint count = k.sourceWidth * k.sourceHeight;
			for (uint j = 0u; j < count; ++j)
				sum += k.veil[j].xyz;
			glow += k.veilStrength / float(max(count, 1u)) * sum;
		}
		if (k.bloomStrength > 0.0)
			c += k.bloomStrength * (k.bloom[i].xyz - bright(float4(c, 0.0)).xyz);
		if (k.glareStrength > 0.0)
			c = lerp(c, k.glare[i].xyz, k.glareStrength);
		c = (c + glow) * (k.whiteBalance.xyz * k.whiteBalance.w);
		if (k.vignetting > 0.0)
		{
			// Natural cos^4 falloff, reaching 45 degrees in the corners at full strength.
			float2 q = (float2(p) + 0.5) / float2(size) * 2.0 - 1.0;
			float cosine2 = 1.0 / (1.0 + 0.5 * dot(q, q));
			c *= lerp(1.0, cosine2 * cosine2, k.vignetting);
		}
		if (k.highlightCompression > 0.0)
		{
			// As measured on pictures of OctaneRender: dark parts stay, and light levels off.
			const float a = 2.0 * k.highlightCompression / (1.0 + k.highlightCompression);
			c /= sqrt(1.0 + a * c * c);
		}
		if (k.saturateToWhite > 0.0)
		{
			// Channels that would leave the range spill into the others.
			float peak = max(max(c.x, c.y), c.z), l = luminance(c);
			c = lerp(c, float3(max(l, 0.0)), k.saturateToWhite * smoothstep(0.5, 4.0, peak));
		}
		if (k.filmStock != 0u || k.linearResponse != 0u)
		{
			// The curve gives what the screen shows; the output is linear, so the view transform is undone.
			if (k.filmStock == 0u)
				c = pow(max(c, 0.0), 1.0 / k.filmGamma);
			else
			{
				c *= k.filmExposure;
				if (k.filmGammaFirst != 0u)
					c = pow(max(c, 0.0), 1.0 / k.filmGamma);
				c = float3(filmCurve(c.x), filmCurve(c.y), filmCurve(c.z));
				if (k.filmGammaFirst == 0u)
					c = pow(c, 1.0 / k.filmGamma);
			}
			c = select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4));
		}
		if (k.contrast != 1.0)
			c = 0.18 * pow(max(c, 0.0) / 0.18, k.contrast);
		// A neutral imager passes negative noise on, so averages stay correct.
		if (k.saturation != 1.0)
			c = max(lerp(float3(luminance(c)), c, k.saturation), 0.0);
		if (k.lutSize > 1u)
			c = lerp(c, lookup(c), k.lutStrength);
		if (k.gamma != 1.0)
			c = pow(max(c, 0.0), 1.0 / k.gamma);
		return float4(c, value.w);
	}
};

[shader("compute")]
[numthreads(8, 8, 1)]
void postProcess(uint3 id : SV_DispatchThreadID)
{
	PostConstants* k = gPost.constants;
	if (id.x >= k.width || id.y >= k.height)
		return;
	Pass pass;
	pass.k = k;
	pass.size = int2(int(k.width), int(k.height));
	int2 p = int2(id.xy);
	uint i = pass.at(p);
	float4 result = float4(0.0);
	switch (k.mode)
	{
		case kPostPrepare: result = pass.prepare(p); break;
		case kPostTemporal: result = pass.temporal(p); break;
		case kPostAtrous: result = pass.atrous(p); break;
		case kPostRemodulate: result = float4(k.source[i].xyz * pass.modulation(i), k.film[i].w / k.samples); break;
		case kPostResolve: result = float4(xyzToRgb(k.film[i].xyz / k.samples), k.film[i].w / k.samples); break;
		case kPostDown: result = pass.tent(p); break;
		case kPostUp: result = k.share < 0.0 ? pass.tent(p) + (k.bloom != nullptr ? k.bloom[i] : float4(0.0)) : lerp(pass.tent(p), pass.bright(k.bloom[i]), k.share); break;
		case kPostStreak: result = pass.streak(p); break;
		case kPostImager: result = pass.imager(p); break;
		case kPostSurround:
		{
			// The picture around may be from a moment when it was drawn smaller.
			bool inside = all(id.xy >= uint2(k.regionX, k.regionY)) && all(id.xy < uint2(k.regionX + k.regionWidth, k.regionY + k.regionHeight));
			uint2 from = min(uint2((float2(id.xy) + 0.5) * float2(k.sourceWidth, k.sourceHeight) / float2(k.width, k.height)), uint2(k.sourceWidth, k.sourceHeight) - 1u);
			result = inside ? k.source[i] : k.history[from.y * k.sourceWidth + from.x];
			break;
		}
		case kPostNormals:
		{
			float4 n = k.normal[i];
			float l = length(n.xyz);
			result = float4(l > 0.0 ? n.xyz * (k.samples / l) : float3(0.0), n.w / k.samples);
			break;
		}
	}
	k.target[i] = result;
}
