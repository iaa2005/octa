#include "network/SceneLog.h"

#include "network/Archive.h"
#include "render/Renderer.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <set>
#include <sstream>

namespace spektra::net
{

namespace
{

constexpr const char* kHeader = "octa-scene 2";

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// ---- What every part consists of ----------------------------------------------------------------

// Addresses differ every time. Without them the same content gives the same bytes, and nothing is sent twice.
template <typename T, typename... Members> void plain(Archive& a, T& d, Members... members)
{
	if (a.reading())
	{
		a.value(d);
		return;
	}
	T copy = d;
	((copy.*members = nullptr), ...);
	a.value(copy);
}

void visit(Archive& a, spkMeshDesc& d)
{
	plain(a, d, &spkMeshDesc::positions, &spkMeshDesc::indices, &spkMeshDesc::normals, &spkMeshDesc::uvs, &spkMeshDesc::materialSlots);
	a.list(d.positions, size_t(d.vertexCount) * 3);
	a.list(d.indices, size_t(d.triangleCount) * 3);
	const size_t corners = size_t(d.triangleCount) * 3;
	a.corners(d.normals, 3, d.indices, corners, d.vertexCount);
	a.corners(d.uvs, 2, d.indices, corners, d.vertexCount);
	a.list(d.materialSlots, d.triangleCount);
}

void visit(Archive& a, spkCurvesDesc& d)
{
	plain(a, d, &spkCurvesDesc::points, &spkCurvesDesc::segments);
	a.list(d.points, size_t(d.pointCount) * 4);
	a.list(d.segments, d.segmentCount);
}

void visit(Archive& a, spkVolumeDesc& d)
{
	plain(a, d, &spkVolumeDesc::density, &spkVolumeDesc::temperature);
	if (a.reading() && (d.sizeX > 4096 || d.sizeY > 4096 || d.sizeZ > 4096))
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "a volume of the scene is too large");
	const size_t count = size_t(d.sizeX) * d.sizeY * d.sizeZ;
	a.list(d.density, count);
	a.list(d.temperature, count);
}

void visit(Archive& a, spkSdfDesc& d)
{
	plain(a, d, &spkSdfDesc::nodes);
	std::vector<spkSdfNode> bare;
	const spkSdfNode* nodes = d.nodes;
	if (!a.reading() && nodes)
	{
		bare.assign(nodes, nodes + d.nodeCount);
		for (spkSdfNode& node : bare)
			node.code = nullptr;
		nodes = bare.data();
	}
	a.list(nodes, d.nodeCount);
	if (a.reading())
		d.nodes = nodes;
	for (uint32_t i = 0; d.nodes && i < d.nodeCount; ++i)
	{
		const char* code = d.nodes[i].code;
		a.text(code);
		if (a.reading())
			const_cast<spkSdfNode*>(d.nodes)[i].code = code;
	}
}

void visit(Archive& a, spkTextureDesc& d)
{
	plain(a, d, &spkTextureDesc::pixels);
	if (a.reading() && (d.width > 32768 || d.height > 32768))
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "a picture of the scene is too large");
	a.list(d.pixels, size_t(d.width) * d.height * (d.format == SPK_TEXTURE_RGBA32F ? 16 : 4));
}

void visit(Archive& a, spkEnvironment& d)
{
	plain(a, d, &spkEnvironment::pixels, &spkEnvironment::daylight);
	a.list(d.pixels, size_t(d.width) * d.height * 3);
	a.list(d.daylight, d.daylight || a.reading() ? 1 : 0);
}

