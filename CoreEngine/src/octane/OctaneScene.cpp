// Octane scene import and export behind the C interface of spektra_octane.h.
#include "Guard.h"
#include "backend/RenderBackend.h"
#include "octane/Orbx.h"
#include "octane/Wavefront.h"
#include "octane/Xml.h"
#include "spektra/spektra_octane.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>

namespace spektra
{

void decodeImage(const void* bytes, size_t size, spkTextureDesc& desc);

namespace
{

using xml::Element;

// Node types from the sample scene and OctaneBlender's public octaneid.py.
enum NodeType
{
	kMesh = 1, kGroup = 3, kPlacement = 4, kScatter = 5, kFloat3 = 6, kInt = 9, kBool = 11, kResolution = 12, kThinLens = 13, kDaylight = 14,
	kImager = 15, kGlossy = 16, kDiffuse = 17, kSpecular = 18, kMix = 19, kPortal = 20, kTurbulence = 22, kPathTracing = 25,
	kScaleTransform = 28, kSunDirection = 30, kFloatTexture = 31, kRgbTexture = 33, kImage = 34, kAlphaImage = 35, kGreyImage = 36,
	kTextureEnvironment = 37, kMixTexture = 38, kMultiplyTexture = 39, kClamp = 41, kInvert = 46, kMarble = 47, kGradient = 49, kFalloff = 50, kColorCorrection = 51, kBlackBody = 53, kTextureEmission = 54,
	kRenderTarget = 56, kEnum = 57, kAbsorption = 58, kScattering = 59, kPhase = 60, kPostProcessing = 61, kDirt = 63, kObjectLayerMap = 64, kObjectLayer = 65,
	kTransform = 67, kSphericalProjection = 77, kMeshUv = 78, kNoise = 87, kDisplacement = 80, kRandomColor = 81, kVertexDisplacement = 97, kFilmSettings = 100, kAdd = 106, kSubtract = 108,
	kMetallic = 120, kToon = 121, kUniversal = 130, kImageTiles = 131, kComposite = 138, kSpecularLayer = 139, kDiffuseLayer = 140,
	kMetallicLayer = 141, kSheenLayer = 142, kLayered = 143, kShadowCatcher = 145, kRandomWalk = 146, kHair = 147,
	kNull = 159, kClipping = 178, kStandardSurface = 277, kInstanceHighlight = 365, kContours = 260, kNoise4D = 162,
	kCosineMix = 40, kRaySwitch = 173, kChannelPick = 171, kChannelMerge = 172, kChannelInvert = 174, kCurvature = 271,
	kSineWave = 44, kTriangleWave = 43, kSawWave = 42, kImageAdjustment = 360, kRidgedFractal = 48, kChecks = 45, kSide = 89,
	kWCoord = 104, kFirstLinker = 30000
};

// Attribute types.
constexpr const char* kAttrBool = "1";
constexpr const char* kAttrInt = "2";
constexpr const char* kAttrInt2 = "3";
constexpr const char* kAttrInt3 = "4";
constexpr const char* kAttrFloat = "6";
constexpr const char* kAttrFloat3 = "8";
constexpr const char* kAttrFilename = "11";

struct Matrix
{
	std::array<double, 12> m = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
};

Matrix operator*(const Matrix& a, const Matrix& b)
{
	Matrix r;
	for (int row = 0; row < 3; ++row)
		for (int column = 0; column < 4; ++column)
			r.m[size_t(row * 4 + column)] = a.m[size_t(row * 4)] * b.m[size_t(column)] + a.m[size_t(row * 4 + 1)] * b.m[size_t(4 + column)]
				+ a.m[size_t(row * 4 + 2)] * b.m[size_t(8 + column)] + (column == 3 ? a.m[size_t(row * 4 + 3)] : 0.0);
	return r;
}

// Rotation about one axis, degrees.
Matrix rotation(int axis, double degrees)
{
	const double c = std::cos(degrees * 3.14159265358979 / 180), s = std::sin(degrees * 3.14159265358979 / 180);
	const int a = (axis + 1) % 3, b = (axis + 2) % 3;
	Matrix r;
	r.m[size_t(a * 4 + a)] = r.m[size_t(b * 4 + b)] = c;
	r.m[size_t(a * 4 + b)] = -s;
	r.m[size_t(b * 4 + a)] = s;
	return r;
}

constexpr int kOrders[6][3] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 } };

int typeOf(const Element& e)
{
	const std::string* t = e.attribute("type");
	return t ? std::atoi(t->c_str()) : -1;
}

struct Vec
{
	double x = 0, y = 0, z = 0;
};

Vec parseVec(const std::string& text)
{
	Vec v;
	const char* p = text.c_str();
	char* end = nullptr;
	for (double* target : { &v.x, &v.y, &v.z })
	{
		*target = std::strtod(p, &end);
		if (end == p)
			break;
		p = end;
	}
	return v;
}

// Colour of a black body with luminance one.
Vec kelvinToRgb(double kelvin);

// A pin value: a constant or the result of a graph node.
struct Value
{
	bool linked = false;
	uint32_t node = 0;
	float c[3] = {};

	static Value constant(double r, double g, double b)
	{
		Value v;
		v.c[0] = float(r);
		v.c[1] = float(g);
		v.c[2] = float(b);
		return v;
	}
	static Value constant(double v) { return constant(v, v, v); }
};

struct MaterialData
{
	std::string name;
	spkMaterial values;
	spkOctaneDisplacement displacement{ SPK_NONE };
	std::vector<spkNode> nodes;
	std::vector<std::vector<float>> stops;
	std::vector<spkPinLink> links;
	spkGraph graph{};
	double flux = 0.0;              // visible watts to spread over the emitting area
	Vec emissionColor;

	uint32_t add(spkNodeType type)
	{
		spkInitNode(&nodes.emplace_back(), type);
		stops.emplace_back();
		return uint32_t(nodes.size() - 1);
	}
	void input(uint32_t node, int index, const Value& v)
	{
		spkNodeInput& in = nodes[node].inputs[index];
		if (v.linked)
			in.node = v.node;
		std::copy(v.c, v.c + 3, in.value);
		in.value[3] = 1.0f;
	}
	Value result(uint32_t node)
	{
		Value v;
		v.linked = true;
		v.node = node;
		return v;
	}
	Value combine(spkNodeType type, const Value& a, const Value& b)
	{
		if (!a.linked && !b.linked)
		{
			Value v;
			for (int i = 0; i < 3; ++i)
				v.c[i] = type == SPK_NODE_ADD ? a.c[i] + b.c[i] : a.c[i] * b.c[i];
			return v;
		}
		const uint32_t n = add(type);
		input(n, 0, a);
		input(n, 1, b);
		return result(n);
	}
	Value mix(const Value& amount, const Value& a, const Value& b)
	{
		if (!amount.linked && !a.linked && !b.linked)
		{
			Value v;
			for (int i = 0; i < 3; ++i)
				v.c[i] = a.c[i] + (b.c[i] - a.c[i]) * std::clamp(amount.c[0], 0.0f, 1.0f);
			return v;
		}
		const uint32_t n = add(SPK_NODE_MIX);
		input(n, 0, amount);
		input(n, 1, a);
		input(n, 2, b);
		return result(n);
	}

	// Constant field behind a pin; components is 1 or 3.
	float* field(spkPin pin, int& components)
	{
		components = 1;
		switch (pin)
		{
			case SPK_PIN_BASE_COLOR: components = 3; return values.baseColor;
			case SPK_PIN_METALLIC: return &values.metallic;
			case SPK_PIN_SPECULAR: components = 3; return values.specular;
			case SPK_PIN_ROUGHNESS: return &values.roughness;
			case SPK_PIN_ROTATION: return &values.rotation;
			case SPK_PIN_ANISOTROPY: return &values.anisotropy;
			case SPK_PIN_IOR: return &values.ior;
			case SPK_PIN_TRANSMISSION: return &values.transmission;
			case SPK_PIN_DIFFUSE_TRANSMISSION: return &values.diffuseTransmission;
			case SPK_PIN_DIFFUSE_TRANSMISSION_COLOR: components = 3; return values.diffuseTransmissionColor;
			case SPK_PIN_COAT: return &values.coat;
			case SPK_PIN_COAT_ROUGHNESS: return &values.coatRoughness;
			case SPK_PIN_COAT_IOR: return &values.coatIor;
			case SPK_PIN_SHEEN: components = 3; return values.sheen;
			case SPK_PIN_SHEEN_ROUGHNESS: return &values.sheenRoughness;
			case SPK_PIN_FILM_THICKNESS: return &values.filmThickness;
			case SPK_PIN_FILM_IOR: return &values.filmIor;
			case SPK_PIN_OPACITY: return &values.opacity;
			case SPK_PIN_MIX_AMOUNT: return &values.mixAmount;
			case SPK_PIN_OUTLINE_COLOR: components = 3; return values.outlineColor;
			case SPK_PIN_OUTLINE_THICKNESS: return &values.outlineThickness;
			case SPK_PIN_MELANIN: return &values.melanin;
			case SPK_PIN_PHEOMELANIN: return &values.pheomelanin;
			case SPK_PIN_AZIMUTHAL_ROUGHNESS: return &values.azimuthalRoughness;
			case SPK_PIN_CUTICLE_TILT: return &values.cuticleTilt;
			case SPK_PIN_TRANSMISSION_COLOR: components = 3; return values.transmissionColor;
			case SPK_PIN_COAT_COLOR: components = 3; return values.coatColor;
			case SPK_PIN_EMISSION: components = 3; return values.emission;
			default: return nullptr;
		}
	}
	Value get(spkPin pin)
	{
		for (const spkPinLink& link : links)
			if (link.pin == pin)
				return result(link.node);
		int n = 0;
		const float* f = field(pin, n);
		return !f ? Value() : n == 3 ? Value::constant(f[0], f[1], f[2]) : Value::constant(*f);
	}
	void set(spkPin pin, const Value& v)
	{
		std::erase_if(links, [pin](const spkPinLink& l) { return l.pin == pin; });
		if (v.linked)
		{
			links.push_back({ pin, v.node });
			return;
		}
		int n = 0;
		if (float* f = field(pin, n))
			std::copy(v.c, v.c + n, f);
	}
	bool linked(spkPin pin) const
	{
		return std::any_of(links.begin(), links.end(), [pin](const spkPinLink& l) { return l.pin == pin; });
	}
};

struct ImageData
{
	std::string name;
	const std::vector<uint8_t>* bytes = nullptr;
	bool linear = false;
	float gamma = 1.0f;             // exponent for floating point pictures
	spkWrapMode wrap = SPK_WRAP_REPEAT;
};

struct MeshData
{
	std::string name;
	WavefrontMesh mesh;
	spkMeshDesc desc{};
};

} // namespace
} // namespace spektra

struct spkOctaneSceneT
{
	void open(const std::string& path);
	void select(uint32_t target);

	std::string version;
	std::unique_ptr<spektra::xml::Element> root;
	std::vector<std::string> targetNames;
	std::vector<std::string> warnings;
	std::vector<std::unique_ptr<spektra::MaterialData>> materials;
	std::vector<std::unique_ptr<spektra::MeshData>> meshes;
	std::vector<spkOctaneInstance> instances;
	std::vector<uint32_t> materialTable;
	std::vector<spektra::ImageData> images;
	spkOctaneView view{};

private:
	using Element = spektra::xml::Element;
	using Value = spektra::Value;
	using MaterialData = spektra::MaterialData;
	using Matrix = spektra::Matrix;
	using Vec = spektra::Vec;

	void index(const Element& e, int depth);
	void warn(const std::string& text);
	const std::vector<uint8_t>* asset(std::string name);

	// Node connected to a pin, looking through the linkers at graph borders.
	const Element* input(const Element* node, const char* pin) const;
	const Element* follow(const Element* node) const;
	const Element* pinTarget(const Element& pin) const;
	std::optional<std::string> attr(const Element* node, const char* name) const;
	Vec vec(const Element* node, Vec fallback = {}) const;
	double number(const Element* node, double fallback) const;
	bool flag(const Element* node, bool fallback) const { return number(node, fallback ? 1 : 0) != 0; }

	Matrix transform(const Element* node);
	void geometry(const Element* node, const Matrix& m, int depth, uint32_t hidden = 0);
	uint32_t mesh(const Element* node);
	uint32_t material(const Element* node);
	void translate(const Element* node, MaterialData& m, int depth);
	void stack(const Element* node, MaterialData& m, bool layered, int depth);
	void medium(const Element* node, MaterialData& m);
	void emission(const Element* node, MaterialData& m);
	void displacement(const Element* node, MaterialData& m);
	float dispersion(const Element* node, float ior) const;
	Value texture(const Element* node, MaterialData& m, double fallback, int depth = 0);
	uint32_t image(const Element* node, std::string file = {});
	void readView(const Element& target);
	void checkMixes();
	void spreadEmission();

	spektra::orbx::Files files_;
	std::filesystem::path folder_;
	std::map<std::string, const Element*> ids_;
	std::vector<const Element*> targets_;
	std::set<std::string> warned_;
	std::map<const Element*, uint32_t> materialIds_;
	std::map<const Element*, std::pair<uint32_t, uint32_t>> meshIds_;   // mesh, material offset
	std::map<std::string, uint32_t> imageIds_;
	std::map<std::string, uint32_t> meshFiles_;
};

namespace spektra
{
namespace
{

Vec kelvinToRgb(double kelvin)
{
	// Planck's law against Gaussian fits of the CIE 1931 colour matching functions.
	auto lobe = [](double l, double mean, double a, double b) { return std::exp(-0.5 * std::pow((l - mean) * (l < mean ? a : b), 2)); };
	double x = 0, y = 0, z = 0;
	for (double l = 380; l <= 780; l += 5)
	{
		const double p = std::pow(560 / l, 5) / (std::exp(1.438776877e7 / (l * std::max(kelvin, 500.0))) - 1);
		x += p * (0.362 * lobe(l, 442, 0.0624, 0.0374) + 1.056 * lobe(l, 599.8, 0.0264, 0.0323) - 0.065 * lobe(l, 501.1, 0.049, 0.0382));
		y += p * (0.821 * lobe(l, 568.8, 0.0213, 0.0247) + 0.286 * lobe(l, 530.9, 0.0613, 0.0322));
		z += p * (1.217 * lobe(l, 437, 0.0845, 0.0278) + 0.681 * lobe(l, 459, 0.0385, 0.0725));
	}
	return { std::max(0.0, (3.2409699 * x - 1.5373832 * y - 0.4986108 * z) / y), std::max(0.0, (-0.9692436 * x + 1.8759675 * y + 0.0415551 * z) / y),
		std::max(0.0, (0.0556301 * x - 0.2039770 * y + 1.0569715 * z) / y) };
}

std::vector<uint8_t> readFile(const std::filesystem::path& path)
{
	std::ifstream file(path, std::ios::binary);
	if (!file)
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "cannot open " + path.string());
	return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
}

std::filesystem::path fromUtf8(const std::string& path) { return std::u8string(path.begin(), path.end()); }

} // namespace
} // namespace spektra

using namespace spektra;

// ---- Graph access ----------------------------------------------------------------------------

void spkOctaneSceneT::warn(const std::string& text)
{
	if (warned_.insert(text).second)
		warnings.push_back(text);
}

void spkOctaneSceneT::index(const Element& e, int depth)
{
	if (e.name == "node" || e.name == "graph")
		if (const std::string* id = e.attribute("id"))
			ids_[*id] = &e;
	if (e.name == "node" && typeOf(e) == kRenderTarget)
	{
		const std::string* name = e.attribute("name");
		targets_.push_back(&e);
		targetNames.push_back(name ? *name : "Render target");
	}
	for (const auto& c : e.children)
		index(*c, depth + 1);
}

const Element* spkOctaneSceneT::follow(const Element* node) const
{
	for (int guard = 0; node && typeOf(*node) >= kFirstLinker && node->name == "node" && guard < 64; ++guard)
	{
		const Element* pin = node->child("pin", "name", "input");
		node = pin ? pinTarget(*pin) : nullptr;
	}
	return node;
}

const Element* spkOctaneSceneT::pinTarget(const Element& pin) const
{
	if (const std::string* id = pin.attribute("connect"))
	{
		const auto found = ids_.find(*id);
		return found == ids_.end() ? nullptr : found->second;
	}
	for (const auto& c : pin.children)
		if (c->name == "node")
			return c.get();
	return nullptr;
}

const Element* spkOctaneSceneT::input(const Element* node, const char* name) const
{
	const Element* pin = node ? node->child("pin", "name", name) : nullptr;
	return pin ? follow(pinTarget(*pin)) : nullptr;
}

std::optional<std::string> spkOctaneSceneT::attr(const Element* node, const char* name) const
{
	const Element* a = node ? node->child("attr", "name", name) : nullptr;
	if (!a)
		return std::nullopt;
	return a->text;
}

Vec spkOctaneSceneT::vec(const Element* node, Vec fallback) const
{
	const auto text = attr(node, "value");
	return text ? parseVec(*text) : fallback;
}

double spkOctaneSceneT::number(const Element* node, double fallback) const
{
	const auto text = attr(node, "value");
	return text ? parseVec(*text).x : fallback;
}

const std::vector<uint8_t>* spkOctaneSceneT::asset(std::string name)
{
	std::replace(name.begin(), name.end(), '\\', '/');
	if (auto found = files_.find(name); found != files_.end())
		return &found->second;
	if (folder_.empty())
		return nullptr;
	try
	{
		return &(files_[name] = readFile(folder_ / fromUtf8(name)));
	}
	catch (const Error&)
	{
		return nullptr;
	}
}

// ---- Loading ---------------------------------------------------------------------------------

void spkOctaneSceneT::open(const std::string& path)
{
	std::vector<uint8_t> data = readFile(fromUtf8(path));
	std::string source;
	if (orbx::isPackage(data))
	{
		files_ = orbx::read(data, version);
		auto project = files_.find("project.ocs");
		if (project == files_.end())
			project = std::find_if(files_.begin(), files_.end(), [](const auto& f) { return f.first.ends_with(".ocs"); });
		if (project == files_.end())
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "the package contains no scene graph");
		source.assign(project->second.begin(), project->second.end());
	}
	else
	{
		source.assign(data.begin(), data.end());
		folder_ = fromUtf8(path).parent_path();
	}
	root = xml::parse(source);
	if (root->name != "OCS2")
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "this is not an OCS2 scene");
	if (const std::string* v = root->attribute("version"))
		version = *v;
	index(*root, 0);
	if (targets_.empty())
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "the scene has no render target");
	select(0);
}

void spkOctaneSceneT::select(uint32_t target)
{
	if (target >= targets_.size())
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "the render target does not exist");
	warnings.clear();
	warned_.clear();
	materials.clear();
	meshes.clear();
	instances.clear();
	materialTable.clear();
	images.clear();
	materialIds_.clear();
	meshIds_.clear();
	imageIds_.clear();
	meshFiles_.clear();
	material(nullptr);          // material 0: unconnected pins
	readView(*targets_[target]);
	geometry(input(targets_[target], "mesh"), Matrix(), 0);
	checkMixes();
	spreadEmission();
	for (auto& m : materials)
	{
		m->values.graph = nullptr;
		if (m->links.empty())
			continue;
		for (size_t i = 0; i < m->nodes.size(); ++i)
			if (!m->stops[i].empty())
				m->nodes[i].stops = m->stops[i].data();
		m->graph = { m->nodes.data(), uint32_t(m->nodes.size()), m->links.data(), uint32_t(m->links.size()) };
		m->values.graph = &m->graph;
	}
}

