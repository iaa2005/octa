// Denoisers and the camera imager.
#include "TestFramework.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>

namespace
{

// Cornell box style scene with a textured floor.
void buildBox(Scene& s, uint32_t width, uint32_t height)
{
	std::vector<uint8_t> pixels(256 * 256 * 4, 255);
	for (uint32_t i = 0; i < 256 * 256; ++i)
		if ((i % 256 / 32 + i / 256 / 32) % 2)
			pixels[i * 4] = pixels[i * 4 + 1] = pixels[i * 4 + 2] = 90;
	spkTextureDesc d{ pixels.data(), 256, 256, SPK_TEXTURE_RGBA8_SRGB, SPK_WRAP_REPEAT, 0 };
	spkMaterial floor = makeMaterial(0.8f, 0.8f, 0.8f);
	SPK_VERIFY(spkCreateTexture(s.engine, &d, &floor.baseColorTexture));
	spkMaterial light = makeMaterial(0, 0, 0);
	light.emission[0] = light.emission[1] = light.emission[2] = 12;
	light.flags = SPK_MATERIAL_EMIT_FRONT;
	const uint32_t white = s.material(makeMaterial(0.75f, 0.75f, 0.75f)), red = s.material(makeMaterial(0.65f, 0.06f, 0.06f)),
		green = s.material(makeMaterial(0.12f, 0.48f, 0.1f));
	s.add(s.mesh(makeQuad({ -1, -1, 1 }, { 2, 0, 0 }, { 0, 0, -2 })), s.material(floor));
	s.add(s.mesh(makeQuad({ -1, 1, -1 }, { 2, 0, 0 }, { 0, 0, 2 })), white);
	s.add(s.mesh(makeQuad({ -1, -1, -1 }, { 2, 0, 0 }, { 0, 2, 0 })), white);
	s.add(s.mesh(makeQuad({ -1, -1, 1 }, { 0, 0, -2 }, { 0, 2, 0 })), red);
	s.add(s.mesh(makeQuad({ 1, -1, -1 }, { 0, 0, 2 }, { 0, 2, 0 })), green);
	s.add(s.mesh(makeQuad({ -0.3f, 0.99f, -0.3f }, { 0.6f, 0, 0 }, { 0, 0, 0.6f })), s.material(light));
	s.add(s.mesh(makeSphere(128, 64)), white, { 0.3f, -0.6f, 0.2f }, { 0.4f, 0.4f, 0.4f });
	s.commit();
	const spkCamera camera = Scene::lookAt({ 0, 0, 3.6f }, { 0, 0, 0 }, 40);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(width, height, 6);
}

double squaredError(const std::vector<float>& a, const std::vector<float>& b)
{
	// Tone mapped, so that the lamp does not dominate.
	double sum = 0;
	for (size_t i = 0; i < a.size(); ++i)
		if (i % 4 != 3)
		{
			const double x = std::max(a[i], 0.0f), y = std::max(b[i], 0.0f), d = x / (1 + x) - y / (1 + y);
			sum += d * d;
		}
	return sum / (double(a.size()) * 0.75);
}

std::vector<float> process(Scene& s, const spkPostSettings& settings)
{
	std::vector<float> rgba(s.pixels * 4);
	SPK_VERIFY(spkProcessImage(s.engine, &settings, rgba.data(), rgba.size()));
	return rgba;
}

void testSvgf()
{
	Scene s;
	buildBox(s, 192, 192);
	const auto reference = s.render(1024);
	s.settings(192, 192, 6, 7);
	const auto noisy = s.render(4);
	spkPostSettings settings;
	spkInitPostSettings(&settings);
	expect(maxDifference(process(s, settings), noisy) < 1e-4, "neutral imager returns the picture", maxDifference(process(s, settings), noisy), 0);
	settings.denoiser = SPK_DENOISER_SVGF;
	const auto clean = process(s, settings);
	dumpImage("reference", reference, 192);
	dumpImage("noisy", noisy, 192);
	dumpImage("svgf", clean, 192);
	const double before = squaredError(noisy, reference), after = squaredError(clean, reference);
	expect(after < before / 5, "SVGF error over noisy error at 4 samples", after / before, 0.15);

	// Texture contrast on the floor: difference between neighbouring checks.
	auto contrast = [](const std::vector<float>& image) {
		double lo = 1e9, hi = 0;
		for (int x = 24; x < 70; ++x)
		{
			double v = 0;
			for (int y = 168; y < 171; ++y)
				v += image[size_t((y * 192 + x) * 4 + 1)] / 3;
			lo = std::min(lo, v);
			hi = std::max(hi, v);
		}
		return hi / lo;
	};
	expectNear("texture contrast is preserved", contrast(clean) / contrast(reference), 1.0, 0.12);

	// More samples leave less to filter: the result converges to the same picture.
	s.settings(192, 192, 6, 9);
	s.render(512);
	const double converged = squaredError(process(s, settings), reference);
	expect(converged < 1e-4, "denoised picture converges", converged, 0);

	const auto start = std::chrono::steady_clock::now();
	for (int i = 0; i < 10; ++i)
		process(s, settings);
	std::printf("    SVGF 192x192 including transfers: %.2f ms\n",
		std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 10);
}

void testTemporal()
{
	// After a small camera move the previous view helps the first sample of the new one.
	auto error = [](bool temporal) {
		Scene s;
		buildBox(s, 160, 160);
		const spkCamera moved = Scene::lookAt({ 0.12f, 0.03f, 3.6f }, { 0, 0, 0 }, 40);
		SPK_VERIFY(spkSetCamera(s.engine, &moved));
		const auto reference = s.render(1024);
		const spkCamera first = Scene::lookAt({ 0, 0, 3.6f }, { 0, 0, 0 }, 40);
		SPK_VERIFY(spkSetCamera(s.engine, &first));
		spkPostSettings settings;
		spkInitPostSettings(&settings);
		settings.denoiser = SPK_DENOISER_SVGF;
		settings.temporal = temporal;
		s.settings(160, 160, 6, 3);
		s.render(16);
		process(s, settings);
		s.settings(160, 160, 6, 4);
		SPK_VERIFY(spkSetCamera(s.engine, &moved));
		s.render(1);
		return squaredError(process(s, settings), reference);
	};
	const double with = error(true), without = error(false);
	expect(with < 0.7 * without, "reprojected history lowers the error", with / without, 0.5);
}

void testOidn()
{
	Scene s;
	buildBox(s, 192, 192);
	const auto reference = s.render(1024);
	s.settings(192, 192, 6, 7);
	const auto noisy = s.render(4);
	spkPostSettings settings;
	spkInitPostSettings(&settings);
	settings.denoiser = SPK_DENOISER_OIDN;
	settings.oidnLibrary = "Z:/does/not/exist/OpenImageDenoise.dll";
	const auto fallback = process(s, settings);
	expect(s.stats().denoiserUsed == SPK_DENOISER_SVGF, "missing library falls back to SVGF", s.stats().denoiserUsed, SPK_DENOISER_SVGF);
	expect(squaredError(fallback, reference) < squaredError(noisy, reference) / 5, "and still denoises", squaredError(fallback, reference), 0);
	const char* library = std::getenv("SPEKTRA_OIDN");
	if (!library)
	{
		std::printf("    set SPEKTRA_OIDN to the path of OpenImageDenoise.dll to test it\n");
		return;
	}
	settings.oidnLibrary = library;
	const auto clean = process(s, settings);
	expect(s.stats().denoiserUsed == SPK_DENOISER_OIDN, "Open Image Denoise runs", s.stats().denoiserUsed, SPK_DENOISER_OIDN);
	const double ratio = squaredError(clean, reference) / squaredError(noisy, reference);
	expect(ratio < 1.0 / 15, "OIDN error over noisy error at 4 samples", ratio, 0.03);
}

void testImager()
{
	Scene s;
	spkMaterial m = makeMaterial(0, 0, 0);
	m.emission[0] = 0.4f;
	m.emission[1] = 0.2f;
	m.emission[2] = 0.1f;
	s.add(s.mesh(makeQuad({ -5, -5, 0 }, { 10, 0, 0 }, { 0, 10, 0 })), s.material(m));
	s.commit();
	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 40);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(33, 33, 1);
	s.render(512);
	const size_t center = (16 * 33 + 16) * 4;
	spkPostSettings settings;
	auto reset = [&] { spkInitPostSettings(&settings); };
	reset();
	const auto plain = process(s, settings);
	settings.exposure = 2;
	expectNear("exposure doubles", process(s, settings)[center] / plain[center], 2.0, 1e-3);
	reset();
	settings.saturation = 0;
	const auto grey = process(s, settings);
	expectNear("no saturation is grey", grey[center] - grey[center + 2], 0.0, 1e-5);
	reset();
	settings.whiteBalance[0] = 0.4f;
	settings.whiteBalance[1] = 0.2f;
	settings.whiteBalance[2] = 0.1f;
	const auto white = process(s, settings);
	expectNear("white balance neutralises its colour", mean(white, 0) / mean(white, 2), 1.0, 0.01);
	reset();
	settings.vignetting = 1;
	const auto dark = process(s, settings);
	expectNear("vignetting leaves the centre", dark[center] / plain[center], 1.0, 1e-3);
	expectNear("cos^4 falloff in the corner", dark[1] / plain[1], 0.25, 0.02);
	reset();
	settings.gamma = 2;
	expectNear("gamma", process(s, settings)[center + 1], std::sqrt(plain[center + 1]), 1e-3);
	reset();
	settings.linearResponse = 1;
	settings.filmGamma = 2.2f;
	for (float screen : { 0.03f, 0.2f, 0.75f })
	{
		settings.exposure = std::pow(screen, 2.2f) / plain[center + 1];
		const double linear = process(s, settings)[center + 1];
		const double display = linear <= 0.0031308 ? 12.92 * linear : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
		expectNear("linear response uses only the requested display gamma", display, screen, 1e-4);
	}
	reset();
	// A LUT that swaps red and blue.
	const uint32_t n = 9;
	std::vector<float> lut;
	for (uint32_t b = 0; b < n; ++b)
		for (uint32_t g = 0; g < n; ++g)
			for (uint32_t r = 0; r < n; ++r)
				lut.insert(lut.end(), { float(b) / (n - 1), float(g) / (n - 1), float(r) / (n - 1) });
	settings.lut = lut.data();
	settings.lutSize = n;
	const auto swapped = process(s, settings);
	expectNear("LUT swaps channels", swapped[center + 2], plain[center], 1e-3);
	reset();
	// A film curve gives what an sRGB screen shows: 0.15 of the light that makes white is a mid tone of this one.
	settings.film = 20;
	settings.exposure = 0.1f / plain[center + 1];
	const double shown = process(s, settings)[center + 1];
	expectNear("film response", 1.055 * std::pow(shown, 1 / 2.4) - 0.055, 0.457 + (0.519 - 0.457) * (std::sqrt(0.1) * 20 - 6), 0.005);
	settings.exposure = 1000;
	expectNear("film ends at white", process(s, settings)[center + 1], 1.0, 1e-3);
	expect(std::string(spkGetFilmName(20)) == "Agfacolor Ultra 50" && std::string(spkGetFilmName(0)) == "Linear", "film names", 1, 1);
	reset();
	settings.saturateToWhite = 1;
	settings.exposure = 100;
	const auto burnt = process(s, settings);
	expectNear("strong light turns white", burnt[center] / burnt[center + 2], 1.0, 0.01);
	reset();
	settings.highlightCompression = 1;
	settings.exposure = 100;
	const auto compressed = process(s, settings);
	expect(compressed[center] < 0.2 * 100 * plain[center], "highlights are compressed", compressed[center] / (100 * plain[center]), 0.1);
	settings.highlightCompression = 0.5f;
	settings.exposure = 1 / plain[center + 1];
	expectNear("white at half compression", process(s, settings)[center + 1], 1 / std::sqrt(1 + 2 * 0.5 / 1.5), 1e-3);
	// A gamma of the light that reaches the film is an exposure for this pixel; one of the picture is not.
	reset();
	settings.film = 20;
	settings.exposure = 0.04f / plain[center + 1];
	settings.filmGamma = 2;
	settings.filmGammaFirst = 1;
	const double before = process(s, settings)[center + 1];
	settings.exposure = 0.2f / plain[center + 1];
	settings.filmGamma = 1;
	expectNear("gamma before the film", before, process(s, settings)[center + 1], 1e-3);
	settings.film = SPK_FILM_COUNT - 1;
	expect(process(s, settings)[center + 1] > 0 && std::string(spkGetFilmName(SPK_FILM_COUNT - 1)) == "Digital FP2900Z", "the last film", 1, 1);
}

