// Universal material, texture pipeline, and the run time node graph compiler.
#include "TestFramework.h"

#include <map>
#include <algorithm>
#include <array>
#include <cstring>

namespace
{

constexpr double kPi = 3.14159265358979;

const float kSpectrum[][2][4] = {
#include "SpectralTables.inl"
};

// Builds a graph whose storage stays alive next to it.
class GraphBuilder
{
public:
	uint32_t node(spkNodeType type)
	{
		spkInitNode(&nodes.emplace_back(), type);
		return uint32_t(nodes.size() - 1);
	}
	uint32_t constant(float r, float g, float b)
	{
		const uint32_t n = node(SPK_NODE_CONSTANT);
		set(n, 0, r, g, b);
		return n;
	}
	void set(uint32_t n, int input, float x, float y, float z, float w = 1.0f)
	{
		float* v = nodes[n].inputs[input].value;
		v[0] = x;
		v[1] = y;
		v[2] = z;
		v[3] = w;
	}
	void set(uint32_t n, int input, float v) { set(n, input, v, v, v, v); }
	void link(uint32_t from, uint32_t to, int input) { nodes[to].inputs[input].node = from; }
	void pin(spkPin p, uint32_t n) { links.push_back({ p, n }); }
	const spkGraph* graph()
	{
		view = { nodes.data(), uint32_t(nodes.size()), links.data(), uint32_t(links.size()) };
		return &view;
	}

	std::vector<spkNode> nodes;
	std::vector<spkPinLink> links;
	spkGraph view{};
};

void setupSphere(Scene& s, const spkMaterial& material, uint32_t depth)
{
	s.add(s.mesh(makeSphere(256, 128)), s.material(material));
	s.commit();
	s.environment(1, 1, 1);
	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 14);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(32, 32, depth);
}

double furnace(const spkMaterial& material, uint32_t samples, uint32_t depth, int channel = 1)
{
	Scene s;
	setupSphere(s, material, depth);
	return mean(s.render(samples), channel);
}

void testUniversalLayers()
{
	for (float anisotropy : { 0.8f, -0.8f })
	{
		spkMaterial m = makeMaterial(1, 1, 1);
		m.metallic = 1;
		m.roughness = 0.4f;
		m.anisotropy = anisotropy;
		m.rotation = 0.6f;
		expectNear("anisotropic white metal furnace", furnace(m, 256, 4), 1.0, 0.03);
	}
	for (float roughness : { 0.2f, 0.6f, 1.0f })
	{
		spkMaterial m = makeMaterial(1, 1, 1);
		m.ior = 1.0f;
		m.sheen[0] = m.sheen[1] = m.sheen[2] = 1;
		m.sheenRoughness = roughness;
		const double v = furnace(m, 256, 4);
		expect(v > 0.93 && v < 1.01, "white sheen over white body", v, 1.0);
	}
	{
		spkMaterial m = makeMaterial(1, 1, 1);
		m.metallic = 1;
		m.roughness = 0.0f;
		m.filmThickness = 420;
		m.filmIor = 1.5f;
		expectNear("film over a perfect mirror", furnace(m, 256, 4), 1.0, 0.01);
		m.metallic = 0;
		m.roughness = 0.1f;
		m.filmIor = 1.9f;
		expectNear("film over white plastic", furnace(m, 512, 4), 1.0, 0.03);
		m.transmission = 1;
		m.roughness = 0;
		expectNear("film over clear glass", furnace(m, 512, 64), 1.0, 0.01);
	}
	{
		spkMaterial m = makeMaterial(1, 1, 1);
		m.diffuseTransmission = 0.5f;
		expectNear("diffuse transmission furnace", furnace(m, 256, 64), 1.0, 0.02);
	}
	{
		// The specular tint scales the mirror reflection of a black body.
		spkMaterial m = makeMaterial(0, 0, 0);
		m.roughness = 0;
		const double untinted = furnace(m, 256, 2, 0);
		m.specular[0] = 0.5f;
		m.specular[1] = m.specular[2] = 1.0f;
		expectNear("specular tint", furnace(m, 256, 2, 0) / untinted, 0.5, 0.02);
		// As in Octane it leaves metals alone.
		spkMaterial metal = makeMaterial(1, 1, 1);
		metal.metallic = 1;
		metal.specular[0] = metal.specular[1] = metal.specular[2] = 0;
		expectNear("metals ignore the specular tint", furnace(metal, 256, 2, 0), 1.0, 0.02);
	}
	for (float roughness : { 0.05f, 1.0f })
	{
		// Roughness blurs such a reflection and takes nothing from it.
		spkMaterial m = makeMaterial(0, 0, 0);
		m.flags = SPK_MATERIAL_CLEAR_GRAZING;
		m.ior = 1.5f;
		m.roughness = 0.0f;
		const double smooth = furnace(m, 256, 2, 0);
		m.roughness = roughness;
		const double clear = furnace(m, 512, 2, 0) / smooth;
		expectNear("rough reflections are as strong as smooth ones", clear, 1.0, 0.02);
	}
	{
		spkMaterial m = makeMaterial(1, 1, 1);
		m.flags = SPK_MATERIAL_CLEAR_GRAZING;
		m.roughness = 0.6f;
		const double v = furnace(m, 256, 64);
		expect(v > 0.9 && v < 1.03, "and creates no energy over a white body", v, 1.0);
	}
	expectNear("Cauchy B of BK7 from its Abbe number", spkDispersionFromAbbe(1.5168f, 64.17f), 0.0042, 0.0001);
}

void testNestedTransmission()
{
	// A light just inside two interfaces. At max depth two, a reflected
	// path cannot reach it. At normal incidence transmission is 1 - F0.
	Scene scene;
	const auto plane = scene.mesh(makeQuad({ -2, -2, 0 }, { 4, 0, 0 }, { 0, 4, 0 }));
	spkMaterial shell = makeMaterial(1, 1, 1);
	shell.roughness = 0;
	shell.transmission = 1;
	shell.ior = 1.5f;
	scene.add(plane, scene.material(shell), { 0, 0, 2 });
	shell.ior = 2.25f;
	scene.add(plane, scene.material(shell), { 0, 0, 1 });
	spkMaterial lamp = makeMaterial(0, 0, 0);
	lamp.emission[0] = lamp.emission[1] = lamp.emission[2] = 1;
	scene.add(plane, scene.material(lamp));
	scene.commit();
	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 1);
	SPK_VERIFY(spkSetCamera(scene.engine, &camera));
	scene.settings(16, 16, 2);
	expectNear("two successive 1.5 index ratios", mean(scene.render(512), 1), 0.96 * 0.96, 0.012);
	spkRenderSettings settings{};
	settings.width = settings.height = 16;
	settings.maxDepth = 2;
	settings.rouletteDepth = 4;
	settings.flags = SPK_RENDER_SEPARATE_GLASS;
	SPK_VERIFY(spkSetRenderSettings(scene.engine, &settings));
	const double second = 1 - (1.25 / 3.25) * (1.25 / 3.25);
	expectNear("each surface borders on air", mean(scene.render(512), 1), 0.96 * second, 0.012);
}

