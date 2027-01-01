// End-to-end tests: render scenes with known solutions on the real device and compare.
#include "TestFramework.h"

#include <algorithm>

namespace
{

// A sphere that fills the whole narrow view, lit by a uniform environment of radiance 1.
std::vector<float> furnace(const spkMaterial& material, uint32_t samples, uint32_t depth, float r = 1, float g = 1, float b = 1)
{
	Scene s;
	s.add(s.mesh(makeSphere(256, 128)), s.material(material));
	s.commit();
	s.environment(r, g, b);
	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 14);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(32, 32, depth);
	return s.render(samples);
}

void testDiffuseSpectrum()
{
	// A convex Lambertian object in a white furnace shows exactly its albedo, which checks
	// wavelength sampling, RGB upsampling and the conversion back to RGB together.
	const float colors[][3] = { { 1, 1, 1 }, { 0.8f, 0.2f, 0.1f }, { 0.05f, 0.6f, 0.2f }, { 0.1f, 0.15f, 0.9f } };
	for (const auto& c : colors)
	{
		spkMaterial m = makeMaterial(c[0], c[1], c[2]);
		m.ior = 1.0f;       // index-matched: no specular layer
		const auto image = furnace(m, 512, 4);
		for (int channel = 0; channel < 3; ++channel)
			expectNear("diffuse furnace channel", mean(image, channel), c[channel], 0.006);
	}
}

void testEnergyConservation()
{
	for (float roughness : { 0.0f, 0.3f, 0.7f, 1.0f })
	{
		spkMaterial metal = makeMaterial(1, 1, 1);
		metal.metallic = 1;
		metal.roughness = roughness;
		expectNear("white metal furnace", mean(furnace(metal, 256, 4), 1), 1.0, 0.015);
	}
	for (float roughness : { 0.0f, 0.5f })
	{
		spkMaterial plastic = makeMaterial(1, 1, 1);
		plastic.roughness = roughness;
		expectNear("white plastic furnace", mean(furnace(plastic, 256, 4), 1), 1.0, 0.02);
	}
	spkMaterial glass = makeMaterial(1, 1, 1);
	glass.transmission = 1;
	glass.roughness = 0;
	expectNear("clear glass furnace", mean(furnace(glass, 512, 64), 1), 1.0, 0.01);
	glass.dispersion = 0.02f;
	const auto dispersed = furnace(glass, 2048, 64);
	for (int channel = 0; channel < 3; ++channel)
		expectNear("dispersive glass furnace channel", mean(dispersed, channel), 1.0, 0.02);
	glass.dispersion = 0;
	glass.flags = SPK_MATERIAL_THIN_WALL;
	expectNear("thin glass furnace", mean(furnace(glass, 512, 64), 1), 1.0, 0.01);
	spkMaterial coated = makeMaterial(1, 1, 1);
	coated.metallic = 1;
	coated.coat = 1;
	coated.roughness = 0.4f;
	const double value = mean(furnace(coated, 256, 8), 1);
	expect(value <= 1.005 && value > 0.9, "coated metal never gains energy", value, 1.0);
}

void testAreaLight()
{
	// Irradiance at the centre below a parallel square light, compared with the closed form.
	const double a = 0.5, h = 1.5, radiance = 5.0, albedo = 0.6;
	const double x = a / h;
	const double formFactor = 4.0 * (2.0 / 3.14159265358979 / 1.0) * 0.5 * (x / std::sqrt(1 + x * x)) * std::atan(x / std::sqrt(1 + x * x));
	Scene s;
	spkMaterial floor = makeMaterial(float(albedo), float(albedo), float(albedo));
	floor.ior = 1.0f;
	spkMaterial light = makeMaterial(0, 0, 0);
	light.emission[0] = light.emission[1] = light.emission[2] = float(radiance);
	s.add(s.mesh(makeQuad({ -5, 0, 5 }, { 10, 0, 0 }, { 0, 0, -10 })), s.material(floor));
	s.add(s.mesh(makeQuad({ -0.5f, float(h), -0.5f }, { 1, 0, 0 }, { 0, 0, 1 })), s.material(light));
	s.commit();
	const spkCamera camera = Scene::lookAt({ 0, 1.2f, 0.0001f }, { 0, 0, 0 }, 0.5f);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(32, 32, 1);
	expectNear("floor radiance under a square light", mean(s.render(256), 1), albedo * radiance * formFactor, 0.01);
}