Matrix spkOctaneSceneT::transform(const Element* node)
{
	Matrix result;
	if (!node)
		return result;
	const int type = typeOf(*node);
	Vec s{ 1, 1, 1 }, r, t;
	int order = 2;
	if (type == kTransform)
	{
		s = parseVec(attr(node, "scale").value_or("1 1 1"));
		r = parseVec(attr(node, "rotation").value_or("0 0 0"));
		t = parseVec(attr(node, "translation").value_or("0 0 0"));
		order = std::clamp(std::atoi(attr(node, "rotationOrder").value_or("2").c_str()), 0, 5);
	}
	else if (input(node, "scale") || input(node, "rotation") || input(node, "translation"))
	{
		s = vec(input(node, "scale"), s);
		r = vec(input(node, "rotation"));
		t = vec(input(node, "translation"));
	}
	else
	{
		warn("transform node type " + std::to_string(type) + " is not supported");
		return result;
	}
	const double angles[3] = { r.x, r.y, r.z };
	result = rotation(kOrders[order][0], angles[kOrders[order][0]]) * rotation(kOrders[order][1], angles[kOrders[order][1]])
		* rotation(kOrders[order][2], angles[kOrders[order][2]]);
	const double scales[3] = { s.x, s.y, s.z }, offsets[3] = { t.x, t.y, t.z };
	for (size_t row = 0; row < 3; ++row)
	{
		for (size_t column = 0; column < 3; ++column)
			result.m[row * 4 + column] *= scales[column];
		result.m[row * 4 + 3] = offsets[row];
	}
	return result;
}

void spkOctaneSceneT::geometry(const Element* node, const Matrix& m, int depth, uint32_t hidden)
{
	if (!node || depth > 256)
		return;
	switch (typeOf(*node))
	{
		case kMesh:
		{
			const uint32_t id = mesh(node);
			if (id == SPK_NONE)
				return;
			spkOctaneInstance instance{};
			for (size_t i = 0; i < 12; ++i)
				instance.transform[i] = float(m.m[i]);
			instance.mesh = id;
			instance.materialOffset = meshIds_[node].second;
			instance.hidden = hidden;
			instances.push_back(instance);
			return;
		}
		case kPlacement:
			geometry(input(node, "geometry"), m * transform(input(node, "transform")), depth + 1, hidden);
			return;
		case kScatter:
		{
			// Rows of 3 x 4 matrices, one after the other.
			const std::string list = attr(node, "transforms").value_or("");
			const char* p = list.c_str();
			size_t count = 0;
			for (Matrix each;; ++count)
			{
				int i = 0;
				for (char* end = nullptr; i < 12; ++i, p = end)
				{
					each.m[i] = std::strtod(p, &end);
					if (end == p)
						break;
				}
				if (i < 12)
					break;
				geometry(input(node, "geometry"), m * each, depth + 1, hidden);
			}
			if (count == 0)
				warn("a scatter without transforms was skipped");
			return;
		}
		case kObjectLayerMap:
			// The pins besides the geometry hold the layers; one layer for the whole mesh is common.
			for (const auto& pin : node->children)
			{
				const std::string* name = pin->name == "pin" ? pin->attribute("name") : nullptr;
				const Element* layer = name && *name != "geometry" ? follow(pinTarget(*pin)) : nullptr;
				if (!layer || typeOf(*layer) != kObjectLayer)
					continue;
				if (!flag(input(layer, "camera_visibility"), true))
					hidden |= SPK_VISIBLE_CAMERA;
				if (!flag(input(layer, "shadow_visibility"), true))
					hidden |= SPK_VISIBLE_SHADOW;
			}
			geometry(input(node, "geometry"), m, depth + 1, hidden);
			return;
		case kGroup:
			for (const auto& pin : node->children)
				if (pin->name == "pin")
					geometry(follow(pinTarget(*pin)), m, depth + 1, hidden);
			return;
		default:
			warn("geometry node type " + std::to_string(typeOf(*node)) + " is not supported");
	}
}

uint32_t spkOctaneSceneT::mesh(const Element* node)
{
	if (auto known = meshIds_.find(node); known != meshIds_.end())
		return known->second.first;
	meshIds_[node] = { SPK_NONE, 0 };
	const std::string file = attr(node, "filename").value_or("");
	const int unit = std::atoi(attr(node, "scaleUnitType").value_or("4").c_str());
	auto [entry, isNew] = meshFiles_.emplace(file + "|" + std::to_string(unit), SPK_NONE);
	if (isNew)
	{
		std::string extension = file.size() > 4 ? file.substr(file.size() - 4) : "";
		std::transform(extension.begin(), extension.end(), extension.begin(), [](char c) { return char(std::tolower(c)); });
		const std::vector<uint8_t>* bytes = extension == ".obj" ? asset(file) : nullptr;
		if (!bytes)
		{
			warn(extension == ".obj" ? "the mesh " + file + " is missing" : "only OBJ meshes are supported, skipped " + (file.empty() ? "an embedded mesh" : file));
			return SPK_NONE;
		}
		auto data = std::make_unique<MeshData>();
		const std::string* name = node->attribute("name");
		data->name = name ? *name : file;
		data->mesh = readWavefront(reinterpret_cast<const char*>(bytes->data()), bytes->size());
		// Millimetres to kilometres, then inches, feet and yards; metres are the scene unit.
		constexpr float units[] = { 1.0f, 0.001f, 0.01f, 0.1f, 1.0f, 10.0f, 100.0f, 1000.0f, 0.0254f, 0.3048f, 0.9144f };
		if (unit < 1 || unit > 10)
			warn("mesh unit " + std::to_string(unit) + " is not known, metres are used");
		else if (unit != 4)
			for (float& v : data->mesh.positions)
				v *= units[unit];
		const WavefrontMesh& w = data->mesh;
		data->desc.positions = w.positions.data();
		data->desc.vertexCount = uint32_t(w.positions.size() / 3);
		data->desc.indices = w.indices.data();
		data->desc.triangleCount = uint32_t(w.indices.size() / 3);
		data->desc.normals = w.normals.empty() ? nullptr : w.normals.data();
		data->desc.uvs = w.uvs.empty() ? nullptr : w.uvs.data();
		data->desc.materialSlots = w.slots.data();
		entry->second = uint32_t(meshes.size());
		meshes.push_back(std::move(data));
	}
	if (entry->second == SPK_NONE)
		return SPK_NONE;
	const uint32_t offset = uint32_t(materialTable.size());
	const std::vector<std::string> slots = meshes[entry->second]->mesh.slotNames;
	std::vector<uint32_t> table;
	for (const std::string& slot : slots)
		table.push_back(material(input(node, slot.c_str())));
	materialTable.insert(materialTable.end(), table.begin(), table.end());
	meshIds_[node] = { entry->second, offset };
	return entry->second;
}

// ---- Materials -------------------------------------------------------------------------------

uint32_t spkOctaneSceneT::material(const Element* node)
{
	if (auto known = materialIds_.find(node); known != materialIds_.end())
		return known->second;
	const uint32_t id = uint32_t(materials.size());
	materialIds_[node] = id;
	materials.push_back(std::make_unique<MaterialData>());
	MaterialData& m = *materials.back();
	spkInitMaterial(&m.values);
	const std::string* name = node ? node->attribute("name") : nullptr;
	m.name = name ? *name : "Material " + std::to_string(id);
	if (node)
		translate(node, m, 0);
	return id;
}

uint32_t spkOctaneSceneT::image(const Element* node, std::string file)
{
	const bool tile = !file.empty();
	if (!tile)
		file = attr(node, "filename").value_or("");
	const double gamma = std::clamp(number(input(node, "gamma"), 2.2), 0.1, 10.0);
	const bool linear = gamma < 1.3;
	constexpr spkWrapMode modes[] = { SPK_WRAP_REPEAT, SPK_WRAP_BLACK, SPK_WRAP_BLACK, SPK_WRAP_CLAMP, SPK_WRAP_MIRROR };
	const spkWrapMode wrap = tile ? SPK_WRAP_CLAMP : modes[std::clamp(int(number(input(node, "borderModeU"), 0)), 0, 4)];
	const std::string key = file + "|" + std::to_string(gamma) + "|" + std::to_string(wrap);
	if (auto known = imageIds_.find(key); known != imageIds_.end())
		return known->second;
	uint32_t id = SPK_NONE;
	if (const std::vector<uint8_t>* bytes = file.empty() ? nullptr : asset(file))
	{
		id = uint32_t(images.size());
		std::string name = file;
		std::replace(name.begin(), name.end(), '\\', '/');
		images.push_back({ name, bytes, linear, float(gamma), wrap });
	}
	else
		warn("the picture " + (file.empty() ? "without a file name" : file) + " is missing");
	imageIds_[key] = id;
	return id;
}

