// Vulkan instance, GPU discovery, logical devices, and device memory.
#pragma once

#include "backend/RenderBackend.h"

#include <vulkan/vulkan.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <source_location>
#include <string>
#include <vector>

namespace spektra::vk
{

const char* resultName(VkResult result);
// Throws spektra::Error for any failure code.
void check(VkResult result, const char* what);

enum class MemoryKind
{
	Device,         // video memory
	Host,           // system memory the GPU reads over the bus; persistently mapped
	Readback        // cached system memory for results; persistently mapped
};

class MemoryBlock;

struct Allocation
{
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkDeviceSize offset = 0;
	VkDeviceSize size = 0;
	void* mapped = nullptr;
	MemoryKind kind = MemoryKind::Device;
	MemoryBlock* block = nullptr;
};

// Best-fit sub-allocator. Drivers cap the number of vkAllocateMemory calls (often at 4096),
// which a scene with thousands of meshes would exceed without it.
class MemoryAllocator
{
public:
	MemoryAllocator(VkPhysicalDevice physical, VkDevice device, VkDeviceSize maxAllocation);
	~MemoryAllocator();
	MemoryAllocator(const MemoryAllocator&) = delete;
	MemoryAllocator& operator=(const MemoryAllocator&) = delete;

	bool supports(MemoryKind kind, uint32_t typeBits) const;
	// linear separates buffers from optimally tiled images (bufferImageGranularity).
	Allocation allocate(const VkMemoryRequirements& requirements, MemoryKind kind, bool linear);
	void free(Allocation& allocation);

	uint64_t deviceBytes() const { return deviceBytes_; }

private:
	int findType(MemoryKind kind, uint32_t typeBits) const;

	VkDevice device_;
	VkPhysicalDeviceMemoryProperties properties_{};
	VkDeviceSize maxAllocation_;
	std::vector<std::unique_ptr<MemoryBlock>> blocks_;
	std::atomic<uint64_t> deviceBytes_{ 0 };
};

struct RayTracingFunctions
{
	PFN_vkCreateAccelerationStructureKHR createAccelerationStructure;
	PFN_vkDestroyAccelerationStructureKHR destroyAccelerationStructure;
	PFN_vkGetAccelerationStructureBuildSizesKHR getBuildSizes;
	PFN_vkGetAccelerationStructureDeviceAddressKHR getAccelerationStructureAddress;
	PFN_vkCmdBuildAccelerationStructuresKHR cmdBuild;
	PFN_vkCmdCopyAccelerationStructureKHR cmdCopy;
	PFN_vkCmdWriteAccelerationStructuresPropertiesKHR cmdWriteProperties;
	PFN_vkCreateRayTracingPipelinesKHR createPipelines;
	PFN_vkGetRayTracingShaderGroupHandlesKHR getGroupHandles;
	PFN_vkCmdTraceRaysKHR cmdTraceRays;
};

class Device;

class Buffer
{
public:
	Buffer() = default;
	Buffer(Device& device, VkDeviceSize size, VkBufferUsageFlags usage, MemoryKind kind);
	~Buffer() { reset(); }
	Buffer(Buffer&& other) noexcept { swap(other); }
	Buffer& operator=(Buffer&& other) noexcept
	{
		if (this != &other)
		{
			reset();
			swap(other);
		}
		return *this;
	}

	void reset();
	explicit operator bool() const { return handle_ != VK_NULL_HANDLE; }
	VkBuffer handle() const { return handle_; }
	VkDeviceAddress address() const { return address_; }
	VkDeviceSize size() const { return size_; }
	MemoryKind kind() const { return allocation_.kind; }
	void* mapped() const { return allocation_.mapped; }

private:
	void swap(Buffer& other) noexcept;

	Device* device_ = nullptr;
	VkBuffer handle_ = VK_NULL_HANDLE;
	VkDeviceAddress address_ = 0;
	VkDeviceSize size_ = 0;
	Allocation allocation_;
};

struct GpuInfo
{
	VkPhysicalDevice handle = VK_NULL_HANDLE;
	std::string name;
	std::string driver;
	std::string unsupportedReason;
	uint64_t memoryBytes = 0;
	uint32_t queueFamily = 0;
	uint32_t apiVersion = 0;
	bool integrated = false;
	bool memoryBudget = false;
	bool globalPriority = false;
};

class DeviceManager;

// One logical device. Used by a single thread at a time.
class Device
{
public:
	// background: the desktop and other programs get the GPU first, where the driver can do that.
	Device(std::shared_ptr<DeviceManager> manager, const GpuInfo& gpu, bool background);
	~Device();
	Device(const Device&) = delete;
	Device& operator=(const Device&) = delete;

