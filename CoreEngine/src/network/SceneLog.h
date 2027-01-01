// What an engine was told about its scene, as files named by their content. Other computers ask for the files they do not
// have yet and build the same scene from them.
#pragma once

#include "backend/RenderBackend.h"

#include <filesystem>
#include <map>
#include <mutex>
#include <string>

namespace spektra
{
class Renderer;
}

namespace spektra::net
{

// SHA-256 as 64 hexadecimal digits.
std::string hashOf(const void* data, size_t size);
bool isHash(const std::string& text);

// One part of a scene: a mesh, a picture, all materials, the camera ..
struct Part
{
	std::string key;        // "mesh/12", "materials"
	std::string hash;
	uint64_t size = 0;
};

// Collects the parts while a scene is built.
class SceneLog
{
public:
	explicit SceneLog(std::filesystem::path folder);

	void mesh(uint32_t id, const spkMeshDesc& desc);
	void curves(uint32_t id, const spkCurvesDesc& desc);
	void volume(uint32_t id, const spkVolumeDesc& desc);
	void sdf(uint32_t id, const spkSdfDesc& desc);
	void positions(uint32_t id, const float* positions, const float* normals);
	void geometryMotion(uint32_t id, const float* positions, const float* normals, uint32_t keyCount);
	void destroyGeometry(uint32_t id);
	void texture(uint32_t id, const spkTextureDesc& desc);
	void ies(uint32_t id, const char* text, size_t length);
	void destroyTexture(uint32_t id);
	void materials(const spkMaterial* materials, uint32_t count);
	void instances(const spkInstance* instances, uint32_t count, const uint32_t* table, uint32_t tableCount);
	void instanceMotion(const float* transforms, uint32_t keyCount);
	void lights(const spkLight* lights, uint32_t count);
	void camera(const spkCamera& camera);
	void cameraMotion(const spkCamera* cameras, uint32_t keyCount);
	void environment(const spkEnvironment& environment);
	void daylight(const spkDaylight& daylight);
	void backplate(const spkBackplate& backplate);
	void settings(const spkRenderSettings& settings);

	// Grows with every change.
	uint64_t revision();
	// Seconds since the last change.
	double quietFor();
	// The list of parts in the order in which they have to be given to an engine.
	std::string manifest();
	const std::filesystem::path& folder() const { return folder_; }

private:
	struct Sizes
	{
		size_t positions = 0, normals = 0;
	};
	void put(const std::string& key, const std::vector<uint8_t>& bytes);
	void drop(const std::string& key);

	std::mutex mutex_;
	std::filesystem::path folder_;
	std::map<std::string, Part> parts_;
	std::map<uint32_t, Sizes> sizes_;
	uint32_t instanceCount_ = 0;
	uint64_t revision_ = 1;
	double changed_ = 0.0;
};

// Builds the scene of a list in another engine, and changes it when the next list comes.
class SceneReader
{
public:
	// seed: this engine draws other random numbers than all others.
	void apply(Renderer& renderer, const std::filesystem::path& folder, const std::string& manifest, uint32_t seed);

private:
	std::map<std::string, std::string> applied_;        // key -> hash
	std::map<uint32_t, uint32_t> geometries_, textures_; // numbers there -> numbers here
	uint32_t seed_ = 0;
};

std::vector<uint8_t> readFile(const std::filesystem::path& path);
// Through a temporary name, so that nobody sees half a file.
void writeFile(const std::filesystem::path& path, const void* data, size_t size);

} // namespace spektra::net
