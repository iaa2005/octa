struct OslGlobals
{
	float3 P, N, Ng, I;
	float u, v;
	float3 dPdu, dPdv;
	float time;
};

OslGlobals osl_globals(GraphContext c)
{
	OslGlobals g;
	g.P = c.objectPosition;
	g.N = c.normal;
	g.Ng = c.geometricNormal;
	g.I = -c.view;
	g.u = c.uv.x;
	g.v = c.uv.y;
	float2 du = float2(dot(c.gradientU, c.tangent), dot(c.gradientU, c.bitangent));
	float2 dv = float2(dot(c.gradientV, c.tangent), dot(c.gradientV, c.bitangent));
	float det = du.x * dv.y - du.y * dv.x;
	g.dPdu = abs(det) < 1e-12 ? c.objectTangent : (dv.y * c.objectTangent - dv.x * c.objectBitangent) / det;
	g.dPdv = abs(det) < 1e-12 ? c.objectBitangent : (du.x * c.objectBitangent - du.y * c.objectTangent) / det;
	g.time = 0.0;
	return g;
}

struct osl_Sdf { float dist; };
osl_Sdf osl_default() { osl_Sdf d; d.dist = 1e30; return d; }

float3 osl_texture(uint texture, float u, float v)
{
	return texture == kInvalidIndex ? float3(0.0) : sampleTextureTop(texture, float2(u, v)).xyz;
}

int osl_div(int x, int y) { return y == 0 ? 0 : x / y; }
float osl_div(float x, float y) { return y == 0.0 ? 0.0 : x / y; }
int osl_rem(int x, int y) { return y == 0 ? 0 : x % y; }
float osl_rem(float x, float y) { return y == 0.0 ? 0.0 : x - trunc(x / y) * y; }
float osl_mod(float x, float y) { return y == 0.0 ? 0.0 : x - floor(x / y) * y; }
float osl_sqrt(float x) { return sqrt(max(0.0, x)); }
float osl_inversesqrt(float x) { return x > 0.0 ? rsqrt(x) : 0.0; }
float osl_log(float x) { return x > 0.0 ? log(x) : 0.0; }
float osl_log2(float x) { return x > 0.0 ? log2(x) : 0.0; }
float osl_log10(float x) { return x > 0.0 ? log10(x) : 0.0; }
float osl_cbrt(float x) { return sign(x) * pow(abs(x), 1.0 / 3.0); }
float osl_hypot(float x, float y) { return sqrt(x*x + y*y); }
float osl_linearstep(float a, float b, float x) { return saturate(osl_div(x - a, b - a)); }

float osl_pow(float x, float y)
{
	if ((x < 0.0 && trunc(y) != y) || (x == 0.0 && y < 0.0))
		return 0.0;
	float r = pow(abs(x), y);
	return x < 0.0 && fmod(abs(y), 2.0) == 1.0 ? -r : r;
}

float3 osl_div(float3 a, float3 b)
{
	return float3(osl_div(a.x, b.x), osl_div(a.y, b.y), osl_div(a.z, b.z));
}

float3 osl_rem(float3 a, float3 b)
{
	return float3(osl_rem(a.x, b.x), osl_rem(a.y, b.y), osl_rem(a.z, b.z));
}

float3 osl_mod(float3 a, float3 b)
{
	return float3(osl_mod(a.x, b.x), osl_mod(a.y, b.y), osl_mod(a.z, b.z));
}

float3 osl_sqrt(float3 a)
{
	return float3(osl_sqrt(a.x), osl_sqrt(a.y), osl_sqrt(a.z));
}

float3 osl_inversesqrt(float3 a)
{
	return float3(osl_inversesqrt(a.x), osl_inversesqrt(a.y), osl_inversesqrt(a.z));
}

float3 osl_log(float3 a)
{
	return float3(osl_log(a.x), osl_log(a.y), osl_log(a.z));
}

float3 osl_log2(float3 a)
{
	return float3(osl_log2(a.x), osl_log2(a.y), osl_log2(a.z));
}

float3 osl_log10(float3 a)
{
	return float3(osl_log10(a.x), osl_log10(a.y), osl_log10(a.z));
}

float3 osl_cbrt(float3 a)
{
	return float3(osl_cbrt(a.x), osl_cbrt(a.y), osl_cbrt(a.z));
}

float3 osl_hypot(float3 a, float3 b)
{
	return float3(osl_hypot(a.x, b.x), osl_hypot(a.y, b.y), osl_hypot(a.z, b.z));
}

float3 osl_linearstep(float3 a, float3 b, float3 c)
{
	return float3(osl_linearstep(a.x, b.x, c.x), osl_linearstep(a.y, b.y, c.y), osl_linearstep(a.z, b.z, c.z));
}

float3 osl_pow(float3 a, float3 b)
{
	return float3(osl_pow(a.x, b.x), osl_pow(a.y, b.y), osl_pow(a.z, b.z));
}