// The graphs live in storage, because the materials point to them.
void visit(Archive& a, const spkMaterial*& materials, uint32_t& count, std::vector<spkGraph>& storage)
{
	a.value(count);
	if (a.reading())
		a.list(materials, count);
	else
	{
		std::vector<spkMaterial> bare(materials, materials + count);
		for (spkMaterial& m : bare)
			m.graph = nullptr;
		const spkMaterial* list = bare.data();
		a.list(list, count);
	}
	if (count && !materials)
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "the materials of the scene are missing");
	if (a.reading())
		storage.assign(count, {});
	for (uint32_t i = 0; i < count; ++i)
	{
		uint32_t present = materials[i].graph != nullptr;
		a.value(present);
		if (a.reading())
			const_cast<spkMaterial*>(materials)[i].graph = nullptr;
		if (!present)
			continue;
		spkGraph graph = a.reading() ? spkGraph{} : *materials[i].graph;
		plain(a, graph, &spkGraph::nodes, &spkGraph::links);
		if (a.reading())
			a.list(graph.nodes, graph.nodeCount);
		else
		{
			std::vector<spkNode> bare(graph.nodes, graph.nodes + graph.nodeCount);
			for (spkNode& node : bare)
			{
				node.stops = nullptr;
				node.code = nullptr;
			}
			const spkNode* list = bare.data();
			a.list(list, graph.nodeCount);
		}
		a.list(graph.links, graph.linkCount);
		for (uint32_t n = 0; graph.nodes && n < graph.nodeCount; ++n)
		{
			spkNode& node = const_cast<spkNode&>(graph.nodes[n]);
			const float* stops = node.stops;
			const char* code = node.code;
			a.list(stops, size_t(node.stopCount) * 4);
			a.text(code);
			if (a.reading())
			{
				node.stops = stops;
				node.code = code;
			}
		}
		if (a.reading())
		{
			if (!graph.nodes)
				graph.nodeCount = 0;
			if (!graph.links)
				graph.linkCount = 0;
			storage[i] = graph;
			const_cast<spkMaterial*>(materials)[i].graph = &storage[i];
		}
	}
}

template <typename T> std::vector<uint8_t> bytesOf(const T& desc)
{
	Archive a;
	T copy = desc;
	visit(a, copy);
	return a.bytes();
}

template <typename T> std::vector<uint8_t> plainBytes(const T& value)
{
	Archive a;
	T copy = value;
	a.value(copy);
	return a.bytes();
}

template <typename T> std::vector<uint8_t> listBytes(const T* values, uint32_t count)
{
	Archive a;
	a.value(count);
	a.list(values, count);
	return a.bytes();
}

// Numbers that are not in the scene become SPK_NONE, which every user of them understands.
uint32_t mapped(const std::map<uint32_t, uint32_t>& numbers, uint32_t id)
{
	const auto found = numbers.find(id);
	return found == numbers.end() ? SPK_NONE : found->second;
}

uint32_t numberOf(const std::string& key) { return uint32_t(std::strtoul(key.substr(key.find('/') + 1).c_str(), nullptr, 10)); }
std::string kindOf(const std::string& key) { return key.substr(0, key.find('/')); }

// In which order an engine wants to hear about the parts.
int rankOf(const std::string& kind)
{
	static const char* const order[] = { "texture", "ies", "mesh", "curves", "volume", "sdf", "positions", "deformation", "materials", "instances", "motion", "lights", "camera", "cameramotion", "sky", "backplate", "settings" };
	const auto found = std::find(std::begin(order), std::end(order), kind);
	return int(found - std::begin(order));
}

} // namespace

std::string hashOf(const void* data, size_t size)
{
	static const BCRYPT_ALG_HANDLE algorithm = [] {
		BCRYPT_ALG_HANDLE handle = nullptr;
		BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
		return handle;
	}();
	BCRYPT_HASH_HANDLE hash = nullptr;
	if (!algorithm || BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) < 0)
		throw Error(SPK_ERROR_INTERNAL, "the system cannot calculate hashes");
	const auto* bytes = static_cast<const uint8_t*>(data);
	bool good = true;
	for (size_t done = 0; done < size && good;)
	{
		const ULONG part = ULONG(std::min<size_t>(size - done, 1u << 30));
		good = BCryptHashData(hash, const_cast<PUCHAR>(bytes + done), part, 0) >= 0;
		done += part;
	}
	uint8_t digest[32];
	good = good && BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0;
	BCryptDestroyHash(hash);
	if (!good)
		throw Error(SPK_ERROR_INTERNAL, "the system cannot calculate hashes");
	std::string text;
	for (uint8_t b : digest)
	{
		text += "0123456789abcdef"[b >> 4];
		text += "0123456789abcdef"[b & 15];
	}
	return text;
}

bool isHash(const std::string& text)
{
	return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::vector<uint8_t> readFile(const std::filesystem::path& path)
{
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in)
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "a file of the shared scene is missing");
	std::vector<uint8_t> bytes(size_t(in.tellg()));
	in.seekg(0);
	in.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size()));
	if (!in)
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "a file of the shared scene cannot be read");
	return bytes;
}

