#pragma once
#include "Common.slang"

// Coloured coats cost registers that hardly any scene needs, so only the full program has them.
#ifndef SPK_COLOURED_COAT
#define SPK_COLOURED_COAT 1
#endif

// Universal surface, from the top: sheen, dielectric coat with its own normal, and a base
// that blends a conductor with a dielectric. The dielectric splits into diffuse reflection,
// diffuse transmission and rough refraction; a thin film may cover either interface.
//
// Directions are in the shading frame. wo is in the upper hemisphere, wi on either side.

float fresnelDielectric(float cosI, float eta) // eta = n_transmitted / n_incident
{
	cosI = saturate(cosI);
	float sin2T = (1.0 - cosI * cosI) / (eta * eta);
	if (sin2T >= 1.0)
		return 1.0;
	float cosT = sqrt(1.0 - sin2T);
	float parallel = (eta * cosI - cosT) / (eta * cosI + cosT);
	float perpendicular = (cosI - eta * cosT) / (cosI + eta * cosT);
	return 0.5 * (parallel * parallel + perpendicular * perpendicular);
}

// Airy sum over all internal reflections of a transparent layer, one polarisation.
float4 airyReflectance(float r12, float4 r23, float4 cosPhase)
{
	float4 a = r12 * r23;
	return (r12 * r12 + r23 * r23 + 2.0 * a * cosPhase) / (1.0 + a * a + 2.0 * a * cosPhase);
}

struct ThinFilm
{
	float thickness;        // nanometres
	float ior;
	float4 lambda;          // nanometres

	bool active() { return thickness > 0.0; }

	// Film between the incident medium n1 and either a dielectric n3 or, when metal is set,
	// a conductor described by its bare reflectance.
	float4 reflectance(float cosI, float n1, float n3, bool metal, float4 bare)
	{
		cosI = saturate(cosI);
		float sin1 = n1 * n1 * (1.0 - cosI * cosI);
		float cos2 = 1.0 - sin1 / (ior * ior);
		if (cos2 <= 0.0)
			return metal ? bare : float4(fresnelDielectric(cosI, n3 / n1));
		cos2 = sqrt(cos2);
		float s12 = (n1 * cosI - ior * cos2) / (n1 * cosI + ior * cos2);
		float p12 = (ior * cosI - n1 * cos2) / (ior * cosI + n1 * cos2);
		float4 cosPhase = cos(4.0 * kPi * ior * thickness * cos2 / lambda);
		if (metal)
		{
			// A conductor reflects with a phase shift close to pi.
			float4 r23 = -sqrt(bare);
			return 0.5 * (airyReflectance(s12, r23, cosPhase) + airyReflectance(p12, r23, cosPhase));
		}
		float cos3 = 1.0 - sin1 / (n3 * n3);
		if (cos3 <= 0.0)
			return float4(1.0);
		cos3 = sqrt(cos3);
		float s23 = (ior * cos2 - n3 * cos3) / (ior * cos2 + n3 * cos3);
		float p23 = (n3 * cos2 - ior * cos3) / (n3 * cos2 + ior * cos3);
		return 0.5 * (airyReflectance(s12, float4(s23), cosPhase) + airyReflectance(p12, float4(p23), cosPhase));
	}
};

struct Ggx
{
	float ax, ay;

	static Ggx create(float roughness, float anisotropy)
	{
		float alpha = max(roughness * roughness, 1e-3);
		float aspect = sqrt(1.0 - 0.9 * saturate(abs(anisotropy)));
		Ggx g;
		g.ax = max(anisotropy >= 0.0 ? alpha / aspect : alpha * aspect, 1e-3);
		g.ay = max(anisotropy >= 0.0 ? alpha * aspect : alpha / aspect, 1e-3);
		return g;
	}

	float d(float3 h)
	{
		float k = square(h.x / ax) + square(h.y / ay) + h.z * h.z;
		return 1.0 / (kPi * ax * ay * k * k);
	}

