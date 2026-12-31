#include "vulkan/ResidencyManager.h"

#include <algorithm>
#include <climits>
#include <cstring>

namespace spektra::vk
{

namespace
{

constexpr VkBufferUsageFlags kTransfer = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kImageUsage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
	| VK_IMAGE_USAGE_TRANSFER_DST_BIT;

VkFormat toVulkan(spkTextureFormat format)
{
	switch (format)
	{
		case SPK_TEXTURE_RGBA8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
		case SPK_TEXTURE_RGBA8_LINEAR: return VK_FORMAT_R8G8B8A8_UNORM;
		case SPK_TEXTURE_RGBA32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
	}
	throw Error(SPK_ERROR_INVALID_ARGUMENT, "unknown texture format");
}

VkDeviceSize texelSize(VkFormat format)
{
	return format == VK_FORMAT_R32G32B32A32_SFLOAT ? 16 : 4;
}

void transition(VkCommandBuffer commands, VkImage image, VkImageLayout from, VkImageLayout to)
{
	VkImageMemoryBarrier2 barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
	barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
	barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
	barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
	barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1 };
	VkDependencyInfo info{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
	info.imageMemoryBarrierCount = 1;
	info.pImageMemoryBarriers = &barrier;
	vkCmdPipelineBarrier2(commands, &info);
}

} // namespace

ResidencyManager::ResidencyManager(Device& device, uint64_t limit)
	: device_(device), limit_(limit ? limit : device.queryBudget())
{
}

ResidencyManager::~ResidencyManager()
{
	for (auto& [id, resource] : resources_)
		destroyImage(resource.image);
}

bool ResidencyManager::fits(uint64_t bytes) const
{
	return device_.memory().deviceBytes() + bytes <= limit_;
}

bool ResidencyManager::makeRoom(uint64_t bytes, int priority)
{
	if (fits(bytes))
		return true;
	std::vector<Resource*> candidates;
	uint64_t reclaimable = 0;
	for (auto& [id, resource] : resources_)
		if (resource.tier == MemoryKind::Device && int(resource.priority) < priority)
		{
			candidates.push_back(&resource);
			reclaimable += resource.size;
		}
	const uint64_t used = device_.memory().deviceBytes();
	if (used + bytes > limit_ + reclaimable)
		return false;       // spilling everything would not help, so leave things in place
	std::sort(candidates.begin(), candidates.end(), [](const Resource* a, const Resource* b) {
		return a->priority != b->priority ? a->priority < b->priority : a->size > b->size;
	});
	for (Resource* resource : candidates)
	{
		if (fits(bytes))
			break;
		migrate(*resource, MemoryKind::Host);
	}
	return fits(bytes);
}

ResidencyManager::Id ResidencyManager::createBuffer(const void* data, VkDeviceSize size,
	VkBufferUsageFlags usage, Priority priority)
{
	Resource resource;
	resource.usage = usage | kTransfer;
	resource.size = size;
	resource.priority = priority;
	resource.tier = makeRoom(size, int(priority)) ? MemoryKind::Device : MemoryKind::Host;
	if (resource.tier == MemoryKind::Device)
	{
		try
		{
			resource.buffer = Buffer(device_, size, resource.usage, MemoryKind::Device);
		}
		catch (const Error& error)
		{
			// Other processes also consume video memory, so the budget is only an estimate.
			if (error.code() != SPK_ERROR_OUT_OF_MEMORY)
				throw;
			resource.tier = MemoryKind::Host;
		}
	}
	if (resource.tier == MemoryKind::Host)
	{
		resource.buffer = Buffer(device_, size, resource.usage, MemoryKind::Host);
		hostBytes_ += size;
	}
	device_.upload(resource.buffer, data, size);
	const Id id = nextId_++;
	resources_.emplace(id, std::move(resource));
	++revision_;
	return id;
}

void ResidencyManager::updateBuffer(Id id, const void* data, VkDeviceSize size)
{
	Resource& resource = resources_.at(id);
	if (size > resource.size)
		throw Error(SPK_ERROR_INTERNAL, "buffer update exceeds its allocation");
	device_.upload(resource.buffer, data, size);
}

ResidencyManager::Image ResidencyManager::createImage(VkFormat format, VkExtent2D extent, uint32_t levels, MemoryKind kind)
{
	Image image;
	VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = format;
	info.extent = { extent.width, extent.height, 1 };
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.usage = kImageUsage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	// Optimal tiling is allowed in system memory by most drivers; use linear where it is not.
	for (VkImageTiling tiling : { VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_TILING_LINEAR })
	{
		info.tiling = tiling;
		VkImageFormatProperties properties;
		if (vkGetPhysicalDeviceImageFormatProperties(device_.gpu().handle, format, info.imageType, tiling,
			kImageUsage, 0, &properties) != VK_SUCCESS
			|| properties.maxExtent.width < extent.width || properties.maxExtent.height < extent.height)
			continue;
		image.levels = std::min(levels, properties.maxMipLevels);
		info.mipLevels = image.levels;
		check(vkCreateImage(device_.handle(), &info, nullptr, &image.handle), "vkCreateImage");
		VkMemoryRequirements requirements;
		vkGetImageMemoryRequirements(device_.handle(), image.handle, &requirements);
		if (!device_.memory().supports(kind, requirements.memoryTypeBits))
		{
			destroyImage(image);
			continue;
		}
		try
		{
			image.allocation = device_.memory().allocate(requirements, kind, tiling == VK_IMAGE_TILING_LINEAR);
			check(vkBindImageMemory(device_.handle(), image.handle, image.allocation.memory,
				image.allocation.offset), "vkBindImageMemory");
			VkImageViewCreateInfo view{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
			view.image = image.handle;
			view.viewType = VK_IMAGE_VIEW_TYPE_2D;
			view.format = format;
			view.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, image.levels, 0, 1 };
			check(vkCreateImageView(device_.handle(), &view, nullptr, &image.view), "vkCreateImageView");
		}
		catch (...)
		{
			destroyImage(image);
			throw;
		}
		return image;
	}
	throw Error(SPK_ERROR_INVALID_ARGUMENT, "a " + std::to_string(extent.width) + "x"
		+ std::to_string(extent.height) + " texture is not supported by this device");
}

void ResidencyManager::destroyImage(Image& image)
{
	vkDestroyImageView(device_.handle(), image.view, nullptr);
	vkDestroyImage(device_.handle(), image.handle, nullptr);
	device_.memory().free(image.allocation);
	image = {};
}

void ResidencyManager::uploadImage(const Image& image, const TextureData& texture)
{
	Buffer& staging = device_.staging();
	const VkDeviceSize texel = texelSize(toVulkan(texture.format));
	device_.submit([&](VkCommandBuffer commands) {
		transition(commands, image.handle, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	});
	const uint8_t* source = texture.pixels.data();
	for (uint32_t level = 0; level < image.levels; ++level)
	{
		const VkExtent2D extent = { std::max(texture.width >> level, 1u), std::max(texture.height >> level, 1u) };
		const VkDeviceSize rowBytes = extent.width * texel;
		const uint32_t rowsPerChunk = uint32_t(std::min<VkDeviceSize>(Device::kStagingSize / rowBytes, extent.height));
		for (uint32_t row = 0; row < extent.height; row += rowsPerChunk)
		{
			const uint32_t rows = std::min(rowsPerChunk, extent.height - row);
			std::memcpy(staging.mapped(), source + row * rowBytes, rows * rowBytes);
			device_.submit([&](VkCommandBuffer commands) {
				VkBufferImageCopy region{};
				region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 };
				region.imageOffset = { 0, int32_t(row), 0 };
				region.imageExtent = { extent.width, rows, 1 };
				vkCmdCopyBufferToImage(commands, staging.handle(), image.handle,
					VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
			});
		}
		source += rowBytes * extent.height;
	}
	device_.submit([&](VkCommandBuffer commands) {
		transition(commands, image.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	});
}

ResidencyManager::Id ResidencyManager::createTexture(const TextureData& texture)
{
	Resource resource;
	resource.format = toVulkan(texture.format);
	resource.extent = { texture.width, texture.height };
	resource.levels = texture.levels;
	resource.size = texture.pixels.size();
	resource.priority = Priority::Texture;
	resource.tier = makeRoom(resource.size, int(resource.priority)) ? MemoryKind::Device : MemoryKind::Host;
	if (resource.tier == MemoryKind::Device)
	{
		try
		{
			resource.image = createImage(resource.format, resource.extent, resource.levels, MemoryKind::Device);
		}
		catch (const Error& error)
		{
			if (error.code() != SPK_ERROR_OUT_OF_MEMORY)
				throw;
			resource.tier = MemoryKind::Host;
		}
	}
	if (resource.tier == MemoryKind::Host)
	{
		resource.image = createImage(resource.format, resource.extent, resource.levels, MemoryKind::Host);
		hostBytes_ += resource.size;
	}
	try
	{
		uploadImage(resource.image, texture);
	}
	catch (...)
	{
		destroyImage(resource.image);
		throw;
	}
	const Id id = nextId_++;
	resources_.emplace(id, std::move(resource));
	++revision_;
	return id;
}

void ResidencyManager::destroy(Id& id)
{
	auto it = resources_.find(id);
	id = kNone;
	if (it == resources_.end())
		return;
	if (it->second.tier == MemoryKind::Host)
		hostBytes_ -= it->second.size;
	destroyImage(it->second.image);
	resources_.erase(it);
	++revision_;
}

VkDeviceAddress ResidencyManager::address(Id id) const
{
	return id == kNone ? 0 : resources_.at(id).buffer.address();
}

VkImageView ResidencyManager::view(Id id) const
{
	return resources_.at(id).image.view;
}

Buffer ResidencyManager::allocatePinned(VkDeviceSize size, VkBufferUsageFlags usage)
{
	if (makeRoom(size, INT_MAX))
	{
		try
		{
			return Buffer(device_, size, usage | kTransfer, MemoryKind::Device);
		}
		catch (const Error& error)
		{
			if (error.code() != SPK_ERROR_OUT_OF_MEMORY)
				throw;
		}
	}
	return Buffer(device_, size, usage | kTransfer, MemoryKind::Host);
}

void ResidencyManager::migrate(Resource& resource, MemoryKind kind)
{
	if (resource.image.handle)
	{
		Image target = createImage(resource.format, resource.extent, resource.image.levels, kind);
		device_.submit([&](VkCommandBuffer commands) {
			transition(commands, resource.image.handle, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
				VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
			transition(commands, target.handle, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
			std::vector<VkImageCopy> regions(target.levels);
			for (uint32_t level = 0; level < target.levels; ++level)
			{
				regions[level].srcSubresource = regions[level].dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 };
				regions[level].extent = { std::max(resource.extent.width >> level, 1u), std::max(resource.extent.height >> level, 1u), 1 };
			}
			vkCmdCopyImage(commands, resource.image.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
				target.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, uint32_t(regions.size()), regions.data());
			transition(commands, target.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
				VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		});
		destroyImage(resource.image);
		resource.image = target;
	}
	else
	{
		Buffer target(device_, resource.size, resource.usage, kind);
		device_.submit([&](VkCommandBuffer commands) {
			VkBufferCopy region{ 0, 0, resource.size };
			vkCmdCopyBuffer(commands, resource.buffer.handle(), target.handle(), 1, &region);
		});
		resource.buffer = std::move(target);
	}
	if (kind == MemoryKind::Host)
		hostBytes_ += resource.size;
	else
		hostBytes_ -= resource.size;
	resource.tier = kind;
	++revision_;
}

void ResidencyManager::promote()
{
	std::vector<Resource*> spilled;
	for (auto& [id, resource] : resources_)
		if (resource.tier == MemoryKind::Host)
			spilled.push_back(&resource);
	std::sort(spilled.begin(), spilled.end(), [](const Resource* a, const Resource* b) {
		return a->priority != b->priority ? a->priority > b->priority : a->size < b->size;
	});
	for (Resource* resource : spilled)
	{
		if (!fits(resource->size))
			continue;
		try
		{
			migrate(*resource, MemoryKind::Device);
		}
		catch (const Error& error)
		{
			if (error.code() != SPK_ERROR_OUT_OF_MEMORY)
				throw;
			return;
		}
	}
}

uint32_t ResidencyManager::spilledCount() const
{
	return uint32_t(std::count_if(resources_.begin(), resources_.end(),
		[](const auto& entry) { return entry.second.tier == MemoryKind::Host; }));
}

} // namespace spektra::vk
