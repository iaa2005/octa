#include "vulkan/AccelerationStructures.h"

#include <algorithm>

namespace spektra::vk
{

namespace
{

// Limits per submission. They bound scratch memory and keep each submission far below the
// operating system's GPU watchdog.
constexpr VkDeviceSize kBatchScratch = 256ull << 20;
constexpr uint64_t kBatchPrimitives = 1'000'000;
constexpr VkDeviceSize kBatchCopy = 64ull << 20;

struct Description
{
	VkAccelerationStructureGeometryKHR geometry{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
	VkAccelerationStructureBuildGeometryInfoKHR info{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
	VkAccelerationStructureBuildRangeInfoKHR range{};
};

void describe(const BlasInput& input, Description& d)
{
	if (input.kind == gpu::kGeometryTriangles)
	{
		d.geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
		// Instances that need no cut-out test are forced opaque in the top level.
		d.geometry.flags = VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
		auto& triangles = d.geometry.geometry.triangles;
		triangles = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR };
		triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
		triangles.vertexData.deviceAddress = input.vertices;
		triangles.vertexStride = 12;
		triangles.maxVertex = input.vertexCount - 1;
		triangles.indexType = VK_INDEX_TYPE_UINT32;
		triangles.indexData.deviceAddress = input.indices;
	}
	else
	{
		d.geometry.geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
		d.geometry.flags = input.kind == gpu::kGeometryCurves ? VK_GEOMETRY_OPAQUE_BIT_KHR
			: VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
		auto& boxes = d.geometry.geometry.aabbs;
		boxes = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR };
		boxes.data.deviceAddress = input.boxes;
		boxes.stride = sizeof(VkAabbPositionsKHR);
	}
	d.info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	d.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR
		| (input.updatable ? VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR
			: VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR);
	d.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	d.info.geometryCount = 1;
	d.info.pGeometries = &d.geometry;
	d.range.primitiveCount = input.primitiveCount;
}

void buildBarrier(VkCommandBuffer commands)
{
	VkMemoryBarrier2 barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
	barrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
	barrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_2_TRANSFER_WRITE_BIT;
	barrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_TRANSFER_BIT
		| VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
	barrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR
		| VK_ACCESS_2_SHADER_READ_BIT;
	VkDependencyInfo info{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
	info.memoryBarrierCount = 1;
	info.pMemoryBarriers = &barrier;
	vkCmdPipelineBarrier2(commands, &info);
}

class QueryPool
{
public:
	QueryPool(Device& device, uint32_t count) : device_(device)
	{
		VkQueryPoolCreateInfo info{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
		info.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
		info.queryCount = count;
		check(vkCreateQueryPool(device.handle(), &info, nullptr, &pool_), "vkCreateQueryPool");
	}
	~QueryPool() { vkDestroyQueryPool(device_.handle(), pool_, nullptr); }
	QueryPool(const QueryPool&) = delete;
	QueryPool& operator=(const QueryPool&) = delete;
	VkQueryPool handle() const { return pool_; }

private:
	Device& device_;
	VkQueryPool pool_ = VK_NULL_HANDLE;
};

} // namespace

AccelerationStructure::AccelerationStructure(Device& device, Buffer storage, VkDeviceSize size,
	VkAccelerationStructureTypeKHR type)
	: device_(&device), storage_(std::move(storage))
{
	VkAccelerationStructureCreateInfoKHR info{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
	info.buffer = storage_.handle();
	info.size = size;
	info.type = type;
	check(device.rt().createAccelerationStructure(device.handle(), &info, nullptr, &handle_),
		"vkCreateAccelerationStructureKHR");
	VkAccelerationStructureDeviceAddressInfoKHR address{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
	address.accelerationStructure = handle_;
	address_ = device.rt().getAccelerationStructureAddress(device.handle(), &address);
}

void AccelerationStructure::reset()
{
	if (handle_)
		device_->rt().destroyAccelerationStructure(device_->handle(), handle_, nullptr);
	handle_ = VK_NULL_HANDLE;
	address_ = 0;
	storage_.reset();
	device_ = nullptr;
}

void AccelerationStructure::swap(AccelerationStructure& other) noexcept
{
	std::swap(device_, other.device_);
	std::swap(storage_, other.storage_);
	std::swap(handle_, other.handle_);
	std::swap(address_, other.address_);
}

AccelerationBuilder::AccelerationBuilder(Device& device, ResidencyManager& residency)
	: device_(device), residency_(residency)
{
}

VkDeviceAddress AccelerationBuilder::scratch(VkDeviceSize size)
{
	const VkDeviceSize alignment = device_.accelerationProperties().minAccelerationStructureScratchOffsetAlignment;
	size += alignment;
	if (!scratch_ || scratch_.size() < size)
	{
		scratch_.reset();
		scratch_ = residency_.allocatePinned(size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
	}
	return (scratch_.address() + alignment - 1) / alignment * alignment;
}

std::vector<AccelerationStructure> AccelerationBuilder::buildBottomLevel(size_t count, const BlasSource& source)
{
	std::vector<BlasInput> inputs(count);
	for (size_t i = 0; i < count; ++i)
		inputs[i] = source(i);
	const VkDeviceSize alignment = device_.accelerationProperties().minAccelerationStructureScratchOffsetAlignment;
	std::vector<AccelerationStructure> result(inputs.size());
	std::vector<Description> descriptions(inputs.size());
	std::vector<VkDeviceSize> scratchSizes(inputs.size());
	std::vector<VkDeviceSize> structureSizes(inputs.size());

	for (size_t i = 0; i < inputs.size(); ++i)
	{
		describe(inputs[i], descriptions[i]);
		VkAccelerationStructureBuildSizesInfoKHR sizes{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
		device_.rt().getBuildSizes(device_.handle(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
			&descriptions[i].info, &inputs[i].primitiveCount, &sizes);
		structureSizes[i] = sizes.accelerationStructureSize;
		scratchSizes[i] = (sizes.buildScratchSize + alignment - 1) / alignment * alignment;
	}

	for (size_t begin = 0; begin < inputs.size();)
	{
		size_t end = begin;
		VkDeviceSize batchScratch = 0;
		uint64_t batchPrimitives = 0;
		while (end < inputs.size() && (end == begin || (batchScratch + scratchSizes[end] <= kBatchScratch
			&& batchPrimitives + inputs[end].primitiveCount <= kBatchPrimitives)))
		{
			batchScratch += scratchSizes[end];
			batchPrimitives += inputs[end].primitiveCount;
			++end;
		}

		VkDeviceAddress scratchAddress = scratch(batchScratch);
		std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos;
		std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> ranges;
		std::vector<VkAccelerationStructureKHR> compactable;
		std::vector<size_t> compactableIndex;
		for (size_t i = begin; i < end; ++i)
			result[i] = AccelerationStructure(device_, residency_.allocatePinned(structureSizes[i],
				VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR), structureSizes[i],
				VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR);
		for (size_t i = begin; i < end; ++i)
		{
			describe(source(i), descriptions[i]);
			descriptions[i].info.dstAccelerationStructure = result[i].handle();
			descriptions[i].info.scratchData.deviceAddress = scratchAddress;
			scratchAddress += scratchSizes[i];
			infos.push_back(descriptions[i].info);
			ranges.push_back(&descriptions[i].range);
			if (!inputs[i].updatable)
			{
				compactable.push_back(result[i].handle());
				compactableIndex.push_back(i);
			}
		}

		const uint32_t queryCount = uint32_t(compactable.size());
		QueryPool queries(device_, std::max(queryCount, 1u));
		device_.submit([&](VkCommandBuffer commands) {
			vkCmdResetQueryPool(commands, queries.handle(), 0, std::max(queryCount, 1u));
			device_.rt().cmdBuild(commands, uint32_t(infos.size()), infos.data(), ranges.data());
			buildBarrier(commands);
			if (queryCount)
				device_.rt().cmdWriteProperties(commands, queryCount, compactable.data(),
					VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, queries.handle(), 0);
		});

		if (queryCount)
		{
			std::vector<VkDeviceSize> compactSizes(queryCount);
			check(vkGetQueryPoolResults(device_.handle(), queries.handle(), 0, queryCount,
				queryCount * sizeof(VkDeviceSize), compactSizes.data(), sizeof(VkDeviceSize),
				VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT), "vkGetQueryPoolResults");
			std::vector<AccelerationStructure> compacted(queryCount);
			for (uint32_t i = 0; i < queryCount; ++i)
				compacted[i] = AccelerationStructure(device_, residency_.allocatePinned(compactSizes[i],
					VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR), compactSizes[i],
					VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR);
			// Memory the device touches for the first time is slow, so a large scene is copied in several steps.
			for (uint32_t first = 0, last = 0; first < queryCount; first = last)
			{
				VkDeviceSize copied = 0;
				while (last < queryCount && (last == first || copied + compactSizes[last] <= kBatchCopy))
					copied += compactSizes[last++];
				device_.submit([&](VkCommandBuffer commands) {
					for (uint32_t i = first; i < last; ++i)
					{
						VkCopyAccelerationStructureInfoKHR copy{ VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR };
						copy.src = compactable[i];
						copy.dst = compacted[i].handle();
						copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
						device_.rt().cmdCopy(commands, &copy);
					}
					buildBarrier(commands);
				});
			}
			for (uint32_t i = 0; i < queryCount; ++i)
				result[compactableIndex[i]] = std::move(compacted[i]);
		}
		begin = end;
	}
	return result;
}

void AccelerationBuilder::refitBottomLevel(const AccelerationStructure& structure, const std::function<BlasInput()>& source)
{
	BlasInput input = source();
	Description description;
	describe(input, description);
	VkAccelerationStructureBuildSizesInfoKHR sizes{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
	device_.rt().getBuildSizes(device_.handle(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
		&description.info, &input.primitiveCount, &sizes);
	const VkDeviceAddress scratchAddress = scratch(sizes.updateScratchSize);
	describe(source(), description);
	description.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
	description.info.srcAccelerationStructure = structure.handle();
	description.info.dstAccelerationStructure = structure.handle();
	description.info.scratchData.deviceAddress = scratchAddress;
	const VkAccelerationStructureBuildRangeInfoKHR* range = &description.range;
	device_.submit([&](VkCommandBuffer commands) {
		device_.rt().cmdBuild(commands, 1, &description.info, &range);
		buildBarrier(commands);
	});
}

void AccelerationBuilder::buildTopLevel(std::span<const VkAccelerationStructureInstanceKHR> instances)
{
	const uint32_t count = uint32_t(instances.size());
	if (count > device_.accelerationProperties().maxInstanceCount)
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "too many instances for this device");

	std::vector<uint64_t> references(count);
	for (uint32_t i = 0; i < count; ++i)
		references[i] = instances[i].accelerationStructureReference;

	const VkDeviceSize bytes = std::max<VkDeviceSize>(instances.size_bytes(), sizeof(VkAccelerationStructureInstanceKHR));
	if (!instanceBuffer_ || instanceBuffer_.size() < bytes)
	{
		instanceBuffer_.reset();
		instanceBuffer_ = residency_.allocatePinned(bytes, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
	}
	device_.upload(instanceBuffer_, instances.data(), instances.size_bytes());

	VkAccelerationStructureGeometryKHR geometry{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
	geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	geometry.geometry.instances = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR };
	geometry.geometry.instances.data.deviceAddress = instanceBuffer_.address();

	VkAccelerationStructureBuildGeometryInfoKHR info{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
	info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
	info.geometryCount = 1;
	info.pGeometries = &geometry;
	VkAccelerationStructureBuildSizesInfoKHR sizes{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
	device_.rt().getBuildSizes(device_.handle(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &count, &sizes);

	const bool refit = tlas_ && count > 0 && tlasRefits_ < kMaxTopLevelRefits && references == tlasReferences_;
	VkDeviceSize scratchSize = sizes.buildScratchSize;
	if (refit)
	{
		info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
		info.srcAccelerationStructure = tlas_.handle();
		scratchSize = sizes.updateScratchSize;
		++tlasRefits_;
	}
	else
	{
		info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
		if (!tlas_ || tlas_.size() < sizes.accelerationStructureSize || count != tlasReferences_.size())
		{
			tlas_.reset();
			tlas_ = AccelerationStructure(device_, residency_.allocatePinned(sizes.accelerationStructureSize,
				VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR), sizes.accelerationStructureSize,
				VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR);
		}
		tlasRefits_ = 0;
	}
	info.dstAccelerationStructure = tlas_.handle();
	info.scratchData.deviceAddress = scratch(scratchSize);
	VkAccelerationStructureBuildRangeInfoKHR range{ count, 0, 0, 0 };
	const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
	device_.submit([&](VkCommandBuffer commands) {
		device_.rt().cmdBuild(commands, 1, &info, &ranges);
		buildBarrier(commands);
	});
	tlasReferences_ = std::move(references);
}

} // namespace spektra::vk