void writeFile(const std::filesystem::path& path, const void* data, size_t size)
{
	static std::atomic<uint32_t> counter = 0;
	std::filesystem::path fresh = path;
	fresh += "." + std::to_string(GetCurrentProcessId()) + "." + std::to_string(++counter);
	{
		std::ofstream out(fresh, std::ios::binary);
		out.write(static_cast<const char*>(data), std::streamsize(size));
		if (!out)
		{
			out.close();
			std::error_code ignored;
			std::filesystem::remove(fresh, ignored);
			throw Error(SPK_ERROR_INTERNAL, "the folder for shared scenes is full or cannot be written");
		}
	}
	std::error_code error;
	// Scanners of viruses hold files that were just written for a moment.
	for (int i = 0; i < 20; ++i)
	{
		std::filesystem::rename(fresh, path, error);
		std::error_code ignored;
		if (!error || std::filesystem::exists(path, ignored))
			break;
		Sleep(20);
	}
	if (error)
	{
		// Somebody is reading the same content; that one is as good.
		std::error_code ignored;
		std::filesystem::remove(fresh, ignored);
		if (!std::filesystem::exists(path, ignored))
			throw Error(SPK_ERROR_INTERNAL, "the folder for shared scenes cannot be written");
	}
}

// ---- SceneLog -----------------------------------------------------------------------------------

SceneLog::SceneLog(std::filesystem::path folder) : folder_(std::move(folder)), changed_(now())
{
	std::filesystem::create_directories(folder_);
}

void SceneLog::put(const std::string& key, const std::vector<uint8_t>& bytes)
{
	Part part{ key, hashOf(bytes.data(), bytes.size()), bytes.size() };
	std::error_code error;
	const std::filesystem::path path = folder_ / part.hash;
	if (!std::filesystem::exists(path, error))
		writeFile(path, bytes.data(), bytes.size());
	else
		std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), error);   // old files get cleaned up
	std::lock_guard lock(mutex_);
	Part& old = parts_[key];
	if (old.hash == part.hash)
		return;
	old = std::move(part);
	++revision_;
	changed_ = now();
}

void SceneLog::drop(const std::string& key)
{
	std::lock_guard lock(mutex_);
	if (!parts_.erase(key))
		return;
	++revision_;
	changed_ = now();
}

void SceneLog::mesh(uint32_t id, const spkMeshDesc& desc)
{
	put("mesh/" + std::to_string(id), bytesOf(desc));
	sizes_[id] = { size_t(desc.vertexCount) * 3, size_t(desc.triangleCount) * 9 };
}

void SceneLog::curves(uint32_t id, const spkCurvesDesc& desc)
{
	put("curves/" + std::to_string(id), bytesOf(desc));
	sizes_[id] = { size_t(desc.pointCount) * 4, 0 };
}

void SceneLog::volume(uint32_t id, const spkVolumeDesc& desc) { put("volume/" + std::to_string(id), bytesOf(desc)); }
void SceneLog::sdf(uint32_t id, const spkSdfDesc& desc) { put("sdf/" + std::to_string(id), bytesOf(desc)); }

void SceneLog::positions(uint32_t id, const float* positions, const float* normals)
{
	const Sizes size = sizes_[id];
	Archive a;
	uint64_t counts[2] = { size.positions, normals ? size.normals : 0 };
	a.value(counts);
	a.list(positions, size_t(counts[0]));
	a.list(normals, size_t(counts[1]));
	put("positions/" + std::to_string(id), a.bytes());
}

void SceneLog::geometryMotion(uint32_t id, const float* positions, const float* normals, uint32_t keyCount)
{
	const std::string key = "deformation/" + std::to_string(id);
	if (keyCount <= 1)
		return drop(key);
	const Sizes size = sizes_[id];
	Archive a;
	uint64_t counts[3] = { size.positions * (keyCount - 1), normals ? size.normals * (keyCount - 1) : 0, keyCount };
	a.value(counts);
	a.list(positions, size_t(counts[0]));
	a.list(normals, size_t(counts[1]));
	put(key, a.bytes());
}

void SceneLog::destroyGeometry(uint32_t id)
{
	for (const char* kind : { "mesh/", "curves/", "volume/", "sdf/", "positions/", "deformation/" })
		drop(kind + std::to_string(id));
	sizes_.erase(id);
}

