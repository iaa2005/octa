#include "Guard.h"
#include "geometry/Displacement.h"
#include "network/Cluster.h"
#include "network/Film.h"
#include "octane/Exr.h"
#include "render/Renderer.h"

#include <cstring>

#include <cstdlib>
#include "vulkan/PostProcessor.h"
#include "vulkan/VulkanBackend.h"

#include <algorithm>
#include <new>

struct spkEngineT
{
	spektra::Renderer renderer;
	std::unique_ptr<spektra::net::Cluster> cluster;     // when the work is shared
	spektra::net::SceneReader reader;                   // of a scene that comes from elsewhere
	spektra::LogFunction log;
	bool interactive = false;
};

namespace
{
std::filesystem::path pathOf(const char* text)
{
	const std::string_view view(text);
	return std::filesystem::path(std::u8string(view.begin(), view.end()));
}

// Work for the other computers. Whatever goes wrong there, a full drive for example, this computer goes on alone.
template <typename Work> void share(spkEngine engine, Work&& work)
{
	if (!engine->cluster)
		return;
	try
	{
		work(*engine->cluster);
	}
	catch (const std::exception& e)
	{
		if (engine->log)
			engine->log(true, std::string("rendering goes on without other computers: ") + e.what());
		engine->cluster.reset();
	}
}
} // namespace

std::string& spektra::lastError()
{
	thread_local std::string message;
	return message;
}

using namespace spektra;

uint32_t spkEnumerateDevices(spkDeviceInfo* devices, uint32_t capacity)
{
	uint32_t count = 0;
	guard([&] {
		const auto found = spektra::vk::enumerateDevices();
		count = uint32_t(found.size());
		if (devices)
			std::copy_n(found.begin(), std::min(count, capacity), devices);
		return SPK_OK;
	});
	return count;
}

spkResult spkCreateEngine(const spkEngineDesc* desc, spkEngine* engine)
{
	return guard([&] {
		requireArguments(desc, engine);
		*engine = nullptr;
		if (desc->apiVersion != SPK_API_VERSION)
			throw spektra::Error(SPK_ERROR_INVALID_ARGUMENT, "the engine library has a different API version");
		spektra::LogFunction log;
		if (desc->log)
			log = [callback = desc->log, user = desc->logUser](bool isError, const std::string& message) {
				callback(isError ? 1 : 0, message.c_str(), user);
			};
		auto backends = spektra::vk::createBackends(*desc, log);
		*engine = new spkEngineT{ spektra::Renderer(std::move(backends), log), nullptr, {}, log };
		(*engine)->renderer.keepMeshes = desc->keepMeshes != 0;
		return SPK_OK;
	});
}

void spkDestroyEngine(spkEngine engine) { delete engine; }
const char* spkGetLastError(void) { return spektra::lastError().c_str(); }

spkResult spkCreateMesh(spkEngine engine, const spkMeshDesc* desc, uint32_t* geometry)
{
	return guard([&] {
		requireArguments(engine, desc, geometry);
		*geometry = engine->renderer.createMesh(*desc);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().mesh(*geometry, *desc); });
		return SPK_OK;
	});
}

spkResult spkCreateCurves(spkEngine engine, const spkCurvesDesc* desc, uint32_t* geometry)
{
	return guard([&] {
		requireArguments(engine, desc, geometry);
		*geometry = engine->renderer.createCurves(*desc);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().curves(*geometry, *desc); });
		return SPK_OK;
	});
}

spkResult spkCreateVolume(spkEngine engine, const spkVolumeDesc* desc, uint32_t* geometry)
{
	return guard([&] {
		requireArguments(engine, desc, geometry);
		*geometry = engine->renderer.createVolume(*desc);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().volume(*geometry, *desc); });
		return SPK_OK;
	});
}

spkResult spkUpdatePositions(spkEngine engine, uint32_t geometry, const float* positions, const float* normals)
{
	return guard([&] {
		requireArguments(engine, positions);
		engine->renderer.updatePositions(geometry, positions, normals);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().positions(geometry, positions, normals); });
		return SPK_OK;
	});
}

spkResult spkDestroyGeometry(spkEngine engine, uint32_t geometry)
{
	return guard([&] {
		requireArguments(engine);
		engine->renderer.destroyGeometry(geometry);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().destroyGeometry(geometry); });
		return SPK_OK;
	});
}

