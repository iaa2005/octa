// Kernels, information channels, adaptive sampling, and the special kinds of materials.
#include "TestFramework.h"

#include <algorithm>
#include <array>
#include <functional>

namespace
{

spkRenderSettings baseSettings(uint32_t size, uint32_t depth)
{
	spkRenderSettings r{};
	r.width = r.height = size;
	r.maxDepth = depth;
	r.rouletteDepth = 8;
	return r;
}

void apply(Scene& s, const spkRenderSettings& r)
{
	SPK_VERIFY(spkSetRenderSettings(s.engine, &r));
	s.pixels = size_t(r.width) * r.height;
}

void look(Scene& s, Vec eye, Vec target, float fov)
{
	const spkCamera camera = Scene::lookAt(eye, target, fov);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
}

spkMaterial matte(float r, float g, float b)
{
	spkMaterial m = makeMaterial(r, g, b);
	m.specular[0] = m.specular[1] = m.specular[2] = 0;
	return m;
}

const float* pixel(const std::vector<float>& image, uint32_t width, uint32_t x, uint32_t y) { return image.data() + (size_t(y) * width + x) * 4; }

// Two walls in a corner, which light each other.
void corner(Scene& s)
{
	const uint32_t white = s.material(matte(0.8f, 0.8f, 0.8f));
	s.add(s.mesh(makeQuad({ -4, -2, -2 }, { 8, 0, 0 }, { 0, 8, 0 })), white);
	s.add(s.mesh(makeQuad({ -4, -2, 6 }, { 8, 0, 0 }, { 0, 0, -8 })), white);
	s.commit();
	s.environment(1, 1, 1);
	look(s, { 0, 1, 5 }, { 0, -1, -1 }, 50);
}

void testDepths()
{
	auto value = [](const std::function<void(spkRenderSettings&)>& change, uint32_t depth) {
		Scene s;
		corner(s);
		spkRenderSettings r = baseSettings(48, depth);
		change(r);
		apply(s, r);
		return mean(s.render(256), 1);
	};
	const double one = value([](auto&) {}, 1), two = value([](auto&) {}, 2), all = value([](auto&) {}, 16);
	expect(one < two && two < all, "every bounce adds light", one, all);
	expectNear("diffuse depth 1 is one event", value([](auto& r) { r.diffuseDepth = 1; }, 16), one, 0.004);
	expectNear("diffuse depth 2 is two events", value([](auto& r) { r.diffuseDepth = 2; }, 16), two, 0.004);
	expectNear("specular depth leaves matte scenes alone", value([](auto& r) { r.specularDepth = 1; }, 16), all, 0.004);
	auto direct = [](spkGiMode mode, uint32_t depth) {
		return [=](spkRenderSettings& r) {
			r.kernel = SPK_KERNEL_DIRECT_LIGHTING;
			r.giMode = mode;
			r.diffuseDepth = depth;
		};
	};
	expectNear("direct lighting without indirect light", value(direct(SPK_GI_NONE, 0), 16), one, 0.004);
	expectNear("direct lighting with two diffuse bounces", value(direct(SPK_GI_DIFFUSE, 2), 16), two, 0.004);
	const double occlusion = value([&](spkRenderSettings& r) { direct(SPK_GI_AMBIENT_OCCLUSION, 0)(r); r.aoDistance = 1; }, 16);
	const double wide = value([&](spkRenderSettings& r) { direct(SPK_GI_AMBIENT_OCCLUSION, 0)(r); r.aoDistance = 100; }, 16);
	expect(occlusion > one + 0.02 && occlusion < 0.8, "ambient occlusion lies between direct and open", occlusion, 0.7);
	expectNear("ambient occlusion of long range is direct light", wide, one, 0.004);

	// Mirrors: each needs one specular event.
	Scene s;
	spkMaterial mirror = makeMaterial(1, 1, 1);
	mirror.metallic = 1;
	mirror.roughness = 0;
	s.add(s.mesh(makeQuad({ -9, -9, 0 }, { 18, 0, 0 }, { 0, 18, 0 })), s.material(mirror));
	s.add(s.mesh(makeQuad({ -9, -9, 8 }, { 0, 18, 0 }, { 18, 0, 0 })), s.material(mirror));
	s.commit();
	s.environment(1, 1, 1);
	look(s, { 0, 0, 4 }, { 0, 1, 0 }, 10);
	spkRenderSettings r = baseSettings(16, 64);
	apply(s, r);
	expectNear("mirrors pass light on", mean(s.render(16), 1), 1.0, 0.01);
	r.specularDepth = 1;
	apply(s, r);
	expectNear("specular depth stops mirrors", mean(s.render(16), 1), 0.0, 1e-4);
	r.specularDepth = 0;
	r.flags = SPK_RENDER_IRRADIANCE;
	apply(s, r);
	const double lit = mean(s.render(256), 1);
	expect(lit > 0.4 && lit < 1.01, "irradiance mode turns the first mirror white", lit, 0.9);
}

void testFakeShadows()
{
	// A matte floor under a pane that is thin enough not to shift anything, lit by a small lamp.
	auto floor = [](unsigned flags, spkKernel kernel, bool pane, unsigned samples) {
		Scene s;
		s.add(s.mesh(makeQuad({ -9, -9, 0 }, { 18, 0, 0 }, { 0, 18, 0 })), s.material(makeMaterial(0.5f, 0.5f, 0.5f)));
		spkMaterial lamp = makeMaterial(0, 0, 0);
		lamp.emission[0] = lamp.emission[1] = lamp.emission[2] = 40;
		s.add(s.mesh(makeQuad({ -0.5f, -0.5f, 4 }, { 0, 1, 0 }, { 1, 0, 0 })), s.material(lamp));
		spkMaterial glass = makeMaterial(0.64f, 0.64f, 0.64f);
		glass.transmission = 1;
		glass.roughness = 0;
		glass.ior = 1.0001f;
		glass.flags = SPK_MATERIAL_TINT | flags;
		if (pane)
			s.add(s.mesh(makeQuad({ -9, -9, 2 }, { 18, 0, 0 }, { 0, 18, 0 })), s.material(glass));
		s.commit();
		look(s, { 1, 0, 1 }, { 0, 0, 0 }, 10);
		spkRenderSettings r = baseSettings(16, 8);
		r.kernel = kernel;
		r.giMode = SPK_GI_DIFFUSE;
		apply(s, r);
		return mean(s.render(samples), 1);
	};
	const double open = floor(0, SPK_KERNEL_PATH_TRACING, false, 64);
	expectNear("a pane with fake shadows lets its colour through", floor(SPK_MATERIAL_FAKE_SHADOWS, SPK_KERNEL_PATH_TRACING, true, 64) / open, 0.64, 0.01);
	expectNear("the same with direct lighting", floor(SPK_MATERIAL_FAKE_SHADOWS, SPK_KERNEL_DIRECT_LIGHTING, true, 64) / open, 0.64, 0.01);
	expectNear("without them paths find the lamp", floor(0, SPK_KERNEL_PATH_TRACING, true, 2048) / open, 0.64, 0.04);
	expectNear("and direct lighting leaves the floor dark", floor(0, SPK_KERNEL_DIRECT_LIGHTING, true, 64) / open, 0.0, 0.002);
}

void testInfoChannels()
{
	Scene s;
	spkMaterial m = makeMaterial(0.2f, 0.4f, 0.6f);
	m.roughness = 0.25f;
	m.ior = 1.5f;
	s.add(s.mesh(makeQuad({ -5, -5, 0 }, { 10, 0, 0 }, { 0, 10, 0 })), s.material(m));
	s.add(s.mesh(makeQuad({ -0.25f, -0.25f, 0.5f }, { 0.5f, 0, 0 }, { 0, 0.5f, 0 })), s.material(m));
	s.commit();
	s.environment(1, 1, 1);
	look(s, { 0, 0, 4 }, { 0, 0, 0 }, 40);
	auto channel = [&](spkInfoChannel c, float scale = 1, float distance = 3) {
		spkRenderSettings r = baseSettings(33, 8);
		r.kernel = SPK_KERNEL_INFO;
		r.infoChannel = c;
		r.infoScale = scale;
		r.aoDistance = distance;
		apply(s, r);
		return s.render(32);
	};
	auto image = channel(SPK_INFO_SHADING_NORMAL);
	expectNear("normal towards the camera, red", pixel(image, 33, 4, 4)[0], 0.5, 0.002);
	expectNear("normal towards the camera, blue", pixel(image, 33, 4, 4)[2], 1.0, 0.002);
	image = channel(SPK_INFO_Z_DEPTH, 8);
	expectNear("depth of the wall", pixel(image, 33, 2, 2)[1], 0.5, 0.002);
	expectNear("depth of the plate in front", pixel(image, 33, 16, 16)[1], 3.5 / 8, 0.002);
	expectNear("roughness", pixel(channel(SPK_INFO_ROUGHNESS), 33, 4, 4)[0], 0.25, 0.002);
	expectNear("diffuse filter, blue", pixel(channel(SPK_INFO_DIFFUSE_FILTER), 33, 4, 4)[2], 0.6, 0.004);
	image = channel(SPK_INFO_AMBIENT_OCCLUSION, 1, 2);
	expectNear("nothing covers the plate", pixel(image, 33, 16, 16)[1], 1.0, 0.002);
	image = channel(SPK_INFO_OBJECT_ID);
	expect(std::abs(pixel(image, 33, 2, 2)[0] - pixel(image, 33, 16, 16)[0]) + std::abs(pixel(image, 33, 2, 2)[1] - pixel(image, 33, 16, 16)[1]) > 0.05,
		"objects have colours of their own", pixel(image, 33, 2, 2)[0], pixel(image, 33, 16, 16)[0]);
	image = channel(SPK_INFO_WIREFRAME);
	dumpImage("wire", image, 33);

	expect(pixel(image, 33, 3, 29)[1] < 0.6 && pixel(image, 33, 4, 12)[1] > 0.7, "the diagonal edge is dark", pixel(image, 33, 3, 29)[1], pixel(image, 33, 4, 12)[1]);
	for (int c = 0; c < SPK_INFO_COUNT; ++c)
		for (float v : channel(spkInfoChannel(c)))
			if (!std::isfinite(v))
				expect(false, "an information channel is not finite", c, 0);
	expect(s.stats().samples == 32, "samples are counted", s.stats().samples, 32);
}

void testAdaptive()
{
	auto run = [](float threshold, double& converged) {
		Scene s;
		corner(s);
		spkRenderSettings r = baseSettings(64, 8);
		r.noiseThreshold = threshold;
		r.minSamples = 32;
		r.adaptiveGroup = 2;
		r.aovMask = (1u << SPK_AOV_DIFFUSE_DIRECT) | (1u << SPK_AOV_DIFFUSE_INDIRECT) | (1u << SPK_AOV_ENVIRONMENT);
		apply(s, r);
		const auto image = s.render(512);
		converged = s.stats().convergedShare;
		const auto direct = s.read(aovImage(SPK_AOV_DIFFUSE_DIRECT)), indirect = s.read(aovImage(SPK_AOV_DIFFUSE_INDIRECT)), sky = s.read(aovImage(SPK_AOV_ENVIRONMENT));
		double worst = 0;
		for (size_t i = 0; i < image.size(); ++i)
			if (i % 4 != 3)
				worst = std::max(worst, double(std::abs(direct[i] + indirect[i] + sky[i] - image[i])));
		expect(worst < 1e-3, "stopped pixels keep their layers in step", worst, 0);
		expectNear("stopped pixels keep their coverage", *std::max_element(image.begin() + 3, image.end()) > 0 ? pixel(image, 64, 32, 32)[3] : 0, 1.0, 1e-3);
		return mean(image, 1);
	};
	double none = 0, some = 0;
	const double plain = run(0, none), adaptive = run(0.02f, some);
	expectNear("no pixel stops without a threshold", none, 0, 1e-6);
	expect(some > 0.5, "most pixels stop early", some, 0.9);
	expectNear("the picture stays the same", adaptive, plain, 0.006);
}

void testHair()
{
	// One thick fibre in white light returns all of it, whatever its roughness.
	const float points[] = { -9, 0, 0, 0.5f, -3, 0, 0, 0.5f, 3, 0, 0, 0.5f, 9, 0, 0, 0.5f };
	auto fibre = [&](const std::function<void(spkMaterial&)>& change, int channel) {
		Scene s;
		spkMaterial m = makeMaterial(1, 1, 1);
		m.kind = SPK_KIND_HAIR;
		m.ior = 1.55f;
		m.roughness = 0.3f;
		m.azimuthalRoughness = 0.3f;
		change(m);
		const uint32_t first = 0;
		spkCurvesDesc d{ points, 4, &first, 1, 3, 1, 0 };
		uint32_t id = 0;
		SPK_VERIFY(spkCreateCurves(s.engine, &d, &id));
		s.add(id, s.material(m));
		s.commit();
		s.environment(1, 1, 1);
		look(s, { 0, 0, 5 }, { 0, 0, 0 }, 8);
		apply(s, baseSettings(24, 16));
		return mean(s.render(512), channel);
	};
	auto clear = [](spkMaterial& m) { m.melanin = m.pheomelanin = 0; };
	expectNear("clear fibre in a furnace", fibre(clear, 1), 1.0, 0.02);
	expectNear("rough clear fibre in a furnace", fibre([&](spkMaterial& m) { clear(m); m.roughness = 0.6f; m.azimuthalRoughness = 0.7f; }, 1), 1.0, 0.03);
	expectNear("tilted scales keep the energy", fibre([&](spkMaterial& m) { clear(m); m.cuticleTilt = 0.05f; }, 1), 1.0, 0.03);
	auto brown = [](spkMaterial& m) { m.melanin = 1.3f; m.pheomelanin = 0; };
	const double red = fibre(brown, 0), blue = fibre(brown, 2);
	expect(red > blue && blue > 0.02 && red < 0.95, "melanin makes brown hair", red, blue);
	const double tinted = fibre([](spkMaterial& m) { m.baseColor[0] = 0.9f; m.baseColor[1] = 0.3f; m.baseColor[2] = 0.05f; }, 0);
	const double tintedBlue = fibre([](spkMaterial& m) { m.baseColor[0] = 0.9f; m.baseColor[1] = 0.3f; m.baseColor[2] = 0.05f; }, 2);
	expect(tinted > 1.3 * tintedBlue, "the base colour is the colour of the hair", tinted, tintedBlue);
}

void testToon()
{
	Scene s;
	const std::vector<float> ramp = { 0.25f, 0.25f, 0.25f, 1, 0.25f, 0.25f, 0.25f, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
	spkTextureDesc d{ ramp.data(), 4, 1, SPK_TEXTURE_RGBA32F, SPK_WRAP_CLAMP, 1 };
	spkMaterial m = makeMaterial(0.8f, 0.4f, 0.2f);
	m.kind = SPK_KIND_TOON;
	m.specular[0] = m.specular[1] = m.specular[2] = 0;
	m.outlineColor[2] = 1;
	m.outlineThickness = 0.3f;
	SPK_VERIFY(spkCreateTexture(s.engine, &d, &m.diffuseRamp));
	s.add(s.mesh(makeSphere(128, 64)), s.material(m));
	s.commit();
	s.environment(3, 3, 3);
	look(s, { 0, 0, 20 }, { 0, 0, 0 }, 5.8f);
	apply(s, baseSettings(65, 8));
	auto image = s.render(512);
	expectNear("light at the camera, through the ramp", pixel(image, 65, 32, 32)[0], 0.8, 0.01);
	expectNear("the environment does not matter", pixel(image, 65, 32, 32)[2], 0.2, 0.01);
	expectNear("the rim is an outline, blue", pixel(image, 65, 32, 1)[2] > 0.5 ? 1.0 : 0.0, 1.0, 0.01);

	s.materials[0].toonLights = 1;
	s.commit();
	spkLight light{};
	light.type = SPK_LIGHT_TOON_DISTANT;
	light.direction[0] = -1;
	light.intensity[0] = light.intensity[1] = light.intensity[2] = 0.5f;
	light.iesTexture = SPK_NONE;
	SPK_VERIFY(spkSetLights(s.engine, &light, 1));
	image = s.render(512);
	expectNear("towards the toon light", pixel(image, 65, 54, 32)[0], 0.4, 0.02);
	expectNear("away from the toon light", pixel(image, 65, 12, 32)[0], 0.1, 0.02);
}

void testShadowCatcher()
{
	Scene s;
	spkMaterial catcher = makeMaterial(1, 1, 1);
	catcher.kind = SPK_KIND_SHADOW_CATCHER;
	s.add(s.mesh(makeQuad({ -9, 0, 9 }, { 18, 0, 0 }, { 0, 0, -18 })), s.material(catcher));
	s.add(s.mesh(makeQuad({ -9, 3, 9 }, { 9, 0, 0 }, { 0, 0, -18 })), s.material(matte(0.5f, 0.5f, 0.5f)), {}, { 1, 1, 1 }, SPK_VISIBLE_SHADOW | SPK_VISIBLE_INDIRECT);
	s.commit();
	spkLight sun{};
	sun.type = SPK_LIGHT_DISTANT;
	sun.direction[1] = -1;
	sun.intensity[0] = sun.intensity[1] = sun.intensity[2] = 3;
	sun.iesTexture = SPK_NONE;
	SPK_VERIFY(spkSetLights(s.engine, &sun, 1));
	look(s, { 0, 2, 4 }, { 0, 0, 0 }, 40);
	apply(s, baseSettings(33, 8));
	const auto image = s.render(64);
	expectNear("the shadow fills the alpha channel", pixel(image, 33, 6, 16)[3], 1.0, 0.01);
	expectNear("and is black", pixel(image, 33, 6, 16)[1], 0.0, 1e-4);
	expectNear("lit parts stay transparent", pixel(image, 33, 27, 16)[3], 0.0, 0.01);
}

void testClipping()
{
	Scene s;
	auto emitter = [](float r, float g, float b) {
		spkMaterial m = makeMaterial(0, 0, 0);
		m.emission[0] = r;
		m.emission[1] = g;
		m.emission[2] = b;
		return m;
	};
	const uint32_t ball = s.material(emitter(1, 0, 0));
	spkMaterial cut = makeMaterial(1, 1, 1);
	cut.kind = SPK_KIND_CLIPPING;
	cut.priority = 100;
	const uint32_t clip = s.material(cut);
	const uint32_t cover = s.material(emitter(0, 0, 1));
	const uint32_t sphere = s.mesh(makeSphere(128, 64));
	s.add(sphere, ball);
	s.add(sphere, clip, { 0, 0, 1 }, { 0.6f, 0.6f, 0.6f });
	s.commit();
	look(s, { 0, 0, 8 }, { 0, 0, 0 }, 20);
	spkRenderSettings r = baseSettings(33, 4);
	apply(s, r);
	auto distance = [&] { return pixel(s.read(SPK_IMAGE_NORMAL_DEPTH), 33, 16, 16)[3]; };
	auto image = s.render(512);
	expectNear("the hole is as deep as the cutter", distance(), 8 - 0.4, 0.01);
	expectNear("the cut shows the material of the object", pixel(image, 33, 16, 16)[0], 1.0, 0.04);
	expectNear("the cutter itself is not seen", pixel(image, 33, 16, 1)[3], 0.0, 0.01);
	s.materials[clip].mixFirst = cover;
	s.commit();
	image = s.render(512);
	expectNear("or its own cover", pixel(image, 33, 16, 16)[2], 1.0, 0.05);
	s.materials[ball].priority = 200;
	s.commit();
	s.render(16);
	expectNear("higher priorities are not cut", distance(), 7.0, 0.01);
}

void testPortal()
{
	auto room = [](bool portal, double& noise) {
		Scene s;
		const uint32_t white = s.material(matte(0.7f, 0.7f, 0.7f));
		s.add(s.mesh(makeQuad({ -5, 0, 5 }, { 10, 0, 0 }, { 0, 0, -10 })), white);
		s.add(s.mesh(makeQuad({ -5, 6, -5 }, { 10, 0, 0 }, { 0, 0, 10 })), white);
		s.add(s.mesh(makeQuad({ -5, 0, -5 }, { 10, 0, 0 }, { 0, 6, 0 })), white);
		s.add(s.mesh(makeQuad({ 5, 0, 5 }, { -10, 0, 0 }, { 0, 6, 0 })), white);
		s.add(s.mesh(makeQuad({ -5, 0, 5 }, { 0, 0, -10 }, { 0, 6, 0 })), white);
		// The last wall has a window from y 2 to 3 and z -1 to 1.
		s.add(s.mesh(makeQuad({ 5, 0, -5 }, { 0, 0, 10 }, { 0, 2, 0 })), white);
		s.add(s.mesh(makeQuad({ 5, 3, -5 }, { 0, 0, 10 }, { 0, 3, 0 })), white);
		s.add(s.mesh(makeQuad({ 5, 2, -5 }, { 0, 0, 4 }, { 0, 1, 0 })), white);
		s.add(s.mesh(makeQuad({ 5, 2, 1 }, { 0, 0, 4 }, { 0, 1, 0 })), white);
		if (portal)
		{
			spkMaterial p = makeMaterial(1, 1, 1);
			p.kind = SPK_KIND_PORTAL;
			s.add(s.mesh(makeQuad({ 5, 2, -1 }, { 0, 0, 2 }, { 0, 1, 0 })), s.material(p));
		}
		s.commit();
		s.environment(20, 20, 20);
		look(s, { 3, 4, 3 }, { -1, 0, -1 }, 50);
		apply(s, baseSettings(48, 4));
		const auto image = s.render(256);
		const auto albedo = s.read(SPK_IMAGE_ALBEDO);
		noise = 0;
		for (uint32_t y = 0; y < 48; ++y)
			for (uint32_t x = 1; x < 48; ++x)
				noise += std::abs(pixel(image, 48, x, y)[1] - pixel(image, 48, x - 1, y)[1]) / (48.0 * 47.0);
		return mean(image, 1);
	};
	double noise = 0, guided = 0;
	const double plain = room(false, noise), portal = room(true, guided);
	expectNear("a portal does not change the light", portal / plain, 1.0, 0.03);
	expect(guided < 0.6 * noise, "but the noise", guided, 0.5 * noise);
}

void testLayers()
{
	auto stack = [](spkLayer layer, float amount, const spkMaterial& top, const spkMaterial& bottom, int channel) {
		Scene s;
		const uint32_t a = s.material(top), b = s.material(bottom);
		spkMaterial mix = makeMaterial(0, 0, 0);
		mix.mixFirst = a;
		mix.mixSecond = b;
		mix.mixAmount = amount;
		mix.mixLayer = layer;
		s.add(s.mesh(makeSphere(256, 128)), s.material(mix));
		s.commit();
		s.environment(1, 1, 1);
		look(s, { 0, 0, 4 }, { 0, 0, 0 }, 12);
		apply(s, baseSettings(32, 8));
		return mean(s.render(256), channel);
	};
	spkMaterial shine = makeMaterial(1, 1, 1);
	shine.metallic = 1;
	shine.roughness = 0.1f;
	shine.ior = 1.5f;
	expectNear("white layer over white", stack(SPK_LAYER_SPECULAR, 1, shine, matte(1, 1, 1), 1), 1.0, 0.01);
	expectNear("the layer reflects like glass", stack(SPK_LAYER_SPECULAR, 1, shine, matte(0, 0, 0), 1), 0.043, 0.006);
	expectNear("an opaque layer hides by its opacity", stack(SPK_LAYER_OPAQUE, 0.25f, matte(1, 1, 1), matte(0, 0, 0), 1), 0.25, 0.01);
	const double sheen = stack(SPK_LAYER_SHEEN, 1, matte(1, 1, 1), matte(0, 0, 0), 1);
	expect(sheen > 0.005 && sheen < 0.6, "a sheen layer shows at the rim", sheen, 0.1);

	auto coated = [](float r, int channel) {
		Scene s;
		spkMaterial m = matte(1, 1, 1);
		m.coat = 1;
		m.coatRoughness = 0;
		m.coatColor[0] = r;
		s.add(s.mesh(makeSphere(256, 128)), s.material(m));
		s.commit();
		s.environment(1, 1, 1);
		look(s, { 0, 0, 4 }, { 0, 0, 0 }, 12);
		apply(s, baseSettings(32, 8));
		return mean(s.render(256), channel);
	};
	const double clear = coated(1, 0), red = coated(0.5f, 0);
	expect(red < 0.45 * clear && red > 0.2 * clear, "a coloured coat filters light twice", red / clear, 0.3);
}

// Many rooms side by side, each with a lamp of its own.
void rooms(Scene& s, int count, float learning, uint32_t size)
{
	const uint32_t white = s.material(matte(0.7f, 0.7f, 0.7f));
	spkMaterial lamp = makeMaterial(0, 0, 0);
	lamp.emission[0] = lamp.emission[1] = lamp.emission[2] = 8;
	const uint32_t shine = s.material(lamp);
	const uint32_t floor = s.mesh(makeQuad({ -float(count), 0, 1 }, { 2.0f * count, 0, 0 }, { 0, 0, -2 }));
	const uint32_t wall = s.mesh(makeQuad({ 0, 0, 1 }, { 0, 0, -2 }, { 0, 2, 0 }));
	const uint32_t light = s.mesh(makeQuad({ -0.2f, 1.8f, -0.2f }, { 0.4f, 0, 0 }, { 0, 0, 0.4f }));
	s.add(floor, white);
	for (int i = 0; i < count; ++i)
	{
		const float x = -float(count) + 2.0f * i;
		s.add(wall, white, { x, 0, 0 });
		s.add(light, shine, { x + 1, 0, 0 });
	}
	s.commit();
	spkCamera camera = Scene::lookAt({ 0, 9, 0.01f }, { 0, 0, 0 }, 1);
	camera.projection = SPK_ORTHOGRAPHIC;
	camera.horizontalFov = 12;
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	spkRenderSettings r = baseSettings(size, 3);
	r.aiLight = learning;
	r.height = size / 6;
	SPK_VERIFY(spkSetRenderSettings(s.engine, &r));
	s.pixels = size_t(r.width) * r.height;
}

void testAiLight()
{
	auto run = [](float learning, uint32_t samples) {
		Scene s;
		rooms(s, 40, learning, 96);
		return s.render(samples);
	};
	const auto reference = run(0, 4096), plain = run(0, 64), learned = run(0.8f, 64);
	auto noise = [&](const std::vector<float>& image) {
		double sum = 0;
		for (size_t i = 1; i < image.size(); i += 4)
			sum += std::abs(image[i] - reference[i]);
		return sum / double(image.size() / 4);
	};
	dumpImage("rooms", learned, 96);
	expectNear("learning keeps the brightness", mean(learned, 1) / mean(reference, 1), 1.0, 0.02);
	expect(noise(learned) < 0.6 * noise(plain), "and takes noise away", noise(learned), noise(plain));

	// Every kind of light at once: sky, sun, lamp, point.
	auto mixed = [](float learning) {
		Scene s;
		corner(s);
		spkMaterial lamp = makeMaterial(0, 0, 0);
		lamp.emission[0] = 6;
		s.add(s.mesh(makeQuad({ -3, 4, 1 }, { 1, 0, 0 }, { 0, 0, 1 })), s.material(lamp));
		s.commit();
		spkLight lights[2] = {};
		lights[0].type = SPK_LIGHT_POINT;
		lights[0].position[0] = 2;
		lights[0].position[1] = 1;
		lights[0].position[2] = 1;
		lights[0].intensity[1] = 3;
		lights[1].type = SPK_LIGHT_DISTANT;
		lights[1].direction[1] = -1;
		lights[1].direction[2] = -0.5f;
		lights[1].intensity[2] = 2;
		lights[1].angularRadius = 0.05f;
		lights[0].iesTexture = lights[1].iesTexture = SPK_NONE;
		SPK_VERIFY(spkSetLights(s.engine, lights, 2));
		spkRenderSettings r = baseSettings(32, 5);
		r.aiLight = learning;
		apply(s, r);
		return s.render(1024);
	};
	const auto a = mixed(0), b = mixed(0.8f);
	for (int c = 0; c < 3; ++c)
		expectNear("all kinds of light together", mean(b, c) / mean(a, c), 1.0, 0.012);
}

void testRoundEdges()
{
	// Looking along the diagonal at the edge of a cube: its normal lies between those of the sides.
	auto normals = [](float radius, uint32_t mode, float turn) {
		Scene s;
		spkMaterial m = matte(1, 1, 1);
		m.roundRadius = radius;
		m.roundSamples = 16;
		m.roundMode = mode;
		MeshData sides = makeQuad({ 0, -2, 0 }, { -2, 0, -2 }, { 0, 4, 0 }), other = makeQuad({ 2, -2, -2 }, { -2, 0, 2 }, { 0, 4, 0 });
		std::vector<float> v = sides.positions;
		v.insert(v.end(), other.positions.begin(), other.positions.end());
		if (turn < 0)
			for (size_t i = 2; i < v.size(); i += 3)
				v[i] = -v[i];
		MeshData both;
		both.positions = v;
		both.indices = turn < 0 ? std::vector<uint32_t>{ 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 } : std::vector<uint32_t>{ 0, 2, 1, 0, 3, 2, 4, 6, 5, 4, 7, 6 };
		s.add(s.mesh(both), s.material(m));
		s.commit();
		s.environment(1, 1, 1);
		look(s, { 0, 0, 10 }, { 0, 0, 0 }, 10);
		spkRenderSettings r = baseSettings(41, 2);
		apply(s, r);
		s.render(256);
		const auto image = s.read(SPK_IMAGE_NORMAL_DEPTH);
		return std::array<float, 2>{ pixel(image, 41, 22, 20)[0], pixel(image, 41, 38, 20)[0] };
	};
	const auto sharp = normals(0, 0, 1), rounded = normals(0.3f, 0, 1), corner = normals(0.3f, 2, 1), inward = normals(0.3f, 0, -1), kept = normals(0.3f, 1, -1);
	expectNear("a sharp edge has the normal of its side", std::abs(sharp[0]), std::sqrt(0.5), 0.03);
	expect(std::abs(rounded[0]) < 0.6 * std::abs(sharp[0]), "a round one turns towards the viewer", rounded[0], sharp[0]);
	expectNear("far from the edge nothing changes", rounded[1], sharp[1], 0.01);
	expectNear("corners only leaves edges sharp", corner[0], sharp[0], 0.03);
	expect(std::abs(inward[0]) < 0.6 * std::abs(sharp[0]), "corners are rounded as well", inward[0], sharp[0]);
	expect(std::abs(kept[0]) > 0.65, "edges only leaves corners sharp", kept[0], sharp[0]);
}

void testDeepImage()
{
	Scene s;
	spkMaterial glow = makeMaterial(0, 0, 0), red = makeMaterial(0, 0, 0);
	glow.emission[1] = 1;
	red.emission[0] = 1;
	red.opacity = 0.25f;
	s.add(s.mesh(makeQuad({ -5, -5, 0 }, { 5, 0, 0 }, { 0, 10, 0 })), s.material(glow));
	s.add(s.mesh(makeQuad({ -5, -5, 2 }, { 10, 0, 0 }, { 0, 10, 0 })), s.material(red));
	s.commit();
	look(s, { 0, 0, 8 }, { 0, 0, 0 }, 40);
	spkRenderSettings r = baseSettings(32, 2);
	r.deepSamples = 4;
	apply(s, r);
	const auto flat = s.render(512);
	std::vector<uint32_t> counts(32 * 32);
	size_t total = 0;
	SPK_VERIFY(spkReadDeepImage(s.engine, counts.data(), nullptr, 0, &total));
	std::vector<spkDeepSample> samples(total);
	SPK_VERIFY(spkReadDeepImage(s.engine, counts.data(), samples.data(), samples.size(), &total));
	std::vector<size_t> first(counts.size() + 1, 0);
	for (size_t i = 0; i < counts.size(); ++i)
		first[i + 1] = first[i] + counts[i];
	const size_t left = 16 * 32 + 6, right = 16 * 32 + 26;
	expect(counts[left] == 2 && counts[right] == 1, "one sample per surface", counts[left], counts[right]);
	const spkDeepSample &front = samples[first[left]], &back = samples[first[left] + 1];
	expectNear("depth of the veil", front.front, 6, 0.01);
	expectNear("depth of the wall", back.back, 8, 0.01);
	expectNear("opacity of the veil", front.rgba[3], 0.25, 0.06);
	expectNear("the wall behind it is solid", back.rgba[3], 1.0, 1e-3);
	expectNear("and has its full colour", back.rgba[1], 1.0, 0.05);
	double worst = 0;
	for (size_t p = 0; p < counts.size(); ++p)
	{
		double sum[4] = {}, open = 1;
		for (size_t i = first[p]; i < first[p + 1]; ++i)
		{
			for (int c = 0; c < 4; ++c)
				sum[c] += open * samples[i].rgba[c];
			open *= 1 - samples[i].rgba[3];
		}
		for (int c = 0; c < 4; ++c)
			worst = std::max(worst, std::abs(sum[c] - flat[p * 4 + size_t(c)]));
	}
	expectNear("composited, the samples give the picture", worst, 0, 2e-3);
	if (const char* folder = std::getenv("SPEKTRA_DUMP"))
		SPK_VERIFY(spkWriteDeepImage(s.engine, (std::string(folder) + "/deep.exr").c_str()));
}

void testLightLinks()
{
	auto run = [](uint32_t exclude, uint32_t disabled, spkKernel kernel = SPK_KERNEL_PATH_TRACING, bool indirect = false) {
		Scene s;
		const uint32_t white = s.material(matte(0.8f, 0.8f, 0.8f));
		s.add(s.mesh(makeQuad({ -4, 0, 4 }, { 8, 0, 0 }, { 0, 0, -8 })), white);
		spkMaterial lamp = makeMaterial(0, 0, 0);
		lamp.emission[0] = 5;
		s.add(s.mesh(makeQuad({ -1, 3, -1 }, { 2, 0, 0 }, { 0, 0, 2 })), s.material(lamp), {}, { 1, 1, 1 }, SPK_VISIBLE_INDIRECT);
		s.instances[0].lightExclude = exclude;
		s.instances[1].lightId = 1;
		s.commit();
		spkLight light{};
		light.type = SPK_LIGHT_POINT;
		light.position[1] = 2;
		light.intensity[1] = 6;
		light.iesTexture = SPK_NONE;
		light.id = 2;
		SPK_VERIFY(spkSetLights(s.engine, &light, 1));
		s.environment(0, 0, 0.5f);
		look(s, { 0, 6, 0.01f }, { 0, 0, 0 }, 40);
		spkRenderSettings r = baseSettings(24, indirect ? 4 : 1);
		r.kernel = kernel;
		r.disabledLights = disabled;
		apply(s, r);
		const auto image = s.render(256);
		return std::array<double, 3>{ mean(image, 0), mean(image, 1), mean(image, 2) };
	};
	const auto all = run(0, 0);
	expect(all[0] > 0.2 && all[1] > 0.1 && all[2] > 0.1, "three lights in three colours", all[0], all[1]);
	const auto noLamp = run(1u << 1, 0), noPoint = run(1u << 2, 0), noSky = run(1u << SPK_LIGHT_ID_ENVIRONMENT, 0), off = run(0, 1u << 1);
	expectNear("a lamp that is linked away", noLamp[0], 0, 0.004);
	expectNear("leaves the others", noLamp[1], all[1], 0.01);
	expectNear("a point light that is linked away", noPoint[1], 0, 0.004);
	expectNear("a sky that is linked away", noSky[2], 0, 0.004);
	expectNear("a lamp that is off", off[0], 0, 0.004);
	expectNear("photon tracing follows the links", run(1u << 1, 0, SPK_KERNEL_PHOTON_TRACING, true)[0], 0, 0.004);
}

// A floor lit through a glass ball: the light behind the ball is a caustic.
struct Caustic
{
	explicit Caustic(float ior, bool window, float size = 2)
	{
		spkMaterial glass = makeMaterial(1, 1, 1);
		glass.transmission = 1;
		glass.roughness = 0;
		glass.ior = ior;
		s.add(s.mesh(makeQuad({ -4, 0, 4 }, { 8, 0, 0 }, { 0, 0, -8 })), s.material(matte(0.7f, 0.7f, 0.7f)));
		s.add(s.mesh(makeSphere(256, 128)), s.material(glass), { 0, 1.5f, 0 });
		spkMaterial lamp = makeMaterial(0, 0, 0);
		lamp.emission[0] = lamp.emission[1] = lamp.emission[2] = 48 / (size * size);
		if (window)
			s.add(s.mesh(makeQuad({ -0.5f * size, 6, -0.5f * size }, { size, 0, 0 }, { 0, 0, size })), s.material(lamp));
		s.commit();
		if (!window)
		{
			spkLight sun{};
			sun.type = SPK_LIGHT_DISTANT;
			sun.direction[1] = -1;
			sun.intensity[0] = sun.intensity[1] = sun.intensity[2] = 2;
			sun.angularRadius = 0.05f;
			sun.iesTexture = SPK_NONE;
			SPK_VERIFY(spkSetLights(s.engine, &sun, 1));
		}
		look(s, { 0, 4, 9 }, { 0, 0.5f, 0 }, 40);
	}

	std::vector<float> render(spkKernel kernel, uint32_t samples)
	{
		spkRenderSettings r = baseSettings(48, 12);
		r.kernel = kernel;
		r.photonRadius = 0.12f;
		apply(s, r);
		return s.render(samples);
	}

	Scene s;
};

double noiseOf(const std::vector<float>& a, const std::vector<float>& b)
{
	double sum = 0;
	for (size_t i = 1; i < a.size(); i += 4)
		sum += std::abs(a[i] - b[i]);
	return sum / double(a.size() / 4);
}

void testPhotons()
{
	for (bool window : { true, false })
	{
		Caustic scene(1.5f, window);
		const auto reference = scene.render(SPK_KERNEL_PATH_TRACING, 8192);
		dumpImage(window ? "caustic_lamp" : "caustic_sun", reference, 48);
		const auto plain = scene.render(SPK_KERNEL_PATH_TRACING, 64);
		const auto photons = scene.render(SPK_KERNEL_PHOTON_TRACING, 64);
		dumpImage(window ? "photons_lamp" : "photons_sun", photons, 48);
		expectNear(window ? "photons bring the light of a lamp" : "photons bring the light of the sun", mean(photons, 1) / mean(reference, 1), 1.0, 0.02);
		expect(noiseOf(photons, reference) < 0.6 * noiseOf(plain, reference), "with less noise than path tracing", noiseOf(photons, reference), noiseOf(plain, reference));
	}
	// Without glass or metal nothing changes.
	Scene s;
	corner(s);
	spkRenderSettings r = baseSettings(32, 8);
	apply(s, r);
	const double plain = mean(s.render(256), 1);
	r.kernel = SPK_KERNEL_PHOTON_TRACING;
	apply(s, r);
	expectNear("matte scenes stay as they are", mean(s.render(256), 1), plain, 0.005);
}

spkSdfNode solid(spkSdfOp op, float x = 0, float y = 0, float z = 0, float w = 0, Vec at = {}, uint32_t slot = 0)
{
	spkSdfNode n;
	spkInitSdfNode(&n, op);
	const float a[4] = { x, y, z, w };
	std::copy(a, a + 4, n.a);
	n.transform[3] = at.x;
	n.transform[7] = at.y;
	n.transform[11] = at.z;
	n.materialSlot = slot;
	return n;
}

uint32_t distanceField(Scene& s, const std::vector<spkSdfNode>& nodes, float extent)
{
	spkSdfDesc d{ nodes.data(), uint32_t(nodes.size()), { -extent, -extent, -extent }, { extent, extent, extent } };
	uint32_t id = 0;
	SPK_VERIFY(spkCreateSdf(s.engine, &d, &id));
	return id;
}

void testVectron()
{
	auto depthAt = [](const std::vector<spkSdfNode>& nodes, uint32_t x, uint32_t y, float* red = nullptr) {
		Scene s;
		s.material(makeMaterial(1, 0, 0));
		s.material(makeMaterial(0, 1, 0));
		s.add(distanceField(s, nodes, 5), 0);
		s.commit();
		s.environment(1, 1, 1);
		spkCamera camera = Scene::lookAt({ 0, 0, 10 }, { 0, 0, 0 }, 1);
		camera.projection = SPK_ORTHOGRAPHIC;
		camera.horizontalFov = 8.2f;
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		spkRenderSettings r = baseSettings(41, 2);
		r.filterSize = 0.01f;
		apply(s, r);
		s.render(4);
		if (red)
			*red = pixel(s.read(SPK_IMAGE_ALBEDO), 41, x, y)[0];
		return double(pixel(s.read(SPK_IMAGE_NORMAL_DEPTH), 41, x, y)[3]);
	};
	// Pixels are 0.2 apart; 20 is the middle.
	expectNear("sphere", depthAt({ solid(SPK_SDF_SPHERE, 1.5f) }, 20, 20), 8.5, 0.002);
	expectNear("sphere, off axis", depthAt({ solid(SPK_SDF_SPHERE, 1.5f) }, 25, 20), 10 - std::sqrt(1.25), 0.003);
	expectNear("box", depthAt({ solid(SPK_SDF_BOX, 1, 1, 2, 0.2f) }, 20, 20), 8, 0.002);
	expectNear("capsule", depthAt({ solid(SPK_SDF_CAPSULE, 0.5f, 1.5f) }, 20, 27), 9.5, 0.002);
	expectNear("cylinder", depthAt({ solid(SPK_SDF_CYLINDER, 1, 1.5f) }, 23, 26), 10 - 0.8, 0.003);
	expectNear("tube is open along its axis", depthAt({ solid(SPK_SDF_TUBE, 2, 1, 1.5f) }, 20, 20), 8, 0.002);
	expectNear("prism with four sides", depthAt({ solid(SPK_SDF_PRISM, 2, 1, 4) }, 20, 20), 10 - std::sqrt(2.0), 0.003);
	expectNear("torus lies around y", depthAt({ solid(SPK_SDF_TORUS, 2, 0.5f) }, 20, 20), 7.5, 0.002);
	const spkSdfNode ball = solid(SPK_SDF_SPHERE, 1), front = solid(SPK_SDF_SPHERE, 1, 0, 0, 0, { 0, 0, 1.2f }, 1);
	float red = 0;
	expectNear("union shows the nearer one", depthAt({ ball, front, solid(SPK_SDF_UNION) }, 20, 20, &red), 10 - 2.2, 0.002);
	expectNear("with its material", red, 0, 0.01);
	expectNear("intersection", depthAt({ ball, front, solid(SPK_SDF_INTERSECT) }, 20, 20), 9, 0.002);
	expectNear("difference", depthAt({ ball, front, solid(SPK_SDF_SUBTRACT) }, 20, 20), 9.8, 0.002);
	const double blended = depthAt({ solid(SPK_SDF_SPHERE, 1, 0, 0, 0, { -1.1f, 0, 0 }), solid(SPK_SDF_SPHERE, 1, 0, 0, 0, { 1.1f, 0, 0 }), solid(SPK_SDF_UNION, 1) }, 20, 20);
	expect(blended > 9 && blended < 10, "a blended union fills the gap", blended, 9.6);
	expectNear("ink changes the material only", depthAt({ ball, front, solid(SPK_SDF_INK) }, 20, 20, &red), 9, 0.002);
	expectNear("and that it does", red, 0, 0.01);
	expectNear("offset", depthAt({ ball, solid(SPK_SDF_OFFSET, 0.5f) }, 20, 20), 8.5, 0.002);
	spkSdfNode clip = solid(SPK_SDF_CLIP);
	const float turned[12] = { 1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 0.25f };
	std::copy(turned, turned + 12, clip.transform);
	expectNear("clip", depthAt({ ball, clip }, 20, 20), 9.75, 0.002);
	expectNear("a shell is hollow", depthAt({ ball, solid(SPK_SDF_SHELL, 0.2f), clip }, 20, 20), 10.8, 0.003);
	spkSdfNode copies = solid(SPK_SDF_DOMAIN, 2.4f, 0, 0, 1);
	expectNear("copies side by side", depthAt({ copies, ball, solid(SPK_SDF_DOMAIN_END) }, 32, 20), 9, 0.002);
	spkSdfNode mirror = solid(SPK_SDF_DOMAIN);
	mirror.mode = 1;
	expectNear("mirror", depthAt({ mirror, solid(SPK_SDF_SPHERE, 1, 0, 0, 0, { 2.4f, 0, 0 }), solid(SPK_SDF_DOMAIN_END) }, 8, 20), 9, 0.002);
	const double rough = depthAt({ ball, solid(SPK_SDF_DISPLACE, 0.3f, 0, 2, 3) }, 20, 20);
	expect(rough > 8.65 && rough < 9.01, "displacement stays within its height", rough, 8.85);

	// Shapes with code of their own.
	spkSdfNode own = solid(SPK_SDF_SCRIPT, 1);
	own.code = "shader Ball(float radius = 1, vector center = 0, output _sdf d = _SDFDEF) { d.dist = length(P - center) - radius; }";
	expectNear("a shape of code with its default values", depthAt({ own }, 20, 20), 9, 0.002);
	own.inputs[0][0] = 1.5f;
	expectNear("and with others", depthAt({ own }, 20, 20), 8.5, 0.002);
	std::fill_n(own.inputs[1], 4, 0.0f);
	own.inputs[1][2] = 0.5f;
	expectNear("vectors too", depthAt({ own }, 20, 20), 8, 0.002);
	spkSdfNode cube = solid(SPK_SDF_SCRIPT, 1, 0, 0, 0, {}, 1);
	cube.code = "shader Cube(output _sdf d = _SDFDEF) { vector q = fabs(vector(P)) - 1; d.dist = max(q[0], max(q[1], q[2])); }";
	expectNear("two scripts in one solid", depthAt({ own, cube, solid(SPK_SDF_SUBTRACT) }, 20, 20, &red), 8, 0.002);
	{
		Scene s;
		const float picture[4] = { 0.5f, 0.5f, 0.5f, 1 };
		const spkTextureDesc texture{ picture, 1, 1, SPK_TEXTURE_RGBA32F, SPK_WRAP_REPEAT, 0 };
		for (uint32_t mode = 0; mode < 4; ++mode)
		{
			spkSdfNode relief = solid(SPK_SDF_RELIEF, 0.4f, 0.1f);
			relief.mode = mode;
			SPK_VERIFY(spkCreateTexture(s.engine, &texture, &relief.texture));
			s.add(distanceField(s, { ball, relief }, 3), s.material(matte(1, 1, 1)), { float(mode) * 4 - 6, 0, 0 });
		}
		s.commit();
		s.environment(1, 1, 1);
		spkCamera camera = Scene::lookAt({ 0, 0, 10 }, { 0, 0, 0 }, 1);
		camera.projection = SPK_ORTHOGRAPHIC;
		camera.horizontalFov = 16;
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		spkRenderSettings r = baseSettings(33, 2);
		r.filterSize = 0.01f;
		apply(s, r);
		s.render(4);
		const auto depth = s.read(SPK_IMAGE_NORMAL_DEPTH);
		for (uint32_t mode = 0; mode < 4; ++mode)
			expectNear("relief of a picture", pixel(depth, 33, 4 + mode * 8, 16)[3], 8.7, 0.02);
	}

	auto closed = [](const std::vector<spkSdfNode>& nodes, const spkMaterial& m) {
		Scene s;
		s.add(distanceField(s, nodes, 2), s.material(m));
		s.commit();
		s.environment(1, 1, 1);
		look(s, { 0, 0, 6 }, { 0, 0, 0 }, 10);
		apply(s, baseSettings(24, 64));
		return mean(s.render(128), 1);
	};
	expectNear("white furnace", closed({ solid(SPK_SDF_BOX, 1, 1, 1, 0.3f) }, matte(1, 1, 1)), 1.0, 0.01);
	spkMaterial glass = makeMaterial(1, 1, 1);
	glass.transmission = 1;
	glass.roughness = 0;
	expectNear("light passes a glass torus", closed({ solid(SPK_SDF_TORUS, 0.5f, 0.4f) }, glass), 1.0, 0.02);

	Scene s;
	auto rejected = [&](const std::vector<spkSdfNode>& nodes) {
		spkSdfDesc d{ nodes.data(), uint32_t(nodes.size()), { -1, -1, -1 }, { 1, 1, 1 } };
		uint32_t id = 0;
		return spkCreateSdf(s.engine, &d, &id) == SPK_ERROR_INVALID_ARGUMENT;
	};
	expect(rejected({ ball, solid(SPK_SDF_UNION) }) && rejected({ ball, ball }) && rejected({ solid(SPK_SDF_DOMAIN), ball }), "broken programs are rejected", 1, 1);
}

void testMetropolis()
{
	{
		Scene s;
		corner(s);
		spkRenderSettings r = baseSettings(48, 8);
		apply(s, r);
		const auto reference = s.render(1024);
		r.kernel = SPK_KERNEL_PMC;
		apply(s, r);
		const auto image = s.render(256);
		dumpImage("pmc_corner", image, 48);
		expectNear("Metropolis sampling keeps the brightness", mean(image, 1) / mean(reference, 1), 1.0, 0.015);
		expectNear("and the red", mean(image, 0) / mean(reference, 0), 1.0, 0.02);
		expect(noiseOf(image, reference) < 0.02, "pixel by pixel", noiseOf(image, reference), 0);
		expectNear("coverage comes from the first surfaces", pixel(image, 48, 24, 24)[3], 1.0, 0.01);
		{
			r.aovMask = (1u << (SPK_AOV_ENVIRONMENT + 1)) - 1u;
			apply(s, r);
			const auto whole = s.render(64);
			std::vector<float> sum(whole.size(), 0.0f);
			for (int layer = 0; layer <= SPK_AOV_ENVIRONMENT; ++layer)
			{
				const auto part = s.read(aovImage(spkAov(layer)));
				for (size_t i = 0; i < sum.size(); ++i)
					sum[i] += part[i];
			}
			expectNear("render layers add up to the picture", noiseOf(sum, whole), 0, 1e-4);
			expect(mean(s.read(aovImage(SPK_AOV_DIFFUSE_INDIRECT)), 1) > 0.05, "indirect light has a layer", mean(s.read(aovImage(SPK_AOV_DIFFUSE_INDIRECT)), 1), 0.1);
			r.aovMask = 0;
		}
		r.regionX = r.regionY = 12;
		r.regionWidth = r.regionHeight = 24;
		apply(s, r);
		const auto region = s.render(256);
		expectNear("a region has the same brightness", pixel(region, 48, 24, 30)[1] > 0 ? noiseOf(region, image) : 1, noiseOf(std::vector<float>(image.size(), 0.0f), image) * 0.75, 0.1);
	}
	// Photons and Metropolis sampling have nothing in common, so they check each other.
	Caustic scene(1.5f, true, 0.4f);
	const auto reference = scene.render(SPK_KERNEL_PHOTON_TRACING, 1024);
	const auto image = scene.render(SPK_KERNEL_PMC, 512);
	{
		const auto plain = scene.render(SPK_KERNEL_PATH_TRACING, 512);
		std::printf("    noise: PMC %.5f, path tracing %.5f\n", noiseOf(image, reference), noiseOf(plain, reference));
		expect(noiseOf(image, reference) < 1.1 * noiseOf(plain, reference), "PMC is no noisier than path tracing", noiseOf(image, reference), noiseOf(plain, reference));
	}
	expectNear("the caustic of a small lamp has the energy of the photons", mean(image, 1) / mean(reference, 1), 1.0, 0.03);
}

} // namespace

void addKernelTests(TestList& tests)
{
	tests.push_back({ "kernel depths", testDepths });
	tests.push_back({ "kernel fake shadows", testFakeShadows });
	tests.push_back({ "kernel information", testInfoChannels });
	tests.push_back({ "kernel photons", testPhotons });
	tests.push_back({ "kernel metropolis", testMetropolis });
	tests.push_back({ "lights learned", testAiLight });
	tests.push_back({ "lights linked", testLightLinks });
	tests.push_back({ "round edges", testRoundEdges });
	tests.push_back({ "deep image", testDeepImage });
	tests.push_back({ "adaptive sampling", testAdaptive });
	tests.push_back({ "special hair", testHair });
	tests.push_back({ "special toon", testToon });
	tests.push_back({ "special shadow catcher", testShadowCatcher });
	tests.push_back({ "special clipping", testClipping });
	tests.push_back({ "special portal", testPortal });
	tests.push_back({ "special vectron", testVectron });
	tests.push_back({ "special layers", testLayers });
}
