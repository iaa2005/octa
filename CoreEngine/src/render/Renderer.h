// Backend-independent renderer: validates and stores the scene, prepares light sampling
// tables, distributes samples over devices, and merges their films.
#pragma once

#include "backend/RenderBackend.h"
#include "material/ShaderGraphCompiler.h"
#include "post/OidnDenoiser.h"

#include <map>
#include <mutex>
#include <thread>
#include <set>

namespace spektra
{

class Renderer
{
public:
	Renderer(std::vector<std::unique_ptr<RenderBackend>> backends, LogFunction log);

	uint32_t createMesh(const spkMeshDesc& desc);
	bool keepMeshes = false;        // set before the first mesh; see spkEngineDesc
	spkMeshDesc getMesh(uint32_t id);
	uint32_t createCurves(const spkCurvesDesc& desc);
	uint32_t createVolume(const spkVolumeDesc& desc);
	uint32_t createSdf(const spkSdfDesc& desc);
	void updatePositions(uint32_t geometry, const float* positions, const float* normals);
	void destroyGeometry(uint32_t geometry);
	void setGeometryMotion(uint32_t geometry, const float* positions, const float* normals, uint32_t keyCount);
	uint32_t createTexture(const spkTextureDesc& desc);
	uint32_t createIesTexture(const char* text, size_t length, float* peakCandela);
	void destroyTexture(uint32_t texture);
	void setMaterials(const spkMaterial* materials, uint32_t count);
	void setInstances(const spkInstance* instances, uint32_t count, const uint32_t* table, uint32_t tableCount);
	void setInstanceMotion(const float* transforms, uint32_t keyCount);
	void setLights(const spkLight* lights, uint32_t count);
	void setCamera(const spkCamera& camera);
	void setCameraMotion(const spkCamera* cameras, uint32_t keyCount);
	void setEnvironment(const spkEnvironment& environment);
	void setBackplate(const spkBackplate& backplate);
	void setDaylight(const spkDaylight& daylight);
	void setSettings(const spkRenderSettings& settings);

	// Returns false when cancelled. Accumulation restarts on the next call in that case.
	bool render(uint32_t samples);
	void cancel() { cancel_ = true; }
	void setInteractive(bool interactive, double pieceSeconds);
	void readImage(spkImage image, float* rgba, size_t floatCount);
	void readCryptomatte(uint32_t which, uint32_t* ids, float* coverage, size_t entryCount);
	// Returns the size of the picture.
	std::pair<uint32_t, uint32_t> readDeep(std::vector<uint32_t>& counts, std::vector<spkDeepSample>& samples);
	spkPick pick(uint32_t x, uint32_t y);
	void processImage(const spkPostSettings& settings, float* rgba, size_t floatCount);
	spkStats stats();

	// For scenes from other computers, whose numbers have to be checked before they are used.
	void checkPositions(uint32_t geometry, size_t positions, size_t normals, size_t keys);
	void checkInstanceMotion(size_t count, uint32_t keyCount);

	// The sums of this engine alone. False while there is nothing to read.
	struct Film
	{
		uint32_t width = 0, height = 0, layers = 0, samples = 0;
		FilmData data;          // without cryptomatte and depths
	};
	bool readFilm(Film& film);
	// Samples that other computers have rendered of the same picture, all of them together. They replace the ones of before
	// and are gone when the scene changes.
	void setRemoteFilm(Film film);

	struct Bounds
	{
		float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
		bool valid() const { return lo[0] <= hi[0]; }
		void add(const Bounds& other);
		Bounds transformed(const float* matrix) const;
	};

private:
	struct StoredGeometry
	{
		GeometryData data;
		uint32_t slotCount = 1;
		float maxDensity = 0.0f;
		bool moving = false;
		Bounds bounds;
		std::vector<uint32_t> pictures;     // textures of reliefs on distance fields
	};
	struct StoredMaterial
	{
		spkMaterial values;
		std::shared_ptr<const GraphData> graph;
		std::shared_ptr<const GraphData> active;    // what is rendered: an older one while graph is compiled
		uint32_t program = SPK_NONE;                // of active
	};