Value spkOctaneSceneT::texture(const Element* node, MaterialData& m, double fallback, int depth)
{
	if (!node || depth > 128)
		return Value::constant(fallback);
	const Vec v = vec(node, { fallback, fallback, fallback });
	auto placement = [&](const Element* image, uint32_t target, int slot = 1, int angle = 2, int component = 0) {
		// Octane scales the picture on the surface, so coordinates are divided.
		const Element* t = input(image, "transform");
		if (!t)
			t = input(input(image, "projection"), "transform");
		if (!t)
			return;
		const Matrix x = transform(t);
		const double sx = std::hypot(x.m[0], x.m[4]), sy = std::hypot(x.m[1], x.m[5]);
		const double ix = sx > 1e-9 ? 1 / sx : 1, iy = sy > 1e-9 ? 1 / sy : 1;
		// v points down in pictures and up in Octane.
		Value scale;
		const uint32_t n = target;
		m.input(n, slot, scale);
		float* s = m.nodes[n].inputs[slot].value;
		s[0] = float(ix);
		s[1] = float(iy);
		s[2] = float((0.5 - x.m[3]) * ix - 0.5);
		s[3] = float((0.5 + x.m[7]) * iy - 0.5);
		m.nodes[n].inputs[angle].value[component] = float(-std::atan2(x.m[4], x.m[0]));
	};
	const int type = typeOf(*node);
	const int noiseType = (type == kNoise || type == kNoise4D) ? int(number(input(node, "noiseType"), 0)) : 0;
	if (type == kContours || (type == kNoise && noiseType == 4) || (type == kNoise4D && noiseType == 22 && !input(node, "octaves")))
	{
		const uint32_t n = m.add(SPK_NODE_VORONOI);
		m.nodes[n].variant = type == kContours ? 2 : type == kNoise ? 0 : 1;
		const Matrix x = transform(input(node, "transform"));
		const double f = number(input(node, "frequency"), type == kContours ? 12 : 1);
		m.input(n, 0, Value::constant(f / std::max(std::hypot(x.m[0], x.m[4], x.m[8]), 1e-9)));
		m.input(n, 1, Value::constant(number(input(node, "time"), 0)));
		m.input(n, 2, Value::constant(flag(input(node, "glossy"), false)));
		return m.combine(SPK_NODE_MULTIPLY, m.result(n), texture(input(node, "power"), m, 1, depth + 1));
	}
	switch (typeOf(*node))
	{
		case kFloat3:
		case kFloatTexture:
			return Value::constant(v.x);
		case kRgbTexture:
			return Value::constant(v.x, v.y, v.z);
		case kImageTiles:
		case kImage:
		case kAlphaImage:
		case kGreyImage:
		{
			const std::string files = attr(node, "filename").value_or("");
			const size_t token = files.find("<UDIM>");
			const bool tiled = typeOf(*node) == kImageTiles || token != std::string::npos;
			const uint32_t n = m.add(tiled ? SPK_NODE_IMAGE_TILES : SPK_NODE_IMAGE);
			if (tiled)
			{
				const Vec grid = parseVec(attr(node, "gridSize").value_or(token == std::string::npos ? "1 1" : "10 100"));
				float* size = m.nodes[n].inputs[5].value;
				size[0] = float(std::clamp(grid.x, 1.0, 4096.0));
				size[1] = float(std::clamp(grid.y, 1.0, 4096.0));
				const uint32_t cells = uint32_t(size[0] * size[1]);
				m.input(n, 6, texture(input(node, "emptyTileColor"), m, 0, depth + 1));
				m.nodes[n].firstTile = uint32_t(m.nodes.size());
				size_t start = 0;
				for (uint32_t i = 0; i < cells && start <= files.size(); ++i)
				{
					std::string file;
					if (token != std::string::npos)
					{
						if (i >= 999)
							break;
						file = std::string(files).replace(token, 6, std::to_string(1001 + i));
					}
					else
					{
						const size_t end = files.find(';', start);
						file = files.substr(start, end - start);
						start = end == std::string::npos ? files.size() + 1 : end + 1;
					}
					if (file.empty() || !asset(file))
						continue;
					const uint32_t tile = m.add(SPK_NODE_IMAGE);
					m.nodes[tile].texture = image(node, file);
					m.nodes[tile].variant = i;
					++m.nodes[n].tileCount;
				}
			}
			else
			{
				m.nodes[n].texture = image(node);
				if (m.nodes[n].texture == SPK_NONE)
					return Value::constant(fallback);
			}
			m.nodes[n].flags = flag(input(node, "invert"), false) ? SPK_NODE_INVERT_FLAG : 0u;
			placement(node, n);
			const Value power = texture(input(node, "power"), m, 1.0, depth + 1);
			m.input(n, 0, power);
			return m.result(n);
		}
		case kMultiplyTexture:
			return m.combine(SPK_NODE_MULTIPLY, texture(input(node, "texture1"), m, 1.0, depth + 1), texture(input(node, "texture2"), m, 1.0, depth + 1));
		case kMixTexture:
			return m.mix(texture(input(node, "amount"), m, 0.5, depth + 1), texture(input(node, "texture1"), m, 0.0, depth + 1),
				texture(input(node, "texture2"), m, 1.0, depth + 1));
		case kColorCorrection:
		{
			const Value source = texture(input(node, "texture"), m, fallback, depth + 1);
			const uint32_t n = m.add(SPK_NODE_COLOR_CORRECTION);
			m.input(n, 0, source);
			m.nodes[n].flags = flag(input(node, "invert"), false) ? SPK_NODE_INVERT_FLAG : 0u;
			m.input(n, 1, texture(input(node, "brightness"), m, 1.0, depth + 1));
			m.input(n, 2, Value::constant(number(input(node, "gamma"), 1.0)));
			m.input(n, 3, Value::constant(1.0 + number(input(node, "contrast"), 0.0)));
			m.input(n, 4, Value::constant(number(input(node, "hue"), 0.0) / 2.0));
			m.input(n, 5, Value::constant(number(input(node, "saturation"), 100.0) / 100.0));
			m.input(n, 6, Value::constant(number(input(node, "gain"), 1.0)));
			return m.result(n);
		}
		case kAdd:
			return m.combine(SPK_NODE_ADD, texture(input(node, "texture1"), m, 0.0, depth + 1), texture(input(node, "texture2"), m, 0.0, depth + 1));
		case kSubtract:
			return m.combine(SPK_NODE_SUBTRACT, texture(input(node, "texture1"), m, 0.0, depth + 1), texture(input(node, "texture2"), m, 0.0, depth + 1));
		case kClamp:
		{
			const Value source = texture(input(node, "input"), m, fallback, depth + 1);
			const Value low = texture(input(node, "min"), m, 0.0, depth + 1), high = texture(input(node, "max"), m, 1.0, depth + 1);
			const uint32_t n = m.add(SPK_NODE_CLAMP);
			m.input(n, 0, source);
			m.input(n, 1, low);
			m.input(n, 2, high);
			return m.result(n);
		}
		case kInvert:
		{
			const Value source = texture(input(node, "texture"), m, fallback, depth + 1);
			const uint32_t n = m.add(SPK_NODE_INVERT);
			m.input(n, 0, source);
			return m.result(n);
		}
		case kGradient:
		{
			const Value source = texture(input(node, "input"), m, 0.0, depth + 1);
			const Value low = texture(input(node, "min"), m, 0.0, depth + 1), high = texture(input(node, "max"), m, 1.0, depth + 1);
			const int kind = int(number(input(node, "gradientInterpolationType"), 2));     // constant, linear, smooth
			const uint32_t variant = kind == 1 ? 2u : kind == 3 ? 1u : 0u;
			if (kind == 4)
				warn("cubic gradients are read as linear");
			auto ramp = [&](std::vector<float> stops) {
				const uint32_t n = m.add(SPK_NODE_GRADIENT);
				m.input(n, 0, source);
				m.nodes[n].variant = variant;
				m.nodes[n].stopCount = uint32_t(stops.size() / 4);
				m.stops[n] = std::move(stops);
				return m.result(n);
			};
			// The control points include both ends. Constant colours become one node.
			std::vector<std::array<float, 4>> points;
			bool constant = !low.linked && !high.linked;
			for (int i = 1; i <= 256; ++i)
			{
				const Element* position = input(node, ("Position " + std::to_string(i)).c_str());
				const Element* value = input(node, ("Value " + std::to_string(i)).c_str());
				if (!position || !value)
					break;
				const Value c = texture(value, m, 0.0, depth + 1);
				constant &= !c.linked;
				points.push_back({ float(number(position, 0.0)), c.c[0], c.c[1], c.c[2] });
			}
			if (constant)
			{
				if (points.size() < 2)
					points = { { 0, low.c[0], low.c[1], low.c[2] }, { 1, high.c[0], high.c[1], high.c[2] } };
				std::stable_sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a[0] < b[0]; });
				std::vector<float> stops;
				for (const auto& point : points)
					stops.insert(stops.end(), point.begin(), point.end());
				return ramp(std::move(stops));
			}
			if (points.size() > 2)
				warn("only the ends of gradients with textured colours are read");
			return m.mix(variant == 0 ? source : ramp({ 0, 0, 0, 0, 1, 1, 1, 1 }), low, high);
		}
		case kFalloff:
		{
			const uint32_t n = m.add(SPK_NODE_FALLOFF);
			const int mode = std::clamp(int(number(input(node, "mode"), 0)), 0, 2);
			m.nodes[n].variant = mode == 0 ? 0u : mode == 1 ? 2u : 1u;
			m.input(n, 0, Value::constant(number(input(node, "normal"), 0.0)));
			m.input(n, 1, Value::constant(number(input(node, "grazing"), 1.0)));
			m.input(n, 2, Value::constant(number(input(node, "falloff index"), 6.0)));
			const Vec d = vec(input(node, "direction"), { 0, 1, 0 });
			m.input(n, 3, Value::constant(d.x, d.y, d.z));
			return m.result(n);
		}
		case kRandomColor:
		{
			const uint32_t n = m.add(SPK_NODE_RANDOM_COLOR);
			m.input(n, 0, Value::constant(number(input(node, "randomSeed"), 0.0)));
			return m.result(n);
		}
		case kDirt:
		{
			const uint32_t n = m.add(SPK_NODE_DIRT);
			m.input(n, 0, Value::constant(number(input(node, "radius"), 0.1)));
			m.input(n, 1, Value::constant(number(input(node, "strength"), 1.0)));
			m.nodes[n].flags = flag(input(node, "invert_normal"), false) ? SPK_NODE_INVERT_FLAG : 0u;
			return m.result(n);
		}
		case kInstanceHighlight:
		{
			const uint32_t n = m.add(SPK_NODE_INSTANCE_HIGHLIGHT);
			m.nodes[n].variant = uint32_t(std::clamp(number(input(node, "instanceId"), 0), 0.0, 2147483647.0));
			m.nodes[n].flags = flag(input(node, "swapInputs"), false) ? SPK_NODE_INVERT_FLAG : 0;
			m.input(n, 0, texture(input(node, "input1"), m, 1, depth + 1));
			m.input(n, 1, texture(input(node, "input2"), m, 0, depth + 1));
			return m.result(n);
		}
		case kCosineMix:
		{
			const uint32_t n = m.add(SPK_NODE_COSINE_MIX);
			m.input(n, 0, texture(input(node, "amount"), m, 0.5, depth + 1));
			m.input(n, 1, texture(input(node, "texture1"), m, 0, depth + 1));
			m.input(n, 2, texture(input(node, "texture2"), m, 1, depth + 1));
			return m.result(n);
		}
		case kRaySwitch:
		{
			const uint32_t n = m.add(SPK_NODE_RAY_SWITCH);
			m.input(n, 0, texture(input(node, "texture"), m, 1, depth + 1));
			m.input(n, 1, texture(input(node, "texture1"), m, 1, depth + 1));
			m.input(n, 2, texture(input(node, "texture2"), m, 1, depth + 1));
			m.input(n, 3, texture(input(node, "texture3"), m, 1, depth + 1));
			m.input(n, 4, texture(input(node, "texture4"), m, 1, depth + 1));
			m.input(n, 5, texture(input(node, "texture5"), m, 1, depth + 1));
			m.input(n, 6, texture(input(node, "texture6"), m, 1, depth + 1));
			return m.result(n);
		}
		case kChannelPick:
		{
			const uint32_t n = m.add(SPK_NODE_CHANNEL_PICK);
			m.input(n, 0, texture(input(node, "texture"), m, 0, depth + 1));
			m.nodes[n].inputs[1].value[0] = float(number(input(node, "colorChannel"), 0));
			m.nodes[n].inputs[1].value[1] = float(number(input(node, "colorSpaceConversion"), 0));
			return m.result(n);
		}
		case kChannelMerge:
		{
			const uint32_t n = m.add(SPK_NODE_CHANNEL_MERGE);
			m.input(n, 0, texture(input(node, "texture1"), m, 0, depth + 1));
			m.input(n, 1, texture(input(node, "texture2"), m, 0, depth + 1));
			m.input(n, 2, texture(input(node, "texture3"), m, 0, depth + 1));
			m.nodes[n].inputs[3].value[0] = float(number(input(node, "colorSpaceConversion"), 0));
			return m.result(n);
		}
		case kChannelInvert:
		{
			const uint32_t n = m.add(SPK_NODE_CHANNEL_INVERT);
			m.input(n, 0, texture(input(node, "texture"), m, 0, depth + 1));
			m.nodes[n].inputs[1].value[0] = float(flag(input(node, "invert"), 0));
			m.nodes[n].inputs[1].value[1] = float(flag(input(node, "invert1"), 0));
			m.nodes[n].inputs[1].value[2] = float(flag(input(node, "invert2"), 0));
			return m.result(n);
		}
		case kCurvature:
		{
			const uint32_t n = m.add(SPK_NODE_CURVATURE);
			m.input(n, 0, texture(input(node, "dirtMap"), m, 1, depth + 1));
			m.nodes[n].inputs[1].value[0] = float(number(input(node, "radius"), 1));
			m.nodes[n].inputs[1].value[1] = float(number(input(node, "strength"), 1));
			m.nodes[n].inputs[1].value[2] = float(number(input(node, "spread"), 1));
			m.nodes[n].inputs[1].value[3] = float(number(input(node, "curvatureMode"), 2));
			m.nodes[n].inputs[2].value[0] = float(number(input(node, "tolerance"), 0.5));
			m.nodes[n].inputs[2].value[1] = float(number(input(node, "offset"), 0.005));
			m.nodes[n].inputs[2].value[2] = float(flag(input(node, "invert_normal"), 0));
			return m.result(n);
		}
		case kTriangleWave:
		case kSawWave:
		case kSineWave:
		{
			const uint32_t n = m.add(SPK_NODE_SINE_WAVE);
			m.input(n, 0, texture(input(node, "offset"), m, 0, depth + 1));
			placement(node, n, 1, 2, 2);
			m.nodes[n].inputs[2].value[1] = type == kTriangleWave ? 1.f : type == kSawWave ? 2.f : 0.f;
			m.nodes[n].inputs[2].value[0] = float(flag(input(node, "circular"), false));
			return m.result(n);
		}
		case kImageAdjustment:
		{
			const uint32_t n = m.add(SPK_NODE_IMAGE_ADJUSTMENT);
			m.nodes[n].flags = 0;
			m.input(n, 0, texture(input(node, "input"), m, 0, depth + 1));
			m.input(n, 1, texture(input(node, "tintColor"), m, 1, depth + 1));
			m.input(n, 2, input(node, "hueRangeCenter") ? texture(input(node, "hueRangeCenter"), m, 1, depth + 1) : Value::constant(1, 0.4, 0.3));
			m.nodes[n].inputs[3].value[0] = float(number(input(node, "strength"), 1));
			m.nodes[n].inputs[3].value[1] = float(flag(input(node, "bypass"), 0));
			m.nodes[n].inputs[3].value[2] = float(flag(input(node, "hueRangeEnabled"), 0));
			m.nodes[n].inputs[3].value[3] = float(number(input(node, "hueRangeWidth"), 10));
			m.nodes[n].inputs[4].value[0] = float(number(input(node, "brightness"), 1));
			m.nodes[n].inputs[4].value[1] = float(number(input(node, "contrast"), 1));
			m.nodes[n].inputs[4].value[2] = float(number(input(node, "lift"), 0));
			m.nodes[n].inputs[4].value[3] = float(number(input(node, "pivot"), 0.5));
			m.nodes[n].inputs[5].value[0] = float(number(input(node, "gamma"), 1));
			m.nodes[n].inputs[5].value[1] = float(number(input(node, "hueShift"), 0));
			m.nodes[n].inputs[5].value[2] = float(number(input(node, "saturation"), 100));
			m.nodes[n].inputs[5].value[3] = float(number(input(node, "tintStrength"), 0));
			m.nodes[n].inputs[6].value[0] = float(number(input(node, "channelMappingRed"), 0));
			m.nodes[n].inputs[6].value[1] = float(number(input(node, "channelMappingGreen"), 1));
			m.nodes[n].inputs[6].value[2] = float(number(input(node, "channelMappingBlue"), 2));
			m.nodes[n].inputs[6].value[3] = float(number(input(node, "hueRangeSoftness"), 10));
			m.nodes[n].inputs[7].value[0] = float(number(input(node, "clampLow"), 0));
			m.nodes[n].inputs[7].value[1] = float(number(input(node, "clampHigh"), 1));
			m.nodes[n].inputs[7].value[2] = float(flag(input(node, "inverseGamma"), 0));
			if (flag(input(node, "channelMappingEnabled"), 0)) m.nodes[n].flags |= 1u;
			if (flag(input(node, "brightnessAdjustmentEnabled"), 1)) m.nodes[n].flags |= 2u;
			if (flag(input(node, "colorAdjustmentEnabled"), 0)) m.nodes[n].flags |= 4u;
			if (flag(input(node, "clamp"), 1)) m.nodes[n].flags |= 8u;
			m.nodes[n].inputs[7].value[3] = float(flag(input(node, "invert"), 0));
			if (!flag(input(node, "outputTintEnabled"), false) || flag(input(node, "bypass"), false))
				return m.result(n);
			const uint32_t tint = m.add(SPK_NODE_OUTPUT_TINT);
			// A standalone output tint exports as an adjustment with the other stages disabled.
			if (m.nodes[n].flags == 0)
				m.nodes[tint].inputs[0] = m.nodes[n].inputs[0];
			else
				m.input(tint, 0, m.result(n));
			m.input(tint, 1, texture(input(node, "shadows"), m, 0, depth + 1));
			m.input(tint, 2, texture(input(node, "midtones"), m, 0.2, depth + 1));
			m.input(tint, 3, texture(input(node, "highlights"), m, 1, depth + 1));
			m.input(tint, 4, Value::constant(number(input(node, "midtoneLevel"), 0.2)));
			m.input(tint, 5, Value::constant(number(input(node, "strength"), 1)));
			return m.result(tint);
		}
		case kRidgedFractal:
		{
			const uint32_t n = m.add(SPK_NODE_RIDGED_FRACTAL);
			m.input(n, 0, texture(input(node, "power"), m, 1, depth + 1));
			m.input(n, 1, texture(input(node, "offset"), m, 0.8, depth + 1));
			m.input(n, 2, texture(input(node, "lacunarity"), m, 0.5, depth + 1));
			m.nodes[n].inputs[4].value[0] = float(number(input(node, "octaves"), 5));
			m.nodes[n].inputs[4].value[1] = float(number(input(node, "omega"), 0.5));
			placement(node, n, 3, 4, 2);
			return m.result(n);
		}
		case kChecks:
		{
			const uint32_t n = m.add(SPK_NODE_CHECKS);
			m.nodes[n].inputs[2].value[0] = m.nodes[n].inputs[2].value[1] = 1;
			placement(node, n, 2, 3);
			return m.result(n);
		}
		case kSide:
		{
			const uint32_t n = m.add(SPK_NODE_POLYGON_SIDE);
			if (flag(input(node, "invert"), false))
			{
				m.input(n, 0, Value::constant(0));
				m.input(n, 1, Value::constant(1));
			}
			return m.result(n);
		}
		case kWCoord:
		{
			const uint32_t n = m.add(SPK_NODE_W_COORDINATE);
			m.input(n, 0, Value::constant(number(input(node, "translation"), 0)));
			m.input(n, 1, Value::constant(number(input(node, "scale"), 1)));
			m.input(n, 2, Value::constant(number(input(node, "borderModeWCoord"), 0)));
			m.nodes[n].flags = flag(input(node, "invert"), false) ? SPK_NODE_INVERT_FLAG : 0;
			return m.result(n);
		}
		case kNoise4D:
		{
			const uint32_t n = m.add(SPK_NODE_C4D_NOISE);
			m.nodes[n].variant = noiseType == 2026 ? 2026u : uint32_t(std::clamp(noiseType, 0, 31));
			const Matrix x = transform(input(node, "transform"));
			for (int i = 0; i < 3; ++i)
			{
				m.nodes[n].inputs[0].value[i] = float(1.0 / std::max(std::hypot(x.m[i], x.m[4+i], x.m[8+i]), 1e-9));
				m.nodes[n].inputs[3].value[i] = -float(x.m[4*i+3]) * m.nodes[n].inputs[0].value[i];
			}
			const Element* projection = input(node, "projection");
			m.nodes[n].space = projection && typeOf(*projection) == kMeshUv ? 2 : 0;
			float* params = m.nodes[n].inputs[1].value;
			params[0] = float(number(input(node, "octaves"), 5));
			params[1] = float(number(input(node, "lacunarity"), 2.1));
			params[2] = float(number(input(node, "gain"), 0.25));
			params[3] = float(number(input(node, "time"), 0));
			float* options = m.nodes[n].inputs[2].value;
			options[0] = float(number(input(node, "randomSeed"), 0));
			options[1] = flag(input(node, "absolute"), false) ? 1.f : 0.f;
			options[2] = flag(input(node, "use4d"), false) ? 1.f : 0.f;
			options[3] = float(number(input(node, "sampleRadius"), 0));
			m.input(n, 4, texture(input(node, "power"), m, 1, depth + 1));
			return m.result(n);
		}
		case kMarble:
		{
			const uint32_t n = m.add(SPK_NODE_NOISE);
			m.nodes[n].variant = 5u;
			const Matrix x = transform(input(node, "transform"));
			m.input(n, 0, Value::constant(1.0 / std::max(std::hypot(x.m[0], x.m[4], x.m[8]), 1e-9)));
			m.input(n, 1, Value::constant(number(input(node, "octaves"), 5)));
			m.input(n, 2, Value::constant(1.99));
			m.input(n, 3, Value::constant(number(input(node, "omega"), 0.5)));
			m.input(n, 4, Value::constant(number(input(node, "offset"), 0.0)));
			m.input(n, 5, Value::constant(number(input(node, "variance"), 0.2)));
			return m.combine(SPK_NODE_MULTIPLY, m.result(n), texture(input(node, "power"), m, 1.0, depth + 1));
		}
		case kNoise:
		case kTurbulence:
		{
			const uint32_t n = m.add(SPK_NODE_NOISE);
			m.nodes[n].variant = typeOf(*node) == kTurbulence ? (flag(input(node, "turbulence"), true) ? 2u : 1u) : 1u;
			const Matrix x = transform(input(node, "transform"));
			const double scale = std::max(std::hypot(x.m[0], x.m[4], x.m[8]), 1e-9);
			m.input(n, 0, Value::constant(1.0 / scale));
			m.input(n, 1, Value::constant(number(input(node, "octaves"), 5)));
			m.input(n, 3, Value::constant(number(input(node, "omega"), 0.5)));
			Value result = m.result(n);
			if (flag(input(node, "invert"), false))
			{
				const uint32_t inverted = m.add(SPK_NODE_INVERT);
				m.input(inverted, 0, result);
				result = m.result(inverted);
			}
			return m.combine(SPK_NODE_MULTIPLY, result, texture(input(node, "power"), m, 1.0, depth + 1));
		}
		default:
			warn("texture node type " + std::to_string(typeOf(*node)) + " was replaced by a constant");
			return Value::constant(fallback);
	}
}

void spkOctaneSceneT::medium(const Element* node, MaterialData& m)
{
	if (!node)
		return;
	const int type = typeOf(*node);
	if (type != kAbsorption && type != kScattering && type != kRandomWalk)
	{
		warn("medium node type " + std::to_string(type) + " is not supported");
		return;
	}
	const double scale = std::max(number(input(node, "scale"), 1.0), 0.0);
	auto coefficients = [&](const char* pin) {
		const Value v = texture(input(node, pin), m, 0.0);
		if (v.linked)
			warn("textured media use their average");
		return v.linked ? Value::constant(0.5) : v;
	};
	if (type == kRandomWalk)
	{
		// Density and radius give the distance between two scattering events in metres.
		const Value albedo = coefficients("albedo"), radius = coefficients("radius");
		for (int i = 0; i < 3; ++i)
		{
			m.values.mediumAlbedo[i] = std::clamp(albedo.c[i], 0.0f, 1.0f);
			m.values.mediumRadius[i] = float(std::max(double(radius.c[i]), 1e-6) / std::max(scale, 1e-6));
		}
		if (scale > 0)
			m.values.flags |= SPK_MATERIAL_SCATTER;
		return;
	}
	Value absorption = coefficients("absorption");
	if (flag(input(node, "invertAbsorption"), false))
		for (float& c : absorption.c)
			c = 1.0f - c;
	if (type == kAbsorption)
	{
		if (absorption.c[0] + absorption.c[1] + absorption.c[2] <= 0 || scale <= 0)
			return;
		for (int i = 0; i < 3; ++i)
			m.values.transmissionColor[i] = std::exp(-absorption.c[i]);
		m.values.transmissionDepth = float(1.0 / scale);
		return;
	}
	const Value scattering = coefficients("scattering");
	double total = 0;
	for (int i = 0; i < 3; ++i)
	{
		const double extinction = (double(absorption.c[i]) + scattering.c[i]) * scale;
		total += extinction;
		m.values.mediumAlbedo[i] = extinction > 0 ? float(scattering.c[i] * scale / extinction) : 1.0f;
		m.values.mediumRadius[i] = float(1.0 / std::max(extinction, 1e-6));
	}
	m.values.mediumAnisotropy = float(number(input(input(node, "phase"), "scattering_direction"), 0.0));
	if (total > 0)
		m.values.flags |= SPK_MATERIAL_SCATTER;
}

void spkOctaneSceneT::emission(const Element* node, MaterialData& m)
{
	if (!node)
		return;
	const int type = typeOf(*node);
	if (type != kBlackBody && type != kTextureEmission)
	{
		warn("emission node type " + std::to_string(type) + " is not supported");
		return;
	}
	const double power = number(input(node, "power"), 100.0);
	const Value efficiency = texture(input(node, "efficiency or texture"), m, 0.025);
	Vec color{ 1, 1, 1 };
	if (type == kBlackBody)
		color = kelvinToRgb(number(input(node, "temperature"), 6500.0));
	double factor = power;
	if (efficiency.linked)
		m.set(SPK_PIN_EMISSION, efficiency);
	else
	{
		color = { color.x * efficiency.c[0], color.y * efficiency.c[1], color.z * efficiency.c[2] };
	}
	if (!flag(input(node, "doubleSided"), false))
		m.values.flags |= SPK_MATERIAL_EMIT_FRONT;
	if (flag(input(node, "transparentEmission"), true))
		m.values.flags |= SPK_MATERIAL_EMIT_TRANSPARENT;
	m.emissionColor = color;
	// Power is the total flux unless it is given per area.
	m.flux = flag(input(node, "surfaceBrightness"), false) ? -factor : factor;
}

// Since version 13 the number may be an Abbe number; older files always hold Cauchy's B.
float spkOctaneSceneT::dispersion(const Element* node, float ior) const
{
	const float v = float(number(input(node, "dispersion_coefficient_B"), 0.0));
	return number(input(node, "dispersionMode"), 2) == 1 ? spkDispersionFromAbbe(ior, v) : v;
}

void spkOctaneSceneT::displacement(const Element* node, MaterialData& m)
{
	if (!node)
		return;
	if (typeOf(*node) != kDisplacement)
	{
		warn(typeOf(*node) == kVertexDisplacement ? "vertex displacement is not supported" : "displacement node type " + std::to_string(typeOf(*node)) + " is not supported");
		return;
	}
	// The placement of the picture is read like that of any other texture.
	MaterialData scratch;
	const Value source = texture(input(node, "texture"), scratch, 0.0);
	if (!source.linked || scratch.nodes[source.node].type != SPK_NODE_IMAGE || scratch.nodes[source.node].inputs[0].node != SPK_NONE)
	{
		warn("displacement needs a picture");
		return;
	}
	const spkNode& image = scratch.nodes[source.node];
	const double factor = (image.inputs[0].value[0] + image.inputs[0].value[1] + image.inputs[0].value[2]) / 3.0;
	spkOctaneDisplacement& d = m.displacement;
	d.image = image.texture;
	std::copy_n(image.inputs[1].value, 2, d.scale);
	std::copy_n(image.inputs[1].value + 2, 2, d.offset);
	d.rotation = image.inputs[2].value[0];
	d.invert = image.flags & SPK_NODE_INVERT_FLAG;
	d.height = float(number(input(node, "amount"), 0.001) * factor);
	d.midLevel = factor > 1e-9 ? float(number(input(node, "black_level"), 0.0) / factor) : 0.0f;
	d.levelOfDetail = 1u << std::clamp(int(number(input(node, "levelOfDetail"), 10)), 8, 13);
}