	float lambda(float3 v)
	{
		float t2 = (square(v.x * ax) + square(v.y * ay)) / max(v.z * v.z, 1e-12);
		return 0.5 * (sqrt(1.0 + t2) - 1.0);
	}

	float g1(float3 v) { return 1.0 / (1.0 + lambda(v)); }
	float g2(float3 a, float3 b) { return 1.0 / (1.0 + lambda(a) + lambda(b)); }

	// Density of visible normals.
	float pdf(float3 v, float3 h) { return g1(v) * max(0.0, dot(v, h)) * d(h) / max(v.z, 1e-6); }

	// Dupuy and Benyoub 2023, spherical cap sampling of visible normals.
	float3 sample(float3 v, float2 u)
	{
		float3 w = normalize(float3(v.x * ax, v.y * ay, v.z));
		float phi = kTwoPi * u.x;
		float z = (1.0 - u.y) * (1.0 + w.z) - w.z;
		float s = sqrt(saturate(1.0 - z * z));
		float3 h = float3(s * cos(phi), s * sin(phi), z) + w;
		return normalize(float3(h.x * ax, h.y * ay, h.z));
	}
};

// Sheen of Estevez and Kulla 2017 with Neubelt's visibility term.
float sheenLobe(float3 wo, float3 wi, float roughness)
{
	float3 h = normalize(wo + wi);
	float inverse = 1.0 / max(roughness * roughness, 0.02);
	float sine = sqrt(max(0.0, 1.0 - h.z * h.z));
	float d = (2.0 + inverse) * pow(sine, inverse) / kTwoPi;
	return d / (4.0 * max(wo.z + wi.z - wo.z * wi.z, 1e-4));
}

// Bilinear lookup in a directional albedo table. Table nodes include both ends of [0, 1]:
// the albedo changes fastest towards roughness 1.
float tableAlbedo(float* table, float cosine, float roughness)
{
	const float last = float(kEnergyTableSize - 1u);
	float x = saturate(cosine) * last;
	float y = saturate(roughness) * last;
	uint x0 = uint(x), y0 = uint(y);
	uint x1 = min(x0 + 1u, kEnergyTableSize - 1u), y1 = min(y0 + 1u, kEnergyTableSize - 1u);
	float fx = x - float(x0), fy = y - float(y0);
	float a = lerp(table[y0 * kEnergyTableSize + x0], table[y0 * kEnergyTableSize + x1], fx);
	float b = lerp(table[y1 * kEnergyTableSize + x0], table[y1 * kEnergyTableSize + x1], fx);
	return lerp(a, b, fy);
}

// Directional albedo of the rough dielectric reflection lobe; cosine < 0 asks for the average.
float interfaceAlbedo(float* table, float ior, float roughness, float cosine)
{
	const float last = float(kEnergyTableSize - 1u);
	float z = clamp((ior - 1.0) / (ior + 1.0) * 2.0, 0.0, 1.0) * float(kInterfaceIorCount - 1u);
	uint z0 = min(uint(z), kInterfaceIorCount - 2u);
	float fz = z - float(z0);
	const uint layer = kEnergyTableSize * kEnergyTableSize;
	if (cosine >= 0.0)
		return lerp(tableAlbedo(table + z0 * layer, cosine, roughness), tableAlbedo(table + (z0 + 1u) * layer, cosine, roughness), fz);
	float* averages = table + kInterfaceIorCount * layer;
	float y = saturate(roughness) * last;
	uint y0 = min(uint(y), kEnergyTableSize - 2u);
	float fy = y - float(y0);
	float a = lerp(averages[z0 * kEnergyTableSize + y0], averages[z0 * kEnergyTableSize + y0 + 1u], fy);
	float b = lerp(averages[(z0 + 1u) * kEnergyTableSize + y0], averages[(z0 + 1u) * kEnergyTableSize + y0 + 1u], fy);
	return lerp(a, b, fz);
}

// How far rough reflections go from microfacets to the strength of a smooth surface; measured.
static const float kClearGrazing = 0.9;