spkResult spkCreateTexture(spkEngine engine, const spkTextureDesc* desc, uint32_t* texture)
{
	return guard([&] {
		requireArguments(engine, desc, texture);
		*texture = engine->renderer.createTexture(*desc);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().texture(*texture, *desc); });
		return SPK_OK;
	});
}

spkResult spkDestroyTexture(spkEngine engine, uint32_t texture)
{
	return guard([&] {
		requireArguments(engine);
		engine->renderer.destroyTexture(texture);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().destroyTexture(texture); });
		return SPK_OK;
	});
}

spkResult spkCreateSdf(spkEngine engine, const spkSdfDesc* desc, uint32_t* geometry)
{
	return guard([&] {
		requireArguments(engine, desc, geometry);
		*geometry = engine->renderer.createSdf(*desc);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().sdf(*geometry, *desc); });
		return SPK_OK;
	});
}

void spkInitSdfNode(spkSdfNode* node, spkSdfOp op)
{
	if (!node)
		return;
	*node = {};
	node->op = op;
	node->transform[0] = node->transform[5] = node->transform[10] = 1.0f;
	node->texture = SPK_NONE;
	for (auto& input : node->inputs)
		input[0] = std::numeric_limits<float>::quiet_NaN();
}

void spkInitMaterial(spkMaterial* material)
{
	if (!material)
		return;
	*material = {};
	for (int i = 0; i < 3; ++i)
	{
		material->baseColor[i] = 0.8f;
		material->transmissionColor[i] = 1.0f;
		material->specular[i] = 1.0f;
		material->diffuseTransmissionColor[i] = 1.0f;
		material->mediumAlbedo[i] = 0.9f;
		material->mediumRadius[i] = 1.0f;
		material->coatColor[i] = 1.0f;
	}
	material->sheenRoughness = 0.3f;
	material->filmIor = 1.4f;
	material->coatNormalScale = 1.0f;
	material->emissionTexture = SPK_NONE;
	material->coatNormalTexture = SPK_NONE;
	material->roughness = 0.5f;
	material->ior = 1.5f;
	material->coatIor = 1.5f;
	material->opacity = 1.0f;
	material->normalScale = 1.0f;
	material->baseColorTexture = SPK_NONE;
	material->roughnessTexture = SPK_NONE;
	material->normalTexture = SPK_NONE;
	material->opacityTexture = SPK_NONE;
	material->mixFirst = material->mixSecond = SPK_NONE;
	material->mixAmount = 0.5f;
	material->melanin = material->pheomelanin = -1.0f;
	material->azimuthalRoughness = 0.3f;
	material->diffuseRamp = material->specularRamp = SPK_NONE;
	material->volumeDensity = 1.0f;
}

spkResult spkSetMaterials(spkEngine engine, const spkMaterial* materials, uint32_t count)
{
	return guard([&] {
		requireArguments(engine);
		engine->renderer.setMaterials(materials, count);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().materials(materials, count); });
		return SPK_OK;
	});
}

spkResult spkSetInstances(spkEngine engine, const spkInstance* instances, uint32_t instanceCount,
	const uint32_t* materialTable, uint32_t materialTableCount)
{
	return guard([&] {
		requireArguments(engine);
		engine->renderer.setInstances(instances, instanceCount, materialTable, materialTableCount);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().instances(instances, instanceCount, materialTable, materialTableCount); });
		return SPK_OK;
	});
}

spkResult spkSetCamera(spkEngine engine, const spkCamera* camera)
{
	return guard([&] {
		requireArguments(engine, camera);
		engine->renderer.setCamera(*camera);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().camera(*camera); });
		return SPK_OK;
	});
}

spkResult spkSetEnvironment(spkEngine engine, const spkEnvironment* environment)
{
	return guard([&] {
		requireArguments(engine, environment);
		engine->renderer.setEnvironment(*environment);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().environment(*environment); });
		return SPK_OK;
	});
}

spkResult spkSetRenderSettings(spkEngine engine, const spkRenderSettings* settings)
{
	return guard([&] {
		requireArguments(engine, settings);
		engine->renderer.setSettings(*settings);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().settings(*settings); });
		return SPK_OK;
	});
}