void testOneSidedEmission()
{
	// front: lights the floor; back: dark; mirrored instance keeps its front side.
	auto floorRadiance = [](bool facesDown, float mirror) {
		Scene s;
		spkMaterial floor = makeMaterial(0.5f, 0.5f, 0.5f);
		floor.ior = 1.0f;
		spkMaterial light = makeMaterial(0, 0, 0);
		light.emission[0] = light.emission[1] = light.emission[2] = 5;
		light.flags = SPK_MATERIAL_EMIT_FRONT;
		s.add(s.mesh(makeQuad({ -5, 0, 5 }, { 10, 0, 0 }, { 0, 0, -10 })), s.material(floor));
		const Vec u = { 1, 0, 0 }, v = { 0, 0, 1 };
		s.add(s.mesh(makeQuad({ -0.5f, 1.5f, -0.5f }, facesDown ? u : v, facesDown ? v : u)), s.material(light), {}, { mirror, 1, 1 });
		s.commit();
		const spkCamera camera = Scene::lookAt({ 0, 1.2f, 0.0001f }, { 0, 0, 0 }, 1);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(32, 32, 3);
		return mean(s.render(64), 1);
	};
	const double lit = floorRadiance(true, 1);
	expect(lit > 0.2, "front side lights the floor", lit, 0.31);
	expectNear("back side stays dark", floorRadiance(false, 1), 0, 0);
	expectNear("mirrored light keeps its front", floorRadiance(true, -1), lit, 0.01);
}

// A picture behind the scene, and emitters that are only seen.
void testBackplate()
{
	Scene s;
	spkMaterial mirror = makeMaterial(1, 1, 1);
	mirror.metallic = 1;
	mirror.roughness = 0;
	s.add(s.mesh(makeQuad({ -1, -1, 0 }, { 1, 0, 0 }, { 0, 2, 0 })), s.material(mirror));
	spkMaterial matte = makeMaterial(1, 1, 1);
	matte.specular[0] = matte.specular[1] = matte.specular[2] = 0;
	s.add(s.mesh(makeQuad({ 0, -1, 0 }, { 1, 0, 0 }, { 0, 2, 0 })), s.material(matte));
	s.commit();
	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 60);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(64, 64, 4);
	const float light[3] = { 0.25f, 0.25f, 0.25f };
	spkEnvironment e{};
	std::copy(light, light + 3, e.color);
	SPK_VERIFY(spkSetEnvironment(s.engine, &e));
	const uint8_t white[4] = { 255, 255, 255, 255 };
	spkTextureDesc desc{};
	desc.pixels = white;
	desc.width = desc.height = 1;
	desc.format = SPK_TEXTURE_RGBA8_SRGB;
	uint32_t texture = 0;
	SPK_VERIFY(spkCreateTexture(s.engine, &desc, &texture));
	spkBackplate plate{ texture, { 0.8f, 0.8f, 0.8f }, 0, 0, 0, 0 };
	SPK_VERIFY(spkSetBackplate(s.engine, &plate));
	const size_t background = (4 * 64 + 4) * 4, inMirror = (32 * 64 + 24) * 4, onMatte = (32 * 64 + 40) * 4;
	auto image = s.render(256);
	expectNear("the camera sees the picture", image[background], 0.8, 0.01);
	expectNear("a mirror shows the environment", image[inMirror], 0.25, 0.01);
	expectNear("and that lights matte surfaces", image[onMatte], 0.25, 0.01);
	plate.inReflections = 1;
	SPK_VERIFY(spkSetBackplate(s.engine, &plate));
	image = s.render(256);
	expectNear("the mirror can show the picture", image[inMirror], 0.8, 0.01);
	expectNear("matte surfaces do not change", image[onMatte], 0.25, 0.01);
	plate.texture = SPK_NONE;
	SPK_VERIFY(spkSetBackplate(s.engine, &plate));

	// A map moved up by a quarter of its height: what was below the horizon stands at 30 degrees.
	std::vector<float> map(8 * 8 * 3, 0.0f);
	std::fill_n(map.begin() + 4 * 8 * 3, 2 * 8 * 3, 1.0f);
	e = {};
	e.pixels = map.data();
	e.width = e.height = 8;
	e.color[0] = e.color[1] = e.color[2] = 1;
	e.offset = 0.25f;
	SPK_VERIFY(spkSetEnvironment(s.engine, &e));
	const spkCamera up = Scene::lookAt({ 0, 0, 40 }, { 0, 11.5f, 60 }, 10);
	SPK_VERIFY(spkSetCamera(s.engine, &up));
	expect(mean(s.render(64), 1) > 0.9, "the offset moves the map up", mean(s.render(16), 1), 1.0);
}

