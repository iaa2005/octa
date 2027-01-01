// Light types, daylight, IES, motion blur, volume emission, and render layers.
#include "TestFramework.h"

#include <algorithm>
#include <cstring>

namespace
{

constexpr double kPi = 3.14159265358979;

const float kSpectrum[][2][4] = {
#include "SpectralTables.inl"
};

spkLight makeLight(spkLightType type)
{
	spkLight l{};
	l.type = type;
	l.direction[1] = -1;
	l.tangent[0] = 1;
	l.intensity[0] = l.intensity[1] = l.intensity[2] = 1;
	l.iesTexture = SPK_NONE;
	return l;
}

// Radiance at the origin of a grey floor, seen from above.
double floorRadiance(Scene& s, uint32_t samples = 64, uint32_t depth = 1)
{
	spkMaterial floor = makeMaterial(0.5f, 0.5f, 0.5f);
	floor.ior = 1.0f;
	s.add(s.mesh(makeQuad({ -50, 0, 50 }, { 100, 0, 0 }, { 0, 0, -100 })), s.material(floor));
	s.commit();
	const spkCamera camera = Scene::lookAt({ 0, 1, 0.0001f }, { 0, 0, 0 }, 0.5f);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(16, 16, depth);
	return mean(s.render(samples), 1);
}

void testPunctualLights()
{
	const double albedo = 0.5;
	{
		Scene s;
		spkLight l = makeLight(SPK_LIGHT_POINT);
		l.position[0] = 1.5f;
		l.position[1] = 2;
		l.intensity[0] = l.intensity[1] = l.intensity[2] = 10;
		SPK_VERIFY(spkSetLights(s.engine, &l, 1));
		const double d2 = 1.5 * 1.5 + 4, cosine = 2 / std::sqrt(d2);
		expectNear("point light", floorRadiance(s), albedo / kPi * 10 * cosine / d2, 1e-3);
	}
	{
		// Smoothstep between the inner and the outer cone.
		Scene s;
		spkLight l = makeLight(SPK_LIGHT_SPOT);
		l.position[0] = 1;
		l.position[1] = 2;
		l.coneInner = 0.3f;
		l.coneOuter = 0.6f;
		l.intensity[0] = l.intensity[1] = l.intensity[2] = 10;
		SPK_VERIFY(spkSetLights(s.engine, &l, 1));
		const double d2 = 5, cosine = 2 / std::sqrt(d2);
		const double t = (cosine - std::cos(0.6)) / (std::cos(0.3) - std::cos(0.6));
		expectNear("spot light in its penumbra", floorRadiance(s), albedo / kPi * 10 * cosine / d2 * t * t * (3 - 2 * t), 1e-3);
	}
	for (float radius : { 0.0f, 0.2f })
	{
		Scene s;
		spkLight l = makeLight(SPK_LIGHT_DISTANT);
		l.direction[0] = 0.6f;
		l.direction[1] = -0.8f;
		l.angularRadius = radius;
		l.intensity[0] = l.intensity[1] = l.intensity[2] = 3;
		SPK_VERIFY(spkSetLights(s.engine, &l, 1));
		expectNear("distant light", floorRadiance(s, 256), albedo / kPi * 3 * 0.8, 4e-3);
	}
	{
		// A sun disc seen in a mirror is found by reflected rays with multiple importance sampling.
		Scene s;
		spkLight l = makeLight(SPK_LIGHT_DISTANT);
		l.angularRadius = 0.1f;
		SPK_VERIFY(spkSetLights(s.engine, &l, 1));
		spkMaterial mirror = makeMaterial(1, 1, 1);
		mirror.metallic = 1;
		mirror.roughness = 0;
		s.add(s.mesh(makeQuad({ -5, 0, 5 }, { 10, 0, 0 }, { 0, 0, -10 })), s.material(mirror));
		s.commit();
		const spkCamera camera = Scene::lookAt({ 0, 1, 0.0001f }, { 0, 0, 0 }, 1);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(16, 16, 2);
		const double sine = std::sin(0.1);
		expectNear("sun disc in a mirror", mean(s.render(256), 1) * kPi * sine * sine, 1.0, 0.02);
	}
	{
		// Many lights of very different power still add up.
		Scene s;
		std::vector<spkLight> lights;
		double expected = 0;
		for (int i = 0; i < 20; ++i)
		{
			spkLight l = makeLight(SPK_LIGHT_POINT);
			l.position[0] = float(i) * 0.5f - 5;
			l.position[1] = 1.0f + float(i % 4);
			const float power = i % 5 == 0 ? 20.0f : 0.5f;
			l.intensity[0] = l.intensity[1] = l.intensity[2] = power;
			lights.push_back(l);
			const double d2 = double(l.position[0]) * l.position[0] + double(l.position[1]) * l.position[1];
			expected += albedo / kPi * power * l.position[1] / std::pow(d2, 1.5);
		}
		SPK_VERIFY(spkSetLights(s.engine, lights.data(), 20));
		expectNear("twenty point lights", floorRadiance(s, 1024) / expected, 1.0, 0.015);
	}
}

void testIes()
{
	// Intensity falls linearly from 1000 cd straight down to 0 at 90 degrees.
	const char* text = "IESNA:LM-63-2002\n[TEST] unit test\nTILT=NONE\n1 1000 1.0 3 1 1 2 0 0 0\n1.0 1.0 50\n0 45 90\n0\n1000 500 0\n";
	Scene s;
	uint32_t texture = 0;
	float peak = 0;
	SPK_VERIFY(spkCreateIesTexture(s.engine, text, std::strlen(text), &texture, &peak));
	expectNear("IES peak candela", peak, 1000, 1e-3);
	spkLight l = makeLight(SPK_LIGHT_POINT);
	l.iesTexture = texture;
	l.position[0] = 1;
	l.position[1] = 1;
	l.intensity[0] = l.intensity[1] = l.intensity[2] = 10;
	SPK_VERIFY(spkSetLights(s.engine, &l, 1));
	expectNear("IES light at 45 degrees", floorRadiance(s), 0.5 / kPi * 10 * 0.5 * std::sqrt(0.5) / 2, 3e-3);
	const char* broken = "IESNA:LM-63-2002\nTILT=NONE\n1 1000 1.0 3 1 1";
	expect(spkCreateIesTexture(s.engine, broken, std::strlen(broken), &texture, nullptr) == SPK_ERROR_INVALID_ARGUMENT,
		"a truncated IES file is rejected", 0, 0);
}

void testDaylight()
{
	auto render = [](float elevation, double* skyColor, double* sunRatio) {
		Scene s;
		spkDaylight d;
		spkInitDaylight(&d);
		d.sunDirection[0] = std::cos(elevation);
		d.sunDirection[1] = std::sin(elevation);
		d.sunDirection[2] = 0;
		SPK_VERIFY(spkSetDaylight(s.engine, &d));
		const double lit = floorRadiance(s, 256);
		d.sunIntensity = 0;
		SPK_VERIFY(spkSetDaylight(s.engine, &d));
		const spkCamera up = Scene::lookAt({ 0, 1, 0 }, { 0, 2, 0 }, 20);
		SPK_VERIFY(spkSetCamera(s.engine, &up));
		const auto zenith = s.render(256);
		for (int c = 0; c < 3; ++c)
			skyColor[c] = mean(zenith, c);
		const spkCamera down = Scene::lookAt({ 0, 1, 0.0001f }, { 0, 0, 0 }, 0.5f);
		SPK_VERIFY(spkSetCamera(s.engine, &down));
		const double shaded = mean(s.render(256), 1);
		*sunRatio = lit / shaded;
		return lit;
	};
	double noonSky[3], noonRatio, duskSky[3], duskRatio;
	const double noon = render(1.2f, noonSky, &noonRatio), dusk = render(0.03f, duskSky, &duskRatio);
	expect(noonSky[2] > 1.5 * noonSky[0], "noon sky is blue", noonSky[2] / noonSky[0], 2.5);
	expect(noonRatio > 4 && noonRatio < 40, "sun dominates at noon", noonRatio, 10);
	expect(dusk < 0.15 * noon, "low sun is much weaker", dusk / noon, 0.05);

	// Colour of the sunlight itself: neutral at noon, red near the horizon.
	auto redness = [](float elevation) {
		Scene s;
		spkDaylight d;
		spkInitDaylight(&d);
		d.sunDirection[0] = std::cos(elevation);
		d.sunDirection[1] = std::sin(elevation);
		d.sunDirection[2] = 0;
		SPK_VERIFY(spkSetDaylight(s.engine, &d));
		const spkCamera camera = Scene::lookAt({ 0, 0, 0 }, { d.sunDirection[0], d.sunDirection[1], 0 }, 0.2f);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(16, 16, 1);
		const auto image = s.render(256);
		return mean(image, 0) / std::max(mean(image, 2), 1e-9);
	};
	const double high = redness(1.2f), low = redness(0.05f);
	expect(high < 1.6, "high sun is nearly white", high, 1.2);
	expect(low > 3 * high, "setting sun is red", low, 5);
}

void testMotionBlur()
{
	auto camera = [](Scene& s) {
		spkCamera c = Scene::lookAt({ 0, 0, 5 }, { 0, 0, 0 }, 1);
		c.projection = SPK_ORTHOGRAPHIC;
		c.horizontalFov = 4;
		SPK_VERIFY(spkSetCamera(s.engine, &c));
		s.settings(64, 16, 1);
		return c;
	};
	auto coverage = [](const std::vector<float>& image, int x) { return double(image[size_t((8 * 64 + x) * 4 + 3)]); };
	const MeshData card = makeQuad({ -0.5f, -5, 0 }, { 1, 0, 0 }, { 0, 10, 0 });
	// A card of width 1 crosses from x = -1 to 1: a point at x is covered for the time the
	// card needs to pass it, min(x + 1.5, 1, 1.5 - x) / 2.
	auto check = [&](const std::vector<float>& image, const char* what) {
		double worst = 0;
		for (int x = 0; x < 64; ++x)
		{
			const double position = (x + 0.5) / 16 - 2;
			const double expected = std::clamp(std::min({ position + 1.5, 1.0, 1.5 - position }) / 2, 0.0, 1.0);
			worst = std::max(worst, std::abs(coverage(image, x) - expected));
		}
		expect(worst < 0.025, what, worst, 0);
	};
	{
		Scene s;
		s.add(s.mesh(card), s.material(makeMaterial(1, 1, 1)), { -1, 0, 0 });
		s.commit();
		float end[12] = { 1, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 0 };
		SPK_VERIFY(spkSetInstanceMotion(s.engine, end, 2));
		camera(s);
		check(s.render(256), "transform motion blur, largest error");
		SPK_VERIFY(spkSetInstanceMotion(s.engine, nullptr, 1));
		expectNear("motion can be removed", coverage(s.render(16), 16), 1.0, 1e-6);
	}
	{
		Scene s;
		MeshData start = card, end = card;
		for (size_t i = 0; i < start.positions.size(); i += 3)
		{
			start.positions[i] -= 1;
			end.positions[i] += 1;
		}
		const uint32_t id = s.mesh(start);
		s.add(id, s.material(makeMaterial(1, 1, 1)));
		s.commit();
		SPK_VERIFY(spkSetGeometryMotion(s.engine, id, end.positions.data(), nullptr, 2));
		camera(s);
		check(s.render(256), "deformation motion blur, largest error");
	}
	{
		Scene s;
		s.add(s.mesh(card), s.material(makeMaterial(1, 1, 1)));
		s.commit();
		spkCamera from = camera(s), to = from;
		from.position[0] = 1;
		to.position[0] = -1;
		SPK_VERIFY(spkSetCamera(s.engine, &from));
		SPK_VERIFY(spkSetCameraMotion(s.engine, &to, 2));
		check(s.render(256), "camera motion blur, largest error");
	}
	{
		// A moving emitter is not in the light list; its light must arrive nevertheless.
		auto lit = [](bool moving) {
			Scene s;
			spkMaterial light = makeMaterial(0, 0, 0);
			light.emission[0] = light.emission[1] = light.emission[2] = 5;
			s.add(s.mesh(makeQuad({ -2, 2, -2 }, { 4, 0, 0 }, { 0, 0, 4 })), s.material(light));
			spkMaterial floor = makeMaterial(0.5f, 0.5f, 0.5f);
			floor.ior = 1;
			s.add(s.mesh(makeQuad({ -50, 0, 50 }, { 100, 0, 0 }, { 0, 0, -100 })), s.material(floor));
			s.commit();
			std::vector<float> same;
			for (int i = 0; i < 2; ++i)
				same.insert(same.end(), s.instances[size_t(i)].transform, s.instances[size_t(i)].transform + 12);
			if (moving)
				SPK_VERIFY(spkSetInstanceMotion(s.engine, same.data(), 2));
			const spkCamera c = Scene::lookAt({ 0, 1, 0.0001f }, { 0, 0, 0 }, 1);
			SPK_VERIFY(spkSetCamera(s.engine, &c));
			s.settings(32, 32, 1);
			return mean(s.render(512), 1);
		};
		expectNear("moving emitter keeps its light", lit(true) / lit(false), 1.0, 0.01);
	}
}

void testBlackBody()
{
	// An optically thick, purely absorbing volume of uniform temperature glows like a black
	// body. Compare its colour with Planck's law integrated on the host.
	for (float kelvin : { 1800.0f, 6500.0f })
	{
		double xyz[3] = {};
		const double c2 = 1.438776877e7;
		for (int i = 0; i < 81; ++i)
		{
			const double l = 380 + 5.0 * i, weight = i == 0 || i == 80 ? 2.5 : 5.0;
			const double planck = std::pow(560 / l, 5) * (std::exp(c2 / (560 * 6500)) - 1) / (std::exp(c2 / (l * kelvin)) - 1);
			for (int k = 0; k < 3; ++k)
				xyz[k] += weight * kSpectrum[i][0][k] * planck;
		}
		const double red = 3.2409699 * xyz[0] - 1.5373832 * xyz[1] - 0.4986108 * xyz[2];
		const double green = -0.9692436 * xyz[0] + 1.8759675 * xyz[1] + 0.0415551 * xyz[2];
		Scene s;
		const std::vector<float> density(8, 1.0f), temperature(8, kelvin);
		spkVolumeDesc d{ density.data(), temperature.data(), 2, 2, 2 };
		uint32_t id = 0;
		SPK_VERIFY(spkCreateVolume(s.engine, &d, &id));
		spkMaterial m = makeMaterial(0, 0, 0);
		m.volumeDensity = 40;
		m.volumeEmission = 1;
		s.add(id, s.material(m), { -1, -1, -1 }, { 2, 2, 2 });
		s.commit();
		const spkCamera camera = Scene::lookAt({ 0, 0, 5 }, { 0, 0, 0 }, 5);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(32, 32, 4);
		const auto image = s.render(256);
		expectNear("black body, red over reference", mean(image, 0) / red, 1.0, 0.01);
		expectNear("black body, green over reference", mean(image, 1) / green, 1.0, 0.01);
	}
}

void testLayers()
{
	Scene s;
	spkMaterial floor = makeMaterial(0.6f, 0.5f, 0.4f);
	floor.roughness = 0.2f;
	spkMaterial glass = makeMaterial(1, 1, 1);
	glass.transmission = 1;
	glass.roughness = 0;
	glass.dispersion = 0.01f;
	spkMaterial light = makeMaterial(0, 0, 0);
	light.emission[0] = light.emission[1] = light.emission[2] = 8;
	const uint32_t sphere = s.mesh(makeSphere(64, 32));
	s.add(s.mesh(makeQuad({ -4, -1, 4 }, { 8, 0, 0 }, { 0, 0, -8 })), s.material(floor));
	s.add(sphere, s.material(glass), { -1.1f, 0, 0 });
	s.add(sphere, s.material(floor), { 1.1f, 0, 0 });
	s.add(s.mesh(makeQuad({ -1, 2.5f, -1 }, { 2, 0, 0 }, { 0, 0, 2 })), s.material(light));
	s.commit();
	s.environment(0.3f, 0.4f, 0.6f);
	const spkCamera camera = Scene::lookAt({ 0, 1, 6 }, { 0, 0.8f, 0 }, 60);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(96, 64, 8, 0, 0xfffu, true);
	const auto beauty = s.render(32);
	std::vector<float> sum(beauty.size(), 0.0f);
	for (int aov = SPK_AOV_DIFFUSE_DIRECT; aov <= SPK_AOV_ENVIRONMENT; ++aov)
	{
		const auto layer = s.read(aovImage(spkAov(aov)));
		for (size_t i = 0; i < sum.size(); ++i)
			if (i % 4 != 3)
				sum[i] += layer[i];
	}
	double worst = 0;
	for (size_t i = 0; i < sum.size(); ++i)
		if (i % 4 != 3)
			worst = std::max(worst, double(std::abs(sum[i] - beauty[i])));
	expect(worst < 2e-4, "light layers add up to the beauty", worst, 0);
	for (spkAov aov : { SPK_AOV_DIFFUSE_DIRECT, SPK_AOV_DIFFUSE_INDIRECT, SPK_AOV_REFLECTION_INDIRECT, SPK_AOV_REFRACTION, SPK_AOV_EMISSION, SPK_AOV_ENVIRONMENT })
	{
		const double v = mean(s.read(aovImage(aov)), 1);
		expect(v > 1e-4, "layer carries light", v, 0.1);
	}

	const auto position = s.read(aovImage(SPK_AOV_POSITION));
	const size_t ground = (60 * 96 + 48) * 4;
	expectNear("position layer on the floor", position[ground + 1] / position[ground + 3], -1.0, 1e-3);

	std::vector<uint32_t> ids(96 * 64 * SPK_CRYPTOMATTE_RANKS);
	std::vector<float> weights(ids.size());
	SPK_VERIFY(spkReadCryptomatte(s.engine, 0, ids.data(), weights.data(), ids.size()));
	double difference = 0;
	for (size_t p = 0; p < 96 * 64; ++p)
	{
		double total = 0;
		for (size_t k = 0; k < SPK_CRYPTOMATTE_RANKS; ++k)
			total += weights[p * SPK_CRYPTOMATTE_RANKS + k];
		difference = std::max(difference, std::abs(total - beauty[p * 4 + 3]));
	}
	expect(difference < 1e-5, "cryptomatte coverage equals alpha", difference, 0);
	const size_t onGlass = (40 * 96 + 36) * SPK_CRYPTOMATTE_RANKS;
	expect(ids[onGlass] == 1 && weights[onGlass] > 0.99f, "cryptomatte names the glass sphere", ids[onGlass], 1);

	spkPick pick;
	SPK_VERIFY(spkPickPixel(s.engine, 36, 40, &pick));
	expect(pick.hit && pick.objectId == 1 && pick.material == 1, "pixel picker finds object and material", pick.objectId, 1);
	expect(pick.focusDistance > 4.8 && pick.focusDistance < 5.9, "picked focus distance", pick.focusDistance, 5.2);
	expect(maxDifference(s.read(SPK_IMAGE_BEAUTY), beauty) == 0, "picking leaves the picture alone", 0, 0);
}

void testAutoFocus()
{
	Scene s;
	s.add(s.mesh(makeQuad({ -0.5f, -0.5f, 0 }, { 1, 0, 0 }, { 0, 1, 0 })), s.material(makeMaterial(0, 0, 0)));
	s.commit();
	s.environment(1, 1, 1);
	s.settings(32, 32, 1, 5);
	spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 40);
	camera.lensRadius = 0.3f;
	auto picture = [&](float distance, bool automatic) {
		camera.focusDistance = distance;
		camera.autoFocus = automatic;
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		return s.render(32);
	};
	const auto sharp = picture(4, false);
	const auto blurred = picture(2, false);
	expect(maxDifference(sharp, blurred) > 0.1, "manual focus changes the silhouette", maxDifference(sharp, blurred), 0.1);
	expectNear("centre hit sets the focal plane", maxDifference(sharp, picture(2, true)), 0.0, 1e-5);
	camera.shift[0] = 0.6f;
	const auto missed = picture(2, false);
	expectNear("centre miss keeps manual focus", maxDifference(missed, picture(2, true)), 0.0, 1e-5);
}