int osl_assignDiv(inout int x, int y) { x = osl_div(x, y); return x; }
float osl_assignDiv(inout float x, float y) { x = osl_div(x, y); return x; }
float3 osl_assignDiv(inout float3 x, float3 y) { x = osl_div(x, y); return x; }

float3 osl_rotate(float3 p, float angle, float3 a, float3 b)
{
	float3 axis = normalize(b - a);
	float3 d = p - a;
	return a + d * cos(angle) + cross(axis, d) * sin(angle) + axis * dot(axis, d) * (1.0 - cos(angle));
}

float3 osl_hue(float h)
{
	return saturate(abs(frac(h + float3(0.0, 2.0/3.0, 1.0/3.0)) * 6.0 - 3.0) - 1.0);
}

float3 osl_hsv(float h, float s, float v) { return v * lerp(float3(1), osl_hue(h), s); }
float3 osl_hsl(float h, float s, float l) { return l + (osl_hue(h) - 0.5) * s * (1.0 - abs(2.0*l - 1.0)); }

float osl_spline<let N : int>(float x, float knots[N], int mode)
{
	float u = saturate(x) * float(mode == 2 ? N - 3 : N - 1);
	int i = min(int(u), mode == 2 ? N - 4 : N - 2);
	float f = u - float(i);
	if (mode == 0)
		return knots[int(u)];
	if (mode == 1)
		return lerp(knots[i], knots[i + 1], f);
	float a = knots[i], b = knots[i + 1], c = knots[i + 2], d = knots[i + 3];
	return b + 0.5*f*((c-a) + f*((2*a-5*b+4*c-d) + f*(3*(b-c)+d-a)));
}

float3 osl_spline<let N : int>(float x, float3 knots[N], int mode)
{
	float u = saturate(x) * float(mode == 2 ? N - 3 : N - 1);
	int i = min(int(u), mode == 2 ? N - 4 : N - 2);
	float f = u - float(i);
	if (mode == 0)
		return knots[int(u)];
	if (mode == 1)
		return lerp(knots[i], knots[i + 1], f);
	float3 a = knots[i], b = knots[i + 1], c = knots[i + 2], d = knots[i + 3];
	return b + 0.5*f*((c-a) + f*((2*a-5*b+4*c-d) + f*(3*(b-c)+d-a)));
}

uint osl_hash(float4 p)
{
	uint4 v = asuint(p);
	return Rng::hash(v.x ^ Rng::hash(v.y ^ Rng::hash(v.z ^ Rng::hash(v.w))));
}

float4 osl_gradient(float4 cell)
{
	uint h = osl_hash(cell);
	return float4(uint4(h, h >> 8, h >> 16, h >> 24) & 255u) / 127.5 - 1.0;
}

float4 osl_wrap(float4 p, float4 period)
{
	for (int i = 0; i < 4; ++i)
		if (period[i] > 0.0)
			p[i] = osl_mod(p[i], period[i]);
	return p;
}

float osl_simplex(float4 p, int dim)
{
	float4 mask = float4(1, float(dim >= 2), float(dim >= 3), float(dim >= 4));
	float root = sqrt(float(dim + 1));
	float skew = (root - 1.0) / dim;
	float unskew = skew / root;
	float4 cell = floor(p + dot(p, mask) * skew) * mask;
	float4 d = p - cell + dot(cell, mask) * unskew * mask;
	float sum = 0.0;
	float4 offset = 0.0;
	for (int i = 0; i <= dim; ++i)
	{
		float4 r = d - offset + float(i) * unskew * mask;
		float w = max(0.0, 0.6 - dot(r, r));
		sum += w*w*w*w * dot(osl_gradient(cell + offset), r);
		int axis = 0;
		for (int j = 1; j < dim; ++j)
			if (d[j] - offset[j] > d[axis] - offset[axis])
				axis = j;
		offset[axis] = 1.0;
	}
	return sum * 32.0;
}

float osl_noise(float4 p, float4 period, int dim, int mode)
{
	if (mode == 2 || mode == 3)
		return float(osl_hash(osl_wrap(mode == 2 ? floor(p) : p, period))) / 4294967295.0;
	if (mode == 4)
		return osl_simplex(osl_wrap(p, period), dim);
	float4 cell = floor(p), f = p - cell;
	float4 u = f*f*f*(f*(f*6.0 - 15.0) + 10.0);
	float sum = 0.0;
	for (int i = 0; i < (1 << dim); ++i)
	{
		float4 offset = float4(int4(i, i >> 1, i >> 2, i >> 3) & 1);
		float4 weights = lerp(1.0 - u, u, offset);
		float4 gradient = osl_gradient(osl_wrap(cell + offset, period));
		sum += dot(gradient, f - offset) * weights.x * weights.y * weights.z * weights.w;
	}
	return mode == 1 ? saturate(0.5 + 0.5 * sum) : sum;
}