void testThinFilmColour()
{
	// Normal incidence on a black body under a film: Airy's formula per wavelength, integrated
	// with the same colour matching functions.
	for (float thickness : { 250.0f, 420.0f, 600.0f })
	{
		const double filmIor = 1.8, baseIor = 1.5;
		double xyz[3] = {}, step = 5.0;
		for (int i = 0; i < 81; ++i)
		{
			const double lambda = 380.0 + step * i, weight = i == 0 || i == 80 ? 0.5 * step : step;
			const double r12 = (1 - filmIor) / (1 + filmIor), r23 = (filmIor - baseIor) / (filmIor + baseIor);
			const double c = std::cos(4 * kPi * filmIor * thickness / lambda);
			const double reflectance = (r12 * r12 + r23 * r23 + 2 * r12 * r23 * c) / (1 + r12 * r12 * r23 * r23 + 2 * r12 * r23 * c);
			for (int k = 0; k < 3; ++k)
				xyz[k] += weight * kSpectrum[i][0][k] * kSpectrum[i][0][3] * reflectance;
		}
		const double rgb[3] = { 3.2409699 * xyz[0] - 1.5373832 * xyz[1] - 0.4986108 * xyz[2],
			-0.9692436 * xyz[0] + 1.8759675 * xyz[1] + 0.0415551 * xyz[2], 0.0556301 * xyz[0] - 0.2039770 * xyz[1] + 1.0569715 * xyz[2] };
		spkMaterial m = makeMaterial(0, 0, 0);
		m.roughness = 0;
		m.ior = float(baseIor);
		m.filmIor = float(filmIor);
		m.filmThickness = thickness;
		Scene s;
		setupSphere(s, m, 2);
		const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 1);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		const auto image = s.render(1024);
		for (int k = 0; k < 3; ++k)
			expectNear("thin film colour channel", mean(image, k), rgb[k], 0.002);
	}
}

void testSubsurface()
{
	auto material = [](float r, float g, float b) {
		spkMaterial m = makeMaterial(1, 1, 1);
		m.ior = 1.0f;
		m.diffuseTransmission = 1;
		m.flags = SPK_MATERIAL_SCATTER;
		m.mediumAlbedo[0] = r;
		m.mediumAlbedo[1] = g;
		m.mediumAlbedo[2] = b;
		m.mediumRadius[0] = 0.3f;
		m.mediumRadius[1] = 0.1f;
		m.mediumRadius[2] = 0.05f;
		return m;
	};
	expectNear("random walk in a white medium", furnace(material(1, 1, 1), 128, 64), 1.0, 0.015);
	{
		spkMaterial glass = material(1, 1, 1);
		glass.diffuseTransmission = 0;
		glass.transmission = 1;
		glass.roughness = 0.2f;
		glass.ior = 1.3f;
		const double v = furnace(glass, 128, 64);
		expect(v > 0.93 && v < 1.01, "white medium behind a rough interface", v, 1.0);
	}
	{
		Scene s;
		setupSphere(s, material(0.98f, 0.8f, 0.6f), 64);
		s.settings(32, 32, 64, 0, 1u << SPK_AOV_SUBSURFACE);
		const auto image = s.render(256);
		const double red = mean(image, 0), green = mean(image, 1), blue = mean(image, 2);
		expect(red > green && green > blue && red < 1.0 && blue > 0.05, "coloured medium stays ordered and below one", red, 0.9);
		const auto layer = s.read(aovImage(SPK_AOV_SUBSURFACE));
		expectNear("all of it lands in the subsurface layer", mean(layer, 0) / red, 1.0, 1e-4);
	}
}

void testTextureFiltering()
{
	// One pixel black and white checks seen from far away: mip mapping has to return the
	// average of the linear values with hardly any noise at a single sample.
	std::vector<uint8_t> pixels(512 * 512 * 4, 255);
	for (uint32_t i = 0; i < 512 * 512; ++i)
		if ((i % 512 + i / 512) % 2)
			pixels[i * 4] = pixels[i * 4 + 1] = pixels[i * 4 + 2] = 0;
	auto deviation = [&](bool mipmaps, double& average) {
		Scene s;
		spkTextureDesc d{ pixels.data(), 512, 512, SPK_TEXTURE_RGBA8_SRGB, SPK_WRAP_REPEAT, !mipmaps };
		spkMaterial m = makeMaterial(1, 1, 1);
		SPK_VERIFY(spkCreateTexture(s.engine, &d, &m.baseColorTexture));
		s.add(s.mesh(makeQuad({ -50, -50, 0 }, { 100, 0, 0 }, { 0, 100, 0 })), s.material(m));
		s.commit();
		const spkCamera camera = Scene::lookAt({ 0, 0, 60 }, { 0, 0, 0 }, 40);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(64, 64, 1);
		s.render(1);
		const auto albedo = s.read(SPK_IMAGE_ALBEDO);
		average = mean(albedo, 0);
		double sum = 0;
		for (size_t i = 0; i < albedo.size(); i += 4)
			sum += (albedo[i] - average) * (albedo[i] - average);
		return std::sqrt(sum / double(albedo.size() / 4));
	};
	double average = 0, plain = 0;
	const double filtered = deviation(true, average);
	expectNear("mip chain averages linear light", average, 0.5, 0.01);
	expect(filtered < 0.02, "filtered texture is free of aliasing", filtered, 0.0);
	const double aliased = deviation(false, plain);
	expect(aliased > 0.1, "the same texture aliases without mips", aliased, 0.3);

	// A repeating black/white ramp is uniform on [0,1] under bilinear sampling.
	// Squaring before integrating gives 1/3, squaring its mip average gives 1/4.
	{
		Scene wall;
		const uint8_t stripes[] = { 0, 0, 0, 255, 255, 255, 255, 255 };
		spkTextureDesc stripeDesc{ stripes, 2, 1, SPK_TEXTURE_RGBA8_LINEAR, SPK_WRAP_REPEAT, 0 };
		uint32_t texture = 0;
		SPK_VERIFY(spkCreateTexture(wall.engine, &stripeDesc, &texture));
		GraphBuilder graph;
		const uint32_t stripe = graph.node(SPK_NODE_IMAGE), square = graph.node(SPK_NODE_MULTIPLY);
		graph.nodes[stripe].texture = texture;
		graph.set(stripe, 1, 512, 512, 0, 0);
		graph.link(stripe, square, 0);
		graph.link(stripe, square, 1);
		graph.pin(SPK_PIN_BASE_COLOR, square);
		spkMaterial surface = makeMaterial(1, 1, 1);
		surface.graph = graph.graph();
		const uint32_t id = wall.material(surface);
		wall.add(wall.mesh(makeQuad({ -5, -5, 0 }, { 10, 0, 0 }, { 0, 10, 0 })), id);
		const spkCamera view = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 60);
		SPK_VERIFY(spkSetCamera(wall.engine, &view));
		wall.settings(32, 32, 1);
		auto squaredMean = [&]() {
			wall.commit();
			return mean(wall.render(64, SPK_IMAGE_ALBEDO), 0);
		};
		graph.set(stripe, 2, 1.0f);
		expectNear("a scalar angle keeps mip filtering", squaredMean(), 0.25, 0.01);
		graph.set(stripe, 2, 1, 1, 0, 0);
		expectNear("per-ray texture response survives minification", squaredMean(), 1.0 / 3.0, 0.01);
	}

	// HDR textures keep values above one, and clamped wrapping holds the border colour.
	Scene s;
	const std::array<float, 8> hdr = { 4.0f, 0.5f, 0.25f, 1.0f, 4.0f, 0.5f, 0.25f, 1.0f };
	spkTextureDesc d{ hdr.data(), 2, 1, SPK_TEXTURE_RGBA32F, SPK_WRAP_CLAMP, 0 };
	spkMaterial m = makeMaterial(0, 0, 0);
	m.emission[0] = m.emission[1] = m.emission[2] = 1;
	SPK_VERIFY(spkCreateTexture(s.engine, &d, &m.emissionTexture));
	s.add(s.mesh(makeQuad({ -5, -5, 0 }, { 10, 0, 0 }, { 0, 10, 0 })), s.material(m));
	s.commit();
	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 30);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(32, 32, 1);
	const auto image = s.render(512);
	expectNear("HDR emission texture, red", mean(image, 0), 4.0, 0.05);
	expectNear("HDR emission texture, blue", mean(image, 2), 0.25, 0.03);
}