struct Lobes
{
	float sheen, coat, metal, specular, diffuse, diffuseTransmit, transmit;
};

// The value is split by the kind of scattering so that render layers can separate them.
struct BsdfValue
{
	float4 diffuse;         // diffuse reflection and sheen
	float4 glossy;          // coat, metal and dielectric reflection
	float4 transmitted;     // both kinds of transmission
	float pdf;

	float4 total() { return diffuse + glossy + transmitted; }

	// Kinds of events of which a path has had enough.
	[mutating] void limit(bool noDiffuse, bool noSpecular)
	{
		if (noDiffuse)
			diffuse = float4(0.0);
		if (noSpecular)
			glossy = transmitted = float4(0.0);
	}
};

struct Bsdf
{
	float4 baseColor;
	float4 specularColor;
	float4 sheenColor;
	float4 diffuseTransmissionColor;
	float metallic;
	float transmission;
	float diffuseTransmission;
	float eta;              // transmitted over incident index for this side of the surface
	float ior;              // of the material, regardless of the side
	bool interior;
	bool thinWall;
	bool tint;              // base colour applies to refraction
	bool clearGrazing;      // roughness blurs reflections but takes nothing from them
	Ggx base;
	Ggx coatLobe;
	float coat;
	float coatEta;
	float4 coatFilter;      // colour of the coat for light passing once
	bool coatFiltered;
	Frame coatFrame;        // relative to the shading frame
	float sheenRoughness;
	float sheenStrength;    // largest sheen colour component
	float metalAlbedo;      // GGX directional albedo at wo
	float* sheenTable;
	float* interfaceTable;
	float roughness;
	ThinFilm film;

	// Rough reflections of Octane keep a round shape around the mirror direction at every angle, where microfacets
	// stretch at grazing ones. What would go below the surface folds back, so no light is lost.
	bool directional() { return clearGrazing && metallic == 0.0 && transmission == 0.0 && roughness > 0.0; }
	float mirrorExponent() { return max(1.0 / max(square(roughness), 1e-6) - 1.0, 0.0); }
	float mirrorPdf(float3 wo, float3 wi)
	{
		float n = mirrorExponent();
		float a = -dot(wo.xy, wi.xy);
		float b = wo.z * wi.z;
		float front = a + b > 0.0 ? pow(saturate(a + b), n) : 0.0;
		float back = a - b > 0.0 ? pow(saturate(a - b), n) : 0.0;
		return (front + back) * ((n + 1.0) / kTwoPi);
	}
	float coatFresnel(float cosine) { return coat * fresnelDielectric(cosine, coatEta); }

	// Reflectance of the bare dielectric interface, film included, tint excluded.
	float4 interface(float cosine)
	{
		if (!film.active())
			return float4(fresnelDielectric(cosine, eta));
		return film.reflectance(cosine, interior ? ior : ior / eta, interior ? ior * eta : ior, false, float4(0.0));
	}

	// Light that the rough interface returns before it reaches the diffuse body.
	float4 bodyLoss(float cosine)
	{
		float rough = interfaceAlbedo(interfaceTable, ior, roughness, cosine);
		if (clearGrazing)
			return directional() ? interface(cosine) : lerp(float4(rough), interface(cosine), kClearGrazing);
		if (!film.active())
			return float4(rough);
		return saturate(interface(cosine) * rough / max(fresnelDielectric(cosine, max(eta, 1.0 / eta)), 1e-4));
	}

	float4 bodyLossAverage()
	{
		if (!film.active())
			return float4(interfaceAlbedo(interfaceTable, ior, roughness, -1.0));
		// Four-point midpoint rule in cos^2, whose measure is exactly 2 cos d(cos).
		return 0.25 * (bodyLoss(sqrt(0.125)) + bodyLoss(sqrt(0.375)) + bodyLoss(sqrt(0.625)) + bodyLoss(sqrt(0.875)));
	}