void SceneLog::texture(uint32_t id, const spkTextureDesc& desc) { put("texture/" + std::to_string(id), bytesOf(desc)); }
void SceneLog::ies(uint32_t id, const char* text, size_t length)
{
	put("ies/" + std::to_string(id), std::vector<uint8_t>(text, text + length));
}
void SceneLog::destroyTexture(uint32_t id)
{
	drop("texture/" + std::to_string(id));
	drop("ies/" + std::to_string(id));
}

void SceneLog::materials(const spkMaterial* materials, uint32_t count)
{
	Archive a;
	std::vector<spkGraph> unused;
	visit(a, materials, count, unused);
	put("materials", a.bytes());
}

void SceneLog::instances(const spkInstance* instances, uint32_t count, const uint32_t* table, uint32_t tableCount)
{
	Archive a;
	a.value(count);
	a.value(tableCount);
	a.list(instances, count);
	a.list(table, tableCount);
	put("instances", a.bytes());
	instanceCount_ = count;
	drop("motion");
}

void SceneLog::instanceMotion(const float* transforms, uint32_t keyCount)
{
	if (keyCount <= 1 || !instanceCount_)
		return drop("motion");
	Archive a;
	uint64_t count = uint64_t(instanceCount_) * 12 * (keyCount - 1);
	a.value(count);
	a.value(keyCount);
	a.list(transforms, size_t(count));
	put("motion", a.bytes());
}

void SceneLog::lights(const spkLight* lights, uint32_t count) { put("lights", listBytes(lights, count)); }
void SceneLog::camera(const spkCamera& camera)
{
	put("camera", plainBytes(camera));
	drop("cameramotion");
}
void SceneLog::cameraMotion(const spkCamera* cameras, uint32_t keyCount)
{
	if (keyCount <= 1)
		return drop("cameramotion");
	Archive a;
	uint32_t count = keyCount - 1;
	a.value(keyCount);
	a.list(cameras, count);
	put("cameramotion", a.bytes());
}

void SceneLog::environment(const spkEnvironment& environment)
{
	Archive a;
	uint32_t kind = 0;
	a.value(kind);
	spkEnvironment copy = environment;
	visit(a, copy);
	put("sky", a.bytes());
}

void SceneLog::daylight(const spkDaylight& daylight)
{
	Archive a;
	uint32_t kind = 1;
	a.value(kind);
	spkDaylight copy = daylight;
	a.value(copy);
	put("sky", a.bytes());
}

void SceneLog::backplate(const spkBackplate& backplate) { put("backplate", plainBytes(backplate)); }
void SceneLog::settings(const spkRenderSettings& settings) { put("settings", plainBytes(settings)); }

uint64_t SceneLog::revision()
{
	std::lock_guard lock(mutex_);
	return revision_;
}

double SceneLog::quietFor()
{
	std::lock_guard lock(mutex_);
	return now() - changed_;
}

std::string SceneLog::manifest()
{
	std::lock_guard lock(mutex_);
	std::vector<const Part*> list;
	for (const auto& [key, part] : parts_)
		list.push_back(&part);
	std::stable_sort(list.begin(), list.end(), [](const Part* a, const Part* b) {
		const int x = rankOf(kindOf(a->key)), y = rankOf(kindOf(b->key));
		return x != y ? x < y : numberOf(a->key) < numberOf(b->key);
	});
	std::ostringstream out;
	out << kHeader << '\n';
	for (const Part* part : list)
		out << part->key << ' ' << part->hash << ' ' << part->size << '\n';
	return out.str();
}

// ---- SceneReader --------------------------------------------------------------------------------