// Renders a wall with a graph linked to its base colour and returns the albedo layer.
std::vector<float> wallAlbedo(GraphBuilder& graph, uint32_t output, uint32_t samples = 1)
{
	Scene s;
	graph.links.clear();
	graph.pin(SPK_PIN_BASE_COLOR, output);
	spkMaterial m = makeMaterial(0, 0, 0);
	m.graph = graph.graph();
	s.add(s.mesh(makeQuad({ -5, -5, 0 }, { 10, 0, 0 }, { 0, 10, 0 })), s.material(m));
	s.commit();
	s.environment(1, 1, 1);
	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 60);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(64, 64, 1);
	s.render(samples);
	return s.read(SPK_IMAGE_ALBEDO);
}

void testPatternNodes()
{
	GraphBuilder g;
	const auto merge = g.node(SPK_NODE_CHANNEL_MERGE), invert = g.node(SPK_NODE_CHANNEL_INVERT);
	const auto pick = g.node(SPK_NODE_CHANNEL_PICK), mix = g.node(SPK_NODE_COSINE_MIX);
	const auto ray = g.node(SPK_NODE_RAY_SWITCH), adjust = g.node(SPK_NODE_IMAGE_ADJUSTMENT);
	g.set(merge, 0, 0.1f);
	g.set(merge, 1, 0.2f);
	g.set(merge, 2, 0.3f);
	g.link(merge, invert, 0);
	g.set(invert, 1, 0, 1, 0, 0);
	g.link(invert, pick, 0);
	g.set(pick, 1, 1, 0, 0);
	g.link(pick, mix, 2);
	g.set(mix, 0, 0.25f);
	g.link(mix, ray, 0);
	g.link(ray, adjust, 0);
	g.set(adjust, 4, 2, 1, 0, 0.5f);
	expectNear("camera ray through adjusted cosine mix and channels", mean(wallAlbedo(g, adjust), 0),
		0.8 * (1.0 - std::cos(kPi / 4.0)), 1e-4);
	for (spkNodeType type : { SPK_NODE_SINE_WAVE, SPK_NODE_RIDGED_FRACTAL, SPK_NODE_CHECKS })
	{
		GraphBuilder pattern;
		const auto n = pattern.node(type);
		const auto image = wallAlbedo(pattern, n);
		float lo = 1, hi = 0;
		for (size_t i = 0; i < image.size(); i += 4)
		{
			lo = std::min(lo, image[i]);
			hi = std::max(hi, image[i]);
		}
		expect(hi - lo > 0.1f, "pattern varies across the wall", hi - lo, 0.5);
	}
	GraphBuilder tint;
	const auto tone = tint.node(SPK_NODE_OUTPUT_TINT);
	tint.set(tone, 0, 0.2f);
	tint.set(tone, 2, 0.7f, 0.2f, 0.1f);
	expectNear("midtone at the pivot", mean(wallAlbedo(tint, tone), 0), 0.7, 1e-4);
	GraphBuilder flat;
	const auto curvature = flat.node(SPK_NODE_CURVATURE);
	expectNear("flat wall has no curvature", mean(wallAlbedo(flat, curvature), 0), 0, 1e-5);
}