spkResult spkRender(spkEngine engine, uint32_t samples)
{
	return guard([&] {
		requireArguments(engine);
		// Also tells when it is over, however it ends.
		struct Rest
		{
			spkEngine engine;
			~Rest() { if (engine->cluster) engine->cluster->rest(); }
		} rest{ engine };
		share(engine, [&](spektra::net::Cluster& c) { c.offer(engine->interactive); });
		const bool whole = engine->renderer.render(samples);
		if (whole)
			share(engine, [&](spektra::net::Cluster& c) { c.collect(engine->renderer); });
		return whole ? SPK_OK : SPK_CANCELLED;
	});
}

void spkCancel(spkEngine engine)
{
	if (engine)
		engine->renderer.cancel();
}

spkResult spkReadImage(spkEngine engine, spkImage image, float* rgba, size_t floatCount)
{
	return guard([&] {
		requireArguments(engine, rgba);
		engine->renderer.readImage(image, rgba, floatCount);
		return SPK_OK;
	});
}

spkResult spkGetStats(spkEngine engine, spkStats* stats)
{
	return guard([&] {
		requireArguments(engine, stats);
		*stats = engine->renderer.stats();
		return SPK_OK;
	});
}

spkResult spkSetNetwork(spkEngine engine, const char* folder, const char* job)
{
	return guard([&] {
		requireArguments(engine, folder);
		engine->cluster = std::make_unique<spektra::net::Cluster>(pathOf(folder), job ? job : "", engine->log);
		return SPK_OK;
	});
}

uint32_t spkGetNetworkNodes(spkEngine engine, spkNetworkNode* nodes, uint32_t capacity)
{
	uint32_t count = 0;
	guard([&] {
		if (!engine || !engine->cluster)
			return SPK_OK;
		const auto found = engine->cluster->nodes();
		count = uint32_t(found.size());
		if (nodes)
			std::copy_n(found.begin(), std::min(count, capacity), nodes);
		return SPK_OK;
	});
	return count;
}

spkResult spkWriteScene(spkEngine engine, const char* listFile)
{
	return guard([&] {
		requireArguments(engine, listFile);
		if (!engine->cluster)
			throw spektra::Error(SPK_ERROR_INVALID_ARGUMENT, "the engine does not share its scene");
		const std::string list = engine->cluster->scene().manifest();
		spektra::net::writeFile(pathOf(listFile), list.data(), list.size());
		return SPK_OK;
	});
}

spkResult spkReadScene(spkEngine engine, const char* folder, const char* listFile, uint32_t seed)
{
	return guard([&] {
		requireArguments(engine, folder, listFile);
		const std::vector<uint8_t> list = spektra::net::readFile(pathOf(listFile));
		engine->reader.apply(engine->renderer, pathOf(folder), std::string(list.begin(), list.end()), seed);
		return SPK_OK;
	});
}

spkResult spkWriteFilm(spkEngine engine, const char* file)
{
	return guard([&] {
		requireArguments(engine, file);
		spektra::Renderer::Film film;
		if (!engine->renderer.readFilm(film))
			throw spektra::Error(SPK_ERROR_INVALID_ARGUMENT, "nothing has been rendered since the last scene change");
		spektra::net::writeFilm(pathOf(file), film);
		return SPK_OK;
	});
}

spkResult spkAddFilm(spkEngine engine, const char* file)
{
	return guard([&] {
		requireArguments(engine, file);
		engine->renderer.setRemoteFilm(spektra::net::readFilm(pathOf(file)));
		return SPK_OK;
	});
}

spkResult spkSetGeometryMotion(spkEngine engine, uint32_t geometry, const float* positions, const float* normals, uint32_t keyCount)
{
	return guard([&] {
		requireArguments(engine);
		engine->renderer.setGeometryMotion(geometry, positions, normals, keyCount);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().geometryMotion(geometry, positions, normals, keyCount); });
		return SPK_OK;
	});
}

spkResult spkSetInstanceMotion(spkEngine engine, const float* transforms, uint32_t keyCount)
{
	return guard([&] {
		requireArguments(engine);
		engine->renderer.setInstanceMotion(transforms, keyCount);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().instanceMotion(transforms, keyCount); });
		return SPK_OK;
	});
}