	float4 metalFresnel(float cosine)
	{
		float m = saturate(1.0 - cosine);
		float m2 = m * m;
		float4 bare = baseColor + (1.0 - baseColor) * (m2 * m2 * m);
		return film.active() ? film.reflectance(cosine, 1.0, 1.0, true, bare) : bare;
	}

	// Fraction of light that passes the sheen layer; symmetric in both directions.
	float sheenPass(float cosO, float cosI)
	{
		if (sheenStrength <= 0.0)
			return 1.0;
		return 1.0 - sheenStrength * saturate(max(tableAlbedo(sheenTable, cosO, sheenRoughness),
			tableAlbedo(sheenTable, cosI, sheenRoughness)));
	}

	// The same for a diffuse body, where dividing by the average returns all of the energy.
	float sheenBody(float cosO, float cosI)
	{
		if (sheenStrength <= 0.0)
			return 1.0;
		float o = saturate(tableAlbedo(sheenTable, cosO, sheenRoughness));
		float i = saturate(tableAlbedo(sheenTable, cosI, sheenRoughness));
		float y = saturate(sheenRoughness) * float(kEnergyTableSize - 1u);
		uint y0 = min(uint(y), kEnergyTableSize - 2u);
		float* averages = sheenTable + kEnergyTableSize * kEnergyTableSize;
		float average = lerp(averages[y0], averages[y0 + 1u], y - float(y0));
		return (1.0 - sheenStrength * o) * (1.0 - sheenStrength * i) / max(1.0 - sheenStrength * average, 1e-3);
	}

	// Selection probabilities. They use wavelength averages, so all four wavelengths share one
	// density.
	Lobes lobes(float3 wo)
	{
		Lobes l;
		float rest = 1.0;
		l.sheen = sheenStrength > 0.0
			? min(average(sheenColor) * tableAlbedo(sheenTable, wo.z, sheenRoughness), 0.9) : 0.0;
		rest -= l.sheen;
		float coatCosine = dot(coatFrame.n, wo);
		l.coat = coat > 0.0 && coatCosine > 1e-4 ? rest * coatFresnel(coatCosine) : 0.0;
		rest -= l.coat;
		l.metal = rest * metallic;
		float dielectric = rest * (1.0 - metallic);
		float f = average(interface(wo.z));
		float reflectWeight = f * average(specularColor);
		float substrate = (1.0 - f) * (1.0 - transmission);
		float transmitWeight = (1.0 - f) * transmission;
		float diffuseWeight = substrate * (1.0 - diffuseTransmission) * max(average(baseColor), 0.05);
		float diffuseTransmitWeight = substrate * diffuseTransmission * max(average(diffuseTransmissionColor), 0.05);
		float scale = dielectric / max(reflectWeight + transmitWeight + diffuseWeight + diffuseTransmitWeight, 1e-6);
		l.specular = reflectWeight * scale;
		l.transmit = transmitWeight * scale;
		l.diffuse = diffuseWeight * scale;
		l.diffuseTransmit = diffuseTransmitWeight * scale;
		return l;
	}

