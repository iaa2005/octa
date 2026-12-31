// Renders a scene that exercises every geometry and material type and writes a PNG.
// Usage: spektra_demo <output.png> [samples] [width] [height]
#include "PngWriter.h"
#include "SceneHelpers.h"

#include <algorithm>
#include <cstdlib>

namespace
{

float hash(uint32_t v)
{
	v = v * 747796405u + 2891336453u;
	v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
	return float((v >> 22u ^ v) & 0xffffffu) / 16777216.0f;
}

void buildScene(Scene& s, uint32_t width, uint32_t height)
{
	const uint32_t sphere = s.mesh(makeSphere(256, 128));

	std::vector<uint8_t> checker(512 * 512 * 4);
	for (uint32_t i = 0; i < 512 * 512; ++i)
	{
		const bool on = (i % 512 / 32 + i / 512 / 32) % 2;
		for (uint32_t c = 0; c < 4; ++c)
			checker[i * 4 + c] = on ? 205 : 120;
	}
	spkTextureDesc texture{ checker.data(), 512, 512, SPK_TEXTURE_RGBA8_SRGB };
	spkMaterial floor = makeMaterial(1, 1, 1);
	SPK_VERIFY(spkCreateTexture(s.engine, &texture, &floor.baseColorTexture));
	floor.roughness = 0.35f;
	s.add(s.mesh(makeQuad({ -12, 0, 8 }, { 24, 0, 0 }, { 0, 0, -20 })), s.material(floor));

	spkMaterial glass = makeMaterial(1, 1, 1);
	glass.transmission = 1;
	glass.roughness = 0;
	glass.ior = 1.6f;
	glass.dispersion = 0.025f;
	s.add(sphere, s.material(glass), { -1.25f, 1, 1.2f });

	spkMaterial gold = makeMaterial(1.0f, 0.71f, 0.29f);
	gold.metallic = 1;
	gold.roughness = 0.22f;
	s.add(sphere, s.material(gold), { 1.15f, 1, 0.2f });

	spkMaterial paint = makeMaterial(0.55f, 0.02f, 0.03f);
	paint.roughness = 0.6f;
	paint.coat = 1;
	s.add(sphere, s.material(paint), { -3.6f, 1, -0.6f });

	spkMaterial absorbing = makeMaterial(1, 1, 1);
	absorbing.transmission = 1;
	absorbing.roughness = 0.12f;
	absorbing.transmissionColor[0] = 0.1f;
	absorbing.transmissionColor[1] = 0.65f;
	absorbing.transmissionColor[2] = 0.45f;
	absorbing.transmissionDepth = 1.0f;
	s.add(sphere, s.material(absorbing), { 0.15f, 0.5f, 2.5f }, { 0.5f, 0.5f, 0.5f });

	// Fur ball: cubic B-splines.
	std::vector<float> points;
	std::vector<uint32_t> segments;
	for (uint32_t i = 0; i < 14000; ++i)
	{
		const float z = 1.0f - 2.0f * hash(i * 3), phi = 6.2831853f * hash(i * 3 + 1);
		const float r = std::sqrt(1.0f - z * z);
		const Vec n = { r * std::cos(phi), z, r * std::sin(phi) };
		const float length = 0.35f + 0.25f * hash(i * 3 + 2);
		const uint32_t first = uint32_t(points.size() / 4);
		for (int k = 0; k < 6; ++k)
		{
			const float t = float(k) / 5.0f;
			points.insert(points.end(), { n.x * (0.7f + length * t) + 0.12f * t * std::sin(9.0f * n.y + 4.0f * t),
				n.y * (0.7f + length * t) - 0.35f * t * t, n.z * (0.7f + length * t) + 0.12f * t * std::cos(8.0f * n.x),
				0.006f * (1.0f - 0.8f * t) });
			if (k < 3)
				segments.push_back(first + uint32_t(k));
		}
	}
	spkCurvesDesc curves{ points.data(), uint32_t(points.size() / 4), segments.data(), uint32_t(segments.size()), 3, 0 };
	uint32_t fur = 0;
	SPK_VERIFY(spkCreateCurves(s.engine, &curves, &fur));
	spkMaterial hair = makeMaterial(0.55f, 0.3f, 0.14f);
	hair.roughness = 0.35f;
	const uint32_t hairMaterial = s.material(hair);
	s.add(fur, hairMaterial, { 3.55f, 1.05f, -0.9f });
	s.add(sphere, hairMaterial, { 3.55f, 1.05f, -0.9f }, { 0.72f, 0.72f, 0.72f });

	// Cloud: dense grid with a noisy falloff.
	const uint32_t n = 64;
	std::vector<float> density(size_t(n) * n * n);
	for (uint32_t z = 0; z < n; ++z)
		for (uint32_t y = 0; y < n; ++y)
			for (uint32_t x = 0; x < n; ++x)
			{
				const float u = (float(x) + 0.5f) / n * 2 - 1, v = (float(y) + 0.5f) / n * 2 - 1, w = (float(z) + 0.5f) / n * 2 - 1;
				const float d = 0.62f - std::sqrt(u * u + v * v * 2.2f + w * w) + 0.14f * std::sin(7 * u + 3 * w) * std::sin(8 * v + 1)
					+ 0.09f * std::sin(17 * u) * std::sin(15 * w + 2) + 0.05f * std::sin(29 * v + 11 * u);
				density[(size_t(z) * n + y) * n + x] = std::clamp(d * 5.0f, 0.0f, 1.0f);
			}
	spkVolumeDesc volume{ density.data(), nullptr, n, n, n };
	uint32_t cloud = 0;
	SPK_VERIFY(spkCreateVolume(s.engine, &volume, &cloud));
	spkMaterial smoke = makeMaterial(0.98f, 0.98f, 0.98f);
	smoke.volumeDensity = 9;
	smoke.volumeAnisotropy = 0.3f;
	s.add(cloud, s.material(smoke), { -2.3f, 1.9f, -5.2f }, { 4.6f, 2.6f, 2.8f });

	// Instanced beads.
	spkMaterial bead = makeMaterial(0.1f, 0.25f, 0.7f);
	bead.roughness = 0.2f;
	const uint32_t beadMaterial = s.material(bead);
	for (int i = 0; i < 240; ++i)
	{
		const float angle = float(i) * 0.131f, radius = 2.3f + 0.012f * float(i);
		s.add(sphere, beadMaterial, { radius * std::cos(angle), 0.07f, 1.0f + 0.75f * radius * std::sin(angle) }, { 0.07f, 0.07f, 0.07f });
	}

	spkMaterial key = makeMaterial(0, 0, 0);
	key.emission[0] = 34;
	key.emission[1] = 29;
	key.emission[2] = 23;
	s.add(s.mesh(makeQuad({ -4.8f, 5.6f, 1.5f }, { 1.8f, 0.5f, 0 }, { 0, -0.6f, 1.8f })), s.material(key));
	s.commit();

	std::vector<float> sky(256 * 128 * 3);
	for (uint32_t y = 0; y < 128; ++y)
		for (uint32_t x = 0; x < 256; ++x)
		{
			const float up = std::cos((float(y) + 0.5f) / 128 * 3.14159265f);
			const float t = std::pow(std::max(1.0f - std::abs(up), 0.0f), 3.0f);
			const float base[3] = { 0.10f + 0.55f * t, 0.17f + 0.42f * t, 0.34f + 0.30f * t };
			for (int c = 0; c < 3; ++c)
				sky[(size_t(y) * 256 + x) * 3 + size_t(c)] = base[c] * (up < 0 ? 0.4f : 1.0f);
		}
	spkEnvironment e{ sky.data(), 256, 128, { 1, 1, 1 }, 0 };
	SPK_VERIFY(spkSetEnvironment(s.engine, &e));

	spkCamera camera = Scene::lookAt({ 0.2f, 2.6f, 9.5f }, { 0, 1.0f, 0 }, 46);
	camera.lensRadius = 0.05f;
	camera.focusDistance = 8.6f;
	camera.bladeCount = 6;
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(width, height, 14);
}

} // namespace

int main(int argc, char** argv)
{
	if (argc < 2)
	{
		std::printf("usage: spektra_demo <output.png> [samples] [width] [height]\n");
		return 2;
	}
	try
	{
		const uint32_t samples = argc > 2 ? uint32_t(std::atoi(argv[2])) : 128;
		const uint32_t width = argc > 3 ? uint32_t(std::atoi(argv[3])) : 1280;
		const uint32_t height = argc > 4 ? uint32_t(std::atoi(argv[4])) : 720;
		Scene s;
		buildScene(s, width, height);
		const auto image = s.render(samples);
		writePng(argv[1], toneMap(image), width, height);
		const spkStats stats = s.stats();
		std::printf("%u samples, %.2f Msamples/s, %llu MiB device memory, %llu MiB BVH, %llu primitives, %llu instances\n",
			stats.samples, stats.megaSamplesPerSecond, (unsigned long long)(stats.deviceBytesUsed >> 20),
			(unsigned long long)(stats.accelerationBytes >> 20), (unsigned long long)stats.uniquePrimitives,
			(unsigned long long)stats.instances);
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "error: %s\n", error.what());
		return 1;
	}
	return 0;
}