void SceneReader::apply(Renderer& renderer, const std::filesystem::path& folder, const std::string& manifest, uint32_t seed)
{
	std::istringstream in(manifest);
	std::string line;
	if (!std::getline(in, line) || line != kHeader)
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "this is no list of a scene, or one of another version");
	std::vector<Part> parts;
	std::set<std::string> keys;
	while (std::getline(in, line))
	{
		std::istringstream words(line);
		Part part;
		if (!(words >> part.key >> part.hash >> part.size) || !isHash(part.hash))
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "the list of the scene is damaged");
		keys.insert(part.key);
		parts.push_back(std::move(part));
	}

	// Numbers of pictures and shapes change when their content does, so whatever names them is given again as well.
	bool numbersChanged = false;
	const auto load = [&](const Part& part) {
		std::vector<uint8_t> bytes = readFile(folder / part.hash);
		if (bytes.size() != part.size || hashOf(bytes.data(), bytes.size()) != part.hash)
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "a file of the shared scene is damaged");
		return bytes;
	};
	std::vector<uint32_t> oldGeometries, oldTextures;
	for (const Part& part : parts)
	{
		const std::string kind = kindOf(part.key);
		const uint32_t id = numberOf(part.key);
		const bool names = kind == "materials" || kind == "instances" || kind == "lights" || kind == "camera" || kind == "cameramotion" || kind == "backplate" || kind == "sdf";
		const bool same = applied_.count(part.key) && applied_[part.key] == part.hash;
		if (same && !(names && numbersChanged) && !(kind == "settings" && seed != seed_) && !(kind == "motion" && numbersChanged))
			continue;
		const auto texture = [&](uint32_t& number) { number = mapped(textures_, number); };
		const auto added = [&](std::map<uint32_t, uint32_t>& numbers, std::vector<uint32_t>& old, uint32_t number) {
			if (const auto known = numbers.find(id); known != numbers.end())
				old.push_back(known->second);
			numbers[id] = number;
			numbersChanged = true;
		};
		Archive a(load(part));
		if (kind == "texture")
		{
			spkTextureDesc desc;
			visit(a, desc);
			added(textures_, oldTextures, renderer.createTexture(desc));
		}
		else if (kind == "ies")
			added(textures_, oldTextures, renderer.createIesTexture(reinterpret_cast<const char*>(a.bytes().data()), a.bytes().size(), nullptr));
		else if (kind == "mesh")
		{
			spkMeshDesc desc;
			visit(a, desc);
			added(geometries_, oldGeometries, renderer.createMesh(desc));
			applied_.erase("positions/" + std::to_string(id));
			applied_.erase("deformation/" + std::to_string(id));
		}
		else if (kind == "curves")
		{
			spkCurvesDesc desc;
			visit(a, desc);
			added(geometries_, oldGeometries, renderer.createCurves(desc));
			applied_.erase("positions/" + std::to_string(id));
			applied_.erase("deformation/" + std::to_string(id));
		}
		else if (kind == "volume")
		{
			spkVolumeDesc desc;
			visit(a, desc);
			added(geometries_, oldGeometries, renderer.createVolume(desc));
		}
		else if (kind == "sdf")
		{
			spkSdfDesc desc;
			visit(a, desc);
			for (uint32_t i = 0; desc.nodes && i < desc.nodeCount; ++i)
				texture(const_cast<spkSdfNode*>(desc.nodes)[i].texture);
			added(geometries_, oldGeometries, renderer.createSdf(desc));
		}
		else if (kind == "positions")
		{
			uint64_t counts[2];
			const float *positions = nullptr, *normals = nullptr;
			a.value(counts);
			a.list(positions, size_t(counts[0]));
			a.list(normals, size_t(counts[1]));
			renderer.checkPositions(mapped(geometries_, id), size_t(counts[0]), size_t(counts[1]), 1);
			renderer.updatePositions(mapped(geometries_, id), positions, normals);
		}
		else if (kind == "deformation")
		{
			uint64_t counts[3];
			const float *positions = nullptr, *normals = nullptr;
			a.value(counts);
			a.list(positions, size_t(counts[0]));
			a.list(normals, size_t(counts[1]));
			if (counts[2] < 2 || counts[2] > 64)
				throw Error(SPK_ERROR_INVALID_ARGUMENT, "too many motion keys");
			renderer.checkPositions(mapped(geometries_, id), size_t(counts[0]), size_t(counts[1]), size_t(counts[2]) - 1);
			renderer.setGeometryMotion(mapped(geometries_, id), positions, normals, uint32_t(counts[2]));
		}
		else if (kind == "materials")
		{
			const spkMaterial* materials = nullptr;
			uint32_t count = 0;
			std::vector<spkGraph> graphs;
			visit(a, materials, count, graphs);
			for (uint32_t i = 0; i < count; ++i)
			{
				spkMaterial& m = const_cast<spkMaterial&>(materials[i]);
				for (uint32_t* number : { &m.baseColorTexture, &m.roughnessTexture, &m.normalTexture, &m.opacityTexture, &m.emissionTexture, &m.coatNormalTexture, &m.diffuseRamp, &m.specularRamp })
					texture(*number);
				for (uint32_t n = 0; m.graph && n < m.graph->nodeCount; ++n)
					texture(const_cast<spkNode&>(m.graph->nodes[n]).texture);
			}
			renderer.setMaterials(materials, count);
		}
		else if (kind == "instances")
		{
			uint32_t count = 0, tableCount = 0;
			const spkInstance* instances = nullptr;
			const uint32_t* table = nullptr;
			a.value(count);
			a.value(tableCount);
			a.list(instances, count);
			a.list(table, tableCount);
			if (!instances)
				count = 0;
			for (uint32_t i = 0; i < count; ++i)
				const_cast<spkInstance&>(instances[i]).geometry = mapped(geometries_, instances[i].geometry);
			renderer.setInstances(instances, count, table, table ? tableCount : 0);
			applied_.erase("motion");
		}
		else if (kind == "motion")
		{
			uint64_t count = 0;
			uint32_t keyCount = 0;
			const float* transforms = nullptr;
			a.value(count);
			a.value(keyCount);
			a.list(transforms, size_t(count));
			renderer.checkInstanceMotion(size_t(count), keyCount);
			renderer.setInstanceMotion(transforms, keyCount);
		}
		else if (kind == "lights")
		{
			uint32_t count = 0;
			const spkLight* lights = nullptr;
			a.value(count);
			a.list(lights, count);
			if (!lights)
				count = 0;
			for (uint32_t i = 0; i < count; ++i)
				texture(const_cast<spkLight&>(lights[i]).iesTexture);
			renderer.setLights(lights, count);
		}
		else if (kind == "camera")
		{
			spkCamera camera;
			a.value(camera);
			texture(camera.apertureTexture);
			renderer.setCamera(camera);
			applied_.erase("cameramotion");
		}
		else if (kind == "cameramotion")
		{
			uint32_t keyCount = 0;
			const spkCamera* cameras = nullptr;
			a.value(keyCount);
			if (keyCount < 2 || keyCount > 64)
				throw Error(SPK_ERROR_INVALID_ARGUMENT, "too many motion keys");
			a.list(cameras, keyCount - 1);
			for (uint32_t i = 0; cameras && i + 1 < keyCount; ++i)
				texture(const_cast<spkCamera&>(cameras[i]).apertureTexture);
			renderer.setCameraMotion(cameras, keyCount);
		}
		else if (kind == "sky")
		{
			uint32_t type = 0;
			a.value(type);
			if (type == 1)
			{
				spkDaylight daylight;
				a.value(daylight);
				renderer.setDaylight(daylight);
			}
			else
			{
				spkEnvironment environment;
				visit(a, environment);
				renderer.setEnvironment(environment);
			}
		}
		else if (kind == "backplate")
		{
			spkBackplate backplate;
			a.value(backplate);
			texture(backplate.texture);
			renderer.setBackplate(backplate);
		}
		else if (kind == "settings")
		{
			spkRenderSettings settings;
			a.value(settings);
			settings.seed += seed;
			// Only one computer writes these, and their samples do not add up.
			settings.cryptomatte = 0;
			settings.deepSamples = 0;
			settings.noiseThreshold = 0.0f;
			renderer.setSettings(settings);
			seed_ = seed;
		}
		else
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "the scene has parts that this version does not know");
		applied_[part.key] = part.hash;
	}

	// What is gone. Nothing refers to it any more.
	for (auto entry = applied_.begin(); entry != applied_.end();)
	{
		if (keys.count(entry->first))
		{
			++entry;
			continue;
		}
		const std::string kind = kindOf(entry->first);
		const uint32_t id = numberOf(entry->first);
		if (kind == "texture" || kind == "ies")
		{
			oldTextures.push_back(textures_[id]);
			textures_.erase(id);
		}
		else if (kind == "mesh" || kind == "curves" || kind == "volume" || kind == "sdf")
		{
			oldGeometries.push_back(geometries_[id]);
			geometries_.erase(id);
		}
		else if (kind == "deformation" && geometries_.count(id))
			renderer.setGeometryMotion(geometries_[id], nullptr, nullptr, 1);
		else if (kind == "motion")
			renderer.setInstanceMotion(nullptr, 1);
		entry = applied_.erase(entry);
	}
	for (uint32_t id : oldGeometries)
		renderer.destroyGeometry(id);
	for (uint32_t id : oldTextures)
		renderer.destroyTexture(id);
}

} // namespace spektra::net
