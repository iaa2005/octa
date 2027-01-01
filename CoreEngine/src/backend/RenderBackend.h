// Interface between the backend-independent renderer and one GPU.
//
// A backend owns every resource of a single device. Renderer drives any number of them and
// merges their films, so a CUDA/OptiX backend only has to implement this class.
#pragma once

#include "SharedTypes.h"
#include "spektra/spektra.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace spektra
{

class Error : public std::runtime_error
{
public:
	Error(spkResult code, const std::string& message) : std::runtime_error(message), code_(code) { }
	spkResult code() const { return code_; }

private:
	spkResult code_;
};

using LogFunction = std::function<void(bool isError, const std::string& message)>;

struct GeometryData
{
	uint32_t kind = gpu::kGeometryTriangles;
	std::vector<float> positions;       // xyz per vertex, or xyz + radius per control point
	std::vector<uint32_t> indices;      // 3 per triangle, or first control point per segment
	std::vector<float> normals;
	std::vector<float> uvs;
	std::vector<uint32_t> materialSlots;
	std::vector<float> density;
	std::vector<float> temperature;
	uint32_t grid[3] = {};
	uint32_t segmentsPerStrand = 0;
	uint32_t curveDegree = 0;
	uint32_t primitiveCount = 0;
	bool deformable = false;
};

struct TextureData
{
	std::vector<uint8_t> pixels;        // all mip levels, largest first, tightly packed
	uint32_t levels = 1;
	spkWrapMode wrap = SPK_WRAP_REPEAT;
	uint32_t width = 0;
	uint32_t height = 0;
	spkTextureFormat format = SPK_TEXTURE_RGBA8_SRGB;
};

struct InstanceData
{
	float transform[12];
	gpu::InstanceRecord record;
	uint32_t geometryKind;
	uint32_t mask;
	bool cutOut;                        // some material needs the any-hit opacity test
};

// Device code generated from node graphs. All entry points live in one SPIR-V module.
struct GraphProgram
{
	std::vector<uint32_t> spirv;
	std::vector<std::string> callables; // one per graph
	bool opacity = false;               // graphAnyHit and graphShadowAnyHit are present
	bool solids = false;                // the hit programs of distance fields, with scripts
};

// The same, compiled for one device.
struct CompiledGraphs
{
	virtual ~CompiledGraphs() = default;
};

// What a pipeline consists of besides the fixed programs.
struct GraphTable
{
	struct Entry
	{
		std::shared_ptr<const CompiledGraphs> part;
		uint32_t callable;
	};
	std::vector<Entry> programs;                        // by MaterialRecord::graph
	std::shared_ptr<const CompiledGraphs> opacity;      // any-hit programs, or null
	std::shared_ptr<const CompiledGraphs> solids;       // hit programs of distance fields, or null
};

struct SceneTables
{
	std::vector<InstanceData> instances;
	std::vector<float> motionTransforms;    // [key - 1][instance][12]
	uint32_t motionKeys = 1;
	std::vector<gpu::PunctualLight> punctual;
	std::vector<gpu::float4> graphParameters;
	std::vector<uint32_t> materialTable;
	std::vector<gpu::MaterialRecord> materials;
	std::vector<gpu::VolumeRecord> volumes;
	std::vector<gpu::LightTriangle> lights;
	std::vector<gpu::LightGroup> lightGroups;   // empty without AI light
	uint32_t features = 0;                  // kFeature...: optional parts of the path tracer in use
};

struct FilmData
{
	std::vector<gpu::float4> color;
	std::vector<gpu::float4> albedo;
	std::vector<gpu::float4> normalDepth;
	std::vector<gpu::float4> aovs;      // enabled layers one after another
	std::array<std::vector<gpu::CryptoSlot>, 2> crypto; // object, material
	std::vector<gpu::DeepSlot> deep;    // per pixel the slots of all devices
};

struct PostInput
{
	const FilmData* film = nullptr;         // null: the film on the device itself
	const gpu::float4* denoised = nullptr;  // linear sRGB + alpha from a host side denoiser
	uint32_t samples = 1;
	gpu::CameraRecord camera{};
	spkPostSettings settings{};
	uint32_t regionX = 0, regionY = 0, regionWidth = 0, regionHeight = 0;   // what was rendered of the picture
};

struct BackendStats
{
	uint64_t deviceBytesUsed = 0;
	uint64_t deviceBytesLimit = 0;
	uint64_t hostBytesUsed = 0;
	uint64_t accelerationBytes = 0;
	uint32_t spilledResources = 0;
	uint32_t blasBuilds = 0;
	uint32_t blasRefits = 0;
	uint32_t validationErrors = 0;
	uint32_t convergedPixels = 0;
};

class RenderBackend
{
public:
	virtual ~RenderBackend() = default;

	virtual void setGeometry(uint32_t id, const GeometryData& data) = 0;
	// Same topology as before. Attributes other than positions, indices and normals may have
	// been dropped from data.
	virtual void updatePositions(uint32_t id, const GeometryData& data) = 0;
	// Vertex keys after the first, as in spkSetGeometryMotion. keyCount 1 removes the motion.
	virtual void setGeometryMotion(uint32_t id, const GeometryData& base, std::vector<float> positions,
		std::vector<float> normals, uint32_t keyCount) = 0;
	virtual void removeGeometry(uint32_t id) = 0;
	// May run on any thread while the others render.
	virtual std::shared_ptr<const CompiledGraphs> compileGraphs(const GraphProgram& program) = 0;
	virtual void setGraphTable(const GraphTable& table) = 0;
	// Upper bound for the time one piece of work keeps the GPU busy.
	virtual void setWorkSize(double seconds) = 0;
	virtual void setTexture(uint32_t id, const TextureData& data) = 0;
	virtual void removeTexture(uint32_t id) = 0;
	virtual void setTables(const SceneTables& tables) = 0;
	virtual void setEnvironment(const std::vector<gpu::EnvironmentTexel>& texels) = 0;

	// frame holds every scalar parameter; the backend fills in the addresses.
	// cameraKeys are the shutter keys after frame.camera.
	virtual void beginAccumulation(const gpu::FrameRecord& frame, const std::vector<gpu::CameraRecord>& cameraKeys) = 0;
	// Returns false when cancelled part-way. The film is then only usable after the same sample was
	// rendered again, which continues where it stopped, or after the next begin.
	virtual bool renderSample(uint32_t sampleIndex, const std::atomic<bool>& cancel) = 0;
	// Adds this device's sums to film.
	virtual void accumulateInto(FilmData& film) = 0;
	virtual gpu::PickResult pick(uint32_t x, uint32_t y) = 0;
	virtual void postProcess(const PostInput& input, uint32_t width, uint32_t height, float* rgba) = 0;
	virtual BackendStats stats() const = 0;
};

} // namespace spektra
