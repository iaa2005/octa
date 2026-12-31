#include "TestFramework.h"
#include "../CoreEngine/src/osl/OslCompiler.h"

#include <algorithm>
#include <cstring>

namespace
{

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

std::vector<float> wallAlbedo(GraphBuilder& graph, uint32_t output, bool texture = false)
{
	Scene s;
	if (texture)
	{
		const float pixels[] = { 1, 0, 0, 1, 0, 1, 0, 1 };
		const spkTextureDesc desc{ pixels, 2, 1, SPK_TEXTURE_RGBA32F, SPK_WRAP_CLAMP, 0 };
		SPK_VERIFY(spkCreateTexture(s.engine, &desc, &graph.nodes[output].texture));
	}
	graph.links.clear();
	graph.pin(SPK_PIN_BASE_COLOR, output);
	spkMaterial m = makeMaterial(0, 0, 0);
	m.graph = graph.graph();
	s.add(s.mesh(makeQuad({ -5, -5, 0 }, { 10, 0, 0 }, { 0, 10, 0 })), s.material(m));
	s.commit();
	s.environment(1, 1, 1);
	const spkCamera camera = Scene::lookAt({ 0, 0, 8.34f }, { 0, 0, 0 }, 60);
	SPK_VERIFY(spkSetCamera(s.engine, &camera));
	s.settings(64, 64, 1);
	s.render(1);
	return s.read(SPK_IMAGE_ALBEDO);
}

std::vector<float> render(const char* code, bool texture = false)
{
	GraphBuilder g;
	const auto node = g.node(SPK_NODE_OSL);
	g.nodes[node].code = code;
	g.set(node, 0, 0.3f);
	return wallAlbedo(g, node, texture);
}

void rgb(const std::vector<float>& pixels, double r, double g, double b)
{
	expectNear("red", mean(pixels, 0), r, 0.001);
	expectNear("green", mean(pixels, 1), g, 0.001);
	expectNear("blue", mean(pixels, 2), b, 0.001);
}

void testValues()
{
	GraphBuilder defaults;
	const auto index = defaults.node(SPK_NODE_OSL);
	defaults.nodes[index].code = "shader t(float a=0.25, output color c=0) { c=a*2; }";
	rgb(wallAlbedo(defaults, index), 0.5, 0.5, 0.5);
	defaults.set(index, 0, 0);
	rgb(wallAlbedo(defaults, index), 0, 0, 0);
	rgb(render("shader t(output color c = 0) { c = color(0.2, 0.4, 0.6); }"), 0.2, 0.4, 0.6);
	rgb(render("shader t(float a = 0.25, output color c = 0) { c = a * 2; }"), 0.6, 0.6, 0.6);
	rgb(render("shader t(output color c = 0) { c[1] = 0.5; }"), 0, 0.5, 0);
	rgb(render("shader t(output color c = 0) { c = 1.0 / 0.0; c += sqrt(-1.0); c += 0.5; c += log(0) + pow(-1,0.5); }"), 0.5, 0.5, 0.5);
	rgb(render("shader t(output color c = 0) { c = color(mod(-0.25,1.0), -fmod(-0.25,1.0), -(-0.25 % 1.0)); }"), 0.75, 0.25, 0.25);
}

void testFunctions()
{
	GraphBuilder g;
	const auto a = g.node(SPK_NODE_OSL), b = g.node(SPK_NODE_OSL), sum = g.node(SPK_NODE_ADD);
	g.nodes[a].code = R"(float calc(int in) {
		int lerp = 0;
		for (int i = 1; i <= in; ++i) lerp += i;
		return (float)lerp / 20;
	}
	shader t(output color out = 0) { out = color(calc(4), 0, 0); })";
	g.nodes[b].code = R"(float calc(int in) { return in * 0.2; }
	shader t(output color out = 0) { out = color(0, calc(2), 0); })";
	g.link(a, sum, 0);
	g.link(b, sum, 1);
	rgb(wallAlbedo(g, sum), 0.5, 0.4, 0);
	rgb(render(R"(#include <math.h>
#define SCALE 0.5
shader t(output color c = 0) {
	float k[4] = {0, 0.25, 0.75, 1};
	int i = 0;
	do { i++; } while (i < 2);
	while (i > 0) { --i; if (i) continue; else break; }
	c = color(spline("linear", SCALE, k), spline("catmull-rom", SCALE, k), spline("constant", SCALE, k));
})"), 0.5, 0.5, 0.25);
	// Loops without an end are cut off instead of hanging the graphics card.
	rgb(render("shader t(output color c = 0) { int i = 0; while (1) i++; c = color(i / 4096.0, 0, 0); }"), 1, 0, 0);
}