void testSeenOnlyEmission()
{
	Scene s;
	spkMaterial lamp = makeMaterial(0, 0, 0);
	lamp.emission[0] = lamp.emission[1] = lamp.emission[2] = 1;
	lamp.flags = SPK_MATERIAL_EMIT_SEEN_ONLY;
	s.add(s.mesh(makeQuad({ -9, -9, -1 }, { 18, 0, 0 }, { 0, 18, 0 })), s.material(lamp));
	spkMaterial matte = makeMaterial(1, 1, 1);
	matte.specular[0] = matte.specular[1] = matte.specular[2] = 0;
	s.add(s.mesh(makeQuad({ -9, -2, -1 }, { 18, 0, 0 }, { 0, 0, 9 })), s.material(matte));
	s.commit();
	const spkCamera camera = Scene::lookAt({ 0, 0, 6 }, { 0, -1.0f, 0 }, 40);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(32, 32, 4);
	const auto image = s.render(64);
	expectNear("the lamp is seen", image[(4 * 32 + 16) * 4], 1.0, 0.01);
	expectNear("but lights nothing", image[(30 * 32 + 16) * 4], 0.0, 1e-6);
}

void testEnvironmentSampling()
{
	// A small bright patch overhead: E = integral of L cos over the patch.
	const uint32_t width = 256, height = 128;
	std::vector<float> map(size_t(width) * height * 3, 0.0f);
	double irradiance = 0.0;
	for (uint32_t y = 10; y < 20; ++y)
		for (uint32_t x = 40; x < 60; ++x)
		{
			for (int c = 0; c < 3; ++c)
				map[(size_t(y) * width + x) * 3 + size_t(c)] = 100.0f;
			const double theta = (y + 0.5) * 3.14159265358979 / height;
			irradiance += 100.0 * std::cos(theta) * std::sin(theta) * (3.14159265358979 / height) * (6.28318530717959 / width);
		}
	Scene s;
	spkMaterial floor = makeMaterial(0.5f, 0.5f, 0.5f);
	floor.ior = 1.0f;
	s.add(s.mesh(makeQuad({ -5, 0, 5 }, { 10, 0, 0 }, { 0, 0, -10 })), s.material(floor));
	s.commit();
	spkEnvironment e{};
	e.pixels = map.data();
	e.width = width;
	e.height = height;
	e.color[0] = e.color[1] = e.color[2] = 1;
	e.rotation = 0.7f;
	SPK_VERIFY(spkSetEnvironment(s.engine, &e));
	const spkCamera camera = Scene::lookAt({ 0, 1, 0.0001f }, { 0, 0, 0 }, 1);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(32, 32, 2);
	const double expected = 0.5 * irradiance / 3.14159265358979;
	expectNear("floor radiance under an environment patch", mean(s.render(256), 1), expected, expected * 0.01);
}

