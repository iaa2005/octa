#include "vulkan/PostProcessor.h"

#include "PostProcess.spv.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace spektra::vk
{

namespace
{

struct FilmCurve
{
	const char* name;
	uint16_t brightness[19];
};
constexpr FilmCurve kFilms[] = {
#include "vulkan/FilmCurves.inl"
};
static_assert(std::size(kFilms) == SPK_FILM_COUNT - 1);

constexpr uint32_t kMaxPasses = 96;
constexpr VkBufferUsageFlags kImageUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT
	| VK_BUFFER_USAGE_TRANSFER_DST_BIT;

} // namespace

const char* filmName(uint32_t film) { return film > 0 && film < SPK_FILM_COUNT ? kFilms[film - 1].name : "Linear"; }

PostProcessor::PostProcessor(Device& device, PipelineCache& cache) : device_(device)
{
	const VkPushConstantRange range{ VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(gpu::PostDispatch) };
	VkPipelineLayoutCreateInfo layout{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges = &range;
	check(vkCreatePipelineLayout(device.handle(), &layout, nullptr, &layout_), "vkCreatePipelineLayout");
	VkShaderModuleCreateInfo source{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	source.codeSize = sizeof(kPostProcessSpirv);
	source.pCode = kPostProcessSpirv;
	VkShaderModule module = VK_NULL_HANDLE;
	VkResult result = vkCreateShaderModule(device.handle(), &source, nullptr, &module);
	if (result == VK_SUCCESS)
	{
		VkComputePipelineCreateInfo info{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
		info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
		info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
		info.stage.module = module;
		info.stage.pName = "postProcess";
		info.layout = layout_;
		result = vkCreateComputePipelines(device.handle(), cache.handle(), 1, &info, nullptr, &pipeline_);
		vkDestroyShaderModule(device.handle(), module, nullptr);
	}
	if (result != VK_SUCCESS)
	{
		vkDestroyPipelineLayout(device.handle(), layout_, nullptr);
		check(result, "creating the post processing pipeline");
	}
	cache.save();
	constants_ = Buffer(device, kMaxPasses * sizeof(gpu::PostConstants), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, MemoryKind::Host);
}

PostProcessor::~PostProcessor()
{
	vkDestroyPipeline(device_.handle(), pipeline_, nullptr);
	vkDestroyPipelineLayout(device_.handle(), layout_, nullptr);
}

Buffer PostProcessor::image(uint64_t pixels) const
{
	return Buffer(device_, pixels * sizeof(gpu::float4), kImageUsage, MemoryKind::Device);
}

void PostProcessor::resize(uint32_t width, uint32_t height)
{
	if (width == width_ && height == height_)
		return;
	const uint64_t pixels = uint64_t(width) * height;
	for (Buffer* buffer : { &film_, &albedo_, &normal_, &work_[0], &work_[1], &current_, &currentNormal_, &history_, &historyNormal_, &bloom_, &glare_, &glow_ })
		buffer->reset();
	pyramid_.clear();
	levels_.clear();
	for (Buffer* buffer : { &work_[0], &work_[1], &current_, &currentNormal_ })
		*buffer = image(pixels);
	readback_ = Buffer(device_, pixels * sizeof(gpu::float4), VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryKind::Readback);
	width_ = width;
	height_ = height;
	hasCurrent_ = hasHistory_ = false;
}

void PostProcessor::run(const PostInput& input, const LiveFilm* live, uint32_t width, uint32_t height, float* rgba)
{
	const spkPostSettings& settings = input.settings;
	resize(width, height);
	const VkDeviceSize bytes = VkDeviceSize(width) * height * sizeof(gpu::float4);
	const bool denoise = !input.denoised && settings.denoiser != SPK_DENOISER_NONE;

	auto send = [&](Buffer& target, const std::vector<gpu::float4>& values) {
		if (!target)
			target = image(uint64_t(width) * height);
		device_.upload(target, values.data(), bytes);
	};
	if (!live)
	{
		send(film_, input.film->color);
		if (denoise)
		{
			send(albedo_, input.film->albedo);
			send(normal_, input.film->normalDepth);
		}
	}
	// A restarted accumulation turns the last result of the previous one into history.
	const bool restarted = input.samples < samples_ || std::memcmp(&camera_, &input.camera, sizeof(camera_)) != 0;
	const bool archive = denoise && restarted && hasCurrent_ && settings.temporal;
	if (archive)
	{
		if (!history_)
		{
			history_ = image(uint64_t(width) * height);
			historyNormal_ = image(uint64_t(width) * height);
		}
		historyCamera_ = camera_;
		hasHistory_ = true;
	}
	if (!settings.temporal)
		hasHistory_ = false;
	camera_ = input.camera;
	samples_ = input.samples;

	gpu::PostConstants common{};
	common.camera = input.camera;
	common.previousCamera = historyCamera_;
	common.film = live ? live->color : film_.address();
	common.albedo = live ? live->albedo : albedo_.address();
	common.normal = live ? live->normalDepth : normal_.address();
	common.history = history_.address();
	common.historyNormal = historyNormal_.address();
	common.samples = float(std::max(input.samples, 1u));
	common.width = common.sourceWidth = width;
	common.height = common.sourceHeight = height;

	std::vector<gpu::PostConstants> passes;
	auto add = [&](uint32_t mode, const Buffer& source, const Buffer& target) -> gpu::PostConstants& {
		gpu::PostConstants& pass = passes.emplace_back(common);
		pass.mode = mode;
		pass.source = source.address();
		pass.target = target.address();
		return pass;
	};

	size_t resultIndex = 0;
	if (input.denoised)
		device_.upload(work_[0], input.denoised, bytes);
	else if (!denoise)
		add(gpu::kPostResolve, film_, work_[0]);
	else
	{
		add(gpu::kPostPrepare, film_, work_[0]);
		int latest = 0;
		if (hasHistory_)
		{
			add(gpu::kPostTemporal, work_[0], work_[1]);
			latest = 1;
		}
		for (uint32_t i = 0; i < 5; ++i)
		{
			// The first filtered image becomes the history of the next view.
			const Buffer& target = i == 0 ? current_ : work_[latest ^ 1];
			const Buffer& source = i == 1 ? current_ : work_[latest];
			add(gpu::kPostAtrous, source, target).step = 1u << i;
			if (i > 0)
				latest ^= 1;
		}
		add(gpu::kPostRemodulate, work_[latest], work_[latest ^ 1]);
		resultIndex = size_t(latest ^ 1);
		hasCurrent_ = true;
		add(gpu::kPostNormals, work_[0], currentNormal_);
	}

	// Light spreads into a render region from the whole picture, of which only the last state is known.
	const bool spreads = settings.bloom > 0.0f || settings.glow > 0.0f || settings.veil > 0.0f || settings.glare > 0.0f;
	const bool part = input.regionWidth < width || input.regionHeight < height;
	const bool keep = settings.temporal && spreads;
	if (part && keep && whole_)
	{
		gpu::PostConstants& pass = add(gpu::kPostSurround, work_[resultIndex], work_[resultIndex ^ 1]);
		pass.history = whole_.address();
		pass.sourceWidth = wholeWidth_;
		pass.sourceHeight = wholeHeight_;
		pass.regionX = input.regionX;
		pass.regionY = input.regionY;
		pass.regionWidth = input.regionWidth;
		pass.regionHeight = input.regionHeight;
		resultIndex ^= 1;
	}

	// Spreads light over all scales alike. The result is either an average of the levels or, for a glow,
	// their sum without the picture itself.
	const float bloomCutoff = std::max(settings.bloomCutoff, 0.0f) / std::max(settings.exposure, 1e-6f);
	auto spread = [&](const Buffer* target, bool added) {
		const size_t count = levels_.size();
		for (size_t i = 0; i < count; ++i)
		{
			gpu::PostConstants& pass = add(gpu::kPostDown, i ? pyramid_[i - 1] : work_[resultIndex], pyramid_[i]);
			pass.sourceWidth = i ? levels_[i - 1].width : width;
			pass.sourceHeight = i ? levels_[i - 1].height : height;
			pass.width = levels_[i].width;
			pass.height = levels_[i].height;
			if (i == 0)
				pass.glowCutoff = added ? 2.0f / std::max(settings.exposure, 1e-6f) : bloomCutoff;
		}
		if (!target)
			return;     // only the levels were asked for
		for (size_t i = count; i-- > 0;)
		{
			// Level i receives level i + 1; the full size image receives level 0.
			const bool last = i + 1 == count;
			gpu::PostConstants& pass = add(gpu::kPostUp, last ? pyramid_[i] : pyramid_[count + i + 1], pyramid_[count + i]);
			pass.sourceWidth = levels_[last ? i : i + 1].width;
			pass.sourceHeight = levels_[last ? i : i + 1].height;
			pass.width = levels_[i].width;
			pass.height = levels_[i].height;
			pass.bloom = last && added ? 0 : pyramid_[i].address();
			pass.share = added ? -1.0f : 1.0f / float(count - i);
		}
		gpu::PostConstants& pass = add(gpu::kPostUp, pyramid_[count], *target);
		pass.sourceWidth = levels_[0].width;
		pass.sourceHeight = levels_[0].height;
		pass.bloom = added ? 0 : work_[resultIndex].address();
		pass.glowCutoff = added ? 0.0f : bloomCutoff;
		pass.share = added ? -1.0f : 1.0f / float(count + 1);
	};
	if (settings.bloom > 0.0f || settings.glow > 0.0f || settings.veil > 0.0f)
	{
		if (levels_.empty())
		{
			for (VkExtent2D e{ width, height }; levels_.size() < 10 && std::min(e.width, e.height) > 4;)
			{
				e = { (e.width + 1) / 2, (e.height + 1) / 2 };
				levels_.push_back(e);
			}
			for (int direction = 0; direction < 2; ++direction)
				for (const VkExtent2D& e : levels_)
					pyramid_.push_back(image(uint64_t(e.width) * e.height));
		}
		for (Buffer* target : { &bloom_, &glow_ })
			if (!*target && (target == &bloom_ ? settings.bloom : settings.glow) > 0.0f)
				*target = image(uint64_t(width) * height);
		if (settings.glow > 0.0f && !levels_.empty())
			spread(&glow_, true);
		// Last, because the veil needs the coarsest level of the whole picture.
		if ((settings.bloom > 0.0f || settings.veil > 0.0f) && !levels_.empty())
			spread(settings.bloom > 0.0f ? &bloom_ : nullptr, false);
	}

	const uint32_t rays = std::clamp(settings.glareRays, 1u, 8u);
	Buffer streaks[2];
	if (settings.glare > 0.0f)
	{
		if (!glare_)
			glare_ = image(uint64_t(width) * height);
		streaks[0] = image(uint64_t(width) * height);
		streaks[1] = image(uint64_t(width) * height);
		// Rays are averaged pairwise: each new one enters with weight 1 / (rays so far).
		for (uint32_t ray = 0; ray < rays; ++ray)
		{
			const float angle = settings.glareAngle + 6.2831853f * float(ray) / float(rays);
			for (uint32_t i = 0; i < 4; ++i)
			{
				gpu::PostConstants& pass = add(gpu::kPostStreak, i ? streaks[(i - 1) & 1] : work_[resultIndex], streaks[i & 1]);
				pass.step = 1u << (2 * i);
				pass.directionX = std::cos(angle);
				pass.directionY = std::sin(angle);
			}
			if (ray == 0)
				add(gpu::kPostImager, streaks[1], glare_).whiteBalance = { 1, 1, 1, 1 };
			else
			{
				gpu::PostConstants& pass = add(gpu::kPostImager, glare_, glare_);
				pass.whiteBalance = { 1, 1, 1, 1 };
				pass.bloom = streaks[1].address();
				pass.bloomStrength = 1.0f / float(ray + 1);
			}
			passes.back().saturation = passes.back().contrast = passes.back().gamma = 1.0f;
		}
	}

	gpu::PostConstants& imager = add(gpu::kPostImager, work_[resultIndex], work_[resultIndex ^ 1]);
	imager.bloom = bloom_.address();
	imager.glare = glare_.address();
	imager.bloomStrength = levels_.empty() ? 0.0f : std::clamp(settings.bloom, 0.0f, 1.0f);
	imager.glowCutoff = bloomCutoff;
	imager.glow = glow_.address();
	if (settings.veil > 0.0f && !levels_.empty())
	{
		imager.veil = pyramid_[levels_.size() - 1].address();
		imager.veilStrength = std::min(settings.veil, 1.0f);
		imager.sourceWidth = levels_.back().width;
		imager.sourceHeight = levels_.back().height;
	}
	imager.glowStrength = levels_.empty() ? 0.0f : std::clamp(settings.glow, 0.0f, 1.0f);
	imager.glareStrength = std::clamp(settings.glare, 0.0f, 1.0f);
	auto gain = [](float white) { return 1.0f / std::max(white, 1e-3f); };
	const float* white = settings.whiteBalance;
	const float level = 0.2126390f * gain(white[0]) + 0.7151687f * gain(white[1]) + 0.0721923f * gain(white[2]);
	imager.whiteBalance = { gain(white[0]) / level, gain(white[1]) / level, gain(white[2]) / level, std::max(settings.exposure, 0.0f) };
	imager.highlightCompression = std::clamp(settings.highlightCompression, 0.0f, 1.0f);
	imager.saturation = std::max(settings.saturation, 0.0f);
	imager.contrast = std::max(settings.contrast, 0.01f);
	imager.gamma = std::max(settings.gamma, 0.01f);
	if (settings.film > 0 && settings.film < SPK_FILM_COUNT)
	{
		imager.filmStock = settings.film;
		const FilmCurve& film = kFilms[settings.film - 1];
		float* curve = &imager.filmCurve[0].x;
		for (int i = 0; i < 19; ++i)
			curve[i + 1] = float(film.brightness[i]) * 0.001f;
		curve[20] = 1.0f;
	}
	imager.filmExposure = std::max(settings.filmExposure, 0.0f);
	imager.filmGamma = std::max(settings.filmGamma, 0.01f);
	imager.filmGammaFirst = settings.filmGammaFirst;
	imager.linearResponse = settings.linearResponse;
	imager.saturateToWhite = std::clamp(settings.saturateToWhite, 0.0f, 1.0f);
	imager.vignetting = std::clamp(settings.vignetting, 0.0f, 1.0f);
	if (settings.lut && settings.lutSize > 1)
	{
		std::vector<gpu::float4> lut(size_t(settings.lutSize) * settings.lutSize * settings.lutSize);
		for (size_t i = 0; i < lut.size(); ++i)
			lut[i] = { settings.lut[i * 3], settings.lut[i * 3 + 1], settings.lut[i * 3 + 2], 0.0f };
		if (lutValues_.size() != lut.size() || std::memcmp(lutValues_.data(), lut.data(), lut.size() * sizeof(gpu::float4)) != 0)
		{
			lut_ = Buffer(device_, lut.size() * sizeof(gpu::float4), kImageUsage, MemoryKind::Device);
			device_.upload(lut_, lut.data(), lut.size() * sizeof(gpu::float4));
			lutValues_ = std::move(lut);
		}
		imager.lut = lut_.address();
		imager.lutSize = settings.lutSize;
		imager.lutStrength = std::clamp(settings.lutStrength, 0.0f, 1.0f);
	}

	if (passes.size() > kMaxPasses)
		throw Error(SPK_ERROR_INTERNAL, "too many post processing passes");
	std::memcpy(constants_.mapped(), passes.data(), passes.size() * sizeof(gpu::PostConstants));
	// A region alone is no picture of its surroundings.
	const bool store = keep && (!part || whole_);
	Buffer resized;
	if (store && (wholeWidth_ != width || wholeHeight_ != height))
		resized = image(uint64_t(width) * height);
	device_.submit([&](VkCommandBuffer commands) {
		vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
		VkMemoryBarrier2 barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
		barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
		barrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
		barrier.dstStageMask = barrier.srcStageMask | VK_PIPELINE_STAGE_2_HOST_BIT;
		barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT
			| VK_ACCESS_2_HOST_READ_BIT;
		VkDependencyInfo dependency{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
		dependency.memoryBarrierCount = 1;
		dependency.pMemoryBarriers = &barrier;
		VkBufferCopy region{ 0, 0, bytes };
		if (archive)
		{
			vkCmdCopyBuffer(commands, current_.handle(), history_.handle(), 1, &region);
			vkCmdCopyBuffer(commands, currentNormal_.handle(), historyNormal_.handle(), 1, &region);
		}
		vkCmdPipelineBarrier2(commands, &dependency);
		for (size_t i = 0; i < passes.size(); ++i)
		{
			const gpu::PostDispatch dispatch{ constants_.address() + i * sizeof(gpu::PostConstants) };
			vkCmdPushConstants(commands, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dispatch), &dispatch);
			vkCmdDispatch(commands, (passes[i].width + 7) / 8, (passes[i].height + 7) / 8, 1);
			vkCmdPipelineBarrier2(commands, &dependency);
		}
		vkCmdCopyBuffer(commands, work_[resultIndex ^ 1].handle(), readback_.handle(), 1, &region);
		if (store)
			vkCmdCopyBuffer(commands, work_[resultIndex].handle(), (resized ? resized : whole_).handle(), 1, &region);
		vkCmdPipelineBarrier2(commands, &dependency);
	});
	if (resized)
	{
		whole_ = std::move(resized);
		wholeWidth_ = width;
		wholeHeight_ = height;
	}
	std::memcpy(rgba, readback_.mapped(), bytes);
}

} // namespace spektra::vk