// The engine takes mixes up to eight levels deep that do not contain themselves.
void spkOctaneSceneT::checkMixes()
{
	for (size_t i = 0; i < materials.size(); ++i)
	{
		std::vector<std::pair<uint32_t, int>> open = { { uint32_t(i), 0 } };
		while (!open.empty())
		{
			const auto [id, depth] = open.back();
			open.pop_back();
			spkMaterial& m = materials[id]->values;
			if (m.mixFirst == SPK_NONE || m.mixSecond == SPK_NONE)
				continue;
			if (depth >= 7)
			{
				warn("a mix is nested too deeply, " + materials[id]->name + " became grey");
				m.mixFirst = m.mixSecond = SPK_NONE;
				materials[id]->links.clear();
				continue;
			}
			open.push_back({ m.mixFirst, depth + 1 });
			open.push_back({ m.mixSecond, depth + 1 });
		}
	}
}

// Watts per square metre and steradian are used as they are. Octane does not document the scale; with this
// one the lamps of the OctaneBench scenes are well exposed at the exposure their authors chose.
void spkOctaneSceneT::spreadEmission()
{
	std::vector<double> areas(materials.size(), 0.0);
	for (const spkOctaneInstance& instance : instances)
	{
		const WavefrontMesh& w = meshes[instance.mesh]->mesh;
		const float* t = instance.transform;
		auto vertex = [&](uint32_t i) {
			const float* p = &w.positions[size_t(i) * 3];
			return Vec{ double(t[0]) * p[0] + double(t[1]) * p[1] + double(t[2]) * p[2], double(t[4]) * p[0] + double(t[5]) * p[1] + double(t[6]) * p[2],
				double(t[8]) * p[0] + double(t[9]) * p[1] + double(t[10]) * p[2] };
		};
		for (size_t k = 0; k < w.slots.size(); ++k)
		{
			const uint32_t id = materialTable[instance.materialOffset + w.slots[k]];
			const Vec a = vertex(w.indices[k * 3]), b = vertex(w.indices[k * 3 + 1]), c = vertex(w.indices[k * 3 + 2]);
			const Vec u{ b.x - a.x, b.y - a.y, b.z - a.z }, v{ c.x - a.x, c.y - a.y, c.z - a.z };
			const double area = 0.5 * std::hypot(u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x);
			// The lamps of a mix share its surface.
			std::vector<uint32_t> open = { id };
			while (!open.empty())
			{
				const uint32_t current = open.back();
				open.pop_back();
				areas[current] += area;
				if (materials[current]->values.mixSecond != SPK_NONE)
					open.insert(open.end(), { materials[current]->values.mixFirst, materials[current]->values.mixSecond });
			}
		}
	}
	for (size_t i = 0; i < materials.size(); ++i)
	{
		MaterialData& m = *materials[i];
		if (m.flux == 0)
			continue;
		const double exitance = m.flux < 0 ? -m.flux : areas[i] > 0 ? m.flux / areas[i] : 0.0;
		const double radiance = exitance / 3.14159265;
		m.values.emission[0] = float(m.emissionColor.x * radiance);
		m.values.emission[1] = float(m.emissionColor.y * radiance);
		m.values.emission[2] = float(m.emissionColor.z * radiance);
	}
}

namespace
{

// Octane adds diffuse reflection and transmission; the engine divides the light between them.
void setBody(spektra::MaterialData& m, const spektra::Value& albedo, const spektra::Value& transmission)
{
	auto peak = [](const spektra::Value& v) { return std::max({ v.c[0], v.c[1], v.c[2] }); };
	const float a = albedo.linked ? 1.0f : peak(albedo), t = transmission.linked ? 1.0f : peak(transmission);
	auto scaled = [&](const spektra::Value& v, float top) {
		// Textures keep their values: half of the light goes each way then.
		return v.linked || top <= 0 ? v : spektra::Value::constant(v.c[0] / top * std::min(a + t, 1.0f), v.c[1] / top * std::min(a + t, 1.0f), v.c[2] / top * std::min(a + t, 1.0f));
	};
	if (t <= 0)
	{
		m.set(SPK_PIN_BASE_COLOR, albedo);
		return;
	}
	m.values.diffuseTransmission = t / (a + t);
	m.set(SPK_PIN_BASE_COLOR, scaled(albedo, a));
	m.set(SPK_PIN_DIFFUSE_TRANSMISSION_COLOR, scaled(transmission, t));
}

// Reflectance of a metal facing the viewer, from its refractive index and extinction.
double metalReflectance(const spektra::Vec& index)
{
	const double n = index.x, k = index.y;
	return ((n - 1) * (n - 1) + k * k) / std::max((n + 1) * (n + 1) + k * k, 1e-9);
}

} // namespace

void spkOctaneSceneT::stack(const Element* node, MaterialData& m, bool layered, int depth)
{
	struct Layer
	{
		const Element* top = nullptr;
		const Element* mask = nullptr;
		const Element* enabled = nullptr;
	};
	std::map<int, Layer> slots;
	for (const auto& pin : node->children)
	{
		const auto* name = pin->attribute("name");
		if (pin->name != "pin" || !name)
			continue;
		std::string key;
		for (char ch : *name)
			if (ch != ' ' && ch != '_')
				key += char(std::tolower(static_cast<unsigned char>(ch)));
		const auto digit = key.find_first_of("0123456789");
		if (digit == key.npos)
			continue;
		const auto prefix = key.substr(0, digit);
		if (layered ? prefix != "layer" : prefix != "material" && prefix != "mask" && prefix != "enabled")
			continue;
		char* end;
		const long index = std::strtol(key.c_str() + digit, &end, 10);
		auto& slot = slots[int(index)];
		const Element* target = follow(pinTarget(*pin));
		if (prefix == "mask" || std::strcmp(end, "mask") == 0)
			slot.mask = target;
		else if (prefix == "enabled" || std::strcmp(end, "enabled") == 0)
			slot.enabled = target;
		else if (!*end)
			slot.top = target;
	}

	const Element* base = layered ? input(node, "material1") : nullptr;
	std::vector<Layer> layers;
	for (auto [index, slot] : slots)
	{
		if (!slot.top || !flag(slot.enabled, true))
			continue;
		if (layered)
		{
			if (!flag(input(slot.top, "enabled"), true))
				continue;
			slot.mask = input(slot.top, "opacity");
		}
		else if (!base && layers.empty() && number(slot.mask, 1) == 1 && (!slot.mask || attr(slot.mask, "value")))
		{
			base = slot.top;
			continue;
		}
		layers.push_back(slot);
	}
	if (layers.empty())
	{
		if (base && base != node)
			translate(base, m, depth + 1);
		return;
	}
	uint32_t below = material(base);
	if (!base && !layered)
	{
		// A masked bottom material has no opaque backing.
		below = uint32_t(materials.size());
		auto& backing = *materials.emplace_back(std::make_unique<MaterialData>());
		spkInitMaterial(&backing.values);
		backing.name = m.name + " background";
		backing.values.opacity = 0;
		backing.values.transmission = 1;
		backing.values.ior = 1;
		backing.values.roughness = 0;
	}
	for (size_t i = 0; i < layers.size(); ++i)
	{
		const auto& layer = layers[i];
		const uint32_t top = material(layer.top);
		MaterialData* current = &m;
		if (i + 1 < layers.size())
		{
			current = materials.emplace_back(std::make_unique<MaterialData>()).get();
			spkInitMaterial(&current->values);
			current->name = m.name + " " + std::to_string(i + 1);
		}
		const int type = typeOf(*layer.top);
		current->values.mixFirst = top;
		current->values.mixSecond = below;
		current->values.mixLayer = type == kSpecularLayer ? SPK_LAYER_SPECULAR : type == kSheenLayer ? SPK_LAYER_SHEEN : SPK_LAYER_OPAQUE;
		current->set(SPK_PIN_MIX_AMOUNT, texture(layer.mask, *current, 1.0));
		current->values.mixAmount = std::clamp(current->values.mixAmount, 0.0f, 1.0f);
		below = uint32_t(materials.size() - 1);
	}
}

void spkOctaneSceneT::translate(const Element* node, MaterialData& m, int depth)
{
	if (depth > 64)
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "circular material connection");
	const int type = typeOf(*node);
	auto pin = [&](spkPin target, const char* name, double fallback) { m.set(target, texture(input(node, name), m, fallback)); };
	auto surface = [&] {
		pin(SPK_PIN_OPACITY, "opacity", 1.0);
		if (const Element* bump = input(node, "bump"))
		{
			const Value v = texture(bump, m, 0.0);
			if (v.linked)
			{
				m.values.normalScale = float(number(input(node, "bumpHeight"), 0.01));
				m.set(SPK_PIN_BUMP, v);
			}
		}
		if (const Element* normal = input(node, "normal"))
		{
			const Value v = texture(normal, m, 0.5);
			if (v.linked)
			{
				m.values.normalScale = 1.0f;
				m.set(SPK_PIN_NORMAL, v);
			}
		}
	};
	auto film = [&] {
		const Value width = texture(input(node, "filmwidth"), m, 0.0);
		m.set(SPK_PIN_FILM_THICKNESS, m.combine(SPK_NODE_MULTIPLY, width, Value::constant(1000.0)));     // micrometres
		m.values.filmIor = float(number(input(node, "filmindex"), 1.45));
	};
	auto black = [](float (&c)[3]) { c[0] = c[1] = c[2] = 0.0f; };

	displacement(input(node, "displacement"), m);
	if (type == kUniversal)
	{
		// Transmission types: specular, diffuse, thin wall, thin wall (diffuse).
		const int mode = std::clamp(int(number(input(node, "transmissionType"), 0)), 0, 3);
		const Value albedo = texture(input(node, "albedo"), m, 0.7);
		m.set(SPK_PIN_BASE_COLOR, albedo);
		pin(SPK_PIN_METALLIC, "metallic", 0.0);
		pin(SPK_PIN_SPECULAR, "specular", 1.0);
		pin(SPK_PIN_ROUGHNESS, "roughness", 0.0632);
		pin(SPK_PIN_ANISOTROPY, "anisotropy", 0.0);
		const Value turn = texture(input(node, "rotation"), m, 0.0);
		m.set(SPK_PIN_ROTATION, turn.linked ? turn : Value::constant(turn.c[0] * 2 * 3.14159265));
		const Value transmission = texture(input(node, "transmission"), m, 0.0);
		const float peak = std::max({ transmission.c[0], transmission.c[1], transmission.c[2] });
		if (mode % 2 == 1)
		{
			// A full metal has no body, and its colour must stay as it is.
			if (m.linked(SPK_PIN_METALLIC) || m.values.metallic < 1.0f)
				setBody(m, albedo, transmission);
		}
		else if (transmission.linked)
			m.set(SPK_PIN_TRANSMISSION, transmission);
		else if (peak > 0)
		{
			m.values.transmission = std::min(peak, 1.0f);
			const bool tinted = std::min({ transmission.c[0], transmission.c[1], transmission.c[2] }) < peak * 0.999f;
			const bool noBody = !albedo.linked && std::max({ albedo.c[0], albedo.c[1], albedo.c[2] }) < 1e-4f;
			if (peak > 0.999f || noBody)
			{
				// Nothing diffuse is left, so the base colour is free to tint the refraction.
				m.values.transmission = 1.0f;
				m.set(SPK_PIN_BASE_COLOR, transmission);
				m.values.flags |= SPK_MATERIAL_TINT;
			}
			else if (tinted)
				warn("the colour of partial transmission is read as grey");
		}
		if (mode >= 2)
			m.values.flags |= SPK_MATERIAL_THIN_WALL;
		pin(SPK_PIN_COAT, "coating", 0.0);
		pin(SPK_PIN_COAT_ROUGHNESS, "coatingRoughness", 0.0632);
		pin(SPK_PIN_SHEEN, "sheen", 0.0);
		pin(SPK_PIN_SHEEN_ROUGHNESS, "sheenRoughness", 0.2);
		// "index" and its siblings describe metals; the dielectric has the fourth.
		m.values.ior = float(std::max(number(input(node, "index4"), 1.5), 1.0001));
		m.values.coatIor = float(std::max(number(input(node, "coatingIndex"), 1.5), 1.0001));
		if (m.linked(SPK_PIN_METALLIC) || m.values.metallic > 0)
		{
			// Modes: colour, colour with an index for the edge, one index per colour.
			if (int(number(input(node, "metallicMode"), 0)) == 2)
			{
				const Vec none{ 0, 0, 0 };
				m.set(SPK_PIN_BASE_COLOR, Value::constant(metalReflectance(vec(input(node, "index"), none)), metalReflectance(vec(input(node, "index2"), none)),
					metalReflectance(vec(input(node, "index3"), none))));
			}
			const Vec edge = vec(input(node, "edgeTint"), { 1, 1, 1 });
			if (std::min({ edge.x, edge.y, edge.z }) < 0.999)
				warn("the edge tint of metals is not supported");
		}
		m.values.dispersion = dispersion(node, m.values.ior);
		film();
		medium(input(node, "medium"), m);
		emission(input(node, "emission"), m);
		surface();
		return;
	}
	switch (type)
	{
		case kDiffuse:
		{
			setBody(m, texture(input(node, "diffuse"), m, 0.7), texture(input(node, "transmission"), m, 0.0));
			black(m.values.specular);
			m.values.ior = 1.0f;
			medium(input(node, "medium"), m);
			emission(input(node, "emission"), m);
			surface();
			return;
		}
		case kGlossy:
		{
			const double index = number(input(node, "index"), 1.3);
			pin(SPK_PIN_ROUGHNESS, "roughness", 0.0);
			pin(SPK_PIN_ANISOTROPY, "anisotropy", 0.0);
			pin(SPK_PIN_SHEEN, "sheen", 0.0);
			pin(SPK_PIN_SHEEN_ROUGHNESS, "sheenRoughness", 0.2);
			film();
			surface();
			const Value diffuse = texture(input(node, "diffuse"), m, 0.7), specular = texture(input(node, "specular"), m, 1.0);
			if (index < 1.001)
			{
				// An index of one switches Fresnel off: a mirror tinted by the specular colour.
				m.values.metallic = 1.0f;
				m.set(SPK_PIN_BASE_COLOR, specular);
				return;
			}
			m.values.ior = float(index);
			m.set(SPK_PIN_BASE_COLOR, diffuse);
			m.set(SPK_PIN_SPECULAR, specular);
			return;
		}
		case kMetallic:
		{
			m.values.metallic = 1.0f;
			pin(SPK_PIN_BASE_COLOR, "specular", 1.0);
			pin(SPK_PIN_ROUGHNESS, "roughness", 0.0632);
			pin(SPK_PIN_ANISOTROPY, "anisotropy", 0.0);
			const Value turn = texture(input(node, "rotation"), m, 0.0);
			m.set(SPK_PIN_ROTATION, turn.linked ? turn : Value::constant(turn.c[0] * 2 * 3.14159265));
			pin(SPK_PIN_SHEEN, "sheen", 0.0);
			pin(SPK_PIN_SHEEN_ROUGHNESS, "sheenRoughness", 0.2);
			if (int(number(input(node, "metallicMode"), 0)) == 2)
			{
				const Vec none{ 0, 0, 0 };
				m.set(SPK_PIN_BASE_COLOR, Value::constant(metalReflectance(vec(input(node, "index"), none)), metalReflectance(vec(input(node, "index2"), none)),
					metalReflectance(vec(input(node, "index3"), none))));
			}
			film();
			surface();
			return;
		}
		case kSpecular:
		{
			m.values.transmission = 1.0f;
			m.values.ior = float(std::max(number(input(node, "index"), 1.3), 1.0001));
			m.values.dispersion = dispersion(node, m.values.ior);
			m.values.flags |= SPK_MATERIAL_TINT | (flag(input(node, "thinWall"), false) ? SPK_MATERIAL_THIN_WALL : 0u);
			pin(SPK_PIN_BASE_COLOR, "transmission", 1.0);
			pin(SPK_PIN_SPECULAR, "reflection", 1.0);
			pin(SPK_PIN_ROUGHNESS, "roughness", 0.0);
			film();
			medium(input(node, "medium"), m);
			surface();
			return;
		}
		case kMix:
		{
			const Element* first = input(node, "material1");
			const Element* second = input(node, "material2");
			if (!first || !second)
			{
				if (first || second)
					translate(first ? first : second, m, depth + 1);
				return;
			}
			m.values.mixFirst = material(first);
			m.values.mixSecond = material(second);
			const Value amount = texture(input(node, "amount"), m, 0.5);       // one selects the first material
			m.values.mixAmount = std::clamp(amount.c[0], 0.0f, 1.0f);
			if (amount.linked)
				m.links.push_back({ SPK_PIN_MIX_AMOUNT, amount.node });
			return;
		}
		case kHair:
		{
			m.values.kind = SPK_KIND_HAIR;
			pin(SPK_PIN_BASE_COLOR, "albedo", 0.7);
			pin(SPK_PIN_SPECULAR, "specular", 1);
			if (number(input(node, "hairMode"), 0) == 1)
			{
				pin(SPK_PIN_MELANIN, "hairMelanin", 0.5);
				pin(SPK_PIN_PHEOMELANIN, "hairPheomelanin", 0);
			}
			else
				m.values.melanin = m.values.pheomelanin = -1;
			pin(SPK_PIN_ROUGHNESS, "roughness", 0.3);
			pin(SPK_PIN_AZIMUTHAL_ROUGHNESS, "roughnessV", 0.3);
			pin(SPK_PIN_IOR, "index", 1.55);
			m.set(SPK_PIN_CUTICLE_TILT, m.combine(SPK_NODE_MULTIPLY, texture(input(node, "offset"), m, 2), Value::constant(3.14159265 / 180)));
			emission(input(node, "emission"), m);
			surface();
			return;
		}
		case kToon:
			m.values.kind = SPK_KIND_TOON;
			pin(SPK_PIN_BASE_COLOR, "diffuse", 0.7);
			pin(SPK_PIN_SPECULAR, "specular", 1);
			pin(SPK_PIN_ROUGHNESS, "roughness", 0.2);
			pin(SPK_PIN_OUTLINE_COLOR, "outlineColor", 0);
			pin(SPK_PIN_OUTLINE_THICKNESS, "width", 0);
			m.values.toonLights = number(input(node, "toonLightMode"), 0) == 0;
			surface();
			return;
		case kClipping:
			m.values.kind = SPK_KIND_CLIPPING;
			m.values.priority = int32_t(std::clamp(number(input(node, "priority"), 100), -2147483648.0, 2147483647.0));
			if (const Element* cut = input(node, "intersectionMaterial"); cut && flag(input(node, "shadingEnabled"), true))
				m.values.mixFirst = material(cut);
			return;
		case kShadowCatcher:
			m.values.kind = SPK_KIND_SHADOW_CATCHER;
			surface();
			return;
		case kNull:
			m.values.transmission = 1;
			m.values.ior = 1;
			m.values.roughness = 0;
			if (const Element* volume = input(node, "medium"))
			{
				medium(volume, m);
				surface();
			}
			else
				m.values.opacity = 0;
			return;
		case kComposite:
		case kLayered:
			stack(node, m, type == kLayered, depth);
			return;
		case kSpecularLayer:
		case kSheenLayer:
		case kDiffuseLayer:
		case kMetallicLayer:
		{
			const bool sheen = type == kSheenLayer;
			pin(SPK_PIN_BASE_COLOR, sheen ? "sheen" : type == kDiffuseLayer ? "diffuse" : "specular", 1);
			if (type == kSpecularLayer)
			{
				m.set(SPK_PIN_SPECULAR, m.get(SPK_PIN_BASE_COLOR));
				pin(SPK_PIN_IOR, "index", 1.5);
			}
			if (type == kMetallicLayer)
				m.values.metallic = 1;
			pin(sheen ? SPK_PIN_SHEEN_ROUGHNESS : SPK_PIN_ROUGHNESS, sheen ? "sheenRoughness" : "roughness", 0.2);
			return;
		}
		case kStandardSurface:
		{
			auto weighted = [&](spkPin target, const char* tint, const char* weight, double fallback) {
				const Value color = texture(input(node, tint), m, 1);
				const Value scale = texture(input(node, weight), m, fallback);
				m.set(target, m.combine(SPK_NODE_MULTIPLY, color, scale));
			};
			weighted(SPK_PIN_BASE_COLOR, "baseColor", "base", 1);
			weighted(SPK_PIN_SPECULAR, "specularColor", "specular", 1);
			weighted(SPK_PIN_SHEEN, "sheenColor", "sheen", 0);
			weighted(SPK_PIN_EMISSION, "emissionColor", "emissionWeight", 0);
			if (m.linked(SPK_PIN_EMISSION))
				std::fill_n(m.values.emission, 3, 1.0f);
			pin(SPK_PIN_TRANSMISSION, "transmission", 0);
			pin(SPK_PIN_TRANSMISSION_COLOR, "transmissionColor", 1);
			m.values.transmissionDepth = float(number(input(node, "transmissionDepth"), 0));
			pin(SPK_PIN_COAT, "coating", 0);
			pin(SPK_PIN_COAT_COLOR, "coatingColor", 1);
			pin(SPK_PIN_COAT_IOR, "coatingIor", 1.5);
			pin(SPK_PIN_COAT_ROUGHNESS, "coatingRoughness", 0.1);
			pin(SPK_PIN_SHEEN_ROUGHNESS, "sheenRoughness", 0.2);
			pin(SPK_PIN_METALLIC, "metallic", 0);
			pin(SPK_PIN_IOR, "ior", 1.5);
			pin(SPK_PIN_ROUGHNESS, "roughness", 0.2);
			pin(SPK_PIN_ANISOTROPY, "anisotropyTexture", 0);
			const Value turn = texture(input(node, "rotation"), m, 0);
			m.set(SPK_PIN_ROTATION, turn.linked ? turn : Value::constant(turn.c[0] * 6.2831853));
			if (flag(input(node, "thinWall"), false))
				m.values.flags |= SPK_MATERIAL_THIN_WALL;
			film();
			m.values.filmIor = float(number(input(node, "filmIor"), m.values.filmIor));
			medium(input(node, "medium"), m);
			emission(input(node, "emission"), m);
			surface();
			return;
		}
		case kPortal:
			m.values.kind = SPK_KIND_PORTAL;
			return;
		default:
			warn("material node type " + std::to_string(type) + " was replaced by grey");
	}
}