void testVolume()
{
	// Pure absorption through a unit cube with a uniform grid follows Beer-Lambert.
	const std::vector<float> density(4 * 4 * 4, 0.5f);
	auto build = [&](Scene& s, float albedo, float scale) {
		spkVolumeDesc d{ density.data(), nullptr, 4, 4, 4 };
		uint32_t id = 0;
		SPK_VERIFY(spkCreateVolume(s.engine, &d, &id));
		spkMaterial m = makeMaterial(albedo, albedo, albedo);
		m.volumeDensity = scale;
		m.volumeAnisotropy = 0.4f;
		s.add(id, s.material(m), { -1, -1, -1 }, { 2, 2, 2 });
		s.commit();
		s.environment(1, 1, 1);
		const spkCamera camera = Scene::lookAt({ 0, 0, 5 }, { 0, 0, 0 }, 2);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
	};
	{
		Scene s;
		build(s, 0.0f, 1.2f);
		s.settings(32, 32, 8);
		expectNear("absorbing volume transmittance", mean(s.render(512), 1), std::exp(-1.2 * 0.5 * 2.0), 0.005);
		// Rays exactly along an axis.
		spkCamera camera = Scene::lookAt({ 0, 0, 5 }, { 0, 0, 0 }, 1);
		camera.projection = SPK_ORTHOGRAPHIC;
		camera.horizontalFov = 1.0f;
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		expectNear("seen along an axis", mean(s.render(512), 1), std::exp(-1.2 * 0.5 * 2.0), 0.005);
	}
	{
		Scene s;
		build(s, 1.0f, 3.0f);
		s.settings(32, 32, 256);
		expectNear("white scattering volume furnace", mean(s.render(256), 1), 1.0, 0.01);
	}
}

void testCurves()
{
	// Straight curves of every degree must match the silhouette and depth of a cylinder.
	for (uint32_t degree = 1; degree <= 3; ++degree)
	{
		Scene s;
		std::vector<float> points;
		std::vector<uint32_t> segments;
		for (int i = 0; i < 12; ++i)
			points.insert(points.end(), { float(i) - 5.5f, 0.0f, 0.0f, 0.25f });
		for (uint32_t i = 0; i + degree < 12; ++i)
			segments.push_back(i);
		spkCurvesDesc d{ points.data(), 12, segments.data(), uint32_t(segments.size()), degree, 0 };
		uint32_t id = 0;
		SPK_VERIFY(spkCreateCurves(s.engine, &d, &id));
		s.add(id, s.material(makeMaterial(1, 1, 1)));
		s.commit();
		s.environment(1, 1, 1);
		spkCamera camera = Scene::lookAt({ 0, 0, 3 }, { 0, 0, 0 }, 1);
		camera.projection = SPK_ORTHOGRAPHIC;
		camera.horizontalFov = 1.0f;
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(64, 64, 2);
		s.render(64);
		const auto beauty = s.read(SPK_IMAGE_BEAUTY);
		expectNear("curve coverage", mean(beauty, 3), 0.5, 0.004);
		const auto normal = s.read(SPK_IMAGE_NORMAL_DEPTH);
		const size_t center = (32 * 64 + 32) * 4;
		expectNear("curve depth at the axis", normal[center + 3], 2.75, 0.002);
		expectNear("curve normal at the axis", normal[center + 2], 1.0, 0.002);
	}
}

void buildMixedScene(Scene& s, bool textured)
{
	spkMaterial floor = makeMaterial(0.7f, 0.7f, 0.7f);
	if (textured)
	{
		std::vector<uint8_t> pixels(1024 * 1024 * 4);
		for (size_t i = 0; i < pixels.size(); ++i)
			pixels[i] = uint8_t((i / 4 % 1024 / 64 + i / 4 / 1024 / 64) % 2 ? 230 : 40 + i % 4 * 30);
		spkTextureDesc d{ pixels.data(), 1024, 1024, SPK_TEXTURE_RGBA8_SRGB };
		SPK_VERIFY(spkCreateTexture(s.engine, &d, &floor.baseColorTexture));
	}
	spkMaterial glass = makeMaterial(1, 1, 1);
	glass.transmission = 1;
	glass.roughness = 0.05f;
	glass.dispersion = 0.01f;
	spkMaterial gold = makeMaterial(1.0f, 0.75f, 0.3f);
	gold.metallic = 1;
	gold.roughness = 0.25f;
	spkMaterial light = makeMaterial(0, 0, 0);
	light.emission[0] = light.emission[1] = light.emission[2] = 12;
	const uint32_t sphere = s.mesh(makeSphere(128, 64));
	s.add(s.mesh(makeQuad({ -4, -1, 4 }, { 8, 0, 0 }, { 0, 0, -8 })), s.material(floor));
	s.add(sphere, s.material(glass), { -1.1f, 0, 0 });
	s.add(sphere, s.material(gold), { 1.1f, 0, 0 });
	s.add(s.mesh(makeQuad({ -1, 3, -1 }, { 2, 0, 0 }, { 0, 0, 2 })), s.material(light));
	s.commit();
	s.environment(0.3f, 0.4f, 0.6f);
	const spkCamera camera = Scene::lookAt({ 0, 1.5f, 6 }, { 0, 0, 0 }, 45);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(160, 90, 8);
}

