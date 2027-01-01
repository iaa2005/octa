#include "vulkan/DeviceManager.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace spektra::vk
{

namespace
{

constexpr VkDeviceSize kBlockSize = 64ull << 20;

constexpr std::array kRequiredExtensions = {
	VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
	VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
	VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
	VK_KHR_RAY_QUERY_EXTENSION_NAME,
	VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME,
};

VkDeviceSize alignUp(VkDeviceSize value, VkDeviceSize alignment)
{
	return (value + alignment - 1) / alignment * alignment;
}

struct FeatureChain
{
	VkPhysicalDeviceFeatures2 core{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
	VkPhysicalDeviceVulkan12Features v12{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
	VkPhysicalDeviceVulkan13Features v13{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
	VkPhysicalDeviceAccelerationStructureFeaturesKHR acceleration{
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
	VkPhysicalDeviceRayTracingPipelineFeaturesKHR pipeline{
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR };
	VkPhysicalDeviceRayQueryFeaturesKHR query{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };

	FeatureChain()
	{
		core.pNext = &v12;
		v12.pNext = &v13;
		v13.pNext = &acceleration;
		acceleration.pNext = &pipeline;
		pipeline.pNext = &query;
	}
	FeatureChain(const FeatureChain&) = delete;
	FeatureChain& operator=(const FeatureChain&) = delete;

	// Calls visit(name, flag) for every feature the engine depends on.
	template <typename Visit>
	void visitRequired(Visit&& visit)
	{
		visit("shaderInt64", core.features.shaderInt64);
		visit("bufferDeviceAddress", v12.bufferDeviceAddress);
		visit("descriptorIndexing", v12.descriptorIndexing);
		visit("runtimeDescriptorArray", v12.runtimeDescriptorArray);
		visit("descriptorBindingPartiallyBound", v12.descriptorBindingPartiallyBound);
		visit("shaderSampledImageArrayNonUniformIndexing", v12.shaderSampledImageArrayNonUniformIndexing);
		visit("scalarBlockLayout", v12.scalarBlockLayout);
		visit("synchronization2", v13.synchronization2);
		visit("accelerationStructure", acceleration.accelerationStructure);
		visit("rayTracingPipeline", pipeline.rayTracingPipeline);
		visit("rayQuery", query.rayQuery);
		visit("samplerAnisotropy", core.features.samplerAnisotropy);
	}
};

template <typename Function>
void load(VkDevice device, const char* name, Function& target)
{
	target = reinterpret_cast<Function>(vkGetDeviceProcAddr(device, name));
	if (!target)
		throw Error(SPK_ERROR_NO_DEVICE, std::string("driver does not export ") + name);
}

} // namespace

const char* resultName(VkResult result)
{
	switch (result)
	{
		case VK_SUCCESS: return "VK_SUCCESS";
		case VK_NOT_READY: return "VK_NOT_READY";
		case VK_TIMEOUT: return "VK_TIMEOUT";
		case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
		case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
		case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
		case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
		case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
		case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
		case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
		case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
		case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
		case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
		default: return "unlisted VkResult";
	}
}

void check(VkResult result, const char* what)
{
	if (result >= 0)
		return;
	spkResult code = SPK_ERROR_INTERNAL;
	if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY)
		code = SPK_ERROR_OUT_OF_MEMORY;
	else if (result == VK_ERROR_DEVICE_LOST)
		throw Error(SPK_ERROR_DEVICE_LOST, std::string("the graphics card stopped responding and its driver was restarted (") + what
			+ ": VK_ERROR_DEVICE_LOST)");
	throw Error(code, std::string(what) + " failed: " + resultName(result)
		+ " (" + std::to_string(int(result)) + ")");
}

// ---- Memory ------------------------------------------------------------------------------

class MemoryBlock
{
public:
	MemoryBlock(VkDevice device, uint32_t type, VkDeviceSize size, MemoryKind kind, bool linear, bool dedicated)
		: device_(device), type_(type), size_(size), kind_(kind), linear_(linear), dedicated_(dedicated)
	{
		VkMemoryAllocateFlagsInfo flags{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO };
		flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
		VkMemoryAllocateInfo info{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags };
		info.allocationSize = size;
		info.memoryTypeIndex = type;
		check(vkAllocateMemory(device, &info, nullptr, &memory_), "vkAllocateMemory");
		if (kind != MemoryKind::Device)
		{
			VkResult mapped = vkMapMemory(device, memory_, 0, VK_WHOLE_SIZE, 0, &mapped_);
			if (mapped < 0)
			{
				vkFreeMemory(device, memory_, nullptr);
				check(mapped, "vkMapMemory");
			}
		}
		free_.emplace(0, size);
	}
	~MemoryBlock() { vkFreeMemory(device_, memory_, nullptr); }
	MemoryBlock(const MemoryBlock&) = delete;
	MemoryBlock& operator=(const MemoryBlock&) = delete;

	bool matches(uint32_t type, MemoryKind kind, bool linear) const
	{
		return !dedicated_ && type_ == type && kind_ == kind && linear_ == linear;
	}
	bool empty() const { return free_.size() == 1 && free_.begin()->second == size_; }
	bool dedicated() const { return dedicated_; }

	bool allocate(VkDeviceSize size, VkDeviceSize alignment, Allocation& result)
	{
		auto best = free_.end();
		for (auto it = free_.begin(); it != free_.end(); ++it)
		{
			VkDeviceSize start = alignUp(it->first, alignment);
			if (start + size <= it->first + it->second && (best == free_.end() || it->second < best->second))
				best = it;
		}
		if (best == free_.end())
			return false;

		const VkDeviceSize rangeStart = best->first;
		const VkDeviceSize rangeEnd = best->first + best->second;
		const VkDeviceSize start = alignUp(rangeStart, alignment);
		free_.erase(best);
		if (start > rangeStart)
			free_.emplace(rangeStart, start - rangeStart);
		if (start + size < rangeEnd)
			free_.emplace(start + size, rangeEnd - start - size);

		result.memory = memory_;
		result.offset = start;
		result.size = size;
		result.mapped = mapped_ ? static_cast<uint8_t*>(mapped_) + start : nullptr;
		result.kind = kind_;
		result.block = this;
		return true;
	}

	void release(VkDeviceSize offset, VkDeviceSize size)
	{
		auto next = free_.lower_bound(offset);
		if (next != free_.end() && offset + size == next->first)
		{
			size += next->second;
			next = free_.erase(next);
		}
		if (next != free_.begin())
		{
			auto previous = std::prev(next);
			if (previous->first + previous->second == offset)
			{
				previous->second += size;
				return;
			}
		}
		free_.emplace(offset, size);
	}

private:
	VkDevice device_;
	VkDeviceMemory memory_ = VK_NULL_HANDLE;
	void* mapped_ = nullptr;
	uint32_t type_;
	VkDeviceSize size_;
	MemoryKind kind_;
	bool linear_;
	bool dedicated_;
	std::map<VkDeviceSize, VkDeviceSize> free_;     // offset -> size, coalesced
};

MemoryAllocator::MemoryAllocator(VkPhysicalDevice physical, VkDevice device, VkDeviceSize maxAllocation)
	: device_(device), maxAllocation_(maxAllocation)
{
	vkGetPhysicalDeviceMemoryProperties(physical, &properties_);
}

MemoryAllocator::~MemoryAllocator() = default;

int MemoryAllocator::findType(MemoryKind kind, uint32_t typeBits) const
{
	constexpr VkMemoryPropertyFlags kMapped = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	// AMD exposes device-coherent types that are uncached and need a separate feature.
	constexpr VkMemoryPropertyFlags kNever = VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD
		| VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD | VK_MEMORY_PROPERTY_PROTECTED_BIT
		| VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
	int best = -1;
	int bestScore = -1;
	for (uint32_t i = 0; i < properties_.memoryTypeCount; ++i)
	{
		const VkMemoryPropertyFlags flags = properties_.memoryTypes[i].propertyFlags;
		if (!(typeBits & (1u << i)) || (flags & kNever))
			continue;
		const bool local = flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
		const bool visible = flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
		const bool cached = flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
		int score = 0;
		if (kind == MemoryKind::Device)
		{
			if (!local)
				continue;
			score = visible ? 1 : 2;
		}
		else
		{
			if ((flags & kMapped) != kMapped)
				continue;
			score = (local ? 0 : 4) + (cached == (kind == MemoryKind::Readback) ? 2 : 0);
		}
		if (score > bestScore)
		{
			bestScore = score;
			best = int(i);
		}
	}
	return best;
}

bool MemoryAllocator::supports(MemoryKind kind, uint32_t typeBits) const
{
	return findType(kind, typeBits) >= 0;
}

Allocation MemoryAllocator::allocate(const VkMemoryRequirements& requirements, MemoryKind kind, bool linear)
{
	const int type = findType(kind, requirements.memoryTypeBits);
	if (type < 0)
		throw Error(SPK_ERROR_INTERNAL, "no compatible memory type");
	if (requirements.size > maxAllocation_)
		throw Error(SPK_ERROR_OUT_OF_MEMORY, "a single resource of " + std::to_string(requirements.size >> 20)
			+ " MiB exceeds the driver limit of " + std::to_string(maxAllocation_ >> 20) + " MiB");

	Allocation result;
	const bool dedicated = requirements.size > kBlockSize / 4;
	if (!dedicated)
		for (auto& block : blocks_)
			if (block->matches(uint32_t(type), kind, linear)
				&& block->allocate(requirements.size, requirements.alignment, result))
				break;
	if (!result.block)
	{
		blocks_.push_back(std::make_unique<MemoryBlock>(device_, uint32_t(type),
			dedicated ? requirements.size : kBlockSize, kind, linear, dedicated));
		blocks_.back()->allocate(requirements.size, requirements.alignment, result);
	}
	if (kind == MemoryKind::Device)
		deviceBytes_ += result.size;
	return result;
}

void MemoryAllocator::free(Allocation& allocation)
{
	if (!allocation.block)
		return;
	MemoryBlock* block = allocation.block;
	block->release(allocation.offset, allocation.size);
	if (allocation.kind == MemoryKind::Device)
		deviceBytes_ -= allocation.size;
	allocation = {};
	if (block->empty())
		std::erase_if(blocks_, [block](const auto& b) { return b.get() == block; });
}

// ---- Buffer ------------------------------------------------------------------------------

Buffer::Buffer(Device& device, VkDeviceSize size, VkBufferUsageFlags usage, MemoryKind kind)
	: device_(&device), size_(std::max<VkDeviceSize>(size, 16))
{
	VkBufferCreateInfo info{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	info.size = size_;
	info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	check(vkCreateBuffer(device.handle(), &info, nullptr, &handle_), "vkCreateBuffer");
	try
	{
		VkMemoryRequirements requirements;
		vkGetBufferMemoryRequirements(device.handle(), handle_, &requirements);
		// Covers shader binding tables, scratch space and 16-byte rows without special cases.
		requirements.alignment = std::max<VkDeviceSize>(requirements.alignment, 256);
		allocation_ = device.memory().allocate(requirements, kind, true);
		check(vkBindBufferMemory(device.handle(), handle_, allocation_.memory, allocation_.offset), "vkBindBufferMemory");
	}
	catch (...)
	{
		reset();
		throw;
	}
	VkBufferDeviceAddressInfo address{ VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
	address.buffer = handle_;
	address_ = vkGetBufferDeviceAddress(device.handle(), &address);
}

void Buffer::reset()
{
	if (handle_)
	{
		device_->forget(handle_);
		vkDestroyBuffer(device_->handle(), handle_, nullptr);
		device_->memory().free(allocation_);
	}
	device_ = nullptr;
	handle_ = VK_NULL_HANDLE;
	address_ = 0;
	size_ = 0;
	allocation_ = {};
}

void Buffer::swap(Buffer& other) noexcept
{
	std::swap(device_, other.device_);
	std::swap(handle_, other.handle_);
	std::swap(address_, other.address_);
	std::swap(size_, other.size_);
	std::swap(allocation_, other.allocation_);
}

// ---- Device ------------------------------------------------------------------------------

Device::Device(std::shared_ptr<DeviceManager> manager, const GpuInfo& gpu, bool background)
	: manager_(std::move(manager)), gpu_(gpu)
{
	std::vector<const char*> extensions(kRequiredExtensions.begin(), kRequiredExtensions.end());
	if (gpu.memoryBudget)
		extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);

	FeatureChain features;
	features.visitRequired([](const char*, VkBool32& flag) { flag = VK_TRUE; });

	const float priority = 1.0f;
	VkDeviceQueueCreateInfo queue{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
	queue.queueFamilyIndex = gpu.queueFamily;
	queue.queueCount = 1;
	queue.pQueuePriorities = &priority;
	VkDeviceQueueGlobalPriorityCreateInfoKHR global{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR };
	global.globalPriority = VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR;
	if (background && gpu.globalPriority)
	{
		extensions.push_back(VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME);
		queue.pNext = &global;
	}
	VkDeviceCreateInfo info{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features.core };
	info.queueCreateInfoCount = 1;
	info.pQueueCreateInfos = &queue;
	info.enabledExtensionCount = uint32_t(extensions.size());
	info.ppEnabledExtensionNames = extensions.data();
	check(vkCreateDevice(gpu.handle, &info, nullptr, &device_), "vkCreateDevice");

	try
	{
		vkGetDeviceQueue(device_, gpu.queueFamily, 0, &queue_);
		load(device_, "vkCreateAccelerationStructureKHR", rt_.createAccelerationStructure);
		load(device_, "vkDestroyAccelerationStructureKHR", rt_.destroyAccelerationStructure);
		load(device_, "vkGetAccelerationStructureBuildSizesKHR", rt_.getBuildSizes);
		load(device_, "vkGetAccelerationStructureDeviceAddressKHR", rt_.getAccelerationStructureAddress);
		load(device_, "vkCmdBuildAccelerationStructuresKHR", rt_.cmdBuild);
		load(device_, "vkCmdCopyAccelerationStructureKHR", rt_.cmdCopy);
		load(device_, "vkCmdWriteAccelerationStructuresPropertiesKHR", rt_.cmdWriteProperties);
		load(device_, "vkCreateRayTracingPipelinesKHR", rt_.createPipelines);
		load(device_, "vkGetRayTracingShaderGroupHandlesKHR", rt_.getGroupHandles);
		load(device_, "vkCmdTraceRaysKHR", rt_.cmdTraceRays);

		pipelineProperties_.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR;
		accelerationProperties_.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
		pipelineProperties_.pNext = &accelerationProperties_;
		VkPhysicalDeviceMaintenance3Properties limits{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES };
		accelerationProperties_.pNext = &limits;
		VkPhysicalDeviceProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &pipelineProperties_ };
		vkGetPhysicalDeviceProperties2(gpu.handle, &properties);
		pipelineProperties_.pNext = nullptr;
		accelerationProperties_.pNext = nullptr;
		maxAnisotropy_ = std::min(properties.properties.limits.maxSamplerAnisotropy, 16.0f);
		maxTextures_ = std::min({ properties.properties.limits.maxPerStageDescriptorSampledImages,
			properties.properties.limits.maxPerStageDescriptorSamplers,
			properties.properties.limits.maxDescriptorSetSampledImages, properties.properties.limits.maxDescriptorSetSamplers,
			properties.properties.limits.maxPerStageResources - 1, 65536u });

		allocator_ = std::make_unique<MemoryAllocator>(gpu.handle, device_, limits.maxMemoryAllocationSize);

		VkCommandPoolCreateInfo pool{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
		pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		pool.queueFamilyIndex = gpu.queueFamily;
		check(vkCreateCommandPool(device_, &pool, nullptr, &pool_), "vkCreateCommandPool");
		VkCommandBufferAllocateInfo commands{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
		commands.commandPool = pool_;
		commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		commands.commandBufferCount = 1;
		check(vkAllocateCommandBuffers(device_, &commands, &commands_), "vkAllocateCommandBuffers");
		VkFenceCreateInfo fence{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
		check(vkCreateFence(device_, &fence, nullptr, &fence_), "vkCreateFence");
	}
	catch (...)
	{
		allocator_.reset();
		vkDestroyFence(device_, fence_, nullptr);
		vkDestroyCommandPool(device_, pool_, nullptr);
		vkDestroyDevice(device_, nullptr);
		throw;
	}
}

Device::~Device()
{
	vkDeviceWaitIdle(device_);
	staging_.reset();
	allocator_.reset();
	vkDestroyFence(device_, fence_, nullptr);
	vkDestroyCommandPool(device_, pool_, nullptr);
	vkDestroyDevice(device_, nullptr);
}

uint64_t Device::queryBudget() const
{
	VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
	VkPhysicalDeviceMemoryProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,
		gpu_.memoryBudget ? &budget : nullptr };
	vkGetPhysicalDeviceMemoryProperties2(gpu_.handle, &properties);
	uint64_t largest = 0;
	for (uint32_t i = 0; i < properties.memoryProperties.memoryHeapCount; ++i)
	{
		const VkMemoryHeap& heap = properties.memoryProperties.memoryHeaps[i];
		if (heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
			largest = std::max(largest, gpu_.memoryBudget ? budget.heapBudget[i] : heap.size);
	}
	// Leave room for the driver, the desktop and the host application's own viewport.
	return largest / 10 * 9;
}

VkCommandBuffer Device::begin()
{
	VkCommandBufferBeginInfo info{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	check(vkBeginCommandBuffer(commands_, &info), "vkBeginCommandBuffer");
	if (!pending_.empty())
	{
		auto barrier = [this](VkPipelineStageFlags2 stage, VkAccessFlags2 access) {
			VkMemoryBarrier2 memory{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, stage, access };
			VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
			dependency.memoryBarrierCount = 1;
			dependency.pMemoryBarriers = &memory;
			vkCmdPipelineBarrier2(commands_, &dependency);
		};
		std::vector<VkBuffer> written;
		for (const PendingCopy& copy : pending_)
		{
			// A later copy into the same buffer has to win.
			if (std::find(written.begin(), written.end(), copy.target) != written.end())
			{
				barrier(VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
				written.clear();
			}
			written.push_back(copy.target);
			vkCmdCopyBuffer(commands_, staging_->handle(), copy.target, 1, &copy.region);
		}
		barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
		pending_.clear();
	}
	return commands_;
}

void Device::endAndWait(VkCommandBuffer commands, const std::source_location& place)
{
	const auto start = std::chrono::steady_clock::now();
	const auto where = [&] {
		const std::string_view file = place.file_name();
		char text[160];
		std::snprintf(text, sizeof(text), "%.1f s at %s:%u", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(),
			std::string(file.substr(file.find_last_of("\\/") + 1)).c_str(), unsigned(place.line()));
		return std::string(text);
	};
	check(vkEndCommandBuffer(commands), "vkEndCommandBuffer");
	VkCommandBufferSubmitInfo buffer{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO };
	buffer.commandBuffer = commands;
	VkSubmitInfo2 submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
	submit.commandBufferInfoCount = 1;
	submit.pCommandBufferInfos = &buffer;
	check(vkQueueSubmit2(queue_, 1, &submit, fence_), "vkQueueSubmit2");
	VkResult waited = vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX);
	// For tests: the submission with this number, counted over all devices, seems to lose its device.
	static const int lost = std::getenv("SPEKTRA_TEST_DEVICE_LOST") ? std::atoi(std::getenv("SPEKTRA_TEST_DEVICE_LOST")) : 0;
	static std::atomic<int> submissions = 0;
	if (lost > 0 && ++submissions == lost)
		waited = VK_ERROR_DEVICE_LOST;
	if (waited < 0)
		manager_->log(true, std::string("the GPU gave up after ") + where());
	check(waited, "vkWaitForFences");
	if (std::chrono::steady_clock::now() - start > std::chrono::milliseconds(300))
		manager_->log(false, "a long piece of work: " + where());
	check(vkResetFences(device_, 1, &fence_), "vkResetFences");
	stagingUsed_ = 0;
}

Buffer& Device::staging()
{
	if (!staging_)
		staging_ = std::make_unique<Buffer>(*this, kStagingSize,
			VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryKind::Host);
	if (!pending_.empty())
		submit([](VkCommandBuffer) { });
	stagingUsed_ = 0;
	return *staging_;
}

void Device::forget(VkBuffer target)
{
	std::erase_if(pending_, [target](const PendingCopy& copy) { return copy.target == target; });
}

void Device::upload(const Buffer& target, const void* data, VkDeviceSize size, VkDeviceSize offset)
{
	if (size == 0)
		return;
	const auto* bytes = static_cast<const uint8_t*>(data);
	if (target.mapped())
	{
		std::memcpy(static_cast<uint8_t*>(target.mapped()) + offset, bytes, size);
		return;
	}
	for (VkDeviceSize done = 0; done < size;)
	{
		if (!staging_ || stagingUsed_ + 16 > kStagingSize)
			staging();
		const VkDeviceSize chunk = std::min(size - done, kStagingSize - stagingUsed_);
		std::memcpy(static_cast<uint8_t*>(staging_->mapped()) + stagingUsed_, bytes + done, chunk);
		pending_.push_back({ target.handle(), { stagingUsed_, offset + done, chunk } });
		stagingUsed_ = std::min((stagingUsed_ + chunk + 15) / 16 * 16, kStagingSize);
		done += chunk;
	}
}

// ---- DeviceManager -------------------------------------------------------------------------

DeviceManager::DeviceManager(bool validation, LogFunction log) : log_(std::move(log))
{
	std::vector<const char*> layers;
	std::vector<const char*> extensions;
	if (validation)
	{
		uint32_t count = 0;
		vkEnumerateInstanceLayerProperties(&count, nullptr);
		std::vector<VkLayerProperties> available(count);
		vkEnumerateInstanceLayerProperties(&count, available.data());
		const char* name = "VK_LAYER_KHRONOS_validation";
		if (std::any_of(available.begin(), available.end(),
			[&](const VkLayerProperties& l) { return std::strcmp(l.layerName, name) == 0; }))
		{
			layers.push_back(name);
			extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
		}
		else
			this->log(true, "Vulkan validation was requested but the layer is not installed");
	}

	VkDebugUtilsMessengerCreateInfoEXT messenger{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
	messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
	messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
	messenger.pfnUserCallback = onDebugMessage;
	messenger.pUserData = this;

	VkApplicationInfo application{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
	application.pApplicationName = "Octa";
	application.pEngineName = "Octa";
	application.apiVersion = VK_API_VERSION_1_3;
	VkInstanceCreateInfo info{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, layers.empty() ? nullptr : &messenger };
	info.pApplicationInfo = &application;
	info.enabledLayerCount = uint32_t(layers.size());
	info.ppEnabledLayerNames = layers.data();
	info.enabledExtensionCount = uint32_t(extensions.size());
	info.ppEnabledExtensionNames = extensions.data();
	check(vkCreateInstance(&info, nullptr, &instance_), "vkCreateInstance");

	if (!layers.empty())
	{
		auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
			vkGetInstanceProcAddr(instance_, "vkCreateDebugUtilsMessengerEXT"));
		if (create)
			create(instance_, &messenger, nullptr, &messenger_);
	}

	uint32_t count = 0;
	vkEnumeratePhysicalDevices(instance_, &count, nullptr);
	std::vector<VkPhysicalDevice> devices(count);
	vkEnumeratePhysicalDevices(instance_, &count, devices.data());
	for (VkPhysicalDevice device : devices)
		gpus_.push_back(inspect(device));
}

DeviceManager::~DeviceManager()
{
	if (messenger_)
	{
		auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
			vkGetInstanceProcAddr(instance_, "vkDestroyDebugUtilsMessengerEXT"));
		if (destroy)
			destroy(instance_, messenger_, nullptr);
	}
	vkDestroyInstance(instance_, nullptr);
}

void DeviceManager::log(bool isError, const std::string& message) const
{
	if (!log_)
		return;
	std::lock_guard lock(logMutex_);
	log_(isError, message);
}

VKAPI_ATTR VkBool32 VKAPI_CALL DeviceManager::onDebugMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
	VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void* user)
{
	auto* self = static_cast<DeviceManager*>(user);
	const bool isError = severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
	if (isError)
		++self->validationErrors_;
	self->log(isError, std::string("Vulkan: ") + data->pMessage);
	return VK_FALSE;
}

GpuInfo DeviceManager::inspect(VkPhysicalDevice physical) const
{
	GpuInfo gpu;
	gpu.handle = physical;

	VkPhysicalDeviceDriverProperties driver{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
	VkPhysicalDeviceProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
	vkGetPhysicalDeviceProperties(physical, &properties.properties);
	gpu.name = properties.properties.deviceName;
	gpu.apiVersion = properties.properties.apiVersion;
	gpu.integrated = properties.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;

	VkPhysicalDeviceMemoryProperties memory;
	vkGetPhysicalDeviceMemoryProperties(physical, &memory);
	for (uint32_t i = 0; i < memory.memoryHeapCount; ++i)
		if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
			gpu.memoryBytes = std::max<uint64_t>(gpu.memoryBytes, memory.memoryHeaps[i].size);

	if (gpu.apiVersion < VK_API_VERSION_1_3)
	{
		gpu.unsupportedReason = "Vulkan 1.3 is required; update the graphics driver";
		return gpu;
	}
	properties.pNext = &driver;
	vkGetPhysicalDeviceProperties2(physical, &properties);
	gpu.driver = std::string(driver.driverName) + " " + driver.driverInfo;

	uint32_t count = 0;
	vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
	std::vector<VkExtensionProperties> extensions(count);
	vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.data());
	auto has = [&](const char* name) {
		return std::any_of(extensions.begin(), extensions.end(),
			[&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
	};
	for (const char* name : kRequiredExtensions)
		if (!has(name))
		{
			gpu.unsupportedReason = std::string("missing extension ") + name;
			return gpu;
		}
	gpu.memoryBudget = has(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
	gpu.globalPriority = has(VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME);

	FeatureChain features;
	vkGetPhysicalDeviceFeatures2(physical, &features.core);
	features.visitRequired([&](const char* name, VkBool32& flag) {
		if (!flag && gpu.unsupportedReason.empty())
			gpu.unsupportedReason = std::string("missing feature ") + name;
	});

	// Ray tracing only needs compute. A compute-only family keeps the host viewport smooth.
	vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
	std::vector<VkQueueFamilyProperties> families(count);
	vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
	int chosen = -1;
	for (uint32_t i = 0; i < count; ++i)
	{
		if (!(families[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
			continue;
		if (chosen < 0 || !(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
			chosen = int(i);
		if (!(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
			break;
	}
	if (chosen < 0 && gpu.unsupportedReason.empty())
		gpu.unsupportedReason = "no compute queue";
	gpu.queueFamily = uint32_t(std::max(chosen, 0));
	return gpu;
}

uint32_t DeviceManager::bestGpu() const
{
	int best = -1;
	auto better = [](const GpuInfo& a, const GpuInfo& b) {
		return a.integrated != b.integrated ? !a.integrated : a.memoryBytes > b.memoryBytes;
	};
	for (size_t i = 0; i < gpus_.size(); ++i)
		if (gpus_[i].unsupportedReason.empty() && (best < 0 || better(gpus_[i], gpus_[size_t(best)])))
			best = int(i);
	if (best >= 0)
		return uint32_t(best);
	std::string message = "no GPU with hardware ray tracing was found";
	for (const GpuInfo& gpu : gpus_)
		message += "; " + gpu.name + ": " + gpu.unsupportedReason;
	throw Error(SPK_ERROR_NO_DEVICE, message);
}

std::unique_ptr<Device> DeviceManager::createDevice(uint32_t index, bool background)
{
	if (index >= gpus_.size())
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "device index " + std::to_string(index) + " does not exist");
	const GpuInfo& gpu = gpus_[index];
	if (!gpu.unsupportedReason.empty())
		throw Error(SPK_ERROR_NO_DEVICE, gpu.name + ": " + gpu.unsupportedReason);
	log(false, "using " + gpu.name + " (" + gpu.driver + ")");
	return std::make_unique<Device>(shared_from_this(), gpu, background);
}

} // namespace spektra::vk