// ---- Camera and environment --------------------------------------------------------------------

void spkOctaneSceneT::readView(const Element& target)
{
	view = {};
	spkInitPostSettings(&view.post);
	spkInitDaylight(&view.daylight);
	view.environmentImage = SPK_NONE;
	view.width = 1024;
	view.height = 512;
	view.samples = 256;
	view.maxDepth = 8;

	const Element* resolution = input(input(&target, "filmSettings"), "resolution");
	if (resolution)
	{
		const Vec size = vec(resolution, { 1024, 512, 0 });
		view.width = uint32_t(std::clamp(size.x, 1.0, 32768.0));
		view.height = uint32_t(std::clamp(size.y, 1.0, 32768.0));
	}
	if (const Element* kernel = input(&target, "kernel"))
	{
		const int type = typeOf(*kernel);
		view.kernel = type == 24 ? SPK_OCTANE_KERNEL_DIRECT : type == kPathTracing ? SPK_OCTANE_KERNEL_PATH_TRACING
			: type == 26 ? SPK_OCTANE_KERNEL_INFO : SPK_OCTANE_KERNEL_OTHER;
		view.samples = uint32_t(std::clamp(number(input(kernel, "maxsamples"), 256), 1.0, 1e6));
		const double depth = std::max({ number(input(kernel, "maxDiffuseDepth"), 8), number(input(kernel, "maxGlossyDepth"), 8),
			number(input(kernel, "diffusedepth"), 0), number(input(kernel, "glossydepth"), 0) });
		view.maxDepth = uint32_t(std::clamp(depth, 1.0, 1024.0));
	}

	if (const Element* camera = input(&target, "camera"))
	{
		if (typeOf(*camera) != kThinLens)
			warn("camera node type " + std::to_string(typeOf(*camera)) + " is read as a thin lens");
		const Vec p = vec(input(camera, "pos"), { 0, 1, 8 }), t = vec(input(camera, "target")), up = vec(input(camera, "up"), { 0, 1, 0 });
		auto normalize = [](Vec v) {
			const double l = std::max(std::hypot(v.x, v.y, v.z), 1e-12);
			return Vec{ v.x / l, v.y / l, v.z / l };
		};
		auto cross = [](const Vec& a, const Vec& b) { return Vec{ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; };
		const Vec direction{ t.x - p.x, t.y - p.y, t.z - p.z };
		const Vec f = normalize(direction), r = normalize(cross(f, up)), u = cross(r, f);
		auto store = [](const Vec& v, float (&out)[3]) {
			out[0] = float(v.x);
			out[1] = float(v.y);
			out[2] = float(v.z);
		};
		spkCamera& c = view.camera;
		store(p, c.position);
		store(r, c.right);
		store(u, c.up);
		store(f, c.forward);
		c.apertureTexture = SPK_NONE;
		const double distance = std::hypot(direction.x, direction.y, direction.z);
		if (flag(input(camera, "orthographic"), false))
		{
			c.projection = SPK_ORTHOGRAPHIC;
			c.horizontalFov = float(std::max(number(input(camera, "scale"), 10.0), 1e-6));
		}
		else
			c.horizontalFov = float(std::clamp(number(input(camera, "fov"), 45.0), 0.1, 179.0) * 3.14159265 / 180);
		const Vec shift = vec(input(camera, "lensShift"));
		c.shift[0] = float(2 * shift.x);
		c.shift[1] = float(2 * shift.y);
		const double pitch = f.x * up.x + f.y * up.y + f.z * up.z;
		if (c.projection == SPK_PERSPECTIVE && flag(input(camera, "perspectiveCorrection"), false) && std::abs(pitch) < 0.95)
		{
			// The film stays parallel to the up vector and slides instead of tilting.
			store(up, c.up);
			const Vec level = cross(up, r);
			store(level, c.forward);
			const double along = f.x * level.x + f.y * level.y + f.z * level.z;
			c.shift[1] += float(pitch / along / (std::tan(c.horizontalFov / 2.0) * view.height / view.width));
		}
		c.lensRadius = float(std::max(number(input(camera, "aperture"), 0.0), 0.0) * 0.01);     // centimetres
		c.focusDistance = float(flag(input(camera, "autofocus"), false) ? distance : std::max(number(input(camera, "focalDepth"), distance), 1e-4));
		c.apertureAspect = float(number(input(camera, "apertureAspectRatio"), 1.0));
		if (number(input(camera, "bokehRoundedness"), 1.0) < 0.5)
			c.bladeCount = uint32_t(std::clamp(number(input(camera, "bokehSidecount"), 6), 3.0, 100.0));
		c.bladeRotation = float(number(input(camera, "bokehRotation"), 0.0) * 3.14159265 / 180);
		view.hasCamera = 1;
	}

	const Element* environment = input(&target, "environment");
	MaterialData scratch;
	if (environment && typeOf(*environment) == kDaylight)
	{
		view.hasDaylight = 1;
		const Vec sun = vec(input(environment, "sundir"), { 0.4, 0.7, 0.5 });
		view.daylight.sunDirection[0] = float(sun.x);
		view.daylight.sunDirection[1] = float(sun.y);
		view.daylight.sunDirection[2] = float(sun.z);
		view.daylight.turbidity = float(number(input(environment, "turbidity"), 2.2) / 2.2);
		view.daylight.power = float(number(input(environment, "power"), 1.0));
		view.daylight.sunIntensity = float(number(input(environment, "sunIntensity"), 1.0));
		view.daylight.sunSize = float(number(input(environment, "sun_size"), 1.0));
	}
	else if (environment && input(environment, "texture"))
	{
		if (typeOf(*environment) != kTextureEnvironment)
			warn("environment node type " + std::to_string(typeOf(*environment)) + " is read as a texture environment");
		const double power = number(input(environment, "power"), 1.0);
		const Element* source = input(environment, "texture");
		const int type = typeOf(*source);
		if (type == kImage || type == kGreyImage || type == kAlphaImage)
		{
			view.environmentImage = image(source);
			const double scale = power * number(input(source, "power"), 1.0);
			std::fill(view.environmentColor, view.environmentColor + 3, float(scale));
			const Matrix t = transform(input(input(source, "projection"), "transform"));
			view.environmentRotation = float(std::atan2(t.m[2], t.m[0]));
		}
		else
		{
			const Value v = texture(source, scratch, 1.0);
			if (v.linked)
				warn("procedural environments are read as grey");
			for (int i = 0; i < 3; ++i)
				view.environmentColor[i] = float((v.linked ? 0.5 : v.c[i]) * power);
		}
	}

	if (const Element* post = input(&target, "postproc"); post && flag(input(post, "on_off"), false))
	{
		view.post.bloom = float(std::clamp(number(input(post, "bloom_power"), 0.0) * 0.01, 0.0, 1.0));
		view.post.glare = float(std::clamp(number(input(post, "glare_power"), 0.0) * 0.01, 0.0, 1.0));
		view.post.glareRays = uint32_t(std::clamp(number(input(post, "glare_ray_amount"), 6), 1.0, 8.0));
		view.post.glareAngle = float(number(input(post, "glare_angle"), 0.0) * 3.14159265 / 180);
	}
	if (const Element* imager = input(&target, "imager"))
	{
		const Vec white = vec(input(imager, "white_balance"), { 1, 1, 1 });
		view.post.whiteBalance[0] = float(std::max(white.x, 1e-3));
		view.post.whiteBalance[1] = float(std::max(white.y, 1e-3));
		view.post.whiteBalance[2] = float(std::max(white.z, 1e-3));
		view.post.exposure = float(std::max(number(input(imager, "exposure"), 1.0), 0.0));
		view.post.vignetting = float(std::clamp(number(input(imager, "vignetting"), 0.0), 0.0, 1.0));
		view.post.highlightCompression = float(std::clamp(number(input(imager, "highlightCompression"), 0.0), 0.0, 1.0));
		view.post.saturation = float(std::max(number(input(imager, "saturation"), 1.0), 0.0));
	}
}

// ---- Export ------------------------------------------------------------------------------------

namespace spektra
{
namespace
{

class Exporter
{
public:
	explicit Exporter(const spkOctaneExport& source) : s_(source) { }

	std::vector<uint8_t> graph(const std::vector<std::string>& meshFiles)
	{
		root_.name = "OCS2";
		root_.set("version", "14010002");
		Element& top = root_.add("graph").set("id", next()).set("type", "4").set("name", "Root");
		std::vector<std::string> meshNodes;
		Element& target = node(top, kRenderTarget, "Render target");
		Element& group = node(input(target, "mesh"), kGroup, "Scene");
		attribute(group, "pin_count", kAttrInt, std::to_string(s_.instanceCount));
		std::map<std::pair<uint32_t, uint32_t>, std::string> meshes;
		materialIds_.assign(s_.materialCount, "");
		for (uint32_t i = 0; i < s_.instanceCount; ++i)
		{
			const spkOctaneInstance& instance = s_.instances[i];
			Element& place = node(group.add("pin").set("name", "Input " + std::to_string(i + 1)), kPlacement, "Placement");
			transform(input(place, "transform"), instance.transform);
			Element* below = &input(place, "geometry");
			if (instance.hidden)
			{
				Element& map = node(*below, kObjectLayerMap, "Object layer map");
				below = &input(map, "geometry");
				Element& layer = node(input(map, "").set("dynamicType", "17"), kObjectLayer, "Object layer");
				boolean(layer, "camera_visibility", (instance.hidden & SPK_VISIBLE_CAMERA) == 0);
				boolean(layer, "shadow_visibility", (instance.hidden & SPK_VISIBLE_SHADOW) == 0);
			}
			Element& geometry = *below;
			std::string& known = meshes[{ instance.mesh, instance.materialOffset }];
			if (!known.empty())
			{
				geometry.set("connect", known);
				continue;
			}
			Element& mesh = node(geometry, kMesh, s_.meshNames ? s_.meshNames[instance.mesh] : "Mesh");
			known = *mesh.attribute("id");
			attribute(mesh, "filename", kAttrFilename, meshFiles[instance.mesh]);
			attribute(mesh, "scaleUnitType", kAttrInt, "4");
			for (uint32_t slot = 0; slot < slotCount(instance.mesh); ++slot)
			{
				Element& pin = mesh.add("pin").set("name", "slot" + std::to_string(slot));
				materialPin(pin, s_.materialTable[instance.materialOffset + slot]);
			}
		}
		view(target);
		const std::string text = xml::write(root_);
		return { text.begin(), text.end() };
	}

	uint32_t slotCount(uint32_t mesh) const
	{
		const spkMeshDesc& m = s_.meshes[mesh];
		return m.materialSlots ? *std::max_element(m.materialSlots, m.materialSlots + m.triangleCount) + 1 : 1;
	}

private:
	std::string next() { return std::to_string(++id_); }
	static std::string text(double v)
	{
		char buffer[40];
		std::snprintf(buffer, sizeof(buffer), "%.9g", v);
		return buffer;
	}
	Element& node(Element& parent, int type, const char* name = nullptr)
	{
		Element& e = parent.add("node").set("id", next()).set("type", std::to_string(type));
		if (name)
			e.set("name", name);
		return e;
	}
	static Element& input(Element& parent, const char* name) { return parent.add("pin").set("name", name); }
	static void attribute(Element& e, const char* name, const char* type, std::string value)
	{
		e.add("attr").set("name", name).set("type", type).text = std::move(value);
	}
	void number(Element& e, const char* pin, double v) { attribute(node(input(e, pin), kFloat3), "value", kAttrFloat3, text(v) + " 0 0"); }
	void vector(Element& e, const char* pin, const float* v)
	{
		attribute(node(input(e, pin), kFloat3), "value", kAttrFloat3, text(v[0]) + " " + text(v[1]) + " " + text(v[2]));
	}
	void boolean(Element& e, const char* pin, bool v) { attribute(node(input(e, pin), kBool), "value", kAttrBool, v ? "1" : "0"); }
	void choice(Element& e, const char* pin, int v) { attribute(node(input(e, pin), kEnum), "value", kAttrInt, std::to_string(v)); }
	void integer(Element& e, const char* pin, int64_t v) { attribute(node(input(e, pin), kInt), "value", kAttrInt3, std::to_string(v) + " 0 0"); }
	void grey(Element& e, const char* pin, double v) { attribute(node(input(e, pin), kFloatTexture), "value", kAttrFloat, text(v)); }
	void color(Element& pin, const float* v)
	{
		attribute(node(pin, kRgbTexture), "value", kAttrFloat3, text(v[0]) + " " + text(v[1]) + " " + text(v[2]));
	}

	void transform(Element& pin, const float* t)
	{
		// Split into translation, scale, and rotation about Y, X, Z. Shear cannot be expressed.
		double s[3], r[3][3];
		for (int column = 0; column < 3; ++column)
		{
			s[column] = std::max(std::hypot(double(t[column]), double(t[4 + column]), double(t[8 + column])), 1e-20);
			for (int row = 0; row < 3; ++row)
				r[row][column] = t[row * 4 + column] / s[column];
		}
		const double determinant = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0])
			+ r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
		if (determinant < 0)
		{
			s[2] = -s[2];
			for (auto& row : r)
				row[2] = -row[2];
		}
		const double degrees = 180 / 3.14159265358979;
		const double x = std::asin(std::clamp(-r[1][2], -1.0, 1.0));
		const double y = std::atan2(r[0][2], r[2][2]), z = std::atan2(r[1][0], r[1][1]);
		Element& e = node(pin, kTransform);
		attribute(e, "rotationOrder", kAttrInt, "2");
		attribute(e, "rotation", kAttrFloat3, text(x * degrees) + " " + text(y * degrees) + " " + text(z * degrees));
		attribute(e, "scale", kAttrFloat3, text(s[0]) + " " + text(s[1]) + " " + text(s[2]));
		attribute(e, "translation", kAttrFloat3, text(t[3]) + " " + text(t[7]) + " " + text(t[11]));
	}

	// Writes a pin value: the linked graph node if it can be expressed, otherwise the constant.
	void value(Element& parent, const char* name, const spkMaterial& m, spkPin pin, const float* constant, int components)
	{
		Element& target = input(parent, name);
		if (m.graph)
			for (uint32_t i = 0; i < m.graph->linkCount; ++i)
				if (m.graph->links[i].pin == pin)
				{
					texture(target, *m.graph, m.graph->links[i].node, 0);
					return;
				}
		if (components == 3)
			color(target, constant);
		else
			attribute(node(target, kFloatTexture), "value", kAttrFloat, text(*constant));
	}

	void nodeInput(Element& parent, const char* name, const spkGraph& g, const spkNode& n, int index, int depth)
	{
		Element& target = input(parent, name);
		if (n.inputs[index].node != SPK_NONE)
			texture(target, g, n.inputs[index].node, depth + 1);
		else
			color(target, n.inputs[index].value);
	}

	// placement: scale xy, offset zw.
	void picture(Element& pin, uint32_t image, double power, bool invert, const float* placement, float rotation)
	{
		const spkOctaneImage& source = s_.images[image];
		const float* u = placement;
		Element& e = node(pin, kImage);
		attribute(e, "filename", kAttrFilename, std::string("assets\\") + source.name);
		grey(e, "power", power);
		number(e, "gamma", source.linear ? 1.0 : 2.2);
		boolean(e, "invert", invert);
		imageTransform(e, u, rotation);
		if (source.wrap != SPK_WRAP_REPEAT)
			for (const char* side : { "borderModeU", "borderModeV" })
				choice(e, side, source.wrap == SPK_WRAP_MIRROR ? 4 : source.wrap == SPK_WRAP_CLAMP ? 3 : 1);
	}

	void imageTransform(Element& e, const float* u, float rotation)
	{
		Element& t = node(input(e, "transform"), kTransform);
		const double sx = 1.0 / (std::abs(u[0]) > 1e-9 ? u[0] : 1.0f), sy = 1.0 / (std::abs(u[1]) > 1e-9 ? u[1] : 1.0f);
		attribute(t, "rotationOrder", kAttrInt, "2");
		attribute(t, "rotation", kAttrFloat3, "0 0 " + text(-rotation * 180 / 3.14159265));
		attribute(t, "scale", kAttrFloat3, text(sx) + " " + text(sy) + " 1");
		attribute(t, "translation", kAttrFloat3, text(0.5 - (u[2] + 0.5) * sx) + " " + text((u[3] + 0.5) * sy - 0.5) + " 0");
		node(input(e, "projection"), kMeshUv);
	}

	void displacement(Element& parent, uint32_t id)
	{
		if (!s_.displacements || s_.displacements[id].image >= s_.imageCount)
			return;
		const spkOctaneDisplacement& d = s_.displacements[id];
		Element& e = node(input(parent, "displacement"), kDisplacement);
		const float placement[4] = { d.scale[0], d.scale[1], d.offset[0], d.offset[1] };
		picture(input(e, "texture"), d.image, 1.0, d.invert != 0, placement, d.rotation);
		number(e, "black_level", d.midLevel);
		int level = 8;
		while (level < 13 && (1u << level) < d.levelOfDetail)
			++level;
		choice(e, "levelOfDetail", level);
		number(e, "amount", d.height);
		choice(e, "displacementDirection", 1);          // along the vertex normal
	}

	void emitter(Element& parent, const spkMaterial& m)
	{
		// Power per area, see spreadEmission().
		Element& light = node(input(parent, "emission"), kTextureEmission);
		const float peak = std::max({ m.emission[0], m.emission[1], m.emission[2] });
		const float tint[3] = { m.emission[0] / peak, m.emission[1] / peak, m.emission[2] / peak };
		value(light, "efficiency or texture", m, SPK_PIN_EMISSION, tint, 3);
		number(light, "power", peak * 3.14159265);
		boolean(light, "surfaceBrightness", true);
		boolean(light, "transparentEmission", (m.flags & SPK_MATERIAL_EMIT_TRANSPARENT) != 0);
		boolean(light, "doubleSided", (m.flags & SPK_MATERIAL_EMIT_FRONT) == 0);
	}

	// The engine counts nanometres, Octane micrometres.
	void filmWidth(Element& e, const spkMaterial& m)
	{
		if (!isLinked(m, { SPK_PIN_FILM_THICKNESS }))
		{
			grey(e, "filmwidth", m.filmThickness / 1000.0);
			return;
		}
		Element& product = node(input(e, "filmwidth"), kMultiplyTexture);
		value(product, "texture1", m, SPK_PIN_FILM_THICKNESS, &m.filmThickness, 1);
		grey(product, "texture2", 0.001);
	}

	static bool isLinked(const spkMaterial& m, std::initializer_list<spkPin> pins)
	{
		for (uint32_t i = 0; m.graph && i < m.graph->linkCount; ++i)
			if (std::find(pins.begin(), pins.end(), m.graph->links[i].pin) != pins.end())
				return true;
		return false;
	}

	// The inverse of setBody(). Textures are scaled by a multiplication.
	void body(Element& e, const char* name, const spkMaterial& m, spkPin pin, const float* v, float share)
	{
		if (share > 0.999f || !isLinked(m, { pin }))
		{
			const float scaled[3] = { v[0] * share, v[1] * share, v[2] * share };
			value(e, name, m, pin, scaled, 3);
			return;
		}
		Element& product = node(input(e, name), kMultiplyTexture);
		value(product, "texture1", m, pin, v, 3);
		grey(product, "texture2", share);
	}

	void universal(Element& e, const spkMaterial& m)
	{
		const bool wall = (m.flags & SPK_MATERIAL_THIN_WALL) != 0;
		const bool refracts = m.transmission > 0 || isLinked(m, { SPK_PIN_TRANSMISSION });
		if (refracts)
		{
			if (m.flags & SPK_MATERIAL_TINT && !isLinked(m, { SPK_PIN_TRANSMISSION }))
			{
				const float tint[3] = { m.baseColor[0] * m.transmission, m.baseColor[1] * m.transmission, m.baseColor[2] * m.transmission };
				value(e, "transmission", m, SPK_PIN_BASE_COLOR, tint, 3);
			}
			else
				value(e, "transmission", m, SPK_PIN_TRANSMISSION, &m.transmission, 1);
		}
		else if (m.diffuseTransmission > 0)
			body(e, "transmission", m, SPK_PIN_DIFFUSE_TRANSMISSION_COLOR, m.diffuseTransmissionColor, m.diffuseTransmission);
		choice(e, "transmissionType", (wall ? 2 : 0) + (!refracts && m.diffuseTransmission > 0 ? 1 : 0));
		body(e, "albedo", m, SPK_PIN_BASE_COLOR, m.baseColor, refracts || m.metallic > 0 ? 1.0f : 1.0f - m.diffuseTransmission);
		value(e, "metallic", m, SPK_PIN_METALLIC, &m.metallic, 1);
		value(e, "specular", m, SPK_PIN_SPECULAR, m.ior <= 1.0002f ? std::array<float, 3>{}.data() : m.specular, 3);
		value(e, "roughness", m, SPK_PIN_ROUGHNESS, &m.roughness, 1);
		number(e, "anisotropy", m.anisotropy);
		const float turns = m.rotation / 6.2831853f;
		value(e, "rotation", m, SPK_PIN_ROTATION, &turns, 1);
		number(e, "index4", std::max(m.ior, 1.0001f));
		choice(e, "metallicMode", 0);
		const float coat[3] = { m.coat, m.coat, m.coat };
		value(e, "coating", m, SPK_PIN_COAT, coat, 3);
		value(e, "coatingRoughness", m, SPK_PIN_COAT_ROUGHNESS, &m.coatRoughness, 1);
		number(e, "coatingIndex", m.coatIor);
		value(e, "sheen", m, SPK_PIN_SHEEN, m.sheen, 3);
		value(e, "sheenRoughness", m, SPK_PIN_SHEEN_ROUGHNESS, &m.sheenRoughness, 1);
		number(e, "dispersion_coefficient_B", m.dispersion);
		choice(e, "dispersionMode", 2);
		if (m.emission[0] + m.emission[1] + m.emission[2] > 0)
			emitter(e, m);
	}

	void gradient(Element& pin, const spkGraph& g, const spkNode& n, int depth)
	{
		Element& e = node(pin, kGradient);
		attribute(e, "controlpoints", kAttrInt, std::to_string(n.stopCount));
		choice(e, "gradientInterpolationType", n.variant == 0 ? 2 : n.variant == 1 ? 3 : 1);
		nodeInput(e, "input", g, n, 0, depth);
		color(input(e, "min"), n.stops + 1);
		color(input(e, "max"), n.stops + (size_t(n.stopCount) - 1) * 4 + 1);
		for (uint32_t i = 0; i < n.stopCount; ++i)
		{
			const float* stop = n.stops + size_t(i) * 4;
			const std::string index = std::to_string(i + 1);
			Element& position = input(e, ("Position " + index).c_str()).set("dynamicType", "2");
			attribute(node(position, kFloat3), "value", kAttrFloat3, text(stop[0]) + " 0 0");
			color(input(e, ("Value " + index).c_str()).set("dynamicType", "5"), stop + 1);
		}
	}

	void texture(Element& pin, const spkGraph& g, uint32_t index, int depth)
	{
		const spkNode& n = g.nodes[index];
		const float neutral[3] = { 0.5f, 0.5f, 0.5f };
		if (depth > 64)
		{
			color(pin, neutral);
			return;
		}
		switch (n.type)
		{
			case SPK_NODE_CONSTANT:
				color(pin, n.inputs[0].value);
				return;
			case SPK_NODE_INSTANCE_HIGHLIGHT:
			{
				Element& e = node(pin, kInstanceHighlight);
				integer(e, "instanceId", n.variant);
				boolean(e, "swapInputs", (n.flags & SPK_NODE_INVERT_FLAG) != 0);
				nodeInput(e, "input1", g, n, 0, depth);
				nodeInput(e, "input2", g, n, 1, depth);
				return;
			}
			case SPK_NODE_VORONOI:
			{
				Element& e = node(pin, n.variant == 2 ? kContours : n.variant == 1 ? kNoise4D : kNoise);
				if (n.variant == 2)
				{
					number(e, "frequency", n.inputs[0].value[0]);
					boolean(e, "glossy", n.inputs[2].value[0] > 0.5f);
				}
				else
				{
					choice(e, "noiseType", n.variant == 1 ? 22 : 4);
					const float size = 1.0f / std::max(n.inputs[0].value[0], 1e-9f), scale[] = { size, size, size };
					vector(node(input(e, "transform"), kScaleTransform), "scale", scale);
				}
				if (n.variant != 0)
					number(e, "time", n.inputs[1].value[0]);
				return;
			}
			case SPK_NODE_C4D_NOISE:
			{
				Element& e = node(pin, kNoise4D);
				choice(e, "noiseType", int(n.variant));
				nodeInput(e, "power", g, n, 4, depth);
				const float* params = n.inputs[1].value;
				number(e, "octaves", params[0]);
				number(e, "lacunarity", params[1]);
				number(e, "gain", params[2]);
				number(e, "time", params[3]);
				const float* options = n.inputs[2].value;
				integer(e, "randomSeed", int64_t(options[0]));
				boolean(e, "absolute", options[1] > 0.5f);
				boolean(e, "use4d", options[2] > 0.5f);
				number(e, "sampleRadius", options[3]);
				float scale[3], translation[3];
				for (int i = 0; i < 3; ++i)
				{
					scale[i] = 1.0f / std::max(n.inputs[0].value[i], 1e-9f);
					translation[i] = -n.inputs[3].value[i] * scale[i];
				}
				Element& transform = node(input(e, "transform"), kTransform);
				attribute(transform, "scale", kAttrFloat3, text(scale[0]) + " " + text(scale[1]) + " " + text(scale[2]));
				attribute(transform, "translation", kAttrFloat3, text(translation[0]) + " " + text(translation[1]) + " " + text(translation[2]));
				if (n.space == 2)
					node(input(e, "projection"), kMeshUv);
				return;
			}
			case SPK_NODE_COSINE_MIX:
			{
				Element& e = node(pin, kCosineMix);
				nodeInput(e, "amount", g, n, 0, depth);
				nodeInput(e, "texture1", g, n, 1, depth);
				nodeInput(e, "texture2", g, n, 2, depth);
				return;
			}
			case SPK_NODE_RAY_SWITCH:
			{
				Element& e = node(pin, kRaySwitch);
				nodeInput(e, "texture", g, n, 0, depth);
				nodeInput(e, "texture1", g, n, 1, depth);
				nodeInput(e, "texture2", g, n, 2, depth);
				nodeInput(e, "texture3", g, n, 3, depth);
				nodeInput(e, "texture4", g, n, 4, depth);
				nodeInput(e, "texture5", g, n, 5, depth);
				nodeInput(e, "texture6", g, n, 6, depth);
				return;
			}
			case SPK_NODE_CHANNEL_PICK:
			{
				Element& e = node(pin, kChannelPick);
				nodeInput(e, "texture", g, n, 0, depth);
				choice(e, "colorChannel", int(n.inputs[1].value[0]));
				choice(e, "colorSpaceConversion", int(n.inputs[1].value[1]));
				return;
			}
			case SPK_NODE_CHANNEL_MERGE:
			{
				Element& e = node(pin, kChannelMerge);
				nodeInput(e, "texture1", g, n, 0, depth);
				nodeInput(e, "texture2", g, n, 1, depth);
				nodeInput(e, "texture3", g, n, 2, depth);
				choice(e, "colorSpaceConversion", int(n.inputs[3].value[0]));
				return;
			}
			case SPK_NODE_CHANNEL_INVERT:
			{
				Element& e = node(pin, kChannelInvert);
				nodeInput(e, "texture", g, n, 0, depth);
				boolean(e, "invert", n.inputs[1].value[0] > 0.5f);
				boolean(e, "invert1", n.inputs[1].value[1] > 0.5f);
				boolean(e, "invert2", n.inputs[1].value[2] > 0.5f);
				return;
			}
			case SPK_NODE_CURVATURE:
			{
				Element& e = node(pin, kCurvature);
				nodeInput(e, "dirtMap", g, n, 0, depth);
				number(e, "radius", n.inputs[1].value[0]);
				number(e, "strength", n.inputs[1].value[1]);
				number(e, "spread", n.inputs[1].value[2]);
				choice(e, "curvatureMode", int(n.inputs[1].value[3]));
				number(e, "tolerance", n.inputs[2].value[0]);
				number(e, "offset", n.inputs[2].value[1]);
				boolean(e, "invert_normal", n.inputs[2].value[2] > 0.5f);
				return;
			}
			case SPK_NODE_SINE_WAVE:
			{
				Element& e = node(pin, n.inputs[2].value[1] == 1 ? kTriangleWave : n.inputs[2].value[1] == 2 ? kSawWave : kSineWave);
				nodeInput(e, "offset", g, n, 0, depth);
				boolean(e, "circular", n.inputs[2].value[0] > 0.5f);
				imageTransform(e, n.inputs[1].value, n.inputs[2].value[2]);
				return;
			}
			case SPK_NODE_OUTPUT_TINT:
			{
				Element& e = node(pin, kImageAdjustment);
				nodeInput(e, "input", g, n, 0, depth);
				boolean(e, "brightnessAdjustmentEnabled", false);
				boolean(e, "clamp", false);
				boolean(e, "outputTintEnabled", true);
				nodeInput(e, "shadows", g, n, 1, depth);
				nodeInput(e, "midtones", g, n, 2, depth);
				nodeInput(e, "highlights", g, n, 3, depth);
				number(e, "midtoneLevel", n.inputs[4].value[0]);
				number(e, "strength", n.inputs[5].value[0]);
				return;
			}
			case SPK_NODE_IMAGE_ADJUSTMENT:
			{
				Element& e = node(pin, kImageAdjustment);
				nodeInput(e, "input", g, n, 0, depth);
				nodeInput(e, "tintColor", g, n, 1, depth);
				nodeInput(e, "hueRangeCenter", g, n, 2, depth);
				number(e, "strength", n.inputs[3].value[0]);
				boolean(e, "bypass", n.inputs[3].value[1] > 0.5f);
				boolean(e, "hueRangeEnabled", n.inputs[3].value[2] > 0.5f);
				number(e, "hueRangeWidth", n.inputs[3].value[3]);
				number(e, "brightness", n.inputs[4].value[0]);
				number(e, "contrast", n.inputs[4].value[1]);
				number(e, "lift", n.inputs[4].value[2]);
				number(e, "pivot", n.inputs[4].value[3]);
				number(e, "gamma", n.inputs[5].value[0]);
				number(e, "hueShift", n.inputs[5].value[1]);
				number(e, "saturation", n.inputs[5].value[2]);
				number(e, "tintStrength", n.inputs[5].value[3]);
				choice(e, "channelMappingRed", int(n.inputs[6].value[0]));
				choice(e, "channelMappingGreen", int(n.inputs[6].value[1]));
				choice(e, "channelMappingBlue", int(n.inputs[6].value[2]));
				number(e, "hueRangeSoftness", n.inputs[6].value[3]);
				number(e, "clampLow", n.inputs[7].value[0]);
				number(e, "clampHigh", n.inputs[7].value[1]);
				boolean(e, "inverseGamma", n.inputs[7].value[2] > 0.5f);
				boolean(e, "channelMappingEnabled", (n.flags & 1u) != 0);
				boolean(e, "brightnessAdjustmentEnabled", (n.flags & 2u) != 0);
				boolean(e, "colorAdjustmentEnabled", (n.flags & 4u) != 0);
				boolean(e, "clamp", (n.flags & 8u) != 0);
				boolean(e, "invert", n.inputs[7].value[3] > 0.5f);
				return;
			}
			case SPK_NODE_RIDGED_FRACTAL:
			{
				Element& e = node(pin, kRidgedFractal);
				nodeInput(e, "power", g, n, 0, depth);
				nodeInput(e, "offset", g, n, 1, depth);
				nodeInput(e, "lacunarity", g, n, 2, depth);
				integer(e, "octaves", int(n.inputs[4].value[0]));
				number(e, "omega", n.inputs[4].value[1]);
				imageTransform(e, n.inputs[3].value, n.inputs[4].value[2]);
				return;
			}
			case SPK_NODE_CHECKS:
			{
				Element& e = node(pin, kChecks);
				imageTransform(e, n.inputs[2].value, n.inputs[3].value[0]);
				return;
			}
			case SPK_NODE_POLYGON_SIDE:
			{
				Element& e = node(pin, kSide);
				boolean(e, "invert", n.inputs[0].value[0] < n.inputs[1].value[0]);
				return;
			}
			case SPK_NODE_W_COORDINATE:
			{
				Element& e = node(pin, kWCoord);
				number(e, "translation", n.inputs[0].value[0]);
				number(e, "scale", n.inputs[1].value[0]);
				choice(e, "borderModeWCoord", int(n.inputs[2].value[0]));
				boolean(e, "invert", (n.flags & SPK_NODE_INVERT_FLAG) != 0);
				return;
			}
			case SPK_NODE_IMAGE_TILES:
			{
				Element& e = node(pin, kImageTiles);
				const float* grid = n.inputs[5].value;
				attribute(e, "gridSize", kAttrInt2, text(grid[0]) + " " + text(grid[1]));
				std::string files;
				uint32_t cursor = 0;
				bool linear = false;
				if (n.firstTile > g.nodeCount || n.tileCount > g.nodeCount - n.firstTile)
					throw Error(SPK_ERROR_INVALID_ARGUMENT, "invalid image tile range");
				for (uint32_t i = 0; i < n.tileCount; ++i)
				{
					const spkNode& tile = g.nodes[n.firstTile + i];
					if (tile.texture >= s_.imageCount || tile.variant < cursor || tile.variant >= 4096 * 4096)
						continue;
					const auto& source = s_.images[tile.texture];
					files.append(tile.variant - cursor, ';');
					files += std::string("assets\\") + source.name;
					cursor = tile.variant;
					linear = source.linear != 0;
				}
				attribute(e, "filename", kAttrFilename, files);
				nodeInput(e, "emptyTileColor", g, n, 6, depth);
				nodeInput(e, "power", g, n, 0, depth);
				number(e, "gamma", linear ? 1.0 : 2.2);
				boolean(e, "invert", (n.flags & SPK_NODE_INVERT_FLAG) != 0);
				imageTransform(e, n.inputs[1].value, n.inputs[2].value[0]);
				return;
			}
			case SPK_NODE_IMAGE:
				if (n.texture >= s_.imageCount)
					break;
				picture(pin, n.texture, n.inputs[0].value[0], (n.flags & SPK_NODE_INVERT_FLAG) != 0, n.inputs[1].value, n.inputs[2].value[0]);
				return;
			case SPK_NODE_ADD:
			case SPK_NODE_SUBTRACT:
			{
				Element& e = node(pin, n.type == SPK_NODE_ADD ? kAdd : kSubtract);
				nodeInput(e, "texture1", g, n, 0, depth);
				nodeInput(e, "texture2", g, n, 1, depth);
				return;
			}
			case SPK_NODE_CLAMP:
			{
				Element& e = node(pin, kClamp);
				nodeInput(e, "input", g, n, 0, depth);
				nodeInput(e, "min", g, n, 1, depth);
				nodeInput(e, "max", g, n, 2, depth);
				return;
			}
			case SPK_NODE_INVERT:
				nodeInput(node(pin, kInvert), "texture", g, n, 0, depth);
				return;
			case SPK_NODE_GRADIENT:
				if (n.stopCount < 2 || !n.stops)
					break;
				gradient(pin, g, n, depth);
				return;
			case SPK_NODE_FALLOFF:
			{
				Element& e = node(pin, kFalloff);
				choice(e, "mode", n.variant == 0 ? 0 : n.variant == 2 ? 1 : 2);
				number(e, "normal", n.inputs[0].value[0]);
				number(e, "grazing", n.inputs[1].value[0]);
				number(e, "falloff index", n.inputs[2].value[0]);
				vector(e, "direction", n.inputs[3].value);
				return;
			}
			case SPK_NODE_RANDOM_COLOR:
				integer(node(pin, kRandomColor), "randomSeed", int64_t(n.inputs[0].value[0]));
				return;
			case SPK_NODE_MULTIPLY:
			{
				Element& e = node(pin, kMultiplyTexture);
				nodeInput(e, "texture1", g, n, 0, depth);
				nodeInput(e, "texture2", g, n, 1, depth);
				return;
			}
			case SPK_NODE_MIX:
			{
				Element& e = node(pin, kMixTexture);
				nodeInput(e, "amount", g, n, 0, depth);
				nodeInput(e, "texture1", g, n, 1, depth);
				nodeInput(e, "texture2", g, n, 2, depth);
				return;
			}
			case SPK_NODE_COLOR_CORRECTION:
			{
				Element& e = node(pin, kColorCorrection);
				nodeInput(e, "texture", g, n, 0, depth);
				grey(e, "brightness", n.inputs[1].value[0]);
				boolean(e, "invert", (n.flags & SPK_NODE_INVERT_FLAG) != 0);
				number(e, "hue", n.inputs[4].value[0] * 2);
				number(e, "saturation", n.inputs[5].value[0] * 100);
				number(e, "gamma", n.inputs[2].value[0]);
				number(e, "contrast", n.inputs[3].value[0] - 1);
				number(e, "gain", n.inputs[6].value[0]);
				return;
			}
			case SPK_NODE_DIRT:
			{
				Element& e = node(pin, kDirt);
				number(e, "strength", n.inputs[1].value[0]);
				number(e, "radius", n.inputs[0].value[0]);
				boolean(e, "invert_normal", (n.flags & SPK_NODE_INVERT_FLAG) != 0);
				return;
			}
			case SPK_NODE_NOISE:
			{
				Element& e = node(pin, n.variant == 5 ? kMarble : kNoise);
				if (n.variant == 5)
				{
					number(e, "offset", n.inputs[4].value[1]);
					number(e, "variance", n.inputs[5].value[0]);
				}
				grey(e, "power", 1.0);
				integer(e, "octaves", int64_t(n.inputs[1].value[0]));
				number(e, "omega", n.inputs[3].value[0]);
				Element& t = node(input(e, "transform"), kScaleTransform);
				const float s = 1.0f / std::max(n.inputs[0].value[0], 1e-9f), scale[3] = { s, s, s };
				vector(t, "scale", scale);
				return;
			}
			default:
				break;
		}
		color(pin, neutral);
	}

	// The first use of a material holds its node, later ones refer to it.
	void materialPin(Element& pin, uint32_t id)
	{
		if (!materialIds_[id].empty())
			pin.set("connect", materialIds_[id]);
		else
			material(pin, id);
	}

	void stack(Element& pin, uint32_t id, const char* name)
	{
		std::vector<uint32_t> layers;
		uint32_t base = id;
		bool layered = false;
		while (s_.materials[base].mixLayer != SPK_LAYER_NONE)
		{
			if (layers.size() >= s_.materialCount)
				throw Error(SPK_ERROR_INVALID_ARGUMENT, "circular layer stack");
			const auto& mix = s_.materials[base];
			layered |= mix.mixLayer != SPK_LAYER_OPAQUE;
			layers.push_back(base);
			base = mix.mixSecond;
		}
		Element& e = node(pin, layered ? kLayered : kComposite, name);
		materialIds_[id] = *e.attribute("id");
		attribute(e, layered ? "pin_count" : "materialCount", kAttrInt, std::to_string(layers.size() + !layered));
		displacement(e, id);
		if (layered)
			materialPin(input(e, "material1"), base);
		else
		{
			boolean(e, "Material 1 enabled", true);
			materialPin(input(e, "Material 1"), base);
			grey(e, "Material 1 mask", 1);
		}
		int index = layered ? 1 : 2;
		for (auto it = layers.rbegin(); it != layers.rend(); ++it)
		{
			const auto& mix = s_.materials[*it];
			const std::string slot = (layered ? "Layer " : "Material ") + std::to_string(index++);
			if (!layered)
			{
				boolean(e, (slot + " enabled").c_str(), true);
				materialPin(input(e, slot.c_str()), mix.mixFirst);
				value(e, (slot + " mask").c_str(), mix, SPK_PIN_MIX_AMOUNT, &mix.mixAmount, 1);
				continue;
			}
			const auto& top = s_.materials[mix.mixFirst];
			const bool sheen = mix.mixLayer == SPK_LAYER_SHEEN;
			const bool specular = mix.mixLayer == SPK_LAYER_SPECULAR;
			const int kind = sheen ? kSheenLayer : specular ? kSpecularLayer : top.metallic >= 0.5f ? kMetallicLayer : kDiffuseLayer;
			Element& layer = node(input(e, slot.c_str()), kind, s_.materialNames ? s_.materialNames[mix.mixFirst] : nullptr);
			boolean(layer, "enabled", true);
			value(layer, "opacity", mix, SPK_PIN_MIX_AMOUNT, &mix.mixAmount, 1);
			if (specular)
			{
				value(layer, "specular", top, SPK_PIN_SPECULAR, top.specular, 3);
				number(layer, "index", top.ior);
			}
			else
				value(layer, sheen ? "sheen" : kind == kMetallicLayer ? "specular" : "diffuse", top, SPK_PIN_BASE_COLOR, top.baseColor, 3);
			if (sheen)
				value(layer, "sheenRoughness", top, SPK_PIN_SHEEN_ROUGHNESS, &top.sheenRoughness, 1);
			else
				value(layer, "roughness", top, SPK_PIN_ROUGHNESS, &top.roughness, 1);
		}
	}

	void standard(Element& e, const spkMaterial& m)
	{
		grey(e, "base", 1);
		value(e, "baseColor", m, SPK_PIN_BASE_COLOR, m.baseColor, 3);
		grey(e, "specular", 1);
		value(e, "specularColor", m, SPK_PIN_SPECULAR, m.specular, 3);
		value(e, "roughness", m, SPK_PIN_ROUGHNESS, &m.roughness, 1);
		value(e, "ior", m, SPK_PIN_IOR, &m.ior, 1);
		value(e, "metallic", m, SPK_PIN_METALLIC, &m.metallic, 1);
		value(e, "anisotropyTexture", m, SPK_PIN_ANISOTROPY, &m.anisotropy, 1);
		const float turns = m.rotation / 6.2831853f;
		value(e, "rotation", m, SPK_PIN_ROTATION, &turns, 1);
		value(e, "transmission", m, SPK_PIN_TRANSMISSION, &m.transmission, 1);
		value(e, "transmissionColor", m, SPK_PIN_TRANSMISSION_COLOR, m.transmissionColor, 3);
		number(e, "transmissionDepth", m.transmissionDepth);
		value(e, "coating", m, SPK_PIN_COAT, &m.coat, 1);
		value(e, "coatingColor", m, SPK_PIN_COAT_COLOR, m.coatColor, 3);
		value(e, "coatingIor", m, SPK_PIN_COAT_IOR, &m.coatIor, 1);
		value(e, "coatingRoughness", m, SPK_PIN_COAT_ROUGHNESS, &m.coatRoughness, 1);
		grey(e, "sheen", 1);
		value(e, "sheenColor", m, SPK_PIN_SHEEN, m.sheen, 3);
		value(e, "sheenRoughness", m, SPK_PIN_SHEEN_ROUGHNESS, &m.sheenRoughness, 1);
		grey(e, "emissionWeight", 1);
		value(e, "emissionColor", m, SPK_PIN_EMISSION, m.emission, 3);
		boolean(e, "thinWall", (m.flags & SPK_MATERIAL_THIN_WALL) != 0);
	}

	void special(Element& e, const spkMaterial& m)
	{
		if (m.kind == SPK_KIND_CLIPPING)
		{
			boolean(e, "enabled", true);
			integer(e, "priority", m.priority);
			boolean(e, "shadingEnabled", m.mixFirst != SPK_NONE);
			if (m.mixFirst != SPK_NONE)
				materialPin(input(e, "intersectionMaterial"), m.mixFirst);
			return;
		}
		if (m.kind == SPK_KIND_PORTAL || m.kind == SPK_KIND_SHADOW_CATCHER)
		{
			boolean(e, "enabled", true);
			if (m.kind == SPK_KIND_SHADOW_CATCHER)
				value(e, "opacity", m, SPK_PIN_OPACITY, &m.opacity, 1);
			return;
		}
		const bool hair = m.kind == SPK_KIND_HAIR;
		value(e, hair ? "albedo" : "diffuse", m, SPK_PIN_BASE_COLOR, m.baseColor, 3);
		value(e, "specular", m, SPK_PIN_SPECULAR, m.specular, 3);
		value(e, "roughness", m, SPK_PIN_ROUGHNESS, &m.roughness, 1);
		value(e, "opacity", m, SPK_PIN_OPACITY, &m.opacity, 1);
		if (hair)
		{
			const bool pigment = m.melanin >= 0 || isLinked(m, { SPK_PIN_MELANIN, SPK_PIN_PHEOMELANIN });
			choice(e, "hairMode", pigment ? 1 : 0);
			if (pigment)
			{
				value(e, "hairMelanin", m, SPK_PIN_MELANIN, &m.melanin, 1);
				value(e, "hairPheomelanin", m, SPK_PIN_PHEOMELANIN, &m.pheomelanin, 1);
			}
			value(e, "roughnessV", m, SPK_PIN_AZIMUTHAL_ROUGHNESS, &m.azimuthalRoughness, 1);
			value(e, "index", m, SPK_PIN_IOR, &m.ior, 1);
			if (isLinked(m, { SPK_PIN_CUTICLE_TILT }))
			{
				Element& product = node(input(e, "offset"), kMultiplyTexture);
				value(product, "texture1", m, SPK_PIN_CUTICLE_TILT, &m.cuticleTilt, 1);
				grey(product, "texture2", 180 / 3.14159265);
			}
			else
				number(e, "offset", m.cuticleTilt * 180 / 3.14159265);
			if (m.emission[0] + m.emission[1] + m.emission[2] > 0)
				emitter(e, m);
		}
		else
		{
			choice(e, "toonLightMode", m.toonLights ? 0 : 1);
			value(e, "outlineColor", m, SPK_PIN_OUTLINE_COLOR, m.outlineColor, 3);
			value(e, "width", m, SPK_PIN_OUTLINE_THICKNESS, &m.outlineThickness, 1);
		}
	}

	void material(Element& pin, uint32_t id)
	{
		const spkMaterial& m = s_.materials[id];
		const char* name = s_.materialNames ? s_.materialNames[id] : "Material";
		if (m.kind != SPK_KIND_UNIVERSAL)
		{
			const int kind = m.kind == SPK_KIND_HAIR ? kHair : m.kind == SPK_KIND_TOON ? kToon :
				m.kind == SPK_KIND_CLIPPING ? kClipping : m.kind == SPK_KIND_PORTAL ? kPortal : kShadowCatcher;
			Element& e = node(pin, kind, name);
			materialIds_[id] = *e.attribute("id");
			special(e, m);
			displacement(e, id);
			return;
		}
		if (m.mixLayer != SPK_LAYER_NONE)
		{
			stack(pin, id, name);
			return;
		}
		if (m.mixFirst != SPK_NONE && m.mixSecond != SPK_NONE)
		{
			Element& e = node(pin, kMix, name);
			materialIds_[id] = *e.attribute("id");
			value(e, "amount", m, SPK_PIN_MIX_AMOUNT, &m.mixAmount, 1);
			displacement(e, id);
			materialPin(input(e, "material1"), m.mixFirst);
			materialPin(input(e, "material2"), m.mixSecond);
			return;
		}
		const bool emits = m.emission[0] + m.emission[1] + m.emission[2] > 0;
		const bool matte = m.specular[0] + m.specular[1] + m.specular[2] <= 0 || m.ior <= 1.0002f;
		// The classic materials as long as they hold everything, otherwise the universal one.
		auto partial = [](float v) { return v > 0.001f && v < 0.999f; };
		const bool layered = m.coat > 0 || partial(m.metallic) || partial(m.transmission) || (emits && !matte) || m.rotation != 0
			|| (m.transmission > 0.5f && m.sheen[0] + m.sheen[1] + m.sheen[2] > 0) || (!matte && m.diffuseTransmission > 0)
			|| (m.transmission <= 0.5f && !matte && (m.flags & SPK_MATERIAL_SCATTER))
			|| isLinked(m, { SPK_PIN_METALLIC, SPK_PIN_TRANSMISSION, SPK_PIN_COAT, SPK_PIN_ROTATION });
		const bool nullSurface = m.transmission == 1 && m.ior == 1 && m.roughness == 0
			&& (m.opacity == 0 || m.transmissionDepth > 0 || (m.flags & SPK_MATERIAL_SCATTER));
		const bool coloredCoat = m.coatColor[0] != 1 || m.coatColor[1] != 1 || m.coatColor[2] != 1;
		const bool coloredTransmission = m.transmissionColor[0] != 1 || m.transmissionColor[1] != 1 || m.transmissionColor[2] != 1;
		const bool useStandard = coloredCoat || (coloredTransmission && m.transmissionDepth == 0) || isLinked(m, { SPK_PIN_COAT_COLOR, SPK_PIN_TRANSMISSION_COLOR });
		const int type = nullSurface ? kNull : useStandard ? kStandardSurface : layered ? kUniversal : m.transmission > 0.5f ? kSpecular : emits || (matte && m.metallic < 0.5f) ? kDiffuse : kGlossy;
		Element& e = node(pin, type, name);
		materialIds_[id] = *e.attribute("id");
		if (type == kStandardSurface)
			standard(e, m);
		else if (type == kUniversal)
			universal(e, m);
		else if (type == kSpecular)
		{
			value(e, "reflection", m, SPK_PIN_SPECULAR, m.specular, 3);
			const float white[3] = { 1, 1, 1 };
			value(e, "transmission", m, SPK_PIN_BASE_COLOR, (m.flags & SPK_MATERIAL_TINT) ? m.baseColor : white, 3);
			value(e, "roughness", m, SPK_PIN_ROUGHNESS, &m.roughness, 1);
			number(e, "index", m.ior);
			number(e, "dispersion_coefficient_B", m.dispersion);
			choice(e, "dispersionMode", 2);
			boolean(e, "thinWall", (m.flags & SPK_MATERIAL_THIN_WALL) != 0);
		}
		else if (type == kDiffuse)
		{
			body(e, "diffuse", m, SPK_PIN_BASE_COLOR, m.baseColor, 1.0f - m.diffuseTransmission);
			value(e, "roughness", m, SPK_PIN_ROUGHNESS, &m.roughness, 1);
			if (m.diffuseTransmission > 0)
				body(e, "transmission", m, SPK_PIN_DIFFUSE_TRANSMISSION_COLOR, m.diffuseTransmissionColor, m.diffuseTransmission);
			if (emits)
				emitter(e, m);
		}
		else if (type == kGlossy)
		{
			const bool metal = m.metallic >= 0.5f;
			const float black[3] = {};
			if (metal)
			{
				color(input(e, "diffuse"), black);
				value(e, "specular", m, SPK_PIN_BASE_COLOR, m.baseColor, 3);
			}
			else
			{
				value(e, "diffuse", m, SPK_PIN_BASE_COLOR, m.baseColor, 3);
				value(e, "specular", m, SPK_PIN_SPECULAR, m.specular, 3);
			}
			value(e, "roughness", m, SPK_PIN_ROUGHNESS, &m.roughness, 1);
			value(e, "anisotropy", m, SPK_PIN_ANISOTROPY, &m.anisotropy, 1);
			value(e, "sheen", m, SPK_PIN_SHEEN, m.sheen, 3);
			value(e, "sheenRoughness", m, SPK_PIN_SHEEN_ROUGHNESS, &m.sheenRoughness, 1);
			number(e, "index", metal ? 1.0 : m.ior);
		}
		if (type != kDiffuse && type != kNull)
		{
			filmWidth(e, m);
			number(e, type == kStandardSurface ? "filmIor" : "filmindex", m.filmIor);
		}
		if ((m.flags & SPK_MATERIAL_SCATTER) && type != kGlossy)
		{
			Element& medium = node(input(e, "medium"), kScattering);
			float absorption[3], scattering[3];
			for (int i = 0; i < 3; ++i)
			{
				const float extinction = 1.0f / std::max(m.mediumRadius[i], 1e-6f);
				scattering[i] = extinction * m.mediumAlbedo[i];
				absorption[i] = extinction - scattering[i];
			}
			number(medium, "scale", 1.0);
			color(input(medium, "absorption"), absorption);
			color(input(medium, "scattering"), scattering);
			number(node(input(medium, "phase"), kPhase), "scattering_direction", m.mediumAnisotropy);
		}
		else if (type != kDiffuse && type != kGlossy && type != kStandardSurface && m.transmissionDepth > 0)
		{
			Element& medium = node(input(e, "medium"), kAbsorption);
			float absorption[3];
			for (int i = 0; i < 3; ++i)
				absorption[i] = -std::log(std::clamp(m.transmissionColor[i], 1e-4f, 1.0f));
			number(medium, "scale", 1.0 / m.transmissionDepth);
			color(input(medium, "absorption"), absorption);
		}
		value(e, "opacity", m, SPK_PIN_OPACITY, &m.opacity, 1);
		displacement(e, id);
		if (m.graph)
			for (uint32_t i = 0; i < m.graph->linkCount; ++i)
			{
				const spkPinLink& link = m.graph->links[i];
				if (link.pin == SPK_PIN_BUMP)
				{
					texture(input(e, "bump"), *m.graph, link.node, 0);
					number(e, "bumpHeight", m.normalScale);
				}
				else if (link.pin == SPK_PIN_NORMAL)
					texture(input(e, "normal"), *m.graph, link.node, 0);
			}
	}

	void view(Element& target)
	{
		if (!s_.view)
			return;
		const spkOctaneView& v = *s_.view;
		if (v.hasCamera)
		{
			const spkCamera& c = v.camera;
			Element& e = node(input(target, "camera"), kThinLens, "Camera");
			boolean(e, "orthographic", c.projection == SPK_ORTHOGRAPHIC);
			if (c.projection == SPK_ORTHOGRAPHIC)
				number(e, "scale", c.horizontalFov);
			else
				number(e, "fov", c.horizontalFov * 180 / 3.14159265);
			const float shift[3] = { c.shift[0] / 2, c.shift[1] / 2, 0 };
			vector(e, "lensShift", shift);
			boolean(e, "autofocus", false);
			number(e, "focalDepth", c.focusDistance);
			number(e, "aperture", c.lensRadius * 100);
			number(e, "apertureAspectRatio", c.apertureAspect > 0 ? c.apertureAspect : 1);
			const float distance = std::max(c.focusDistance, 1e-3f);
			const float aim[3] = { c.position[0] + c.forward[0] * distance, c.position[1] + c.forward[1] * distance, c.position[2] + c.forward[2] * distance };
			vector(e, "pos", c.position);
			vector(e, "target", aim);
			vector(e, "up", c.up);
		}
		if (v.hasDaylight)
		{
			Element& e = node(input(target, "environment"), kDaylight, "Daylight");
			Element& sun = node(input(e, "sundir"), kSunDirection);
			const float* d = v.daylight.sunDirection;
			attribute(sun, "value", kAttrFloat3, text(d[0]) + " " + text(d[1]) + " " + text(d[2]));
			number(e, "turbidity", v.daylight.turbidity * 2.2);
			number(e, "power", v.daylight.power);
			number(e, "sunIntensity", v.daylight.sunIntensity);
			number(e, "sun_size", v.daylight.sunSize);
		}
		else
		{
			Element& e = node(input(target, "environment"), kTextureEnvironment, "Environment");
			if (v.environmentImage < s_.imageCount)
			{
				Element& picture = node(input(e, "texture"), kImage);
				attribute(picture, "filename", kAttrFilename, std::string("assets\\") + s_.images[v.environmentImage].name);
				grey(picture, "power", v.environmentColor[0]);
				number(picture, "gamma", s_.images[v.environmentImage].linear ? 1.0 : 2.2);
				Element& turn = node(input(node(input(picture, "projection"), kSphericalProjection), "transform"), kTransform);
				attribute(turn, "rotationOrder", kAttrInt, "2");
				attribute(turn, "rotation", kAttrFloat3, "0 " + text(v.environmentRotation * 180 / 3.14159265) + " 0");
				attribute(turn, "scale", kAttrFloat3, "1 1 1");
				attribute(turn, "translation", kAttrFloat3, "0 0 0");
			}
			else
				color(input(e, "texture"), v.environmentColor);
			number(e, "power", 1.0);
		}
		Element& film = node(input(target, "filmSettings"), kFilmSettings);
		attribute(node(input(film, "resolution"), kResolution), "value", kAttrInt3, std::to_string(v.width) + " " + std::to_string(v.height) + " 0");
		Element& kernel = node(input(target, "kernel"), kPathTracing, "Path tracing");
		integer(kernel, "maxsamples", v.samples);
		integer(kernel, "maxDiffuseDepth", v.maxDepth);
		integer(kernel, "maxGlossyDepth", v.maxDepth);
		Element& imager = node(input(target, "imager"), kImager);
		number(imager, "exposure", v.post.exposure);
		color(input(imager, "white_balance"), v.post.whiteBalance);
		number(imager, "vignetting", v.post.vignetting);
		number(imager, "highlightCompression", v.post.highlightCompression);
		number(imager, "saturation", v.post.saturation);
	}

	const spkOctaneExport& s_;
	Element root_;
	std::vector<std::string> materialIds_;
	int id_ = 0;
};

void save(const std::string& path, const spkOctaneExport& contents)
{
	for (uint32_t i = 0; i < contents.instanceCount; ++i)
		if (contents.instances[i].mesh >= contents.meshCount || contents.instances[i].materialOffset >= contents.materialTableCount)
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "an exported instance is out of range");
	for (uint32_t i = 0; i < contents.materialTableCount; ++i)
		if (contents.materialTable[i] >= contents.materialCount)
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "an exported material index is out of range");
	for (uint32_t i = 0; i < contents.materialCount; ++i)
	{
		const spkMaterial& m = contents.materials[i];
		if (m.kind == SPK_KIND_CLIPPING)
		{
			if (m.mixLayer != SPK_LAYER_NONE || (m.mixFirst != SPK_NONE && m.mixFirst >= contents.materialCount))
				throw Error(SPK_ERROR_INVALID_ARGUMENT, "an exported clipping material is out of range");
			continue;
		}
		if ((m.mixFirst != SPK_NONE || m.mixSecond != SPK_NONE || m.mixLayer != SPK_LAYER_NONE)
			&& (m.mixFirst >= contents.materialCount || m.mixSecond >= contents.materialCount))
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "an exported mix is out of range");
	}
	Exporter exporter(contents);
	orbx::Files files;
	std::vector<std::string> meshFiles;
	for (uint32_t i = 0; i < contents.meshCount; ++i)
	{
		std::vector<std::string> slots;
		for (uint32_t slot = 0; slot < exporter.slotCount(i); ++slot)
			slots.push_back("slot" + std::to_string(slot));
		const std::string text = writeWavefront(contents.meshes[i], slots);
		const std::string name = "assets/mesh" + std::to_string(i) + ".obj";
		files[name].assign(text.begin(), text.end());
		meshFiles.push_back("assets\\mesh" + std::to_string(i) + ".obj");
	}
	for (uint32_t i = 0; i < contents.imageCount; ++i)
	{
		const auto* bytes = static_cast<const uint8_t*>(contents.images[i].bytes);
		files[std::string("assets/") + contents.images[i].name].assign(bytes, bytes + contents.images[i].size);
	}
	files["project.ocs"] = exporter.graph(meshFiles);

	const std::filesystem::path target = fromUtf8(path);
	auto writeFile = [](const std::filesystem::path& name, const std::vector<uint8_t>& data) {
		std::ofstream file(name, std::ios::binary | std::ios::trunc);
		if (!file.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size())))
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "cannot write " + name.string());
	};
	if (target.extension() == ".orbx")
	{
		writeFile(target, orbx::write(files, "14010002"));
		return;
	}
	std::filesystem::create_directories(target.parent_path() / "assets");
	for (const auto& [name, data] : files)
		writeFile(name == "project.ocs" ? target : target.parent_path() / fromUtf8(name), data);
}