void testRegionAndClay()
{
	Scene s;
	spkMaterial red = makeMaterial(0.8f, 0.1f, 0.1f);
	red.ior = 1;
	s.add(s.mesh(makeQuad({ -5, -5, 0 }, { 10, 0, 0 }, { 0, 10, 0 })), s.material(red));
	s.commit();
	s.environment(1, 1, 1);
	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 40);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(32, 32, 1, 5);
	const auto full = s.render(8);
	spkRenderSettings settings{};
	settings.width = settings.height = 32;
	settings.maxDepth = 1;
	settings.rouletteDepth = 4;
	settings.seed = 5;
	settings.regionX = 8;
	settings.regionY = 4;
	settings.regionWidth = 16;
	settings.regionHeight = 10;
	SPK_VERIFY(spkSetRenderSettings(s.engine, &settings));
	const auto part = s.render(8);
	double inside = 0, outside = 0;
	for (size_t y = 0; y < 32; ++y)
		for (size_t x = 0; x < 32; ++x)
		{
			const bool in = x >= 8 && x < 24 && y >= 4 && y < 14;
			const size_t i = (y * 32 + x) * 4;
			if (in)
				inside = std::max(inside, double(std::abs(part[i] - full[i])));
			else
				outside = std::max(outside, double(std::abs(part[i])));
		}
	expect(inside == 0 && outside == 0, "region equals that part of the full picture", inside + outside, 0);
	settings.regionWidth = 0;
	settings.clay = SPK_CLAY_WHITE;
	SPK_VERIFY(spkSetRenderSettings(s.engine, &settings));
	s.render(1);
	const auto clay = s.read(SPK_IMAGE_ALBEDO);
	expectNear("white clay replaces the colour", mean(clay, 1), 0.7, 1e-4);
	settings.clay = SPK_CLAY_COLORED;
	SPK_VERIFY(spkSetRenderSettings(s.engine, &settings));
	s.render(1);
	expectNear("coloured clay keeps it", mean(s.read(SPK_IMAGE_ALBEDO), 0), 0.8, 1e-4);
}

} // namespace

void addLightTests(TestList& tests)
{
	tests.insert(tests.end(), { { "punctual", testPunctualLights }, { "ies", testIes }, { "daylight", testDaylight },
		{ "motion", testMotionBlur }, { "black body", testBlackBody }, { "aov", testLayers }, { "region", testRegionAndClay },
		{ "autofocus", testAutoFocus } });
}