	VkDevice handle() const { return device_; }
	const GpuInfo& gpu() const { return gpu_; }
	const RayTracingFunctions& rt() const { return rt_; }
	MemoryAllocator& memory() { return *allocator_; }
	const DeviceManager& manager() const { return *manager_; }

	const VkPhysicalDeviceRayTracingPipelinePropertiesKHR& pipelineProperties() const { return pipelineProperties_; }
	const VkPhysicalDeviceAccelerationStructurePropertiesKHR& accelerationProperties() const { return accelerationProperties_; }
	uint32_t maxTextures() const { return maxTextures_; }
	float maxAnisotropy() const { return maxAnisotropy_; }

	// Memory this process may still use on the device according to the driver.
	uint64_t queryBudget() const;

	// Records commands, submits them, and waits for completion. Windows resets a device that works on one submission for
	// about two seconds, so long ones are written down.
	template <typename Record>
	void submit(Record&& record, const std::source_location place = std::source_location::current())
	{
		VkCommandBuffer commands = begin();
		record(commands);
		endAndWait(commands, place);
	}

	// Copies host data into any buffer, directly when it is mapped. Otherwise the copy becomes the
	// beginning of the next submission: in large scenes every submission costs milliseconds.
	void upload(const Buffer& target, const void* data, VkDeviceSize size, VkDeviceSize offset = 0);
	// The whole staging buffer, free for direct use until the next upload.
	Buffer& staging();
	// Drops copies into a buffer that is about to be destroyed.
	void forget(VkBuffer target);

	static constexpr VkDeviceSize kStagingSize = 32ull << 20;

private:
	VkCommandBuffer begin();
	void endAndWait(VkCommandBuffer commands, const std::source_location& place);

	std::shared_ptr<DeviceManager> manager_;
	GpuInfo gpu_;
	VkDevice device_ = VK_NULL_HANDLE;
	VkQueue queue_ = VK_NULL_HANDLE;
	VkCommandPool pool_ = VK_NULL_HANDLE;
	VkCommandBuffer commands_ = VK_NULL_HANDLE;
	VkFence fence_ = VK_NULL_HANDLE;
	RayTracingFunctions rt_{};
	VkPhysicalDeviceRayTracingPipelinePropertiesKHR pipelineProperties_{};
	VkPhysicalDeviceAccelerationStructurePropertiesKHR accelerationProperties_{};
	uint32_t maxTextures_ = 0;
	float maxAnisotropy_ = 1.0f;
	std::unique_ptr<MemoryAllocator> allocator_;
	std::unique_ptr<Buffer> staging_;
	struct PendingCopy
	{
		VkBuffer target;
		VkBufferCopy region;
	};
	std::vector<PendingCopy> pending_;
	VkDeviceSize stagingUsed_ = 0;
};

class DeviceManager : public std::enable_shared_from_this<DeviceManager>
{
public:
	DeviceManager(bool validation, LogFunction log);
	~DeviceManager();
	DeviceManager(const DeviceManager&) = delete;
	DeviceManager& operator=(const DeviceManager&) = delete;

	const std::vector<GpuInfo>& gpus() const { return gpus_; }
	// Supported discrete GPUs first, then by memory. Throws when nothing can render.
	uint32_t bestGpu() const;
	std::unique_ptr<Device> createDevice(uint32_t index, bool background);

	uint32_t validationErrors() const { return validationErrors_; }
	void log(bool isError, const std::string& message) const;

private:
	static VKAPI_ATTR VkBool32 VKAPI_CALL onDebugMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
		VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT* data, void* user);
	GpuInfo inspect(VkPhysicalDevice physical) const;

	VkInstance instance_ = VK_NULL_HANDLE;
	VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
	LogFunction log_;
	mutable std::mutex logMutex_;
	std::atomic<uint32_t> validationErrors_{ 0 };
	std::vector<GpuInfo> gpus_;
};

} // namespace spektra::vk