void load(spkOctaneSceneT& scene, spkEngine engine)
{
	auto check = [](spkResult result) {
		if (result != SPK_OK)
			throw Error(result, spkGetLastError());
	};
	std::vector<uint32_t> textures(scene.images.size(), SPK_NONE);
	auto decode = [&](const ImageData& image, spkTextureDesc& desc) {
		try
		{
			decodeImage(image.bytes->data(), image.bytes->size(), desc);
			if (desc.format == SPK_TEXTURE_RGBA32F && image.gamma != 1.0f)
			{
				float* p = static_cast<float*>(const_cast<void*>(desc.pixels));
				for (size_t i = 0; i < size_t(desc.width) * desc.height * 4; ++i)
					if (i % 4 != 3)
						p[i] = std::pow(std::max(p[i], 0.0f), image.gamma);
			}
			return true;
		}
		catch (const Error& error)
		{
			scene.warnings.push_back(image.name + ": " + error.what());
			return false;
		}
	};
	for (size_t i = 0; i < scene.images.size(); ++i)
	{
		if (i == scene.view.environmentImage)
			continue;
		spkTextureDesc desc{};
		if (!decode(scene.images[i], desc))
			continue;
		desc.wrap = scene.images[i].wrap;
		if (desc.format == SPK_TEXTURE_RGBA8_SRGB && scene.images[i].linear)
			desc.format = SPK_TEXTURE_RGBA8_LINEAR;
		const spkResult result = spkCreateTexture(engine, &desc, &textures[i]);
		spkFreePixels(desc.pixels);
		check(result);
	}
	// Point the graphs at engine textures while they are being sent.
	std::vector<spkMaterial> materials;
	std::vector<std::vector<spkNode>> nodes(scene.materials.size());
	std::vector<spkGraph> graphs(scene.materials.size());
	for (size_t i = 0; i < scene.materials.size(); ++i)
	{
		materials.push_back(scene.materials[i]->values);
		if (!materials.back().graph)
			continue;
		nodes[i] = scene.materials[i]->nodes;
		for (spkNode& node : nodes[i])
			if (node.texture != SPK_NONE)
				node.texture = textures[node.texture];
		graphs[i] = scene.materials[i]->graph;
		graphs[i].nodes = nodes[i].data();
		materials.back().graph = &graphs[i];
	}
	check(spkSetMaterials(engine, materials.data(), uint32_t(materials.size())));
	std::vector<uint32_t> meshes;
	for (const auto& mesh : scene.meshes)
		check(spkCreateMesh(engine, &mesh->desc, &meshes.emplace_back()));
	std::map<uint32_t, spkTextureDesc> heights;     // decoded pictures of displacements
	struct Release
	{
		std::map<uint32_t, spkTextureDesc>& heights;
		~Release()
		{
			for (auto& [image, desc] : heights)
				spkFreePixels(desc.pixels);
		}
	} release{ heights };
	std::map<std::pair<uint32_t, uint32_t>, uint32_t> displaced;    // mesh and material offset -> geometry
	auto displace = [&](const spkOctaneInstance& source) {
		const spkMeshDesc& mesh = scene.meshes[source.mesh]->desc;
		const auto [entry, isNew] = displaced.emplace(std::pair(source.mesh, source.materialOffset), meshes[source.mesh]);
		if (!isNew || !mesh.uvs)
			return entry->second;
		const uint32_t slots = mesh.materialSlots ? *std::max_element(mesh.materialSlots, mesh.materialSlots + mesh.triangleCount) + 1 : 1;
		std::vector<spkDisplacement> values(slots);
		std::vector<const spkDisplacement*> used(slots, nullptr);
		for (uint32_t slot = 0; slot < slots; ++slot)
		{
			const spkOctaneDisplacement& d = scene.materials[scene.materialTable[source.materialOffset + slot]]->displacement;
			if (d.image == SPK_NONE || d.height == 0.0f)
				continue;
			auto known = heights.find(d.image);
			if (known == heights.end())
			{
				spkTextureDesc desc{};
				if (!decode(scene.images[d.image], desc))
					desc.pixels = nullptr;
				if (desc.format == SPK_TEXTURE_RGBA8_SRGB && scene.images[d.image].linear)
					desc.format = SPK_TEXTURE_RGBA8_LINEAR;
				known = heights.emplace(d.image, desc).first;
			}
			const spkTextureDesc& picture = known->second;
			if (!picture.pixels)
				continue;
			spkDisplacement& v = values[slot];
			v.pixels = picture.pixels;
			v.width = picture.width;
			v.height = picture.height;
			v.format = picture.format;
			v.wrap = scene.images[d.image].wrap;
			std::copy_n(d.scale, 2, v.scale);
			std::copy_n(d.offset, 2, v.offset);
			v.rotation = d.rotation;
			v.invert = d.invert;
			v.height3d = d.height;
			v.midLevel = d.midLevel;
			v.levelOfDetail = d.levelOfDetail;
			used[slot] = &v;
		}
		if (std::none_of(used.begin(), used.end(), [](const spkDisplacement* d) { return d != nullptr; }))
			return entry->second;
		spkMeshDesc result{};
		uint32_t limited = 0;
		check(spkDisplaceMesh(&mesh, used.data(), slots, 8000000, nullptr, &result, &limited, nullptr));
		if (limited)
			scene.warnings.push_back("the displacement of " + scene.meshes[source.mesh]->name + " was simplified");
		const spkResult created = spkCreateMesh(engine, &result, &entry->second);
		spkFreeMesh(&result);
		check(created);
		return entry->second;
	};
	std::vector<spkInstance> instances;
	for (const spkOctaneInstance& source : scene.instances)
	{
		spkInstance instance{};
		std::copy(source.transform, source.transform + 12, instance.transform);
		instance.geometry = displace(source);
		instance.materialOffset = source.materialOffset;
		instance.objectId = instance.index = uint32_t(instances.size());
		instance.visibility = SPK_VISIBLE_ALL & ~source.hidden;
		instance.color[0] = instance.color[1] = instance.color[2] = 1.0f;
		instances.push_back(instance);
	}
	check(spkSetInstances(engine, instances.data(), uint32_t(instances.size()), scene.materialTable.data(), uint32_t(scene.materialTable.size())));

	const spkOctaneView& view = scene.view;
	if (view.hasCamera)
		check(spkSetCamera(engine, &view.camera));
	if (view.hasDaylight)
		check(spkSetDaylight(engine, &view.daylight));
	else
	{
		spkEnvironment environment{};
		std::copy(view.environmentColor, view.environmentColor + 3, environment.color);
		environment.rotation = view.environmentRotation;
		std::vector<float> pixels;
		spkTextureDesc desc{};
		if (view.environmentImage != SPK_NONE && decode(scene.images[view.environmentImage], desc))
		{
			const size_t count = size_t(desc.width) * desc.height;
			pixels.resize(count * 3);
			for (size_t i = 0; i < count * 3; ++i)
			{
				const size_t source = i / 3 * 4 + i % 3;
				if (desc.format == SPK_TEXTURE_RGBA32F)
					pixels[i] = static_cast<const float*>(desc.pixels)[source];
				else
				{
					const float v = float(static_cast<const uint8_t*>(desc.pixels)[source]) / 255.0f;
					pixels[i] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
				}
			}
			spkFreePixels(desc.pixels);
			environment.pixels = pixels.data();
			environment.width = desc.width;
			environment.height = desc.height;
		}
		check(spkSetEnvironment(engine, &environment));
	}
	spkRenderSettings settings{};
	settings.width = view.width;
	settings.height = view.height;
	settings.maxDepth = view.maxDepth;
	settings.rouletteDepth = 4;
	check(spkSetRenderSettings(engine, &settings));
}

} // namespace
} // namespace spektra