void testMultiDevice()
{
	Scene one(1), two(2);
	buildMixedScene(one, true);
	buildMixedScene(two, true);
	const auto a = one.render(24);
	const auto b = two.render(24);
	expect(two.stats().deviceCount == 2, "logical devices", two.stats().deviceCount, 2);
	expect(maxDifference(a, b) < 1e-3, "two devices reproduce one device", maxDifference(a, b), 0);
}

void testOutOfCore()
{
	Scene normal;
	buildMixedScene(normal, true);
	const auto a = normal.render(8);
	expect(normal.stats().spilledResources == 0, "nothing spills by default", normal.stats().spilledResources, 0);
	Scene tight(1, 3ull << 20);
	buildMixedScene(tight, true);
	const auto b = tight.render(8);
	const spkStats stats = tight.stats();
	expect(stats.spilledResources > 0, "resources spill under a 3 MiB limit", stats.spilledResources, 1);
	expect(stats.hostBytesUsed >= 4u << 20, "spilled MiB", double(stats.hostBytesUsed) / (1 << 20), 4);
	expect(maxDifference(a, b) == 0.0, "spilled image is identical", maxDifference(a, b), 0);
}

void testRefit()
{
	// Deforming through refits must match a scene built directly in the final pose.
	MeshData rest = makeSphere(96, 48, false), moved = rest;
	for (size_t i = 0; i < moved.positions.size(); i += 3)
		moved.positions[i + 1] = moved.positions[i + 1] * 0.6f + 0.2f * std::sin(4.0f * moved.positions[i]);
	auto setup = [](Scene& s, uint32_t id) {
		s.add(id, s.material(makeMaterial(0.8f, 0.5f, 0.3f)));
		s.commit();
		s.environment(1, 1, 1);
		const spkCamera camera = Scene::lookAt({ 0, 1, 4 }, { 0, 0, 0 }, 40);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(96, 96, 4);
	};
	Scene refitted, rebuilt;
	const uint32_t id = refitted.mesh(rest, true);
	setup(refitted, id);
	refitted.render(1);
	SPK_VERIFY(spkUpdatePositions(refitted.engine, id, moved.positions.data(), nullptr));
	const auto a = refitted.render(16);
	setup(rebuilt, rebuilt.mesh(moved));
	const auto b = rebuilt.render(16);
	expect(refitted.stats().blasRefits == 1 && refitted.stats().blasBuilds == 1, "refit instead of rebuild", refitted.stats().blasRefits, 1);
	// Edges shared by two triangles may resolve to either one depending on the tree.
	expectNear("refitted image mean", mean(a, 0), mean(b, 0), 2e-4);

	refitted.instances[0].transform[3] = 0.5f;
	rebuilt.instances[0].transform[3] = 0.5f;
	refitted.commit();
	rebuilt.commit();
	expectNear("moved instance mean", mean(refitted.render(16), 0), mean(rebuilt.render(16), 0), 2e-4);
}

