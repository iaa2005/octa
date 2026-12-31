// Ray tracing pipeline and its shader binding table.
#pragma once

#include "vulkan/DeviceManager.h"

#include <array>
#include <memory>
#include <span>
#include <string>

namespace spektra::vk
{

// Keeps compiled shaders across pipeline rebuilds and, with a file, across sessions.
class PipelineCache
{
public:
	PipelineCache(Device& device, std::string file);    // UTF-8, may be empty
	~PipelineCache();
	PipelineCache(const PipelineCache&) = delete;
	PipelineCache& operator=(const PipelineCache&) = delete;

	VkPipelineCache handle() const { return handle_; }
	void save();

private:
	Device& device_;
	std::string file_;
	std::vector<char> saved_;
	VkPipelineCache handle_ = VK_NULL_HANDLE;
};

// Entry points are referenced as { module, name }; an empty name leaves a stage out.
struct ShaderEntry
{
	std::span<const uint32_t> module;
	const char* name = nullptr;
};

struct ShaderGroup
{
	enum class Kind { Raygen, Miss, Callable, Triangles, Procedural };
	Kind kind = Kind::Miss;
	ShaderEntry general;            // raygen, miss, callable
	ShaderEntry closestHit;
	ShaderEntry anyHit;
	ShaderEntry intersection;
};

// Pipeline assembled from separately compiled libraries. The path tracer itself is by far the
// largest program and never changes, so replacing the generated part only relinks.
class RayTracingPipeline
{
public:
	RayTracingPipeline(Device& device, PipelineCache& cache, uint32_t maxTextures);
	~RayTracingPipeline();
	RayTracingPipeline(const RayTracingPipeline&) = delete;
	RayTracingPipeline& operator=(const RayTracingPipeline&) = delete;

	struct Library
	{
		explicit Library(VkDevice device) : device(device) { }
		~Library() { vkDestroyPipeline(device, pipeline, nullptr); }
		Library(const Library&) = delete;
		Library& operator=(const Library&) = delete;

		VkDevice device;
		VkPipeline pipeline = VK_NULL_HANDLE;
		uint32_t groupCount = 0;
	};
	// Compiles groups into a library. May run on any thread, also next to rendering.
	std::shared_ptr<const Library> compile(const std::vector<ShaderGroup>& groups) const;

	// Position of a group in the shader binding table.
	struct GroupReference
	{
		const Library* library;
		uint32_t group;
	};
	struct Table
	{
		std::vector<GroupReference> raygen, miss, hit, callable;
	};
	// Links the referenced libraries and writes the table. Nothing changes on failure.
	void link(const Table& table);

	void bindTopLevel(VkAccelerationStructureKHR structure);
	void bindTexture(uint32_t slot, VkImageView view, spkWrapMode wrap);

	void trace(VkCommandBuffer commands, uint32_t raygen, const gpu::DispatchConstants& constants, uint32_t width, uint32_t height) const;

private:
	void createLayouts(uint32_t maxTextures);
	void destroy();

	Device& device_;
	PipelineCache& cache_;
	std::array<VkSampler, 4> samplers_{};    // indexed by spkWrapMode
	VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
	VkPipelineLayout layout_ = VK_NULL_HANDLE;
	VkDescriptorPool pool_ = VK_NULL_HANDLE;
	VkDescriptorSet set_ = VK_NULL_HANDLE;
	VkPipeline pipeline_ = VK_NULL_HANDLE;
	Buffer bindingTable_;
	std::vector<VkStridedDeviceAddressRegionKHR> raygenRegions_;
	VkStridedDeviceAddressRegionKHR missRegion_{};
	VkStridedDeviceAddressRegionKHR hitRegion_{};
	VkStridedDeviceAddressRegionKHR callableRegion_{};
};

} // namespace spektra::vk