void testLibrary()
{
	rgb(render(R"(void write(output float x) { x = 0.5; }
	shader t(output color c=0) {
		matrix m = matrix(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1);
		point p = transform(m, point(1,0,0));
		vector q = rotate(p, M_PI_2, point(0), point(0,0,1));
		float struct = 0;
		write(struct);
		struct /= 2;
		c = color("hsv", 0, 1, struct) + color("hsl", 0, 0, 0.1) + q * 0.5;
	})"), 0.35, 0.6, 0.1);
	rgb(render(R"(shader t(output color c=0) {
		float x = pnoise(P, vector(2)) - pnoise(P + vector(2), vector(2));
		float y = noise("simplex", P, time) + snoise(u,v) + cellnoise(P) + hashnoise(P);
		c = color(abs(x), isfinite(y) ? 0.5 : 0, linearstep(0, 2, hypot(0.6, 0.8)));
	})"), 0, 0.5, 0.5);
	rgb(render("shader t(output _sdf out=_SDFDEF) { out.dist=distance(P,P)+0.25; }"), 0.25, 0.25, 0.25);
}

void testMapping()
{
	auto pixels = render("shader t(output color c = 0) { c = color(u, v, 0); }");
	expectNear("left u", pixels[0], 0, 0.03);
	expectNear("right u", pixels[63*4], 1, 0.03);
	pixels = render(R"(shader t(string name="map", output color c=0) { c=texture(name,u,v); })", true);
	expectNear("left red", pixels[0], 1, 0.001);
	expectNear("right green", pixels[63*4+1], 1, 0.001);
	pixels = render(R"(shader t(output color c=0) {
		c = color(0.5 + noise("perlin", P * 0.1), noise("cell", P), noise("cell", P)); })");
	expectNear("signed Perlin mean", mean(pixels, 0) - 0.5, 0, 0.1);
	float lo = 1, hi = 0, diff = 0;
	for (size_t i = 0; i < pixels.size(); i += 4)
	{
		lo = std::min(lo, pixels[i]);
		hi = std::max(hi, pixels[i]);
		diff = std::max(diff, std::abs(pixels[i+1] - pixels[i+2]));
	}
	expect(hi - lo > 0.1f, "Perlin variation", hi - lo, 0.1);
	expectNear("repeatable cell noise", diff, 0, 1e-6);
}

void testParameters()
{
	char message[128];
	auto invalid = [&](const char* code, const char* part) {
		const auto result = spkCheckOsl(code, message, sizeof(message));
		expect(result == SPK_ERROR_INVALID_ARGUMENT && std::strstr(message, part), part, result, SPK_ERROR_INVALID_ARGUMENT);
	};
	invalid("shader t(output color c = 0) { c = 1 }", "line 1");
	invalid("shader t(output color c = 0) {\nc = trace(P, N); }", "line 2: function \"trace\"");
	invalid("shader t(output float c = 0) { c = P; }", "incompatible");
	invalid("shader t(string a, string b, output color c=0) {}", "string");
	invalid("shader t(float a,float b,float c,float d,float e,float f,float g,float h,float i,output color o){}", "eight");
	const char* source = R"(shader t(float a=0.25 [[string label="Gain",float min=-1,float max=2]],
		int k=2, vector p=1, string name="map", output color c=color(0.2,0.4,0.6)) {})";
	spkOslParameter p[5]{};
	uint32_t n = 0;
	SPK_VERIFY(spkGetOslParameters(source, nullptr, 0, &n));
	expect(n == 5, "parameter count", n, 5);
	SPK_VERIFY(spkGetOslParameters(source, p, 5, &n));
	expect(!std::strcmp(p[0].name,"a") && !std::strcmp(p[0].label,"Gain") && p[0].low == -1 && p[0].high == 2, "metadata", p[0].high, 2);
	expect(p[0].type == 1 && p[1].type == 0 && p[2].type == 3 && p[3].type == 4 && p[4].type == 2 && p[4].output, "parameter types", p[4].type, 2);
	expectNear("gain", p[0].value[0], 0.25, 0.001);
	expectNear("vector default", p[2].value[2], 1, 0.001);
	expectNear("blue default", p[4].value[2], 0.6, 0.001);
	auto sdf = spektra::osl::compile("shader sphere(point translate=0,float radius=1,output _sdf out=_SDFDEF) { out.dist=distance(P,translate)-radius; }", "test_");
	expect(sdf.entry == "test_distance" && sdf.code.find("float test_distance(") != std::string::npos, "SDF entry", double(sdf.code.size()), 1);
}

} // namespace

void addOslTests(TestList& tests)
{
	tests.insert(tests.end(), { { "osl parameters", testParameters }, { "osl values", testValues },
		{ "osl functions", testFunctions }, { "osl library", testLibrary }, { "osl mapping", testMapping } });
}