void testOpacityAndInstancing()
{
	Scene s;
	spkMaterial half = makeMaterial(0, 0, 0);
	half.ior = 1.0f;
	half.opacity = 0.25f;
	s.add(s.mesh(makeQuad({ -5, -5, 0 }, { 10, 0, 0 }, { 0, 10, 0 })), s.material(half));
	s.commit();
	s.environment(1, 1, 1);
	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 20);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(64, 64, 2);
	expectNear("25% opaque black card", mean(s.render(256), 1), 0.75, 0.005);

	Scene cloud;
	const uint32_t sphere = cloud.mesh(makeSphere(32, 16));
	const uint32_t material = cloud.material(makeMaterial(0.5f, 0.6f, 0.7f));
	for (int i = 0; i < 200000; ++i)
		cloud.add(sphere, material, { float(i % 100) - 50.0f, float(i / 100 % 40) - 20.0f, -float(i / 4000) * 1.5f }, { 0.4f, 0.4f, 0.4f });
	cloud.commit();
	cloud.environment(1, 1, 1);
	const spkCamera wide = Scene::lookAt({ 0, 0, 30 }, { 0, 0, 0 }, 50);
	SPK_VERIFY(spkSetCamera(cloud.engine, &wide));
	cloud.settings(128, 72, 3);
	const double value = mean(cloud.render(4), 1);
	expect(value > 0.1 && value < 1.0, "200000 instances render", value, 0.5);
	expect(cloud.stats().blasBuilds == 1, "one shared BVH for all instances", cloud.stats().blasBuilds, 1);
}

void testErrors()
{
	Scene s;
	const float positions[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
	const uint32_t bad[3] = { 0, 1, 7 };
	spkMeshDesc d{};
	d.positions = positions;
	d.vertexCount = 3;
	d.indices = bad;
	d.triangleCount = 1;
	uint32_t id = 0;
	const spkResult result = spkCreateMesh(s.engine, &d, &id);
	expect(result == SPK_ERROR_INVALID_ARGUMENT, "out-of-range index is rejected", result, SPK_ERROR_INVALID_ARGUMENT);
	expect(spkRender(s.engine, 1) == SPK_ERROR_INVALID_ARGUMENT, "rendering without a camera is rejected", 0, 0);

	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 20);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(16, 16, 2);
	expectNear("empty scene is black", mean(s.render(1), 1), 0, 0);
}

void testValidation()
{
	Scene s(1, 3ull << 20, true);
	buildMixedScene(s, true);
	s.render(1);
	s.instances[1].transform[3] -= 0.2f;
	s.commit();
	s.render(1);
	expect(s.stats().validationErrors == 0, "Vulkan validation errors", s.stats().validationErrors, 0);
}

} // namespace

int main(int argc, char** argv)
{
	std::vector<spkDeviceInfo> devices(spkEnumerateDevices(nullptr, 0));
	spkEnumerateDevices(devices.data(), uint32_t(devices.size()));
	bool supported = false;
	for (const auto& d : devices)
	{
		std::printf("%s | %s | %s\n", d.name, d.driver, d.supported ? "ray tracing" : d.unsupportedReason);
		supported |= d.supported != 0;
	}
	if (!supported)
	{
		std::printf("no ray tracing device, tests skipped\n");
		return 77;
	}

	std::vector<std::pair<const char*, std::function<void()>>> tests = {
		{ "errors", testErrors }, { "validation", testValidation }, { "spectrum", testDiffuseSpectrum },
		{ "energy", testEnergyConservation }, { "area light", testAreaLight }, { "one-sided light", testOneSidedEmission }, { "environment", testEnvironmentSampling }, { "backplate", testBackplate }, { "seen only", testSeenOnlyEmission },
		{ "volume", testVolume }, { "curves", testCurves }, { "multi-device", testMultiDevice },
		{ "out-of-core", testOutOfCore }, { "refit", testRefit }, { "opacity, instancing", testOpacityAndInstancing },
	};
	addMaterialTests(tests);
	addLightTests(tests);
	addPostTests(tests);
	addNetworkTests(tests);
	addKernelTests(tests);
	addOslTests(tests);
	addOctaneTests(tests);
	for (const auto& [name, test] : tests)
	{
		if (argc > 1 && std::string(name).find(argv[1]) == std::string::npos)
			continue;
		std::printf("[%s]\n", name);
		std::fflush(stdout);
		try
		{
			test();
		}
		catch (const std::exception& error)
		{
			std::printf("    FAILED: %s\n", error.what());
			++failures;
		}
		std::fflush(stdout);
	}
	std::printf(failures ? "%d checks failed\n" : "all checks passed\n", failures);
	return failures ? 1 : 0;
}