	uint32_t addGeometry(StoredGeometry geometry);
	StoredGeometry& geometry(uint32_t id);
	uint32_t addTexture(TextureData data);
	void applyEnvironment(const spkEnvironment& environment);
	void setSun(const spkDaylight& daylight, const float (&irradiance)[3], float angularRadius);
	// Graphs on their way through the compilers.
	struct GraphJob
	{
		std::map<uint32_t, std::shared_ptr<const GraphData>> graphs;    // new ones by program index
		std::map<uint32_t, std::shared_ptr<const GraphData>> hits;      // all that decide hits
		std::vector<std::string> keys;                                  // of graphs, in order
		std::vector<std::shared_ptr<const CompiledGraphs>> parts, opacity;  // per device
		std::string error;
		double seconds = 0.0;
		std::atomic<bool> finished{ false };
		std::jthread thread;
	};
	void updateGraphPrograms();
	void runGraphJob(GraphJob& job);
	void installGraphJob(GraphJob& job);
	void collectFilm();
	void prepare();
	SceneTables buildTables();
	void buildLightGroups(SceneTables& tables, const std::vector<double>& trianglePowers, double totalPower, const std::vector<double>& punctual, size_t emitterCount,
		const std::function<std::array<uint32_t, 3>(size_t)>& emitter);
	void forEachBackend(const std::function<void(RenderBackend&)>& work);

	std::mutex mutex_;
	std::vector<std::unique_ptr<RenderBackend>> backends_;
	std::map<uint32_t, StoredGeometry> geometries_;
	std::map<uint32_t, bool> textures_;
	std::vector<StoredMaterial> materials_;
	std::vector<spkLight> lights_;
	std::vector<spkLight> sun_;             // at most one, from the daylight
	std::vector<float> motionTransforms_;
	uint32_t motionKeys_ = 1;
	std::vector<gpu::CameraRecord> cameraKeys_;
	std::vector<spkInstance> instances_;
	std::vector<uint32_t> materialTable_;
	gpu::FrameRecord frame_{};
	uint32_t features_ = SPK_NONE;          // of the last tables
	bool specialSettings_ = false;          // the settings ask for the program with everything
	float photonRadius_ = 0.0f;
	float aiLight_ = 0.0f;
	ShaderGraphCompiler compiler_;          // used by one job at a time
	std::map<std::string, uint32_t> programs_;  // structure of the compiled graphs
	std::vector<GraphTable> graphTables_;   // per device
	std::map<std::string, uint32_t> scripts_;   // code of shapes, numbered as they came
	size_t compiledScripts_ = 0;
	std::set<uint32_t> hitPrograms_;        // in the current any-hit programs
	std::set<std::string> failedGraphs_;
	std::unique_ptr<GraphJob> graphJob_;
	bool interactive_ = false;
	uint32_t graphCompilations_ = 0;
	double graphCompileSeconds_ = 0.0;
	LogFunction log_;
	std::unique_ptr<OidnDenoiser> oidn_;
	std::string oidnPath_;
	bool oidnTried_ = false;
	spkDenoiser denoiserUsed_ = SPK_DENOISER_NONE;
	uint64_t visibleTriangles_ = 0;
	bool hasCamera_ = false;
	float autoFocusFallback_ = 0.0f;
	bool tablesDirty_ = true;
	bool restart_ = true;
	bool partial_ = false;                  // a cancelled sample waits for its other half
	std::atomic<bool> cancel_{ false };
	uint32_t samples_ = 0;
	double throughput_ = 0.0;
	FilmData film_;
	uint32_t filmSamples_ = 0;
	Film remote_;                           // samples 0: none
	uint32_t total() const { return samples_ + remote_.samples; }
};

} // namespace spektra
