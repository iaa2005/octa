// Bottom level (one per geometry) and top level (instances) acceleration structures.
#pragma once

#include "vulkan/ResidencyManager.h"

#include <functional>
#include <span>

namespace spektra::vk
{

struct BlasInput
{
	uint32_t kind = gpu::kGeometryTriangles;
	VkDeviceAddress vertices = 0;           // triangles: tightly packed float3
	uint32_t vertexCount = 0;
	VkDeviceAddress indices = 0;            // triangles: uint32
	VkDeviceAddress boxes = 0;              // curves, volumes: VkAabbPositionsKHR
	uint32_t primitiveCount = 0;
	bool updatable = false;
};

// Describes geometry on demand. Allocating memory for a build may migrate vertex data, so
// device addresses are only valid when queried after every allocation.
using BlasSource = std::function<BlasInput(size_t index)>;

class AccelerationStructure
{
public:
	AccelerationStructure() = default;
	AccelerationStructure(Device& device, Buffer storage, VkDeviceSize size, VkAccelerationStructureTypeKHR type);
	~AccelerationStructure() { reset(); }
	AccelerationStructure(AccelerationStructure&& other) noexcept { swap(other); }
	AccelerationStructure& operator=(AccelerationStructure&& other) noexcept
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
	VkAccelerationStructureKHR handle() const { return handle_; }
	VkDeviceAddress address() const { return address_; }
	VkDeviceSize size() const { return storage_.size(); }

private:
	void swap(AccelerationStructure& other) noexcept;

	Device* device_ = nullptr;
	Buffer storage_;
	VkAccelerationStructureKHR handle_ = VK_NULL_HANDLE;
	VkDeviceAddress address_ = 0;
};

class AccelerationBuilder
{
public:
	AccelerationBuilder(Device& device, ResidencyManager& residency);

	// Builds all inputs with batched submissions. Static structures are compacted, which
	// typically halves their size; updatable ones are left alone so they can be refitted.
	std::vector<AccelerationStructure> buildBottomLevel(size_t count, const BlasSource& source);
	// In-place refit after vertices moved; topology must be unchanged.
	void refitBottomLevel(const AccelerationStructure& structure, const std::function<BlasInput()>& source);

	// Refits when only transforms changed since the last build, otherwise rebuilds.
	void buildTopLevel(std::span<const VkAccelerationStructureInstanceKHR> instances);
	VkAccelerationStructureKHR topLevel() const { return tlas_.handle(); }
	uint64_t topLevelBytes() const { return tlas_ ? tlas_.size() : 0; }

private:
	// A refitted tree loses quality as instances drift; rebuild after this many refits.
	static constexpr uint32_t kMaxTopLevelRefits = 32;

	VkDeviceAddress scratch(VkDeviceSize size);

	Device& device_;
	ResidencyManager& residency_;
	Buffer scratch_;
	Buffer instanceBuffer_;
	AccelerationStructure tlas_;
	std::vector<uint64_t> tlasReferences_;
	uint32_t tlasRefits_ = 0;
};

} // namespace spektra::vk