void testNodes()
{
	{
		GraphBuilder g;
		const uint32_t mix = g.node(SPK_NODE_MIX), product = g.node(SPK_NODE_MULTIPLY), sum = g.node(SPK_NODE_ADD),
			clamped = g.node(SPK_NODE_CLAMP), inverted = g.node(SPK_NODE_INVERT);
		g.set(mix, 0, 0.25f);
		g.set(mix, 1, 0.2f, 0.4f, 0.8f);
		g.set(mix, 2, 1.0f, 0.0f, 0.0f);
		g.link(mix, product, 0);
		g.set(product, 1, 0.5f);
		g.link(product, sum, 0);
		g.set(sum, 1, 0.1f, 0.2f, 0.9f);
		g.link(sum, clamped, 0);
		g.set(clamped, 2, 0.9f);
		g.link(clamped, inverted, 0);
		const auto a = wallAlbedo(g, inverted);
		expectNear("arithmetic chain, red", mean(a, 0), 1 - (0.4 * 0.5 + 0.1), 1e-4);
		expectNear("arithmetic chain, green", mean(a, 1), 1 - (0.3 * 0.5 + 0.2), 1e-4);
		expectNear("arithmetic chain, blue", mean(a, 2), 0.1, 1e-4);
	}
	for (uint32_t kind : { 7u, 22u, 29u })
	{
		GraphBuilder g;
		const auto n = g.node(SPK_NODE_C4D_NOISE);
		g.nodes[n].variant = kind;
		g.set(n, 0, 5);
		g.set(n, 2, 33, 0, 1, 0);
		const auto image = wallAlbedo(g, n);
		float lo = 1, hi = 0;
		for (size_t i = 0; i < image.size(); i += 4)
		{
			lo = std::min(lo, image[i]);
			hi = std::max(hi, image[i]);
		}
		expect(hi - lo > 0.1f, "Cinema noise varies across the wall", hi - lo, 0.5);
	}
	for (uint32_t kind = 0; kind < 9; ++kind)
	{
		GraphBuilder g;
		const uint32_t n = g.node(kind < 6 ? SPK_NODE_NOISE : SPK_NODE_VORONOI);
		g.nodes[n].variant = kind % 6;
		g.set(n, 0, kind == 5 ? 4.0f : 2.0f);
		g.set(n, 5, 1.0f);
		const auto a = wallAlbedo(g, n);
		float lo = 1, hi = 0;
		for (size_t i = 0; i < a.size(); i += 4)
		{
			lo = std::min(lo, a[i]);
			hi = std::max(hi, a[i]);
		}
		expect(lo >= 0 && hi <= 1 && hi - lo > 0.3f, "noise varies inside [0, 1]", hi - lo, 0.6);
	}
	{
		GraphBuilder g;
		const uint32_t uv = g.node(SPK_NODE_UV), ramp = g.node(SPK_NODE_GRADIENT);
		const float stops[] = { 0, 1, 0, 0, 0.5f, 0, 1, 0, 1, 0, 0, 1 };
		g.nodes[ramp].stops = stops;
		g.nodes[ramp].stopCount = 3;
		g.link(uv, ramp, 0);
		const auto a = wallAlbedo(g, ramp, 16);
		// The view spans x = -2.309 .. 2.309 on a wall of width 10.
		const double u = 0.5 + (2.309 / 10) * ((48 + 0.5) / 32 - 1);
		const size_t i = (32 * 64 + 48) * 4;
		expectNear("gradient between two stops, green", a[i + 1], 1 - (u - 0.5) * 2, 0.01);
		expectNear("gradient between two stops, blue", a[i + 2], (u - 0.5) * 2, 0.01);
	}
	{
		GraphBuilder g;
		const uint32_t c = g.node(SPK_NODE_COLOR_CORRECTION);
		g.set(c, 0, 0.6f, 0.3f, 0.1f);
		const auto same = wallAlbedo(g, c);
		expectNear("neutral colour correction", mean(same, 0), 0.6, 1e-4);
		g.set(c, 5, 0.0f);
		const auto grey = wallAlbedo(g, c);
		expectNear("zero saturation keeps luminance", mean(grey, 2), 0.212639 * 0.6 + 0.7151687 * 0.3 + 0.0721923 * 0.1, 1e-4);
	}
	{
		GraphBuilder g;
		const uint32_t f = g.node(SPK_NODE_FALLOFF);
		Scene s;
		g.pin(SPK_PIN_BASE_COLOR, f);
		spkMaterial m = makeMaterial(0, 0, 0);
		m.graph = g.graph();
		setupSphere(s, m, 1);
		const spkCamera camera = Scene::lookAt({ 0, 0, 40 }, { 0, 0, 0 }, 3.2f);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(65, 65, 1);
		s.render(1);
		const auto a = s.read(SPK_IMAGE_ALBEDO);
		expectNear("falloff facing the eye", a[(32 * 65 + 32) * 4], 0.0, 0.01);
		expect(a[(32 * 65 + 61) * 4] > 0.5, "falloff near the silhouette", a[(32 * 65 + 61) * 4], 0.6);
	}
	{
		GraphBuilder g;
		const uint32_t side = g.node(SPK_NODE_POLYGON_SIDE);
		g.set(side, 0, 0.7f);
		g.set(side, 1, 0.2f);
		expectNear("polygon side, front", mean(wallAlbedo(g, side), 0), 0.7, 1e-4);
	}
	{
		GraphBuilder g;
		const auto n = g.node(SPK_NODE_IMAGE_TILES);
		g.set(n, 6, 0.37f);
		expectNear("empty grid", mean(wallAlbedo(g, n), 0), 0.37, 1e-4);
	}
	{
		Scene scene;
		const std::array<uint8_t, 4> red = { 255, 0, 0, 255 };
		spkTextureDesc desc{ red.data(), 1, 1, SPK_TEXTURE_RGBA8_LINEAR, SPK_WRAP_CLAMP, 0 };
		GraphBuilder g;
		const auto grid = g.node(SPK_NODE_IMAGE_TILES), tile = g.node(SPK_NODE_IMAGE);
		SPK_VERIFY(spkCreateTexture(scene.engine, &desc, &g.nodes[tile].texture));
		g.nodes[grid].firstTile = tile;
		g.nodes[grid].tileCount = 1;
		g.nodes[tile].variant = 12;
		g.set(grid, 1, 1, 1, 2, -1);
		g.pin(SPK_PIN_BASE_COLOR, grid);
		spkMaterial surface = makeMaterial(0, 0, 0);
		surface.graph = g.graph();
		setupSphere(scene, surface, 1);
		scene.render(1);
		expectNear("UDIM 1013 after UV transform", mean(scene.read(SPK_IMAGE_ALBEDO), 0), 1, 1e-4);
	}
	{
		// Triplanar projection of a constant picture is that constant from every direction.
		Scene s;
		const std::array<uint8_t, 4> pixel = { 255, 128, 0, 255 };
		spkTextureDesc d{ pixel.data(), 1, 1, SPK_TEXTURE_RGBA8_LINEAR, SPK_WRAP_REPEAT, 0 };
		uint32_t texture = 0;
		SPK_VERIFY(spkCreateTexture(s.engine, &d, &texture));
		GraphBuilder g;
		const uint32_t t = g.node(SPK_NODE_TRIPLANAR);
		g.nodes[t].texture = texture;
		g.pin(SPK_PIN_BASE_COLOR, t);
		spkMaterial m = makeMaterial(0, 0, 0);
		m.graph = g.graph();
		setupSphere(s, m, 1);
		s.render(1);
		expectNear("triplanar constant, green", mean(s.read(SPK_IMAGE_ALBEDO), 1), 128.0 / 255.0, 1e-3);
	}
}

void testInstanceNodes()
{
	Scene s;
	const uint32_t quad = s.mesh(makeQuad({ -0.5f, -0.5f, 0 }, { 1, 0, 0 }, { 0, 1, 0 }));
	GraphBuilder highlight;
	const auto id = highlight.node(SPK_NODE_INSTANCE_HIGHLIGHT);
	highlight.set(id, 0, 0.8f);
	highlight.set(id, 1, 0.2f);
	expectNear("matching instance", mean(wallAlbedo(highlight, id), 0), 0.8, 1e-4);
	highlight.nodes[id].variant = 17;
	expectNear("other instance", mean(wallAlbedo(highlight, id), 0), 0.2, 1e-4);
	highlight.nodes[id].flags = SPK_NODE_INVERT_FLAG;
	expectNear("swap highlight", mean(wallAlbedo(highlight, id), 0), 0.8, 1e-4);
	GraphBuilder color, range, random;
	color.pin(SPK_PIN_BASE_COLOR, color.node(SPK_NODE_INSTANCE_COLOR));
	const uint32_t r = range.node(SPK_NODE_INSTANCE_RANGE);
	range.set(r, 0, 4.0f);
	range.pin(SPK_PIN_BASE_COLOR, r);
	random.pin(SPK_PIN_BASE_COLOR, random.node(SPK_NODE_RANDOM_COLOR));
	spkMaterial m = makeMaterial(0, 0, 0);
	m.graph = color.graph();
	const uint32_t a = s.material(m);
	m.graph = range.graph();
	const uint32_t b = s.material(m);
	m.graph = random.graph();
	const uint32_t c = s.material(m);
	s.add(quad, a, { -1.5f, 0, 0 });
	s.add(quad, b, { -0.5f, 0, 0 });
	s.add(quad, c, { 0.5f, 0, 0 });
	s.add(quad, c, { 1.5f, 0, 0 });
	s.instances[0].color[0] = 0.1f;
	s.instances[0].color[1] = 0.6f;
	s.instances[0].color[2] = 0.3f;
	s.instances[1].index = 3;
	s.commit();
	spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 1);
	camera.projection = SPK_ORTHOGRAPHIC;
	camera.horizontalFov = 4;
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(64, 16, 1);
	s.render(1);
	const auto albedo = s.read(SPK_IMAGE_ALBEDO);
	auto at = [&](int x, int channel) { return double(albedo[size_t((8 * 64 + x) * 4 + channel)]); };
	expectNear("instance colour", at(8, 1), 0.6, 1e-4);
	expectNear("instance range 3 of 4", at(24, 0), 0.75, 1e-4);
	const double difference = std::abs(at(40, 0) - at(56, 0)) + std::abs(at(40, 1) - at(56, 1)) + std::abs(at(40, 2) - at(56, 2));
	expect(difference > 0.05, "random colours differ per object", difference, 0.5);
	expect(s.stats().graphPrograms == 3, "one program per graph structure", s.stats().graphPrograms, 3);
}