spkResult spkSetCameraMotion(spkEngine engine, const spkCamera* cameras, uint32_t keyCount)
{
	return guard([&] {
		requireArguments(engine);
		engine->renderer.setCameraMotion(cameras, keyCount);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().cameraMotion(cameras, keyCount); });
		return SPK_OK;
	});
}

spkResult spkSetLights(spkEngine engine, const spkLight* lights, uint32_t count)
{
	return guard([&] {
		requireArguments(engine);
		engine->renderer.setLights(lights, count);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().lights(lights, count); });
		return SPK_OK;
	});
}

spkResult spkSetBackplate(spkEngine engine, const spkBackplate* backplate)
{
	return guard([&] {
		requireArguments(engine, backplate);
		engine->renderer.setBackplate(*backplate);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().backplate(*backplate); });
		return SPK_OK;
	});
}

spkResult spkSetDaylight(spkEngine engine, const spkDaylight* daylight)
{
	return guard([&] {
		requireArguments(engine, daylight);
		engine->renderer.setDaylight(*daylight);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().daylight(*daylight); });
		return SPK_OK;
	});
}

spkResult spkCreateIesTexture(spkEngine engine, const char* text, size_t length, uint32_t* texture, float* peakCandela)
{
	return guard([&] {
		requireArguments(engine, text, texture);
		*texture = engine->renderer.createIesTexture(text, length, peakCandela);
		share(engine, [&](spektra::net::Cluster& c) { c.scene().ies(*texture, text, length); });
		return SPK_OK;
	});
}

spkResult spkReadDeepImage(spkEngine engine, uint32_t* counts, spkDeepSample* samples, size_t capacity, size_t* sampleCount)
{
	return guard([&] {
		requireArguments(engine, counts, sampleCount);
		std::vector<uint32_t> number;
		std::vector<spkDeepSample> all;
		engine->renderer.readDeep(number, all);
		std::copy(number.begin(), number.end(), counts);
		*sampleCount = all.size();
		if (!samples)
			return SPK_OK;
		if (capacity < all.size())
			throw spektra::Error(SPK_ERROR_INVALID_ARGUMENT, "the buffer for deep samples is too small");
		std::copy(all.begin(), all.end(), samples);
		return SPK_OK;
	});
}

spkResult spkWriteDeepImage(spkEngine engine, const char* path)
{
	return guard([&] {
		requireArguments(engine, path);
		std::vector<uint32_t> number;
		std::vector<spkDeepSample> all;
		const auto [width, height] = engine->renderer.readDeep(number, all);
		spektra::writeDeepExr(path, width, height, number, all);
		return SPK_OK;
	});
}

spkResult spkReadCryptomatte(spkEngine engine, uint32_t which, uint32_t* ids, float* coverage, size_t entryCount)
{
	return guard([&] {
		requireArguments(engine);
		engine->renderer.readCryptomatte(which, ids, coverage, entryCount);
		return SPK_OK;
	});
}

spkResult spkPickPixel(spkEngine engine, uint32_t x, uint32_t y, spkPick* pick)
{
	return guard([&] {
		requireArguments(engine, pick);
		*pick = engine->renderer.pick(x, y);
		return SPK_OK;
	});
}

spkResult spkProcessImage(spkEngine engine, const spkPostSettings* settings, float* rgba, size_t floatCount)
{
	return guard([&] {
		requireArguments(engine, settings, rgba);
		engine->renderer.processImage(*settings, rgba, floatCount);
		return SPK_OK;
	});
}