void testBloom()
{
	Scene s;
	spkMaterial m = makeMaterial(0, 0, 0);
	m.emission[0] = m.emission[1] = m.emission[2] = 100;
	s.add(s.mesh(makeQuad({ -0.1f, -0.1f, 0 }, { 0.2f, 0, 0 }, { 0, 0.2f, 0 })), s.material(m));
	s.commit();
	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 60);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(128, 128, 1);
	s.render(32);
	spkPostSettings settings;
	spkInitPostSettings(&settings);
	const auto plain = process(s, settings);
	settings.bloom = 0.5f;
	const auto bloom = process(s, settings);
	expectNear("bloom moves light without creating it", mean(bloom, 1) / mean(plain, 1), 1.0, 0.05);
	expect(bloom[(64 * 128 + 80) * 4] > 0.01 && plain[(64 * 128 + 80) * 4] == 0, "light spreads around the source", bloom[(64 * 128 + 80) * 4], 0.1);
	settings.bloomCutoff = 1e4f;
	const auto kept = process(s, settings);
	expect(kept[(64 * 128 + 80) * 4] == 0 && std::abs(mean(kept, 1) / mean(plain, 1) - 1.0) < 1e-3, "light below the cutoff stays where it is", kept[(64 * 128 + 80) * 4], 0);
	settings.bloomCutoff = 1e-4f;
	const auto all = process(s, settings);
	expectNear("and a low one lets everything through", all[(64 * 128 + 80) * 4] / bloom[(64 * 128 + 80) * 4], 1.0, 0.02);
	settings.bloomCutoff = 0;
	settings.bloom = 0;
	settings.glow = 0.1f;
	const auto glow = process(s, settings);
	expect(mean(glow, 1) > 1.2 * mean(plain, 1), "a glow is added to bright light", mean(glow, 1) / mean(plain, 1), 1.6);
	settings.exposure = 0.01f;
	const auto dim = process(s, settings);
	expectNear("dim light does not glow", mean(dim, 1) / mean(plain, 1), 0.01, 1e-4);
	settings.exposure = 1;
	settings.glow = 0;
	settings.veil = 0.2f;
	const auto veiled = process(s, settings);
	expectNear("the veil adds its share of the picture", mean(veiled, 1) / mean(plain, 1), 1.2, 0.03);
	expect(veiled[1] > 0, "and reaches the corners", veiled[1], 0.01);
	settings.veil = 0;
	settings.glare = 0.5f;
	settings.glareRays = 4;
	const auto glare = process(s, settings);
	const double along = glare[(64 * 128 + 84) * 4], diagonal = glare[(78 * 128 + 78) * 4];
	expect(along > 10 * std::max(diagonal, 1e-6), "glare streaks follow the rays", along, 0.1);
}