void testStrandCoordinate()
{
	Scene s;
	std::vector<float> points;
	std::vector<uint32_t> segments;
	for (int i = 0; i < 9; ++i)
		points.insert(points.end(), { float(i) - 4.0f, 0, 0, 0.5f });
	for (uint32_t i = 0; i < 8; ++i)
		segments.push_back(i);
	spkCurvesDesc d{ points.data(), 9, segments.data(), 8, 1, 8, 0 };
	uint32_t id = 0;
	SPK_VERIFY(spkCreateCurves(s.engine, &d, &id));
	GraphBuilder g;
	g.pin(SPK_PIN_BASE_COLOR, g.node(SPK_NODE_W_COORDINATE));
	spkMaterial m = makeMaterial(0, 0, 0);
	m.graph = g.graph();
	s.add(id, s.material(m));
	s.commit();
	spkCamera camera = Scene::lookAt({ 0, 0, 5 }, { 0, 0, 0 }, 1);
	camera.projection = SPK_ORTHOGRAPHIC;
	camera.horizontalFov = 8;
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(64, 8, 1);
	s.render(64);
	const auto a = s.read(SPK_IMAGE_ALBEDO);
	expectNear("W coordinate at a quarter of the strand", a[(4 * 64 + 16) * 4], 16.5 / 64, 0.01);
	expectNear("W coordinate at three quarters", a[(4 * 64 + 48) * 4], 48.5 / 64, 0.01);
}

void testBumpAndNormal()
{
	// Height rising by 2 over a wall of width 10 tilts the normal by atan(0.2).
	Scene s;
	GraphBuilder g;
	const uint32_t uv = g.node(SPK_NODE_UV), scale = g.node(SPK_NODE_MULTIPLY);
	g.link(uv, scale, 0);
	g.set(scale, 1, 2.0f);
	g.pin(SPK_PIN_BUMP, scale);
	spkMaterial m = makeMaterial(0.5f, 0.5f, 0.5f);
	m.graph = g.graph();
	const uint32_t bumped = s.material(m);
	GraphBuilder n;
	n.pin(SPK_PIN_NORMAL, n.constant(0.5f + 0.3f, 0.5f, 0.5f + 0.4f));  // (0.6, 0, 0.8)
	m.graph = n.graph();
	const uint32_t mapped = s.material(m);
	s.add(s.mesh(makeQuad({ -5, -5, 0 }, { 10, 0, 0 }, { 0, 10, 0 })), bumped, { -5, 0, 0 });
	s.add(s.mesh(makeQuad({ -5, -5, 0 }, { 10, 0, 0 }, { 0, 10, 0 })), mapped, { 5, 0, 0 });
	s.commit();
	const spkCamera camera = Scene::lookAt({ 0, 0, 10 }, { 0, 0, 0 }, 40);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(64, 64, 1);
	s.render(4);
	const auto normal = s.read(SPK_IMAGE_NORMAL_DEPTH);
	const size_t left = (32 * 64 + 16) * 4, right = (32 * 64 + 48) * 4;
	expectNear("bump slope, x", normal[left], -std::sin(std::atan(0.2)), 0.002);
	expectNear("bump slope, z", normal[left + 2], std::cos(std::atan(0.2)), 0.002);
	expectNear("normal map, x", normal[right], 0.6, 0.002);
	expectNear("normal map, z", normal[right + 2], 0.8, 0.002);
}

void testDirt()
{
	// A floor next to a tall wall: occlusion on the floor grows towards the corner.
	Scene s;
	GraphBuilder g;
	const uint32_t dirt = g.node(SPK_NODE_DIRT);
	g.set(dirt, 0, 1.0f);
	g.pin(SPK_PIN_BASE_COLOR, dirt);
	spkMaterial m = makeMaterial(0, 0, 0);
	m.graph = g.graph();
	const uint32_t material = s.material(m);
	s.add(s.mesh(makeQuad({ -5, 0, 5 }, { 10, 0, 0 }, { 0, 0, -10 })), material);
	s.add(s.mesh(makeQuad({ 0, 0, 5 }, { 0, 5, 0 }, { 0, 0, -10 })), material);
	s.commit();
	spkCamera camera = Scene::lookAt({ -2, 8, 0 }, { -2, 0, 0 }, 1);
	camera.projection = SPK_ORTHOGRAPHIC;
	camera.horizontalFov = 4;
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(64, 64, 1);
	s.render(256);
	const auto a = s.read(SPK_IMAGE_ALBEDO);
	// Columns span x = -4 .. 0 in one direction or the other; average along the wall.
	double first = 0, last = 0;
	for (int row = 0; row < 64; ++row)
	{
		first += a[size_t(row * 64 + 2) * 4] / 64;
		last += a[size_t(row * 64 + 61) * 4] / 64;
	}
	expectNear("dirt far from the wall", std::max(first, last), 1.0, 1e-3);
	// Distance d to the wall, radius 1: half of the cosine weighted directions are free, the
	// others average min(1, d / s) with density 4/pi sqrt(1 - s^2) over s in [0, 1].
	const double d = 2.5 / 64 * 4;
	double enclosed = 0;
	for (int i = 0; i < 10000; ++i)
	{
		const double x = (i + 0.5) / 10000;
		enclosed += 4 / kPi * std::sqrt(1 - x * x) * std::min(1.0, d / x) / 10000;
	}
	expectNear("dirt close to the corner", std::min(first, last), 0.5 + 0.5 * enclosed, 0.01);
}