// ---- C interface -------------------------------------------------------------------------------

spkResult spkOctaneOpen(const char* path, spkOctaneScene* scene)
{
	return guard([&] {
		requireArguments(path, scene);
		*scene = nullptr;
		auto created = std::make_unique<spkOctaneSceneT>();
		created->open(path);
		*scene = created.release();
		return SPK_OK;
	});
}

void spkOctaneClose(spkOctaneScene scene) { delete scene; }

spkResult spkOctaneGetInfo(spkOctaneScene scene, spkOctaneInfo* info)
{
	return guard([&] {
		requireArguments(scene, info);
		*info = { uint32_t(std::strtoul(scene->version.c_str(), nullptr, 10)), uint32_t(scene->targetNames.size()), uint32_t(scene->materials.size()),
			uint32_t(scene->meshes.size()), uint32_t(scene->instances.size()), uint32_t(scene->images.size()), uint32_t(scene->warnings.size()) };
		return SPK_OK;
	});
}

const char* spkOctaneGetTargetName(spkOctaneScene scene, uint32_t target)
{
	return scene && target < scene->targetNames.size() ? scene->targetNames[target].c_str() : "";
}

const char* spkOctaneGetWarning(spkOctaneScene scene, uint32_t index)
{
	return scene && index < scene->warnings.size() ? scene->warnings[index].c_str() : "";
}

