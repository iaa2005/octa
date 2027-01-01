#include "scene.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <stdexcept>

namespace octa
{

const char* const kLookNames[] = { "Automatic", "Satin paint", "Gloss paint", "Matte", "Metal", "Polished metal", "Foil", "Plastic", "Rubber", "Glass", "Solar cell", "Light" };
const char* const kSurroundingsNames[] = { "Studio", "Day", "Overcast", "Space" };
const char* const kGroundNames[] = { "None", "Shadow", "Floor", "Lunar" };
const char* const kLensNames[] = { "KOMPAS", "85 mm", "50 mm", "35 mm" };

namespace
{

constexpr float kPi = 3.14159265f;
constexpr uint32_t kFloorMaterial = 0, kShadowMaterial = 1, kLunarMaterial = 2, kOwnMaterials = 3;

void check(spkResult result)
{
	if (result != SPK_OK)
		throw std::runtime_error(spkGetLastError());
}

float linear(uint8_t v)
{
	const float c = float(v) / 255.0f;
	return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

spkNodeInput value(float x, float y, float z) { return { SPK_NONE, { x, y, z, 1.0f } }; }
spkNodeInput value(float x) { return value(x, x, x); }

// A material with the nodes it needs; the engine copies them when the materials are sent.
struct Built
{
	spkMaterial material;
	std::vector<spkNode> nodes;
	std::vector<spkPinLink> links;
	spkGraph graph{};

	// Noise in the space of the part, one wave per size.
	uint32_t noise(uint32_t variant, float size, float octaves, float gain)
	{
		spkNode n;
		spkInitNode(&n, SPK_NODE_NOISE);
		n.variant = variant;
		n.space = 0;
		n.inputs[0] = value(1.0f / size);
		n.inputs[1] = value(octaves);
		n.inputs[2] = value(2.0f);
		n.inputs[3] = value(gain);
		nodes.push_back(n);
		return uint32_t(nodes.size() - 1);
	}
	uint32_t mix(uint32_t amount, float from, float to)
	{
		spkNode n;
		spkInitNode(&n, SPK_NODE_MIX);
		n.inputs[0].node = amount;
		n.inputs[1] = value(from);
		n.inputs[2] = value(to);
		nodes.push_back(n);
		return uint32_t(nodes.size() - 1);
	}
	void link(spkPin pin, uint32_t node) { links.push_back({ pin, node }); }
	void finish()
	{
		if (nodes.empty())
			return;
		graph = { nodes.data(), uint32_t(nodes.size()), links.data(), uint32_t(links.size()) };
		material.graph = &graph;
	}
};

void build(Built& b, const Paint& paint, Look look)
{
	spkMaterial& m = b.material;
	spkInitMaterial(&m);
	m.baseColor[0] = linear(paint.r);
	m.baseColor[1] = linear(paint.g);
	m.baseColor[2] = linear(paint.b);
	if (look == Look::AUTOMATIC)
		look = guessLook(paint);
	switch (look)
	{
		case Look::PAINT: m.roughness = 0.45f; break;
		case Look::GLOSS:
			m.roughness = 0.5f;
			m.coat = 1.0f;
			m.coatRoughness = 0.06f;
			break;
		case Look::MATTE: m.roughness = 0.9f; break;
		case Look::METAL:
			m.metallic = 1.0f;
			b.link(SPK_PIN_ROUGHNESS, b.mix(b.noise(1, 3.0f, 5.0f, 0.55f), 0.26f, 0.42f));
			break;
		case Look::POLISHED:
			m.metallic = 1.0f;
			m.roughness = 0.1f;
			break;
		case Look::FOIL:
			// Crumpled sheets: flat facets with sharp folds.
			m.metallic = 1.0f;
			m.roughness = 0.16f;
			m.normalScale = 1.0f;
			b.link(SPK_PIN_BUMP, b.mix(b.noise(3, 9.0f, 4.0f, 0.5f), 0.0f, 1.5f));
			break;
		case Look::PLASTIC: m.roughness = 0.28f; break;
		case Look::RUBBER:
			m.roughness = 0.75f;
			m.ior = 1.4f;
			break;
		case Look::GLASS:
			m.transmission = 1.0f;
			m.roughness = 0.0f;
			m.flags = SPK_MATERIAL_TINT | SPK_MATERIAL_FAKE_SHADOWS;
			for (float& c : m.baseColor)
				c = 0.5f + 0.5f * c;
			break;
		case Look::SOLAR:
			for (float& c : m.baseColor)
				c *= 0.22f;
			m.roughness = 0.4f;
			m.coat = 1.0f;
			m.coatRoughness = 0.03f;
			break;
		case Look::LIGHT:
			for (int i = 0; i < 3; ++i)
				m.emission[i] = 8.0f * m.baseColor[i];
			break;
		default: break;
	}
	if (paint.opacity < 250 && look != Look::GLASS)
		m.opacity = float(paint.opacity) / 255.0f;
	b.finish();
}

// Smooth window: 1 inside, falling to 0 over soft.
float box(float x, float half, float soft) { return std::clamp((half + soft - std::abs(x)) / soft, 0.0f, 1.0f); }

// Lights of a photo studio around the model: a large one from the front left, a strip from behind, one above.
std::vector<float> studio(uint32_t width, uint32_t height)
{
	std::vector<float> map(size_t(width) * height * 3);
	for (uint32_t y = 0; y < height; ++y)
		for (uint32_t x = 0; x < width; ++x)
		{
			const float phi = (float(x) + 0.5f) / float(width) * 360.0f, rise = 90.0f - (float(y) + 0.5f) / float(height) * 180.0f;
			const auto turn = [phi](float at) { float d = std::fmod(phi - at + 540.0f, 360.0f) - 180.0f; return d; };
			const float key = box(turn(60.0f), 32.0f, 6.0f) * box(rise - 38.0f, 22.0f, 6.0f);
			const float rim = box(turn(235.0f), 12.0f, 4.0f) * box(rise - 30.0f, 34.0f, 6.0f);
			const float fill = box(turn(150.0f), 26.0f, 14.0f) * box(rise - 20.0f, 18.0f, 12.0f);
			const float top = box(rise - 90.0f, 22.0f, 10.0f);
			const float room = 0.16f + 0.20f * std::max(rise, 0.0f) / 90.0f;
			const float warm = key * 9.0f + top * 5.0f, cool = rim * 8.0f + fill * 1.6f;
			float* p = &map[(size_t(y) * width + x) * 3];
			p[0] = room + warm + cool * 0.90f;
			p[1] = room + warm * 0.97f + cool * 0.97f;
			p[2] = room * 1.04f + warm * 0.92f + cool * 1.08f;
		}
	return map;
}

std::vector<float> stars(uint32_t width, uint32_t height)
{
	std::vector<float> map(size_t(width) * height * 3, 0.0f);
	std::mt19937 random(7);
	std::uniform_real_distribution<float> unit(0.0f, 1.0f);
	for (int i = 0; i < 5200; ++i)
	{
		// Even over the sphere; few are bright.
		const float u = unit(random), v = std::acos(1.0f - 2.0f * unit(random)) / kPi, power = 0.12f / std::pow(unit(random) + 0.012f, 0.9f), tint = unit(random);
		float* p = &map[(std::min(size_t(v * float(height)), size_t(height - 1)) * width + std::min(size_t(u * float(width)), size_t(width - 1))) * 3];
		p[0] += power * (0.8f + 0.4f * tint);
		p[1] += power;
		p[2] += power * (1.3f - 0.4f * tint);
	}
	return map;
}

float hash(int x, int y, int seed)
{
	uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u + uint32_t(seed) * 2246822519u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return float((h ^ (h >> 16)) & 0xffffffu) / 16777215.0f;
}

float smooth(float x, float y, int seed)
{
	const int ix = int(std::floor(x)), iy = int(std::floor(y));
	float fx = x - float(ix), fy = y - float(iy);
	fx = fx * fx * (3.0f - 2.0f * fx);
	fy = fy * fy * (3.0f - 2.0f * fy);
	const float a = std::lerp(hash(ix, iy, seed), hash(ix + 1, iy, seed), fx), b = std::lerp(hash(ix, iy + 1, seed), hash(ix + 1, iy + 1, seed), fx);
	return std::lerp(a, b, fy) * 2.0f - 1.0f;
}

// Height of the lunar ground in radii of the model, which stands at the origin.
float regolith(float x, float y)
{
	float h = 0.0f, scale = 0.35f, strength = 0.16f;
	for (int i = 0; i < 7; ++i)
	{
		h += strength * smooth(x * scale, y * scale, i);
		scale *= 2.1f;
		strength *= 0.46f;
	}
	// Craters of four sizes, at most one in every cell of a grid.
	for (int layer = 0; layer < 4; ++layer)
	{
		const float cell = 5.2f / std::pow(2.3f, float(layer));
		const int cx = int(std::floor(x / cell)), cy = int(std::floor(y / cell));
		for (int j = -1; j <= 1; ++j)
			for (int i = -1; i <= 1; ++i)
			{
				const int gx = cx + i, gy = cy + j;
				if (hash(gx, gy, 90 + layer) > 0.6f)
					continue;
				const float px = (float(gx) + 0.2f + 0.6f * hash(gx, gy, 50 + layer)) * cell, py = (float(gy) + 0.2f + 0.6f * hash(gx, gy, 60 + layer)) * cell;
				const float size = cell * (0.16f + 0.22f * hash(gx, gy, 70 + layer)), d = std::hypot(x - px, y - py) / size;
				if (d < 2.2f)
				{
					const float bowl = d < 1.0f ? (d * d - 1.0f) * 0.30f : 0.0f, rim = 0.09f * std::exp(-std::pow((d - 1.05f) * 3.2f, 2.0f));
					h += size * (bowl + rim);
				}
			}
	}
	return h;
}

} // namespace

Look guessLook(const Paint& paint)
{
	if (paint.opacity < 200)
		return Look::GLASS;
	const float r = float(paint.r) / 255.0f, g = float(paint.g) / 255.0f, b = float(paint.b) / 255.0f;
	const float high = std::max({ r, g, b }), low = std::min({ r, g, b }), saturation = high > 0.0f ? (high - low) / high : 0.0f;
	const bool shiny = paint.shininess > 128;
	if (saturation < 0.16f)
		return high > 0.84f ? Look::PAINT : high < 0.3f ? (shiny ? Look::GLOSS : Look::PLASTIC) : Look::METAL;
	// Brass, gold and copper.
	if (saturation > 0.55f && high > 0.6f && r >= g && g > b && g > 0.55f * r)
		return Look::METAL;
	// Cells of solar panels are the usual reason for a dark, shiny blue.
	if (shiny && b > 1.35f * r && b > g && high < 0.65f)
		return Look::SOLAR;
	return shiny ? Look::GLOSS : Look::PAINT;
}

void SceneBuilder::setModel(std::shared_ptr<const Model> model)
{
	check(spkSetInstances(engine_, nullptr, 0, nullptr, 0));
	for (uint32_t mesh : meshes_)
		if (mesh != SPK_NONE)
			spkDestroyGeometry(engine_, mesh);
	meshes_.clear();
	if (lunar_ != SPK_NONE)
		spkDestroyGeometry(engine_, lunar_);
	lunar_ = SPK_NONE;
	paints_.clear();
	table_ = { kFloorMaterial, kShadowMaterial, kLunarMaterial };
	offsets_.clear();
	std::map<Paint, uint32_t> known;
	std::vector<uint32_t> indices;
	for (const Mesh& mesh : model->meshes)
	{
		offsets_.push_back(uint32_t(table_.size()));
		for (const Paint& paint : mesh.paints)
		{
			const auto [found, fresh] = known.try_emplace(paint, uint32_t(paints_.size()));
			if (fresh)
				paints_.push_back(paint);
			table_.push_back(kOwnMaterials + found->second);
		}
		uint32_t id = SPK_NONE;
		if (!mesh.slots.empty())
		{
			indices.resize(mesh.slots.size() * 3);
			for (uint32_t i = 0; i < indices.size(); ++i)
				indices[i] = i;
			spkMeshDesc d{};
			d.positions = mesh.positions.data();
			d.vertexCount = uint32_t(mesh.positions.size() / 3);
			d.indices = indices.data();
			d.triangleCount = uint32_t(mesh.slots.size());
			d.normals = mesh.normals.empty() ? nullptr : mesh.normals.data();
			d.materialSlots = mesh.slots.data();
			check(spkCreateMesh(engine_, &d, &id));
		}
		meshes_.push_back(id);
	}
	float sum = 0.0f;
	for (int i = 0; i < 3; ++i)
	{
		centre_[i] = 0.5f * (model->low[i] + model->high[i]);
		sum += (model->high[i] - model->low[i]) * (model->high[i] - model->low[i]);
	}
	radius_ = std::max(0.5f * std::sqrt(sum), 0.1f);
	model_ = std::move(model);
	sent_.reset();
}

std::optional<Paint> SceneBuilder::paintOf(uint32_t material) const
{
	if (material < kOwnMaterials || material - kOwnMaterials >= paints_.size())
		return std::nullopt;
	return paints_[material - kOwnMaterials];
}

void SceneBuilder::apply(const Options& options)
{
	if (!model_)
		return;
	if (!sent_ || sent_->looks != options.looks)
		sendMaterials(options);
	if (!sent_ || sent_->ground != options.ground)
		sendInstances(options);
	if (!sent_ || sent_->surroundings != options.surroundings || sent_->lightAngle != options.lightAngle || sent_->lightHeight != options.lightHeight)
		sendSurroundings(options);
	sent_ = options;
}

void SceneBuilder::sendMaterials(const Options& options)
{
	std::vector<Built> built(kOwnMaterials + paints_.size());
	spkMaterial& floor = built[kFloorMaterial].material;
	spkInitMaterial(&floor);
	floor.baseColor[0] = floor.baseColor[1] = floor.baseColor[2] = 0.55f;
	floor.roughness = 0.55f;
	spkMaterial& shadow = built[kShadowMaterial].material;
	spkInitMaterial(&shadow);
	shadow.kind = SPK_KIND_SHADOW_CATCHER;
	Built& lunar = built[kLunarMaterial];
	spkInitMaterial(&lunar.material);
	lunar.material.baseColor[0] = 0.135f;
	lunar.material.baseColor[1] = 0.128f;
	lunar.material.baseColor[2] = 0.120f;
	lunar.material.roughness = 1.0f;
	lunar.material.specular[0] = lunar.material.specular[1] = lunar.material.specular[2] = 0.15f;
	lunar.link(SPK_PIN_BUMP, lunar.mix(lunar.noise(1, 0.05f * radius_, 6.0f, 0.62f), 0.0f, 0.02f * radius_));
	lunar.finish();
	for (size_t i = 0; i < paints_.size(); ++i)
	{
		const auto chosen = options.looks.find(paints_[i]);
		build(built[kOwnMaterials + i], paints_[i], chosen != options.looks.end() ? chosen->second : Look::AUTOMATIC);
	}
	std::vector<spkMaterial> materials;
	for (const Built& b : built)
		materials.push_back(b.material);
	check(spkSetMaterials(engine_, materials.data(), uint32_t(materials.size())));
}

uint32_t SceneBuilder::lunarMesh()
{
	// Cells grow with the distance, so the ground is fine where the model stands and reaches the horizon.
	constexpr uint32_t kSide = 900;
	std::vector<float> positions(size_t(kSide) * kSide * 3);
	const auto at = [](uint32_t i) {
		const float t = float(i) / float(kSide - 1) * 2.0f - 1.0f;
		return 2.2f * t + 58.0f * t * t * t * t * t;
	};
	for (uint32_t j = 0; j < kSide; ++j)
		for (uint32_t i = 0; i < kSide; ++i)
		{
			const float x = at(i), y = at(j), d = std::hypot(x, y);
			// Level under the model.
			const float free = std::clamp((d - 0.95f) / 1.3f, 0.0f, 1.0f), rise = free * free * (3.0f - 2.0f * free);
			const float h = std::lerp(0.012f * smooth(x * 9.0f, y * 9.0f, 40) - 0.012f, regolith(x + 31.0f, y + 17.0f), rise);
			float* p = &positions[(size_t(j) * kSide + i) * 3];
			p[0] = centre_[0] + x * radius_;
			p[1] = model_->low[1] + h * radius_;
			p[2] = centre_[2] + y * radius_;
		}
	std::vector<uint32_t> indices;
	indices.reserve(size_t(kSide - 1) * (kSide - 1) * 6);
	std::vector<float> normals, smoothNormals(positions.size());
	for (uint32_t j = 0; j < kSide; ++j)
		for (uint32_t i = 0; i < kSide; ++i)
		{
			const auto p = [&](uint32_t a, uint32_t b) { return &positions[(size_t(b) * kSide + a) * 3]; };
			const float *l = p(i ? i - 1 : 0, j), *r = p(std::min(i + 1, kSide - 1), j), *d = p(i, j ? j - 1 : 0), *u = p(i, std::min(j + 1, kSide - 1));
			const float sx = (r[1] - l[1]) / (r[0] - l[0]), sz = (u[1] - d[1]) / (u[2] - d[2]), n = 1.0f / std::sqrt(1.0f + sx * sx + sz * sz);
			float* q = &smoothNormals[(size_t(j) * kSide + i) * 3];
			q[0] = -sx * n;
			q[1] = n;
			q[2] = -sz * n;
			if (i + 1 < kSide && j + 1 < kSide)
			{
				const uint32_t a = j * kSide + i;
				indices.insert(indices.end(), { a, a + kSide, a + 1, a + 1, a + kSide, a + kSide + 1 });
			}
		}
	normals.reserve(indices.size() * 3);
	for (uint32_t i : indices)
		normals.insert(normals.end(), { smoothNormals[i * 3], smoothNormals[i * 3 + 1], smoothNormals[i * 3 + 2] });
	spkMeshDesc d{};
	d.positions = positions.data();
	d.vertexCount = kSide * kSide;
	d.indices = indices.data();
	d.triangleCount = uint32_t(indices.size() / 3);
	d.normals = normals.data();
	uint32_t id = SPK_NONE;
	check(spkCreateMesh(engine_, &d, &id));
	return id;
}

void SceneBuilder::sendInstances(const Options& options)
{
	std::vector<spkInstance> instances;
	const auto add = [&](uint32_t mesh, uint32_t offset, const float* transform) {
		if (mesh == SPK_NONE)
			return;
		spkInstance i{};
		std::copy_n(transform, 12, i.transform);
		i.geometry = mesh;
		i.materialOffset = offset;
		i.objectId = i.index = uint32_t(instances.size());
		i.visibility = SPK_VISIBLE_ALL;
		i.color[0] = i.color[1] = i.color[2] = 1.0f;
		instances.push_back(i);
	};
	for (const Placed& part : model_->parts)
		add(meshes_[part.mesh], offsets_[part.mesh], part.transform.data());
	if (options.ground == Ground::FLOOR || options.ground == Ground::SHADOW)
	{
		if (floor_ == SPK_NONE)
		{
			const float positions[] = { -1, 0, -1, -1, 0, 1, 1, 0, 1, 1, 0, -1 };
			const uint32_t indices[] = { 0, 1, 2, 0, 2, 3 };
			spkMeshDesc d{};
			d.positions = positions;
			d.vertexCount = 4;
			d.indices = indices;
			d.triangleCount = 2;
			check(spkCreateMesh(engine_, &d, &floor_));
		}
		const float s = 400.0f * radius_;
		const float transform[12] = { s, 0, 0, centre_[0], 0, s, 0, model_->low[1] - 1e-4f * radius_, 0, 0, s, centre_[2] };
		add(floor_, options.ground == Ground::FLOOR ? kFloorMaterial : kShadowMaterial, transform);
	}
	else if (options.ground == Ground::LUNAR)
	{
		if (lunar_ == SPK_NONE)
			lunar_ = lunarMesh();
		const float transform[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
		add(lunar_, kLunarMaterial, transform);
	}
	check(spkSetInstances(engine_, instances.data(), uint32_t(instances.size()), table_.data(), uint32_t(table_.size())));
}

void SceneBuilder::sendSurroundings(const Options& options)
{
	const float heading = (options.lightAngle + 0.17f) * 2.0f * kPi, rise = (0.06f + 0.88f * options.lightHeight) * 0.5f * kPi;
	const float sun[3] = { std::cos(rise) * std::cos(heading), std::sin(rise), std::cos(rise) * std::sin(heading) };
	std::vector<float> map;
	spkEnvironment e{};
	e.color[0] = e.color[1] = e.color[2] = 1.0f;
	spkLight star{};
	uint32_t lights = 0;
	switch (options.surroundings)
	{
		case Surroundings::DAY:
		{
			spkDaylight d;
			spkInitDaylight(&d);
			std::copy_n(sun, 3, d.sunDirection);
			check(spkSetLights(engine_, nullptr, 0));
			check(spkSetDaylight(engine_, &d));
			return;
		}
		case Surroundings::OVERCAST:
			// Three times as bright overhead as at the horizon (CIE).
			e.width = 4;
			e.height = 64;
			for (uint32_t y = 0; y < e.height; ++y)
				for (uint32_t x = 0; x < e.width; ++x)
				{
					const float up = std::cos((float(y) + 0.5f) / float(e.height) * kPi), v = up > 0.0f ? (1.0f + 2.0f * up) * 0.42f : 0.16f;
					map.insert(map.end(), { v * 0.97f, v, v * 1.04f });
				}
			break;
		case Surroundings::SPACE:
			e.width = 4096;
			e.height = 2048;
			map = stars(e.width, e.height);
			star.type = SPK_LIGHT_DISTANT;
			for (int i = 0; i < 3; ++i)
				star.direction[i] = -sun[i];
			star.tangent[0] = 1.0f;
			star.intensity[0] = 11.0f;
			star.intensity[1] = 10.8f;
			star.intensity[2] = 10.3f;
			star.angularRadius = 0.00465f;
			star.iesTexture = SPK_NONE;
			lights = 1;
			break;
		default:
			e.width = 1024;
			e.height = 512;
			map = studio(e.width, e.height);
			break;
	}
	e.pixels = map.data();
	e.rotation = options.lightAngle * 2.0f * kPi;
	check(spkSetEnvironment(engine_, &e));
	check(spkSetLights(engine_, lights ? &star : nullptr, lights));
}

void SceneBuilder::setCamera(const View& view, const Options& options, uint32_t width, uint32_t height)
{
	const float aspect = float(width) / float(std::max(height, 1u));
	spkCamera c{};
	std::copy_n(view.right.data(), 3, c.right);
	std::copy_n(view.up.data(), 3, c.up);
	std::copy_n(view.forward.data(), 3, c.forward);
	c.apertureTexture = SPK_NONE;
	c.apertureAspect = 1.0f;
	// The point of the view axis next to the middle of the model.
	float along = 0.0f;
	for (int i = 0; i < 3; ++i)
		along += (centre_[i] - view.position[i]) * view.forward[i];
	float back = 0.0f;
	if (view.perspective)
	{
		c.projection = SPK_PERSPECTIVE;
		c.horizontalFov = 2.0f * std::atan(0.5f * view.height * aspect);
	}
	else if (options.lens == Lens::KOMPAS)
	{
		c.projection = SPK_ORTHOGRAPHIC;
		c.horizontalFov = view.height * aspect;
		back = along - 6.0f * radius_;
	}
	else
	{
		// The same picture of the middle of the model through a lens, for a film 24 mm high.
		const float half = 12.0f / (options.lens == Lens::MM85 ? 85.0f : options.lens == Lens::MM50 ? 50.0f : 35.0f);
		c.projection = SPK_PERSPECTIVE;
		c.horizontalFov = 2.0f * std::atan(half * aspect);
		back = along - 0.5f * view.height / half;
	}
	for (int i = 0; i < 3; ++i)
		c.position[i] = view.position[i] + back * view.forward[i];
	c.focusDistance = std::max(along - back, 1.0f);
	check(spkSetCamera(engine_, &c));
}

} // namespace octa