void testGraphCompiler()
{
	// Noise -> Gradient -> albedo, image -> normal and roughness, random walk SSS below.
	Scene s;
	std::vector<uint8_t> pixels(64 * 64 * 4);
	for (uint32_t i = 0; i < 64 * 64; ++i)
	{
		pixels[i * 4] = uint8_t(118 + i % 21);
		pixels[i * 4 + 1] = uint8_t(118 + i / 64 % 21);
		pixels[i * 4 + 2] = pixels[i * 4 + 3] = 255;
	}
	spkTextureDesc d{ pixels.data(), 64, 64, SPK_TEXTURE_RGBA8_LINEAR, SPK_WRAP_REPEAT, 0 };
	uint32_t texture = 0;
	SPK_VERIFY(spkCreateTexture(s.engine, &d, &texture));
	GraphBuilder g;
	const uint32_t noise = g.node(SPK_NODE_NOISE), ramp = g.node(SPK_NODE_GRADIENT), image = g.node(SPK_NODE_IMAGE);
	g.nodes[noise].variant = 1;
	g.set(noise, 0, 3.0f);
	float stops[] = { 0, 1, 1, 1, 1, 1, 1, 1 };
	g.nodes[ramp].stops = stops;
	g.nodes[ramp].stopCount = 2;
	g.link(noise, ramp, 0);
	g.nodes[image].texture = texture;
	g.pin(SPK_PIN_BASE_COLOR, ramp);
	g.pin(SPK_PIN_DIFFUSE_TRANSMISSION_COLOR, ramp);
	g.pin(SPK_PIN_NORMAL, image);
	g.pin(SPK_PIN_ROUGHNESS, image);
	spkMaterial m = makeMaterial(0, 0, 0);
	m.diffuseTransmission = 0.5f;
	m.flags = SPK_MATERIAL_SCATTER;
	m.mediumAlbedo[0] = m.mediumAlbedo[1] = m.mediumAlbedo[2] = 1;
	m.mediumRadius[0] = m.mediumRadius[1] = m.mediumRadius[2] = 0.2f;
	m.graph = g.graph();
	setupSphere(s, m, 64);
	const double energy = mean(s.render(192), 1);
	expect(energy > 0.93 && energy < 1.01, "complex graph conserves energy", energy, 1.0);
	const spkStats first = s.stats();
	expect(first.graphCompilations == 1, "compiled once", first.graphCompilations, 1);
	std::printf("    compiled and swapped the pipeline in %.2f s\n", first.graphCompileSeconds);

	// New values and colours: no compilation.
	stops[4 + 1] = 0.2f;
	stops[4 + 2] = 0.1f;
	g.set(noise, 0, 9.0f);
	s.materials[0].graph = g.graph();
	s.commit();
	const auto recoloured = s.render(32);
	expect(mean(recoloured, 0) < 0.98 * energy, "edited values reach the picture", mean(recoloured, 0), 0.8);
	expect(s.stats().graphCompilations == 1, "editing values does not recompile", s.stats().graphCompilations, 1);

	// A new link: one compilation, geometry untouched.
	g.pin(SPK_PIN_SHEEN, ramp);
	s.materials[0].graph = g.graph();
	s.commit();
	s.render(1);
	expect(s.stats().graphCompilations == 2, "a new link recompiles", s.stats().graphCompilations, 2);
	expect(s.stats().blasBuilds == 1, "without rebuilding geometry", s.stats().blasBuilds, 1);

	// A material without a graph and back again reuses the program.
	s.materials[0].graph = nullptr;
	s.commit();
	s.render(1);
	s.materials[0].graph = g.graph();
	s.commit();
	s.render(1);
	expect(s.stats().graphCompilations == 2, "known structures are reused", s.stats().graphCompilations, 2);

	g.link(ramp, noise, 0);
	s.materials[0].graph = g.graph();
	const spkResult result = spkSetMaterials(s.engine, s.materials.data(), 1);
	expect(result == SPK_ERROR_INVALID_ARGUMENT, "cycles are rejected", result, SPK_ERROR_INVALID_ARGUMENT);
}

void testGraphOpacity()
{
	Scene s;
	GraphBuilder g;
	const uint32_t checks = g.node(SPK_NODE_CHECKS);
	g.set(checks, 0, 0.0f);
	g.set(checks, 1, 0.5f);
	g.set(checks, 2, 40.0f);
	g.pin(SPK_PIN_OPACITY, checks);
	spkMaterial m = makeMaterial(0, 0, 0);
	m.ior = 1.0f;
	m.graph = g.graph();
	s.add(s.mesh(makeQuad({ -5, -5, 0 }, { 10, 0, 0 }, { 0, 10, 0 })), s.material(m));
	s.commit();
	s.environment(1, 1, 1);
	const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 60);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(64, 64, 2);
	expectNear("black card with 25% average graph opacity", mean(s.render(128), 1), 0.75, 0.012);
}

void testGraphValidation()
{
	Scene s(1, 0, true);
	GraphBuilder g;
	const uint32_t dirt = g.node(SPK_NODE_DIRT), noise = g.node(SPK_NODE_NOISE);
	g.link(noise, dirt, 1);
	g.pin(SPK_PIN_BASE_COLOR, dirt);
	g.pin(SPK_PIN_OPACITY, noise);
	g.pin(SPK_PIN_BUMP, noise);
	spkMaterial m = makeMaterial(0, 0, 0);
	m.graph = g.graph();
	setupSphere(s, m, 4);
	s.render(1);
	expect(s.stats().validationErrors == 0, "Vulkan validation errors with graphs", s.stats().validationErrors, 0);
}

spkMaterial makeMix(uint32_t first, uint32_t second, float amount)
{
	spkMaterial m;
	spkInitMaterial(&m);
	m.mixFirst = first;
	m.mixSecond = second;
	m.mixAmount = amount;
	return m;
}