	// Values include |cos(wi)|; pdf is the solid angle density of sample().
	BsdfValue eval(float3 wo, float3 wi)
	{
		BsdfValue r;
		r.diffuse = r.glossy = r.transmitted = float4(0.0);
		r.pdf = 0.0;
		if (wo.z <= 1e-6 || abs(wi.z) <= 1e-6)
			return r;

		Lobes l = lobes(wo);
		float under = sheenPass(wo.z, abs(wi.z));
		float underBody = sheenBody(wo.z, abs(wi.z));
		if (sheenStrength > 0.0 && wi.z > 0.0)
		{
			r.diffuse += sheenColor * sheenLobe(wo, wi, sheenRoughness) * wi.z / max(tableAlbedo(sheenTable, wo.z, sheenRoughness), 1.0);
			r.pdf += l.sheen * wi.z * kInvPi;
		}

		if (coat > 0.0)
		{
			float3 o = coatFrame.toLocal(wo);
			float3 i = coatFrame.toLocal(wi);
			if (o.z > 1e-4 && i.z > 1e-6 && wi.z > 0.0)
			{
				float3 h = normalize(o + i);
				float hv = max(dot(o, h), 1e-6);
				r.glossy += under * coatFresnel(hv) * coatLobe.d(h) * coatLobe.g2(o, i) / (4.0 * o.z);
				r.pdf += l.coat * coatLobe.pdf(o, h) / (4.0 * hv);
			}
			float pass = (1.0 - coatFresnel(max(o.z, 0.0))) * (1.0 - coatFresnel(abs(i.z)));
			under *= pass;
			underBody *= pass;
		}
#if SPK_COLOURED_COAT
		float4 shallow = r.glossy, sheen = r.diffuse;     // not filtered by the coat
#endif

		float dielectric = under * (1.0 - metallic);
		if (wi.z > 0.0)
		{
			float3 h = normalize(wo + wi);
			float hv = max(dot(wo, h), 1e-6);
			if (l.specular > 0.0 && directional())
			{
				float density = mirrorPdf(wo, wi);
				r.glossy += dielectric * specularColor * bodyLoss(wo.z) * density;
				r.pdf += l.specular * density;
			}
			else if (l.metal + l.specular > 0.0)
			{
				float dg = base.d(h) * base.g2(wo, wi) / (4.0 * wo.z);
				if (metallic > 0.0)
				{
					// Turquin 2019: return the energy lost to multiple scattering.
					float4 boost = 1.0 + baseColor * ((1.0 - metalAlbedo) / metalAlbedo);
					r.glossy += under * metallic * metalFresnel(hv) * boost * dg;
				}
				r.glossy += dielectric * specularColor * (clearGrazing ? lerp(interface(hv), interface(wo.z) / metalAlbedo, kClearGrazing) : interface(hv)) * dg;
				r.pdf += (l.metal + l.specular) * base.pdf(wo, h) / (4.0 * hv);
			}
		}

		float substrate = underBody * (1.0 - metallic) * (1.0 - transmission);
		if (l.diffuse + l.diffuseTransmit > 0.0 && substrate > 0.0)
		{
			// Interface-coupled Lambertian body; conserves energy for white albedo.
			float4 tint = specularColor;
			float4 coupling = (1.0 - tint * bodyLoss(wo.z)) * (1.0 - tint * bodyLoss(abs(wi.z)))
				/ (1.0 - tint * bodyLossAverage());
			float4 body = substrate * coupling * (abs(wi.z) * kInvPi);
			if (wi.z > 0.0)
			{
				r.diffuse += body * (1.0 - diffuseTransmission) * baseColor;
				r.pdf += l.diffuse * wi.z * kInvPi;
			}
			else
			{
				r.transmitted += body * diffuseTransmission * diffuseTransmissionColor;
				r.pdf += l.diffuseTransmit * -wi.z * kInvPi;
			}
		}

		if (wi.z < 0.0 && l.transmit > 0.0)
		{
			float weight = dielectric * transmission;
			if (thinWall)
			{
				// A thin sheet does not bend light: mirror the reflection lobe through it.
				float3 mirrored = float3(wi.xy, -wi.z);
				float3 h = normalize(wo + mirrored);
				float hv = max(dot(wo, h), 1e-6);
				r.transmitted += weight * (1.0 - interface(hv)) * baseColor * base.d(h) * base.g2(wo, mirrored)
					/ (4.0 * wo.z);
				r.pdf += l.transmit * base.pdf(wo, h) / (4.0 * hv);
			}
			else
			{
				float3 h = normalize(wo + wi * eta);
				if (h.z < 0.0)
					h = -h;
				float hv = dot(wo, h);
				float hl = dot(wi, h);
				if (hv > 0.0 && hl < 0.0)
				{
					float denominator = square(hv + eta * hl);
					float jacobian = eta * eta * -hl / max(denominator, 1e-20);
					// Radiance is not rescaled by eta^2: the factors of entering and leaving
					// cancel for every path that starts and ends outside the medium.
					r.transmitted += weight * (1.0 - interface(hv)) * (tint ? baseColor : float4(1.0)) * base.d(h) * base.g2(wo, wi) * hv
						* jacobian / wo.z;
					r.pdf += l.transmit * base.pdf(wo, h) * jacobian;
				}
			}
		}
#if SPK_COLOURED_COAT
		if (coatFiltered)
		{
			// Light crosses the coat twice, at both angles.
			float4 filter = coatFilter * coatFilter;
			r.glossy = shallow + (r.glossy - shallow) * filter;
			r.diffuse = sheen + (r.diffuse - sheen) * filter;
			r.transmitted *= coatFilter;
		}
#endif
		return r;
	}