spkResult spkOctaneSelectTarget(spkOctaneScene scene, uint32_t target)
{
	return guard([&] {
		requireArguments(scene);
		scene->select(target);
		return SPK_OK;
	});
}

spkResult spkOctaneGetMaterial(spkOctaneScene scene, uint32_t index, spkMaterial* material, const char** name)
{
	return guard([&] {
		requireArguments(scene, material);
		if (index >= scene->materials.size())
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "the material does not exist");
		*material = scene->materials[index]->values;
		if (name)
			*name = scene->materials[index]->name.c_str();
		return SPK_OK;
	});
}

spkResult spkOctaneGetDisplacement(spkOctaneScene scene, uint32_t material, spkOctaneDisplacement* displacement)
{
	return guard([&] {
		requireArguments(scene, displacement);
		if (material >= scene->materials.size())
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "the material does not exist");
		*displacement = scene->materials[material]->displacement;
		return SPK_OK;
	});
}

spkResult spkOctaneGetMesh(spkOctaneScene scene, uint32_t index, spkMeshDesc* mesh, const char** name)
{
	return guard([&] {
		requireArguments(scene, mesh);
		if (index >= scene->meshes.size())
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "the mesh does not exist");
		*mesh = scene->meshes[index]->desc;
		if (name)
			*name = scene->meshes[index]->name.c_str();
		return SPK_OK;
	});
}

spkResult spkOctaneGetInstances(spkOctaneScene scene, const spkOctaneInstance** instances, const uint32_t** materialTable, uint32_t* materialTableCount)
{
	return guard([&] {
		requireArguments(scene, instances, materialTable, materialTableCount);
		*instances = scene->instances.data();
		*materialTable = scene->materialTable.data();
		*materialTableCount = uint32_t(scene->materialTable.size());
		return SPK_OK;
	});
}

spkResult spkOctaneGetImage(spkOctaneScene scene, uint32_t index, spkOctaneImage* image)
{
	return guard([&] {
		requireArguments(scene, image);
		if (index >= scene->images.size())
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "the picture does not exist");
		const ImageData& source = scene->images[index];
		*image = { source.name.c_str(), source.bytes->data(), source.bytes->size(), source.linear ? 1u : 0u, uint32_t(source.wrap) };
		return SPK_OK;
	});
}

spkResult spkOctaneGetView(spkOctaneScene scene, spkOctaneView* view)
{
	return guard([&] {
		requireArguments(scene, view);
		*view = scene->view;
		return SPK_OK;
	});
}

spkResult spkOctaneLoad(spkOctaneScene scene, spkEngine engine)
{
	return guard([&] {
		requireArguments(scene, engine);
		load(*scene, engine);
		return SPK_OK;
	});
}

spkResult spkOctaneSave(const char* path, const spkOctaneExport* contents)
{
	return guard([&] {
		requireArguments(path, contents);
		save(path, *contents);
		return SPK_OK;
	});
}

spkResult spkDecodeImage(const void* bytes, size_t size, spkTextureDesc* desc)
{
	return guard([&] {
		requireArguments(bytes, desc);
		decodeImage(bytes, size, *desc);
		return SPK_OK;
	});
}

void spkFreePixels(const void* pixels) { std::free(const_cast<void*>(pixels)); }