void spkInitNode(spkNode* node, spkNodeType type)
{
	if (!node)
		return;
	*node = {};
	node->type = type;
	node->texture = SPK_NONE;
	auto set = [node](int input, float x, float y, float z, float w) {
		float* v = node->inputs[input].value;
		v[0] = x;
		v[1] = y;
		v[2] = z;
		v[3] = w;
	};
	auto splat = [&set](int input, float v) { set(input, v, v, v, v); };
	for (spkNodeInput& input : node->inputs)
		input.node = SPK_NONE;
	switch (type)
	{
		case SPK_NODE_OSL:
			// The source and its defaults are only known when the graph is copied.
			for (auto& input : node->inputs)
				input.value[0] = std::numeric_limits<float>::quiet_NaN();
			break;
		case SPK_NODE_CONSTANT: splat(0, 0.5f); break;
		case SPK_NODE_INSTANCE_HIGHLIGHT: splat(0, 1.0f); break;
		case SPK_NODE_VORONOI: splat(0, 12); break;
		case SPK_NODE_C4D_NOISE: splat(0, 1); set(1, 5, 2.1f, 0.25f, 0); splat(4, 1); break;
		case SPK_NODE_COSINE_MIX: splat(0, 0.5f); splat(2, 1); break;
		case SPK_NODE_RAY_SWITCH: for (int i = 0; i < 7; ++i) splat(i, 1); break;
		case SPK_NODE_CURVATURE: splat(0, 1); set(1, 1, 1, 1, 2); set(2, 0.5f, 0.005f, 0, 0); break;
		case SPK_NODE_SINE_WAVE: set(1, 1, 1, 0, 0); break;
		case SPK_NODE_IMAGE_ADJUSTMENT: splat(1, 1); set(2, 1, 0.4f, 0.3f, 1); set(3, 1, 0, 0, 10); set(4, 1, 1, 0, 0.5f); set(5, 1, 0, 100, 0); set(6, 0, 1, 2, 10); set(7, 0, 1, 0, 0); node->flags = 10; break;
		case SPK_NODE_RIDGED_FRACTAL: splat(0, 1); splat(1, 0.8f); splat(2, 0.5f); set(3, 1, 1, 0, 0); set(4, 5, 0.5f, 0, 0); break;
		case SPK_NODE_OUTPUT_TINT: splat(2, 0.2f); splat(3, 1); splat(4, 0.2f); splat(5, 1); break;
		case SPK_NODE_IMAGE_TILES: set(5, 10, 100, 1001, 4); [[fallthrough]];
		case SPK_NODE_IMAGE: splat(0, 1.0f); set(1, 1, 1, 0, 0); break;
		case SPK_NODE_NOISE: splat(0, 1.0f); splat(1, 5.0f); splat(2, 2.0f); splat(3, 0.5f); break;
		case SPK_NODE_FALLOFF: splat(1, 1.0f); splat(2, 1.0f); set(3, 0, 1, 0, 0); break;
		case SPK_NODE_DIRT: splat(0, 1.0f); splat(1, 1.0f); splat(2, 1.0f); break;
		case SPK_NODE_TRIPLANAR: splat(0, 1.0f); splat(1, 1.0f); splat(2, 4.0f); break;
		case SPK_NODE_COLOR_CORRECTION: splat(1, 1.0f); splat(2, 1.0f); splat(3, 1.0f); splat(5, 1.0f); splat(6, 1.0f); break;
		case SPK_NODE_MIX: splat(0, 0.5f); splat(2, 1.0f); break;
		case SPK_NODE_MULTIPLY: splat(0, 1.0f); splat(1, 1.0f); break;
		case SPK_NODE_CLAMP: splat(2, 1.0f); break;
		case SPK_NODE_INSTANCE_RANGE: splat(0, 1.0f); break;
		case SPK_NODE_POLYGON_SIDE: splat(0, 1.0f); break;
		case SPK_NODE_W_COORDINATE: splat(1, 1); break;
		case SPK_NODE_CHECKS: splat(1, 1.0f); set(2, 8, 8, 0, 0); break;
		default: break;
	}
}

float spkDispersionFromAbbe(float ior, float abbe)
{
	// V = (n_d - 1) / (n_F - n_C) with n = A + B / l^2 at 486.1 and 656.3 nm.
	return abbe > 0.0f ? (ior - 1.0f) / (abbe * (1.0f / (0.4861f * 0.4861f) - 1.0f / (0.6563f * 0.6563f))) : 0.0f;
}

void spkInitDaylight(spkDaylight* daylight)
{
	if (!daylight)
		return;
	*daylight = { { 0.4f, 0.7f, 0.5f }, 1.0f, 1.0f, 100.0f, 1.0f, 1.0f, 1.0f, 1.0f, { 0.3f, 0.3f, 0.3f }, {}, {} };
}

void spkInitPostSettings(spkPostSettings* settings)
{
	if (!settings)
		return;
	*settings = {};
	settings->exposure = settings->saturation = settings->contrast = settings->gamma = settings->lutStrength = 1.0f;
	settings->whiteBalance[0] = settings->whiteBalance[1] = settings->whiteBalance[2] = 1.0f;
	settings->glareRays = 6;
	settings->filmGamma = settings->filmExposure = 1.0f;
}