// The glow of a lamp outside the render region stays when the region is rendered on its own.
void testRegionGlow()
{
	Scene s;
	buildBox(s, 128, 128);
	spkPostSettings settings;
	spkInitPostSettings(&settings);
	settings.temporal = 1;
	settings.bloom = 0.5f;
	settings.glow = 0.5f;
	settings.veil = 0.1f;
	s.render(64);
	const auto full = process(s, settings);
	spkRenderSettings part{};
	part.width = part.height = 128;
	part.maxDepth = 6;
	part.regionX = 40;
	part.regionY = 36;
	part.regionWidth = 48;
	part.regionHeight = 40;
	SPK_VERIFY(spkSetRenderSettings(s.engine, &part));
	s.render(64);
	auto difference = [&](const std::vector<float>& image) {
		double wanted = 0, found = 0;
		for (size_t y = 36; y < 76; ++y)
			for (size_t x = 40; x < 88; ++x)
			{
				wanted += full[(y * 128 + x) * 4 + 1];
				found += image[(y * 128 + x) * 4 + 1];
			}
		return std::abs(found / wanted - 1.0);
	};
	const double kept = difference(process(s, settings)), again = difference(process(s, settings));
	settings.temporal = 0;
	const double alone = difference(process(s, settings));
	expect(kept < 0.02 && again < 0.02, "a region keeps the glow from outside", std::max(kept, again), 0.0);
	expect(alone > 0.05, "which is missing when nothing is known about it", alone, 0.1);
}

} // namespace

void addPostTests(TestList& tests)
{
	tests.insert(tests.end(), { { "svgf", testSvgf }, { "temporal", testTemporal }, { "oidn", testOidn }, { "imager", testImager },
		{ "bloom", testBloom }, { "region_glow", testRegionGlow } });
}