void testMix()
{
	auto render = [](std::vector<spkMaterial> materials, uint32_t used, uint32_t depth, uint32_t samples, bool smooth = true) {
		Scene s;
		s.environment(1, 1, 1);
		for (const spkMaterial& m : materials)
			s.material(m);
		s.add(s.mesh(makeSphere(48, 24, smooth)), used);
		s.commit();
		const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 20);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(32, 32, depth);
		return s.render(samples);
	};
	spkMaterial red = makeMaterial(0.8f, 0.1f, 0.1f), metal = makeMaterial(0.2f, 0.6f, 0.9f), glass = makeMaterial(1, 1, 1);
	red.roughness = 0.6f;
	metal.metallic = 1;
	metal.roughness = 0.3f;
	glass.transmission = 1;
	glass.roughness = 0;        // rough refraction loses light between its facets
	{
		const std::vector<spkMaterial> set = { red, metal, makeMix(0, 1, 0.3f), makeMix(2, 0, 0.5f) };
		const auto a = render(set, 0, 1, 512), b = render(set, 1, 1, 512), mix = render(set, 2, 1, 1024), nested = render(set, 3, 1, 1024);
		for (int c = 0; c < 3; ++c)
		{
			expectNear("a mix is the weighted sum of its inputs", mean(mix, c), 0.3 * mean(a, c) + 0.7 * mean(b, c), 0.004);
			expectNear("nested mix", mean(nested, c), 0.5 * mean(a, c) + 0.5 * (0.3 * mean(a, c) + 0.7 * mean(b, c)), 0.004);
		}
	}
	{
		// White inputs, one of them glass: nothing may get lost in between.
		const std::vector<spkMaterial> set = { makeMaterial(1, 1, 1), glass, makeMix(0, 1, 0.5f) };
		expectNear("white furnace of a mix", mean(render(set, 2, 512, 256, false), 1), 1.0, 0.01);
	}
	{
		// One input is cut out: exactly its share of the background shines through.
		spkMaterial hole = red, black = makeMaterial(0, 0, 0);
		hole.opacity = 0;
		for (float& v : black.specular)
			v = 0;
		black.ior = 1;
		Scene s;
		s.environment(1, 1, 1);
		s.material(hole);
		s.material(black);
		s.add(s.mesh(makeQuad({ -9, -9, 0 }, { 18, 0, 0 }, { 0, 18, 0 })), s.material(makeMix(0, 1, 0.3f)));
		s.commit();
		const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 20);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(32, 32, 4);
		expectNear("cut-out input of a mix", mean(s.render(1024), 1), 0.3, 0.003);
	}
	// Emission: sampled through the light list with a constant amount, by chance with a node.
	for (bool node : { false, true })
	{
		spkMaterial lamp = makeMaterial(0, 0, 0), dark = makeMaterial(0, 0, 0), floor = makeMaterial(0.5f, 0.5f, 0.5f);
		lamp.emission[0] = lamp.emission[1] = lamp.emission[2] = 4;
		floor.ior = 1;
		auto brightness = [&](const spkMaterial& used, uint32_t samples) {
			Scene s;
			s.material(lamp);
			s.material(dark);
			const uint32_t shown = s.material(used);
			s.add(s.mesh(makeQuad({ -1, 2, -1 }, { 2, 0, 0 }, { 0, 0, 2 })), shown);
			s.add(s.mesh(makeQuad({ -20, 0, 20 }, { 40, 0, 0 }, { 0, 0, -40 })), s.material(floor));
			s.commit();
			const spkCamera camera = Scene::lookAt({ 0, 1, 0.0001f }, { 0, 0, 0 }, 1);
			SPK_VERIFY(spkSetCamera(s.engine, &camera));
			s.settings(32, 32, 1);
			return mean(s.render(samples), 1);
		};
		spkMaterial mix = makeMix(0, 1, 0.25f);
		spkNode constant;
		spkInitNode(&constant, SPK_NODE_CONSTANT);
		for (float& v : constant.inputs[0].value)
			v = 0.25f;
		const spkPinLink link{ SPK_PIN_MIX_AMOUNT, 0 };
		const spkGraph graph{ &constant, 1, &link, 1 };
		if (node)
			mix.graph = &graph;
		expectNear(node ? "emitting mix driven by a node" : "emitting mix in the light list", brightness(mix, 1024) / brightness(lamp, 256), 0.25, 0.004);
	}
	{
		// A texture chooses between the inputs.
		spkMaterial a = makeMaterial(0, 0, 0), b = a;
		a.emission[0] = b.emission[1] = 1;
		spkNode checks;
		spkInitNode(&checks, SPK_NODE_CHECKS);
		checks.inputs[2].value[0] = checks.inputs[2].value[1] = 2;
		const spkPinLink link{ SPK_PIN_MIX_AMOUNT, 0 };
		const spkGraph graph{ &checks, 1, &link, 1 };
		spkMaterial mix = makeMix(0, 1, 0.5f);
		mix.graph = &graph;
		Scene s;
		s.material(a);
		s.material(b);
		s.add(s.mesh(makeQuad({ -1, -1, 0 }, { 2, 0, 0 }, { 0, 2, 0 })), s.material(mix));
		s.commit();
		spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 20);
		camera.projection = SPK_ORTHOGRAPHIC;
		camera.horizontalFov = 2;
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(32, 32, 1);
		const auto image = s.render(16);
		auto at = [&](int x, int y, int c) { return double(image[size_t(y * 32 + x) * 4 + size_t(c)]); };
		expect(at(8, 8, 0) + at(8, 8, 1) > 0.95 && std::abs(at(8, 8, 0) - at(24, 8, 0)) > 0.95 && std::abs(at(8, 8, 1) - at(24, 8, 1)) > 0.95,
			"a texture chooses the input", at(8, 8, 0), at(24, 8, 1));
	}
	{
		Scene s;
		const spkMaterial loop[] = { makeMix(1, 1, 0.5f), makeMix(0, 0, 0.5f) }, unknown = makeMix(0, 7, 0.5f);
		expect(spkSetMaterials(s.engine, loop, 2) != SPK_OK, "a mix cannot contain itself", 0, 0);
		expect(spkSetMaterials(s.engine, &unknown, 1) != SPK_OK, "a mix needs known inputs", 0, 0);
	}
}

