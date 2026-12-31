#include "vulkan/RayTracingPipeline.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>

namespace spektra::vk
{

namespace
{

constexpr VkShaderStageFlags kAllStages = VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR
	| VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_INTERSECTION_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR
	| VK_SHADER_STAGE_CALLABLE_BIT_KHR;

std::filesystem::path fromUtf8(const std::string& path)
{
	return std::filesystem::path(std::u8string(path.begin(), path.end()));
}

std::vector<char> readFile(const std::string& path)
{
	std::ifstream file(fromUtf8(path), std::ios::binary);
	return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
}

struct ModuleSet
{
	explicit ModuleSet(VkDevice device) : device(device) { }
	~ModuleSet()
	{
		for (VkShaderModule module : modules)
			vkDestroyShaderModule(device, module, nullptr);
	}
	ModuleSet(const ModuleSet&) = delete;
	ModuleSet& operator=(const ModuleSet&) = delete;

	VkDevice device;
	std::vector<VkShaderModule> modules;
};

} // namespace

PipelineCache::PipelineCache(Device& device, std::string file) : device_(device), file_(std::move(file))
{
	// The driver validates the header and ignores data written by another driver version.
	if (!file_.empty())
		saved_ = readFile(file_);
	VkPipelineCacheCreateInfo info{ VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
	info.initialDataSize = saved_.size();
	info.pInitialData = saved_.data();
	check(vkCreatePipelineCache(device.handle(), &info, nullptr, &handle_), "vkCreatePipelineCache");
}

PipelineCache::~PipelineCache() { vkDestroyPipelineCache(device_.handle(), handle_, nullptr); }

void PipelineCache::save()
{
	if (file_.empty())
		return;
	size_t size = 0;
	vkGetPipelineCacheData(device_.handle(), handle_, &size, nullptr);
	std::vector<char> data(size);
	if (!size || vkGetPipelineCacheData(device_.handle(), handle_, &size, data.data()) != VK_SUCCESS || data == saved_)
		return;
	std::ofstream file(fromUtf8(file_), std::ios::binary | std::ios::trunc);
	if (!file.write(data.data(), std::streamsize(size)))
		device_.manager().log(true, "cannot write pipeline cache " + file_);
	saved_ = std::move(data);
}

RayTracingPipeline::RayTracingPipeline(Device& device, PipelineCache& cache, uint32_t maxTextures)
	: device_(device), cache_(cache)
{
	try
	{
		createLayouts(maxTextures);
	}
	catch (...)
	{
		destroy();
		throw;
	}
}

RayTracingPipeline::~RayTracingPipeline() { destroy(); }

void RayTracingPipeline::destroy()
{
	bindingTable_.reset();
	vkDestroyPipeline(device_.handle(), pipeline_, nullptr);
	vkDestroyDescriptorPool(device_.handle(), pool_, nullptr);
	vkDestroyPipelineLayout(device_.handle(), layout_, nullptr);
	vkDestroyDescriptorSetLayout(device_.handle(), setLayout_, nullptr);
	for (VkSampler sampler : samplers_)
		vkDestroySampler(device_.handle(), sampler, nullptr);
}

void RayTracingPipeline::createLayouts(uint32_t maxTextures)
{
	constexpr VkSamplerAddressMode kModes[] = { VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
		VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER };
	for (size_t i = 0; i < samplers_.size(); ++i)
	{
		VkSamplerCreateInfo sampler{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
		sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
		sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
		sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = kModes[i];
		sampler.maxLod = VK_LOD_CLAMP_NONE;
		sampler.anisotropyEnable = VK_TRUE;
		sampler.maxAnisotropy = device_.maxAnisotropy();
		sampler.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
		check(vkCreateSampler(device_.handle(), &sampler, nullptr, &samplers_[i]), "vkCreateSampler");
	}

	const std::array<VkDescriptorSetLayoutBinding, 2> bindings = { {
		{ 0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, kAllStages, nullptr },
		{ 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, maxTextures, kAllStages, nullptr },
	} };
	const std::array<VkDescriptorBindingFlags, 2> flags = { 0, VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT };
	VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO };
	flagsInfo.bindingCount = uint32_t(flags.size());
	flagsInfo.pBindingFlags = flags.data();
	VkDescriptorSetLayoutCreateInfo set{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &flagsInfo };
	set.bindingCount = uint32_t(bindings.size());
	set.pBindings = bindings.data();
	check(vkCreateDescriptorSetLayout(device_.handle(), &set, nullptr, &setLayout_), "vkCreateDescriptorSetLayout");

	const VkPushConstantRange constants{ kAllStages, 0, sizeof(gpu::DispatchConstants) };
	VkPipelineLayoutCreateInfo layout{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout.setLayoutCount = 1;
	layout.pSetLayouts = &setLayout_;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges = &constants;
	check(vkCreatePipelineLayout(device_.handle(), &layout, nullptr, &layout_), "vkCreatePipelineLayout");

	const std::array<VkDescriptorPoolSize, 2> sizes = { {
		{ VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1 },
		{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, maxTextures },
	} };
	VkDescriptorPoolCreateInfo pool{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	pool.maxSets = 1;
	pool.poolSizeCount = uint32_t(sizes.size());
	pool.pPoolSizes = sizes.data();
	check(vkCreateDescriptorPool(device_.handle(), &pool, nullptr, &pool_), "vkCreateDescriptorPool");
	VkDescriptorSetAllocateInfo allocate{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	allocate.descriptorPool = pool_;
	allocate.descriptorSetCount = 1;
	allocate.pSetLayouts = &setLayout_;
	check(vkAllocateDescriptorSets(device_.handle(), &allocate, &set_), "vkAllocateDescriptorSets");
}

namespace
{

// Limits every library of one pipeline has to agree on. The callable data is not covered.
const VkRayTracingPipelineInterfaceCreateInfoKHR kInterface = { VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_INTERFACE_CREATE_INFO_KHR,
	nullptr, 256, 16 };

} // namespace

std::shared_ptr<const RayTracingPipeline::Library> RayTracingPipeline::compile(const std::vector<ShaderGroup>& groups) const
{
	ModuleSet modules(device_.handle());
	std::vector<const uint32_t*> sources;
	std::vector<VkPipelineShaderStageCreateInfo> stages;
	auto addStage = [&](const ShaderEntry& entry, VkShaderStageFlagBits stage) -> uint32_t {
		if (!entry.name)
			return VK_SHADER_UNUSED_KHR;
		size_t index = size_t(std::find(sources.begin(), sources.end(), entry.module.data()) - sources.begin());
		if (index == sources.size())
		{
			VkShaderModuleCreateInfo info{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
			info.codeSize = entry.module.size_bytes();
			info.pCode = entry.module.data();
			VkShaderModule module = VK_NULL_HANDLE;
			check(vkCreateShaderModule(device_.handle(), &info, nullptr, &module), "vkCreateShaderModule");
			modules.modules.push_back(module);
			sources.push_back(entry.module.data());
		}
		VkPipelineShaderStageCreateInfo info{ VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
		info.stage = stage;
		info.module = modules.modules[index];
		info.pName = entry.name;
		for (uint32_t i = 0; i < stages.size(); ++i)
			if (stages[i].stage == stage && stages[i].module == info.module && std::strcmp(stages[i].pName, entry.name) == 0)
				return i;
		stages.push_back(info);
		return uint32_t(stages.size() - 1);
	};

	std::vector<VkRayTracingShaderGroupCreateInfoKHR> records;
	for (const ShaderGroup& group : groups)
	{
		VkRayTracingShaderGroupCreateInfoKHR record{ VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR };
		record.type = group.kind == ShaderGroup::Kind::Triangles ? VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR
			: group.kind == ShaderGroup::Kind::Procedural ? VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR
			: VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
		record.generalShader = addStage(group.general, group.kind == ShaderGroup::Kind::Raygen ? VK_SHADER_STAGE_RAYGEN_BIT_KHR
			: group.kind == ShaderGroup::Kind::Miss ? VK_SHADER_STAGE_MISS_BIT_KHR : VK_SHADER_STAGE_CALLABLE_BIT_KHR);
		record.closestHitShader = addStage(group.closestHit, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR);
		record.anyHitShader = addStage(group.anyHit, VK_SHADER_STAGE_ANY_HIT_BIT_KHR);
		record.intersectionShader = addStage(group.intersection, VK_SHADER_STAGE_INTERSECTION_BIT_KHR);
		records.push_back(record);
	}

	VkRayTracingPipelineCreateInfoKHR info{ VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR };
	info.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
	info.stageCount = uint32_t(stages.size());
	info.pStages = stages.data();
	info.groupCount = uint32_t(records.size());
	info.pGroups = records.data();
	info.maxPipelineRayRecursionDepth = 1;      // paths are iterated in the raygen program
	info.pLibraryInterface = &kInterface;
	info.layout = layout_;
	auto library = std::make_shared<Library>(device_.handle());
	library->groupCount = info.groupCount;
	check(device_.rt().createPipelines(device_.handle(), VK_NULL_HANDLE, cache_.handle(), 1, &info, nullptr, &library->pipeline),
		"compiling a ray tracing library");
	return library;
}

void RayTracingPipeline::link(const Table& table)
{
	std::vector<VkPipeline> pipelines;
	std::map<const Library*, uint32_t> firstGroup;
	uint32_t groupCount = 0;
	for (const auto* list : { &table.raygen, &table.miss, &table.hit, &table.callable })
		for (const GroupReference& reference : *list)
			if (firstGroup.emplace(reference.library, groupCount).second)
			{
				groupCount += reference.library->groupCount;
				pipelines.push_back(reference.library->pipeline);
			}
	VkPipelineLibraryCreateInfoKHR libraries{ VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR };
	libraries.libraryCount = uint32_t(pipelines.size());
	libraries.pLibraries = pipelines.data();
	VkRayTracingPipelineCreateInfoKHR info{ VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR };
	info.maxPipelineRayRecursionDepth = 1;
	info.pLibraryInfo = &libraries;
	info.pLibraryInterface = &kInterface;
	info.layout = layout_;
	VkPipeline linked = VK_NULL_HANDLE;
	check(device_.rt().createPipelines(device_.handle(), VK_NULL_HANDLE, cache_.handle(), 1, &info, nullptr, &linked),
		"linking the ray tracing pipeline");

	const auto& properties = device_.pipelineProperties();
	auto align = [](VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) / a * a; };
	const uint32_t handleSize = properties.shaderGroupHandleSize;
	const VkDeviceSize stride = align(handleSize, properties.shaderGroupHandleAlignment);
	const VkDeviceSize base = properties.shaderGroupBaseAlignment;
	Buffer bindingTable;
	std::vector<uint8_t> handles(size_t(groupCount) * handleSize);
	// Every raygen record is a region of its own and must have size == stride.
	const VkDeviceSize raygenSize = align(stride, base);
	const VkDeviceSize missOffset = table.raygen.size() * raygenSize;
	const VkDeviceSize hitOffset = missOffset + align(table.miss.size() * stride, base);
	const VkDeviceSize callableOffset = hitOffset + align(table.hit.size() * stride, base);
	std::vector<uint8_t> bytes(callableOffset + align(table.callable.size() * stride, base) + base);
	VkDeviceAddress start = 0;
	try
	{
		check(device_.rt().getGroupHandles(device_.handle(), linked, 0, groupCount, handles.size(), handles.data()),
			"vkGetRayTracingShaderGroupHandlesKHR");
		bindingTable = Buffer(device_, bytes.size(), VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
			MemoryKind::Device);
		start = align(bindingTable.address(), base);
		auto write = [&](VkDeviceSize offset, VkDeviceSize step, const std::vector<GroupReference>& groups) {
			for (const GroupReference& reference : groups)
			{
				std::memcpy(bytes.data() + (start - bindingTable.address()) + offset,
					handles.data() + size_t(firstGroup.at(reference.library) + reference.group) * handleSize, handleSize);
				offset += step;
			}
		};
		write(0, raygenSize, table.raygen);
		write(missOffset, stride, table.miss);
		write(hitOffset, stride, table.hit);
		write(callableOffset, stride, table.callable);
		device_.upload(bindingTable, bytes.data(), bytes.size());
	}
	catch (...)
	{
		vkDestroyPipeline(device_.handle(), linked, nullptr);
		throw;
	}

	vkDestroyPipeline(device_.handle(), pipeline_, nullptr);
	pipeline_ = linked;
	bindingTable_ = std::move(bindingTable);
	raygenRegions_.clear();
	for (size_t i = 0; i < table.raygen.size(); ++i)
		raygenRegions_.push_back({ start + i * raygenSize, raygenSize, raygenSize });
	missRegion_ = { start + missOffset, stride, table.miss.size() * stride };
	hitRegion_ = { start + hitOffset, stride, table.hit.size() * stride };
	callableRegion_ = {};
	if (!table.callable.empty())
		callableRegion_ = { start + callableOffset, stride, table.callable.size() * stride };
}

void RayTracingPipeline::bindTopLevel(VkAccelerationStructureKHR structure)
{
	VkWriteDescriptorSetAccelerationStructureKHR acceleration{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR };
	acceleration.accelerationStructureCount = 1;
	acceleration.pAccelerationStructures = &structure;
	VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &acceleration };
	write.dstSet = set_;
	write.dstBinding = 0;
	write.descriptorCount = 1;
	write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	vkUpdateDescriptorSets(device_.handle(), 1, &write, 0, nullptr);
}

void RayTracingPipeline::bindTexture(uint32_t slot, VkImageView view, spkWrapMode wrap)
{
	const VkDescriptorImageInfo image{ samplers_[wrap], view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
	VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
	write.dstSet = set_;
	write.dstBinding = 1;
	write.dstArrayElement = slot;
	write.descriptorCount = 1;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &image;
	vkUpdateDescriptorSets(device_.handle(), 1, &write, 0, nullptr);
}

void RayTracingPipeline::trace(VkCommandBuffer commands, uint32_t raygen, const gpu::DispatchConstants& constants, uint32_t width, uint32_t height) const
{
	vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pipeline_);
	vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, layout_, 0, 1, &set_, 0, nullptr);
	vkCmdPushConstants(commands, layout_, kAllStages, 0, sizeof(constants), &constants);
	device_.rt().cmdTraceRays(commands, &raygenRegions_[raygen], &missRegion_, &hitRegion_, &callableRegion_, width, height, 1);
}

} // namespace spektra::vk
