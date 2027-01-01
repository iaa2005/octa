// Runs the image pipeline of PostProcess.slang on the primary device.
#pragma once

#include "vulkan/RayTracingPipeline.h"

namespace spektra::vk
{

class PostProcessor
{
public:
	PostProcessor(Device& device, PipelineCache& cache);
	~PostProcessor();
	PostProcessor(const PostProcessor&) = delete;
	PostProcessor& operator=(const PostProcessor&) = delete;

	// Addresses of the film sums while they are still on this device.
	struct LiveFilm
	{
		VkDeviceAddress color, albedo, normalDepth;
	};
	void run(const PostInput& input, const LiveFilm* live, uint32_t width, uint32_t height, float* rgba);

private:
	void resize(uint32_t width, uint32_t height);
	Buffer image(uint64_t pixels) const;

	Device& device_;
	VkPipelineLayout layout_ = VK_NULL_HANDLE;
	VkPipeline pipeline_ = VK_NULL_HANDLE;
	uint32_t width_ = 0;
	uint32_t height_ = 0;
	Buffer film_, albedo_, normal_;
	Buffer work_[2];
	Buffer current_, currentNormal_, history_, historyNormal_;
	Buffer constants_, readback_, lut_;
	std::vector<Buffer> pyramid_;       // reduced copies, then the same sizes going back up
	std::vector<VkExtent2D> levels_;
	Buffer bloom_, glare_, glow_;
	Buffer whole_;                      // the last picture before the imager, for the light a render region gets from outside
	uint32_t wholeWidth_ = 0, wholeHeight_ = 0;
	gpu::CameraRecord camera_{};
	gpu::CameraRecord historyCamera_{};
	uint32_t samples_ = 0;
	bool hasCurrent_ = false;
	bool hasHistory_ = false;
	std::vector<gpu::float4> lutValues_;     // what lut_ holds
};

// Films of spkPostSettings; 0 is none.
const char* filmName(uint32_t film);

} // namespace spektra::vk
