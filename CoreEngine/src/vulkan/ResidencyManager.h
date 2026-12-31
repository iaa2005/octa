// Out-of-core placement of buffers and textures.
//
// Every pageable resource lives either in video memory or in system memory that the GPU
// reads directly over the bus. When the video memory budget is exhausted the least
// important resources are migrated to system memory; when space returns, the most important
// spilled ones come back. Shaders reach resources through tables of addresses, so a
// migration only requires those tables to be rewritten, which revision() signals.
#pragma once

#include "vulkan/DeviceManager.h"

#include <unordered_map>

namespace spektra::vk
{

enum class Priority : int
{
	Texture = 0,        // sampled at most a few times per bounce
	ShadingAttribute = 1,
	Geometry = 2,       // positions and indices, read at every hit
	SceneTable = 3
};

class ResidencyManager
{
public:
	using Id = uint32_t;
	static constexpr Id kNone = 0;

	// limit 0 follows the driver's budget.
	ResidencyManager(Device& device, uint64_t limit);
	~ResidencyManager();
	ResidencyManager(const ResidencyManager&) = delete;
	ResidencyManager& operator=(const ResidencyManager&) = delete;

	Id createBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage, Priority priority);
	void updateBuffer(Id id, const void* data, VkDeviceSize size);
	Id createTexture(const TextureData& texture);
	void destroy(Id& id);

	VkDeviceAddress address(Id id) const;
	VkImageView view(Id id) const;

	// Allocates a buffer that never migrates, spilling others first. Falls back to system
	// memory as a last resort.
	Buffer allocatePinned(VkDeviceSize size, VkBufferUsageFlags usage);

	// Brings spilled resources back while they fit.
	void promote();

	uint64_t revision() const { return revision_; }
	uint64_t limit() const { return limit_; }
	uint64_t hostBytes() const { return hostBytes_; }
	uint32_t spilledCount() const;

private:
	struct Image
	{
		VkImage handle = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
		Allocation allocation;
		uint32_t levels = 1;        // fewer than requested when the memory type forces it
	};
	struct Resource
	{
		Buffer buffer;
		Image image;
		VkFormat format = VK_FORMAT_UNDEFINED;
		VkExtent2D extent{};
		uint32_t levels = 1;
		VkBufferUsageFlags usage = 0;
		VkDeviceSize size = 0;
		Priority priority = Priority::Texture;
		MemoryKind tier = MemoryKind::Device;
	};

	Image createImage(VkFormat format, VkExtent2D extent, uint32_t levels, MemoryKind kind);
	void destroyImage(Image& image);
	void uploadImage(const Image& image, const TextureData& texture);
	bool fits(uint64_t bytes) const;
	// Spills resources of lower (or, for pinned memory, any) priority until bytes fit.
	bool makeRoom(uint64_t bytes, int priority);
	void migrate(Resource& resource, MemoryKind kind);

	Device& device_;
	uint64_t limit_;
	std::unordered_map<Id, Resource> resources_;
	Id nextId_ = 1;
	uint64_t revision_ = 1;
	uint64_t hostBytes_ = 0;
};

} // namespace spektra::vk