	bool sample(float3 wo, inout Rng rng, out float3 wi)
	{
		Lobes l = lobes(wo);
		float pick = rng.next();
		float2 u = rng.next2();
		wi = float3(0.0, 0.0, 1.0);

		pick -= l.sheen;
		if (pick < 0.0)
		{
			wi = cosineHemisphere(u);
			return wi.z > 0.0;
		}
		pick -= l.coat;
		if (pick < 0.0)
		{
			float3 o = coatFrame.toLocal(wo);
			wi = coatFrame.toWorld(reflect(-o, coatLobe.sample(o, u)));
			return wi.z > 0.0;
		}
		pick -= l.metal + l.specular;
		if (pick < 0.0)
		{
			if (directional())
			{
				float z = pow(u.y, 1.0 / (mirrorExponent() + 1.0));
				float s = sqrt(saturate(1.0 - z * z)), phi = kTwoPi * u.x;
				wi = Frame::fromNormal(float3(-wo.xy, wo.z)).toWorld(float3(s * cos(phi), s * sin(phi), z));
				wi.z = abs(wi.z);
				return wi.z > 0.0;
			}
			wi = reflect(-wo, base.sample(wo, u));
			return wi.z > 0.0;
		}
		pick -= l.diffuse;
		if (pick < 0.0)
		{
			wi = cosineHemisphere(u);
			return wi.z > 0.0;
		}
		pick -= l.diffuseTransmit;
		if (pick < 0.0)
		{
			wi = cosineHemisphere(u);
			wi.z = -wi.z;
			return wi.z < 0.0;
		}
		if (l.transmit <= 0.0)
			return false;

		float3 h = base.sample(wo, u);
		if (thinWall)
		{
			wi = reflect(-wo, h);
			if (wi.z <= 0.0)
				return false;
			wi.z = -wi.z;
			return true;
		}
		float hv = dot(wo, h);
		float sin2T = (1.0 - hv * hv) / (eta * eta);
		if (hv <= 0.0 || sin2T >= 1.0)
			return false;
		wi = normalize(-wo / eta + (hv / eta - sqrt(1.0 - sin2T)) * h);
		return wi.z < 0.0;
	}
};

// Henyey-Greenstein; g > 0 scatters forward. Both directions point along propagation.
float phaseHg(float cosine, float g)
{
	float d = max(1.0 + g * g - 2.0 * g * cosine, 1e-6);
	return (1.0 - g * g) / (4.0 * kPi * d * sqrt(d));
}

float3 sampleHg(float3 direction, float g, float2 u)
{
	float cosine;
	if (abs(g) < 1e-3)
		cosine = 1.0 - 2.0 * u.x;
	else
	{
		float s = (1.0 - g * g) / (1.0 - g + 2.0 * g * u.x);
		cosine = clamp((1.0 + g * g - s * s) / (2.0 * g), -1.0, 1.0);
	}
	float sine = sqrt(max(0.0, 1.0 - cosine * cosine));
	float phi = kTwoPi * u.y;
	return normalize(Frame::fromNormal(direction).toWorld(
		float3(sine * cos(phi), sine * sin(phi), cosine)));
}