const char* spkGetFilmName(uint32_t film) { return spektra::vk::filmName(film); }

spkResult spkDisplaceMesh(const spkMeshDesc* mesh, const spkDisplacement* const* slots, uint32_t slotCount, uint32_t maxTriangles, const spkDisplacementView* view,
	spkMeshDesc* result, uint32_t* limited, const volatile uint32_t* cancel)
{
	return guard([&] {
		requireArguments(mesh, slots, result);
		*result = {};
		const spektra::DisplacedMesh d = spektra::displaceMesh(*mesh, slots, slotCount, maxTriangles, view, cancel);
		auto copy = [](const auto& source) {
			using T = std::decay_t<decltype(source[0])>;
			T* target = static_cast<T*>(std::malloc(source.size() * sizeof(T)));
			if (!target)
				throw std::bad_alloc();
			std::memcpy(target, source.data(), source.size() * sizeof(T));
			return target;
		};
		try
		{
			result->positions = copy(d.positions);
			result->indices = copy(d.indices);
			result->normals = copy(d.normals);
			result->uvs = copy(d.uvs);
			result->materialSlots = copy(d.slots);
		}
		catch (...)
		{
			spkFreeMesh(result);
			throw;
		}
		result->vertexCount = uint32_t(d.positions.size() / 3);
		result->triangleCount = uint32_t(d.indices.size() / 3);
		result->deformable = mesh->deformable;
		if (limited)
			*limited = d.limited;
		return SPK_OK;
	});
}

void spkFreeMesh(spkMeshDesc* mesh)
{
	if (!mesh)
		return;
	for (const void* block : { static_cast<const void*>(mesh->positions), static_cast<const void*>(mesh->indices), static_cast<const void*>(mesh->normals),
			static_cast<const void*>(mesh->uvs), static_cast<const void*>(mesh->materialSlots) })
		std::free(const_cast<void*>(block));
	*mesh = {};
}

spkResult spkGetMesh(spkEngine engine, uint32_t geometry, spkMeshDesc* mesh)
{
	return guard([&] {
		requireArguments(engine, mesh);
		*mesh = engine->renderer.getMesh(geometry);
		return SPK_OK;
	});
}

spkResult spkSetInteractive(spkEngine engine, uint32_t interactive, double pieceSeconds)
{
	return guard([&] {
		requireArguments(engine);
		engine->renderer.setInteractive(interactive != 0, pieceSeconds);
		engine->interactive = interactive != 0;
		return SPK_OK;
	});
}

#include "osl/OslCompiler.h"

spkResult spkCheckOsl(const char* code, char* message, size_t capacity)
{
	const spkResult result = guard([&] {
		requireArguments(code);
		osl::compile(code, "check_");
		return SPK_OK;
	});
	if (message && capacity)
	{
		const size_t size = result == SPK_OK ? 0 : std::min(capacity - 1, lastError().size());
		std::memcpy(message, lastError().data(), size);
		message[size] = '\0';
	}
	return result;
}

spkResult spkGetOslParameters(const char* code, spkOslParameter* parameters, uint32_t capacity, uint32_t* count)
{
	return guard([&] {
		requireArguments(code, count);
		const auto shader = osl::compile(code, "check_");
		*count = uint32_t(shader.parameters.size());
		for (uint32_t i = 0; parameters && i < std::min(capacity, *count); ++i)
		{
			using osl::Type;
			const auto& p = shader.parameters[i];
			auto& result = parameters[i];
			result = {};
			std::memcpy(result.name, p.name.data(), std::min(sizeof(result.name) - 1, p.name.size()));
			std::memcpy(result.label, p.label.data(), std::min(sizeof(result.label) - 1, p.label.size()));
			result.type = p.type == Type::Int ? 0 : p.type == Type::Float ? 1 : p.type == Type::Color ? 2 : p.type == Type::String ? 4 : 3;
			result.output = p.output;
			std::copy_n(p.values.begin(), std::min(size_t(3), p.values.size()), result.value);
			result.low = p.low;
			result.high = p.high;
		}
		return SPK_OK;
	});
}
