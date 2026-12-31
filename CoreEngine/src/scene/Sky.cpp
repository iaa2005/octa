#include "scene/Sky.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <thread>

namespace spektra
{

namespace
{

constexpr double kPi = 3.14159265358979323846;
constexpr double kEarth = 6360e3;
constexpr double kAtmosphere = 6420e3;
constexpr double kRayleighHeight = 8000.0;
constexpr double kMieHeight = 1200.0;
constexpr double kMieAnisotropy = 0.76;
constexpr int kBands = 16;

const gpu::SpectralNode kNodes[] = {
#include "scene/SpectralTables.inl"
};

using Band = std::array<double, kBands>;

struct Vec
{
	double x, y, z;
};
double dot(const Vec& a, const Vec& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec along(const Vec& o, const Vec& d, double t) { return { o.x + d.x * t, o.y + d.y * t, o.z + d.z * t }; }

double lambda(int band) { return 380.0 + 400.0 * (band + 0.5) / kBands; }

// Ozone absorption: a smooth fit of the Chappuis band, per metre at the layer's peak.
double ozoneAbsorption(double nm)
{
	auto lobe = [nm](double mean, double width) { return std::exp(-0.5 * std::pow((nm - mean) / width, 2.0)); };
	return 2.1e-6 * (0.75 * lobe(575.0, 28.0) + 0.95 * lobe(603.0, 22.0) + 0.35 * lobe(640.0, 40.0) + 0.25 * lobe(530.0, 30.0));
}

double ozoneDensity(double height) { return std::max(0.0, 1.0 - std::abs(height - 25000.0) / 15000.0); }

struct Density
{
	double rayleigh = 0.0, mie = 0.0, ozone = 0.0;
};

Density densityAt(double height)
{
	return { std::exp(-height / kRayleighHeight), std::exp(-height / kMieHeight), ozoneDensity(height) };
}

// Distance to the far intersection with a sphere around the planet's centre, or -1.
double exitDistance(const Vec& o, const Vec& d, double radius)
{
	const double b = dot(o, d), c = dot(o, o) - radius * radius, q = b * b - c;
	return q < 0.0 ? -1.0 : -b + std::sqrt(q);
}

bool hitsGround(const Vec& o, const Vec& d)
{
	const double b = dot(o, d), c = dot(o, o) - kEarth * kEarth;
	return b < 0.0 && b * b - c > 0.0;
}

Density opticalDepth(const Vec& o, const Vec& d, double length, int steps)
{
	Density sum;
	const double step = length / steps;
	for (int i = 0; i < steps; ++i)
	{
		const Vec p = along(o, d, (i + 0.5) * step);
		const Density s = densityAt(std::sqrt(dot(p, p)) - kEarth);
		sum.rayleigh += s.rayleigh * step;
		sum.mie += s.mie * step;
		sum.ozone += s.ozone * step;
	}
	return sum;
}

struct Coefficients
{
	Band rayleigh{}, mie{}, ozone{}, sun{};

	double transmittance(int band, const Density& d) const
	{
		const size_t i = size_t(band);
		return std::exp(-(rayleigh[i] * d.rayleigh + 1.11 * mie[i] * d.mie + ozone[i] * d.ozone));
	}
};

// Spectrum to linear sRGB through the engine's own colour matching functions.
void toRgb(const Band& spectrum, double* rgb)
{
	double xyz[3] = {};
	for (int band = 0; band < kBands; ++band)
	{
		const double position = (lambda(band) - 380.0) / 5.0;
		const size_t i = std::min<size_t>(size_t(position), gpu::kSpectralNodeCount - 2);
		const double f = position - double(i);
		auto mix = [f](float a, float b) { return a + (b - a) * f; };
		const gpu::float4 &a = kNodes[i].cmfAndIlluminant, &b = kNodes[i + 1].cmfAndIlluminant;
		const double width = 400.0 / kBands * spectrum[size_t(band)];
		xyz[0] += mix(a.x, b.x) * width;
		xyz[1] += mix(a.y, b.y) * width;
		xyz[2] += mix(a.z, b.z) * width;
	}
	rgb[0] = std::max(0.0, 3.2409699 * xyz[0] - 1.5373832 * xyz[1] - 0.4986108 * xyz[2]);
	rgb[1] = std::max(0.0, -0.9692436 * xyz[0] + 1.8759675 * xyz[1] + 0.0415551 * xyz[2]);
	rgb[2] = std::max(0.0, 0.0556301 * xyz[0] - 0.2039770 * xyz[1] + 1.0569715 * xyz[2]);
}

} // namespace

const gpu::SpectralNode* spectralNodes() { return kNodes; }

SkyModel computeSky(const spkDaylight& daylight)
{
	Coefficients k;
	for (int band = 0; band < kBands; ++band)
	{
		const size_t i = size_t(band);
		const double nm = lambda(band);
		k.rayleigh[i] = 1.24062e-6 * std::pow(1000.0 / nm, 4.0);
		k.mie[i] = 3.996e-6 * std::clamp<double>(daylight.turbidity, 0.0, 20.0) * std::pow(550.0 / nm, 0.5);
		k.ozone[i] = ozoneAbsorption(nm) * std::max(daylight.ozone, 0.0f);
		// Planck curve of the sun's surface, 1 at 550 nm.
		auto planck = [](double l) { return std::pow(550.0 / l, 5.0) * (std::exp(1.438776877e7 / (550.0 * 5778.0)) - 1.0) / (std::exp(1.438776877e7 / (l * 5778.0)) - 1.0); };
		k.sun[i] = planck(nm);
	}

	const double length = std::sqrt(double(daylight.sunDirection[0]) * daylight.sunDirection[0]
		+ double(daylight.sunDirection[1]) * daylight.sunDirection[1] + double(daylight.sunDirection[2]) * daylight.sunDirection[2]);
	const Vec sun = length > 0.0 ? Vec{ daylight.sunDirection[0] / length, daylight.sunDirection[1] / length, daylight.sunDirection[2] / length }
		: Vec{ 0.0, 1.0, 0.0 };
	const Vec eye = { 0.0, kEarth + std::clamp<double>(daylight.altitude, 1.0, 50000.0), 0.0 };
	const double power = std::max(daylight.power, 0.0f);

	SkyModel sky;
	sky.width = 512;
	sky.height = 256;
	sky.pixels.resize(size_t(sky.width) * sky.height * 3);
	sky.sunAngularRadius = float(0.2665 * kPi / 180.0 * std::clamp(daylight.sunSize, 0.0f, 60.0f));

	Band direct{};
	if (!hitsGround(eye, sun))
	{
		const Density d = opticalDepth(eye, sun, exitDistance(eye, sun, kAtmosphere), 64);
		for (int band = 0; band < kBands; ++band)
			direct[size_t(band)] = kPi * k.sun[size_t(band)] * k.transmittance(band, d);
	}
	double rgb[3];
	toRgb(direct, rgb);
	for (int c = 0; c < 3; ++c)
		sky.sunIrradiance[c] = float(rgb[c] * power * std::max(daylight.sunIntensity, 0.0f));

	const double skyIntensity = std::max(daylight.skyIntensity, 0.0f);
	auto luminance = [](const auto& c) { return 0.2126390 * c[0] + 0.7151687 * c[1] + 0.0721923 * c[2]; };
	const bool tinted = luminance(daylight.skyColor) > 0.0;
	double day[3], evening[3];
	for (int c = 0; c < 3; ++c)
	{
		day[c] = std::max(daylight.skyColor[c], 0.0f) / std::max<double>(luminance(daylight.skyColor), 1e-6);
		evening[c] = std::max(daylight.sunsetColor[c], 0.0f) / std::max<double>(luminance(daylight.sunsetColor), 1e-6);
	}
	auto row = [&](uint32_t y) {
		const double theta = (y + 0.5) / sky.height * kPi;
		for (uint32_t x = 0; x < sky.width; ++x)
		{
			const double phi = ((x + 0.5) / sky.width - 0.5) * 2.0 * kPi;
			const Vec d = { std::sin(theta) * std::sin(phi), std::cos(theta), std::sin(theta) * std::cos(phi) };
			float* out = sky.pixels.data() + (size_t(y) * sky.width + x) * 3;
			// Below the horizon: the ground colour lit by the sky just above and the sun.
			Vec view = d;
			const bool ground = d.y < 0.0;
			if (ground)
				view.y = -d.y * 0.02 + 0.001;
			const double size = std::sqrt(dot(view, view));
			view = { view.x / size, view.y / size, view.z / size };

			constexpr int steps = 24;
			const double step = exitDistance(eye, view, kAtmosphere) / steps;
			const double cosine = dot(view, sun);
			const double rayleighPhase = 3.0 / (16.0 * kPi) * (1.0 + cosine * cosine);
			const double g = kMieAnisotropy;
			const double miePhase = 3.0 / (8.0 * kPi) * ((1.0 - g * g) * (1.0 + cosine * cosine))
				/ ((2.0 + g * g) * std::pow(1.0 + g * g - 2.0 * g * cosine, 1.5));
			Band radiance{}, scattered{};
			Density path;
			for (int i = 0; i < steps; ++i)
			{
				const Vec p = along(eye, view, (i + 0.5) * step);
				const Density here = densityAt(std::sqrt(dot(p, p)) - kEarth);
				path.rayleigh += here.rayleigh * step;
				path.mie += here.mie * step;
				path.ozone += here.ozone * step;
				if (hitsGround(p, sun))
					continue;
				Density total = opticalDepth(p, sun, exitDistance(p, sun, kAtmosphere), 12);
				total.rayleigh += path.rayleigh;
				total.mie += path.mie;
				total.ozone += path.ozone;
				for (int band = 0; band < kBands; ++band)
				{
					const size_t b = size_t(band);
					const double light = kPi * k.sun[b] * k.transmittance(band, total) * step;
					radiance[b] += light * k.mie[b] * here.mie * miePhase;
					scattered[b] += light * k.rayleigh[b] * here.rayleigh * rayleighPhase;
				}
			}
			double color[3], blue[3];
			toRgb(radiance, color);
			toRgb(scattered, blue);
			if (tinted)
			{
				// The light of the air keeps its brightness and turns from one colour to the other as it reddens.
				const double level = luminance(blue), redness = blue[2] > 0.0 ? blue[0] / blue[2] : 1e3;
				const double t = std::clamp((redness - 0.6) / 2.0, 0.0, 1.0);
				for (int c = 0; c < 3; ++c)
					blue[c] = level * (day[c] + (evening[c] - day[c]) * t * t * (3.0 - 2.0 * t));
			}
			for (int c = 0; c < 3; ++c)
				color[c] += blue[c];
			for (int c = 0; c < 3; ++c)
			{
				if (ground)
					color[c] = daylight.groundColor[c] * (color[c] + rgb[c] * std::max(sun.y, 0.0) / kPi);
				out[c] = float(color[c] * power * skyIntensity);
			}
		}
	};
	const uint32_t workers = std::max(1u, std::min(std::thread::hardware_concurrency(), 16u));
	std::vector<std::jthread> threads;
	for (uint32_t w = 0; w < workers; ++w)
		threads.emplace_back([&, w] {
			for (uint32_t y = w; y < sky.height; y += workers)
				row(y);
		});
	threads.clear();
	return sky;
}

} // namespace spektra