void testDisplacement()
{
	auto displace = [](const MeshData& mesh, const spkDisplacement& d, uint32_t limit, uint32_t* limited = nullptr) {
		spkMeshDesc source{}, result{};
		source.positions = mesh.positions.data();
		source.vertexCount = uint32_t(mesh.positions.size() / 3);
		source.indices = mesh.indices.data();
		source.triangleCount = uint32_t(mesh.indices.size() / 3);
		source.normals = mesh.normals.empty() ? nullptr : mesh.normals.data();
		source.uvs = mesh.uvs.data();
		const spkDisplacement* slots[] = { &d };
		SPK_VERIFY(spkDisplaceMesh(&source, slots, 1, limit, nullptr, &result, limited, nullptr));
		MeshData out;
		out.positions.assign(result.positions, result.positions + size_t(result.vertexCount) * 3);
		out.indices.assign(result.indices, result.indices + size_t(result.triangleCount) * 3);
		out.normals.assign(result.normals, result.normals + size_t(result.triangleCount) * 9);
		out.uvs.assign(result.uvs, result.uvs + size_t(result.triangleCount) * 6);
		spkFreeMesh(&result);
		return out;
	};
	// Edges used by one triangle only: the outline, plus any gap.
	auto openEdges = [](const MeshData& mesh) {
		std::map<std::pair<uint32_t, uint32_t>, int> edges;
		for (size_t i = 0; i < mesh.indices.size(); i += 3)
			for (size_t k = 0; k < 3; ++k)
			{
				const uint32_t a = mesh.indices[i + k], b = mesh.indices[i + (k + 1) % 3];
				++edges[{ std::min(a, b), std::max(a, b) }];
			}
		return std::count_if(edges.begin(), edges.end(), [](const auto& e) { return e.second != 2; });
	};
	spkDisplacement d{};
	d.scale[0] = d.scale[1] = 1;
	d.format = SPK_TEXTURE_RGBA32F;
	d.wrap = SPK_WRAP_CLAMP;
	{
		// Only the shared diagonal fits. Its midpoint must sample the peak once.
		std::array<float, 3 * 3 * 4> peak{};
		std::fill_n(peak.begin() + 16, 4, 1.0f);
		d.pixels = peak.data();
		d.width = d.height = 3;
		d.height3d = 1;
		d.levelOfDetail = 4;
		uint32_t limited = 0;
		const MeshData grid = displace(makeQuad({ -1, 0, 1 }, { 2, 0, 0 }, { 0, 0, -2 }), d, 4, &limited);
		expect(limited && grid.indices.size() == 12 && grid.positions.size() == 15 && openEdges(grid) == 4,
			"limited grid shares its diagonal", double(grid.indices.size() / 3), 4);
		expectNear("height on the diagonal", grid.positions[grid.positions.size() - 2], 1, 1e-6);
		// On a fine map the same point stands for many texels; a single bright one hardly lifts it.
		std::vector<float> speck(64 * 64 * 4, 0.0f);
		std::fill_n(speck.begin() + (32 * 64 + 32) * 4, 4, 1.0f);
		d.pixels = speck.data();
		d.width = d.height = 64;
		const MeshData calm = displace(makeQuad({ -1, 0, 1 }, { 2, 0, 0 }, { 0, 0, -2 }), d, 4, &limited);
		expect(calm.positions[calm.positions.size() - 2] < 0.1f, "single texels are averaged", calm.positions[calm.positions.size() - 2], 0);
	}
	{
		// A view keeps what is smaller than a pixel whole and refines what is near.
		const std::vector<float> grey(4 * 4 * 4, 0.5f);
		d.pixels = grey.data();
		d.width = d.height = 4;
		d.height3d = 0;
		d.levelOfDetail = 256;
		const MeshData quad = makeQuad({ -1, -1, 0 }, { 2, 0, 0 }, { 0, 2, 0 });
		auto triangles = [&](float distance, float pixel, float left, float right) {
			spkMeshDesc source{}, result{};
			source.positions = quad.positions.data();
			source.vertexCount = uint32_t(quad.positions.size() / 3);
			source.indices = quad.indices.data();
			source.triangleCount = uint32_t(quad.indices.size() / 3);
			source.uvs = quad.uvs.data();
			const spkDisplacement* slots[] = { &d };
			spkDisplacementView view{ { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, distance }, pixel, 0, left, right, left, right };
			SPK_VERIFY(spkDisplaceMesh(&source, slots, 1, 8000000, &view, &result, nullptr, nullptr));
			MeshData out;
			out.indices.assign(result.indices, result.indices + size_t(result.triangleCount) * 3);
			const uint32_t count = result.triangleCount;
			spkFreeMesh(&result);
			expect(openEdges(out) > 0 && openEdges(out) < int64_t(8 * std::sqrt(double(count)) + 8), "the seen mesh has no gaps", double(openEdges(out)), 0);
			return double(count);
		};
		const double near = triangles(4, 0.01f, 0, 0), far = triangles(40, 0.01f, 0, 0), aside = triangles(4, 0.01f, 2, 3);
		expect(near > 20 * far && far >= 2, "triangles follow the distance", near, far);
		expect(aside < near / 20, "fewer triangles out of the picture", aside, near);
	}
	{
		// Constant grey lifts a plane by an exact distance.
		const std::vector<float> grey(4 * 4 * 4, 0.75f);
		d.pixels = grey.data();
		d.width = d.height = 4;
		d.height3d = 2;
		d.midLevel = 0.25f;
		d.levelOfDetail = 8;
		const MeshData flat = displace(makeQuad({ -1, 0, 1 }, { 2, 0, 0 }, { 0, 0, -2 }), d, 100000);
		double worst = 0;
		for (size_t i = 1; i < flat.positions.size(); i += 3)
			worst = std::max(worst, std::abs(flat.positions[i] - 1.0));
		expectNear("constant height lifts a plane", worst, 0, 1e-6);
		expect(flat.indices.size() / 3 >= 2 * 8 * 8, "detail sets the number of triangles", double(flat.indices.size() / 3), 128);
	}
	{
		// A ramp becomes a slope: position and normal are known everywhere.
		std::vector<float> ramp;
		for (int y = 0; y < 2; ++y)
			for (int x = 0; x < 256; ++x)
				ramp.insert(ramp.end(), 4, (float(x) + 0.5f) / 256.0f);
		d.pixels = ramp.data();
		d.width = 256;
		d.height = 2;
		d.height3d = 1;
		d.midLevel = 0;
		d.levelOfDetail = 64;
		const MeshData slope = displace(makeQuad({ -1, 0, 1 }, { 2, 0, 0 }, { 0, 0, -2 }), d, 100000);
		double worst = 0, normals = 0;
		for (size_t i = 0; i < slope.positions.size(); i += 3)
			if (std::abs(slope.positions[i]) < 0.95f)         // the last texel is flat
				worst = std::max(worst, std::abs(slope.positions[i + 1] - (slope.positions[i] + 1) * 0.5));
		for (size_t i = 0; i < slope.normals.size(); i += 3)
		{
			const float* p = &slope.positions[size_t(slope.indices[i / 3]) * 3];
			if (std::abs(p[0]) < 0.9f)
				normals = std::max(normals, std::abs(slope.normals[i] / slope.normals[i + 1] + 0.5));
		}
		expectNear("a ramp becomes a slope", worst, 0, 1e-3);
		expectNear("normals follow the slope", normals, 0, 1e-3);
	}
	// Bumps on a closed sphere, seen against its poles and its texture seam.
	std::vector<float> noise;
	for (int i = 0; i < 64 * 64; ++i)
		noise.insert(noise.end(), 4, float((uint32_t(i) * 2654435761u >> 16) & 255u) / 255.0f);
	d.pixels = noise.data();
	d.width = d.height = 64;
	d.height3d = 0.2f;
	d.midLevel = 0.5f;
	d.levelOfDetail = 128;
	d.wrap = SPK_WRAP_REPEAT;
	const MeshData rough = displace(makeSphere(32, 16, true), d, 1000000);
	expect(openEdges(rough) == 0, "no gaps at seams and poles", double(openEdges(rough)), 0);
	{
		uint32_t limited = 0;
		const MeshData coarse = displace(makeSphere(32, 16, true), d, 5000, &limited);
		expect(limited && coarse.indices.size() / 3 <= 5000 && openEdges(coarse) == 0, "the triangle limit holds", double(coarse.indices.size() / 3), 5000);
	}
	{
		// Rendered: a lifted square covers the distance it was moved to.
		const std::vector<float> white(4, 1.0f);
		d.pixels = white.data();
		d.width = d.height = 1;
		d.height3d = 1.5f;
		d.midLevel = 0;
		d.levelOfDetail = 4;
		Scene s;
		s.environment(1, 1, 1);
		s.add(s.mesh(displace(makeQuad({ -1, -1, 0 }, { 2, 0, 0 }, { 0, 2, 0 }), d, 1000)), s.material(makeMaterial(0.5f, 0.5f, 0.5f)));
		s.commit();
		const spkCamera camera = Scene::lookAt({ 0, 0, 4 }, { 0, 0, 0 }, 10);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(16, 16, 1);
		s.render(1);
		spkPick pick;
		SPK_VERIFY(spkPickPixel(s.engine, 8, 8, &pick));
		expectNear("rays hit the displaced surface", pick.focusDistance, 2.5, 1e-4);
	}
}

} // namespace

void addMaterialTests(TestList& tests)
{
	tests.insert(tests.end(), { { "mix", testMix }, { "displacement", testDisplacement }, { "layers", testUniversalLayers }, { "nested transmission", testNestedTransmission }, { "thin film", testThinFilmColour }, { "subsurface", testSubsurface },
		{ "textures", testTextureFiltering }, { "patterns", testPatternNodes }, { "nodes", testNodes }, { "instance nodes", testInstanceNodes },
		{ "strand", testStrandCoordinate }, { "bump", testBumpAndNormal }, { "dirt", testDirt }, { "graph compiler", testGraphCompiler },
		{ "graph alpha", testGraphOpacity }, { "graph check", testGraphValidation } });
}
