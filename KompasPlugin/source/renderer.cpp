#include "renderer.h"

#include "guard.h"

#include <windows.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace octa
{

namespace
{

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::wstring registryText(const std::wstring& key)
{
	wchar_t text[1024];
	DWORD size = sizeof(text);
	return RegGetValueW(HKEY_CLASSES_ROOT, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, text, &size) == ERROR_SUCCESS ? text : std::wstring();
}

std::string narrow(const std::wstring& text)
{
	std::string out(size_t(WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr)), '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), int(out.size()), nullptr, nullptr);
	out.pop_back();
	return out;
}

// Compiled shaders, so that the next start is quick.
std::string cacheFile()
{
	wchar_t folder[MAX_PATH];
	if (!GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH))
		return {};
	const std::wstring path = std::wstring(folder) + L"\\Octa";
	CreateDirectoryW(path.c_str(), nullptr);
	return narrow(path + L"\\kompas-pipeline.cache");
}

// Lets other computers help, when Octa Network runs here.
void shareEngine(spkEngine engine)
{
	wchar_t folder[MAX_PATH];
	std::wstring network;
	if (const DWORD length = GetEnvironmentVariableW(L"OCTA_NETWORK", folder, MAX_PATH); length && length < MAX_PATH)
		network = folder;       // for tests
	else if (GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH))
		network = std::wstring(folder) + L"\\Octa\\network";
	else
		return;
	if (GetFileAttributesW((network + L"\\service.txt").c_str()) == INVALID_FILE_ATTRIBUTES)
		return;
	if (spkSetNetwork(engine, narrow(network).c_str(), "KOMPAS-3D") != SPK_OK)
		writeLog(std::string("network: ") + spkGetLastError());
}

// An installed Cinema 4D brings Open Image Denoise along.
std::string findDenoiser()
{
	const std::wstring command = registryText(registryText(L".c4d") + L"\\shell\\open\\command");
	const size_t from = command.find_first_not_of(L'"'), to = command.rfind(L'\\');
	if (from == std::wstring::npos || to == std::wstring::npos || to < from)
		return {};
	const size_t end = command.find(L".exe");
	const size_t slash = command.rfind(L'\\', end);
	const std::wstring path = command.substr(from, slash - from) + L"\\resource\\modules\\denoiser.module\\libs\\win64\\OpenImageDenoise.dll";
	if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
		return {};
	return narrow(path);
}

// The shadow on the page is only in the alpha channel, which the denoisers leave alone. Blurs it in growing steps
// (a trous); pixels that show the model, known by their albedo, neither give nor take.
void smoothShadow(spkEngine engine, std::vector<float>& pixels, uint32_t width, uint32_t height)
{
	std::vector<float> albedo(pixels.size());
	if (spkReadImage(engine, SPK_IMAGE_ALBEDO, albedo.data(), albedo.size()) != SPK_OK)
		return;
	const size_t count = size_t(width) * height;
	std::vector<float> value(count), weight(count), next(count), nextWeight(count);
	for (size_t i = 0; i < count; ++i)
	{
		// Edge pixels hold both; what is left of the model tells how much counts.
		const float solid = std::clamp((albedo[i * 4] + albedo[i * 4 + 1] + albedo[i * 4 + 2]) * 40.0f, 0.0f, 1.0f);
		weight[i] = 1.0f - solid;
		value[i] = pixels[i * 4 + 3];
	}
	const std::vector<float> open = weight;
	constexpr float kernel[5] = { 0.0625f, 0.25f, 0.375f, 0.25f, 0.0625f };
	for (int step = 1; step <= 16; step *= 2)
		for (int axis = 0; axis < 2; ++axis)
		{
			for (int y = 0; y < int(height); ++y)
				for (int x = 0; x < int(width); ++x)
				{
					float sum = 0.0f, total = 0.0f;
					for (int k = -2; k <= 2; ++k)
					{
						const int px = axis ? x : x + k * step, py = axis ? y + k * step : y;
						if (px < 0 || py < 0 || px >= int(width) || py >= int(height))
							continue;
						const size_t j = size_t(py) * width + size_t(px);
						sum += kernel[k + 2] * weight[j] * value[j];
						total += kernel[k + 2] * weight[j];
					}
					const size_t i = size_t(y) * width + size_t(x);
					next[i] = total > 1e-5f ? sum / total : value[i];
					nextWeight[i] = weight[i];
				}
			value.swap(next);
		}
	for (size_t i = 0; i < count; ++i)
		if (open[i] > 0.999f)
			pixels[i * 4 + 3] = value[i];
}

uint8_t encode(float v)
{
	v = std::clamp(v, 0.0f, 1.0f);
	v = v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
	return uint8_t(v * 255.0f + 0.5f);
}

} // namespace

Renderer::Renderer(std::function<void()> changed) : changed_(std::move(changed)), oidn_(findDenoiser()), thread_([this] { start(); }) {}

Renderer::~Renderer()
{
	stop_ = true;
	wake();
	thread_.join();
}

void Renderer::wake()
{
	if (spkEngine engine = engine_.load())
		spkCancel(engine);
	signal_.notify_all();
}

void Renderer::setModel(std::shared_ptr<const Model> model)
{
	{
		std::lock_guard lock(mutex_);
		model_ = std::move(model);
		newModel_ = true;
		picture_.samples = 0;
	}
	wake();
}

void Renderer::setView(const View& view)
{
	{
		std::lock_guard lock(mutex_);
		if (view_ == view)
			return;
		view_ = view;
		newView_ = true;
		picture_.samples = 0;
	}
	wake();
}

void Renderer::setOptions(const Options& options)
{
	{
		std::lock_guard lock(mutex_);
		if (options_ == options)
			return;
		options_ = options;
		newOptions_ = true;
		picture_.samples = 0;
	}
	wake();
}

void Renderer::setSize(uint32_t width, uint32_t height)
{
	{
		std::lock_guard lock(mutex_);
		if (width == width_ && height == height_)
			return;
		width_ = width;
		height_ = height;
		newSize_ = true;
		picture_.samples = 0;
	}
	wake();
}

void Renderer::setPaused(bool paused)
{
	{
		std::lock_guard lock(mutex_);
		paused_ = paused;
	}
	signal_.notify_all();
}

void Renderer::setLimit(uint32_t samples)
{
	{
		std::lock_guard lock(mutex_);
		limit_ = samples;
	}
	signal_.notify_all();
}

void Renderer::pick(float x, float y)
{
	{
		std::lock_guard lock(mutex_);
		pick_ = { x, y };
	}
	wake();
}

bool Renderer::take(Picture& picture, uint64_t& serial)
{
	std::lock_guard lock(mutex_);
	if (serial == serial_)
		return false;
	picture = picture_;
	serial = serial_;
	return true;
}

std::optional<Renderer::Hit> Renderer::picked()
{
	std::lock_guard lock(mutex_);
	return std::exchange(picked_, std::nullopt);
}

std::string Renderer::error()
{
	std::lock_guard lock(mutex_);
	return error_;
}

bool Renderer::preparing() const
{
	const double since = since_;
	return since > 0.0 && now() - since > 1.5;
}

void Renderer::start()
{
	const unsigned long fault = guarded("the render thread", [](void* self) { 
		// A card that was reset needs a new engine. It gets smaller pieces of work.
		for (int attempt = 0; static_cast<Renderer*>(self)->run(0.012 / (1 + attempt)) && attempt < 3; ++attempt)
			writeLog("starting again after the graphics card was reset");
	}, this);
	if (!fault)
		return;
	// The engine is left as it is: closing it could fail again.
	engine_ = nullptr;
	const std::unique_lock lock(mutex_, std::try_to_lock);
	if (lock.owns_lock())
		error_ = faultText(fault);
	changed_();
}

bool Renderer::run(double pieceSeconds)
{
	spkEngine engine = nullptr;
	bool lost = false;
	try
	{
		spkEngineDesc desc{};
		desc.apiVersion = SPK_API_VERSION;
		desc.background = 1;
		const std::string cache = cacheFile();
		desc.pipelineCacheFile = cache.empty() ? nullptr : cache.c_str();
		desc.log = [](int isError, const char* message, void* self) {
			writeLog(std::string(isError ? "engine error: " : "engine: ") + message);
			// The engine says so right before it hands a program to the driver.
			if (std::string_view(message).starts_with("path tracer with"))
				static_cast<Renderer*>(self)->since_ = now();
		};
		desc.logUser = this;
		writeLog("starting the engine");
		if (spkCreateEngine(&desc, &engine) != SPK_OK)
			throw std::runtime_error(spkGetLastError());
		writeLog("the engine is ready");
		spkSetInteractive(engine, 1, pieceSeconds);
		shareEngine(engine);
		engine_ = engine;
		SceneBuilder scene(engine);
		bool ready = false, moving = false, partial = false, first = true;
		uint32_t samples = 0;
		double lastChange = 0.0, shown = 0.0, interval = 0.0, speed = 0.0, polished = 0.0;
		Options options;
		while (!stop_)
		{
			std::shared_ptr<const Model> model;
			std::optional<std::pair<float, float>> pick;
			View view;
			uint32_t width, height, limit;
			bool changedModel, changedView, changedOptions, changedSize;
			{
				std::unique_lock lock(mutex_);
				const auto idle = [&] { return !newModel_ && !newView_ && !newOptions_ && !newSize_ && !pick_ && !(ready && !paused_ && samples < limit_) && !(moving) && !partial; };
				if (idle())
					signal_.wait_for(lock, std::chrono::milliseconds(200));
				changedModel = std::exchange(newModel_, false);
				changedView = std::exchange(newView_, false);
				changedOptions = std::exchange(newOptions_, false);
				changedSize = std::exchange(newSize_, false);
				if (changedModel)
					model = model_;
				pick = std::exchange(pick_, std::nullopt);
				view = view_;
				if (changedOptions || changedModel)
					options = options_;
				width = width_;
				height = height_;
				limit = paused_ ? 0 : limit_;
			}
			if (changedModel && model)
			{
				scene.setModel(model);
				ready = true;
			}
			if (!ready || width < 16 || height < 16)
				continue;
			const bool sceneChanged = changedModel || changedOptions, turned = changedView || changedSize;
			if (sceneChanged)
			{
				scene.apply(options);
				std::lock_guard lock(mutex_);
				error_ = scene.notice();
			}
			const double time = now();
			if (sceneChanged || turned)
			{
				lastChange = time;
				moving = true;
				partial = false;
			}
			const bool settled = moving && time - lastChange > 0.18;
			if (sceneChanged || turned || settled)
			{
				moving = !settled;
				// While things move the picture is reduced to what the device renders at once.
				const double pixels = double(width) * height;
				const uint32_t factor = settled ? 1 : uint32_t(std::clamp(std::ceil(std::sqrt(pixels / (std::max(speed, 4.0) * 1e6 * 0.035))), 1.0, 6.0));
				spkRenderSettings s{};
				s.width = shownWidth_ = std::max(width / factor, 16u);
				s.height = shownHeight_ = std::max(height / factor, 16u);
				s.maxDepth = 10;
				s.rouletteDepth = 4;
				s.sampleClamp = 30.0f;
				s.causticBlur = 0.05f;
				s.flags = onPage(options) ? SPK_RENDER_HIDE_ENVIRONMENT : 0u;
				if (spkSetRenderSettings(engine, &s) != SPK_OK)
					throw std::runtime_error(spkGetLastError());
				scene.setCamera(view, options, width, height);
				samples = 0;
				partial = false;
			}
			if (pick)
			{
				spkPick p{};
				if (spkPickPixel(engine, std::min(uint32_t(pick->first * float(shownWidth_)), shownWidth_ - 1), std::min(uint32_t(pick->second * float(shownHeight_)), shownHeight_ - 1), &p) == SPK_OK && p.hit)
				{
					Hit hit{ scene.targetOf(p.material), { p.position[0], p.position[1], p.position[2] } };
					std::lock_guard lock(mutex_);
					picked_ = std::move(hit);
				}
				changed_();
			}
			if (samples >= limit && !partial && !(samples == 0))
				continue;
			if (first)
				writeLog("first picture, " + std::to_string(shownWidth_) + " x " + std::to_string(shownHeight_));
			const double start = now();
			const spkResult result = spkRender(engine, 1);
			since_ = 0.0;
			if (result == SPK_CANCELLED)
			{
				partial = true;
				continue;
			}
			if (result != SPK_OK)
				throw std::runtime_error(spkGetLastError());
			partial = false;
			spkStats stats{};
			const uint32_t before = samples;
			++samples;
			if (spkGetStats(engine, &stats) == SPK_OK)
				samples = std::max(samples, stats.samples);     // other computers may help
			if (std::exchange(first, false))
				writeLog("first picture done");
			const double took = now() - start;
			speed = double(shownWidth_) * shownHeight_ / 1e6 / std::max(took, 1e-4);
			// The better denoiser takes a while, so it only works at doublings of the samples.
			const bool fine = samples >= 16 && std::bit_width(samples) != std::bit_width(before);
			if (before == 0 || samples >= limit || fine || (now() - shown > interval && (samples < 16 || now() - polished > 1.5)))
			{
				const double from = now();
				develop(scene, samples >= limit || fine);
				shown = now();
				if (fine)
					polished = shown;
				interval = std::clamp((shown - from) * 4.0, 0.06, 3.0);
				{
					std::lock_guard lock(mutex_);
					picture_.samples = samples;
					picture_.speed = speed;
				}
				changed_();
			}
		}
	}
	catch (const std::exception& e)
	{
		writeLog(std::string("error: ") + e.what());
		lost = std::string_view(e.what()).find("DEVICE_LOST") != std::string_view::npos;
		{
			std::lock_guard lock(mutex_);
			error_ = e.what();
			newModel_ = model_ != nullptr;
			newView_ = newOptions_ = newSize_ = true;
		}
		changed_();
	}
	engine_ = nullptr;
	if (engine)
		spkDestroyEngine(engine);
	return lost && !stop_;
}

void Renderer::develop(SceneBuilder&, bool final)
{
	Options options;
	{
		std::lock_guard lock(mutex_);
		options = options_;
	}
	spkPostSettings post;
	spkInitPostSettings(&post);
	const bool page = onPage(options);
	float paper[3];
	for (size_t k = 0; k < 3; ++k)
		paper[k] = std::pow(options.page[k], 2.2f);
	post.exposure = std::exp2(options.exposure);
	post.highlightCompression = options.highlights;
	post.contrast = options.contrast;
	post.saturation = options.saturation;
	post.bloom = options.bloom * 0.35f;
	post.vignetting = options.vignette;
	post.denoiser = !options.denoise ? SPK_DENOISER_NONE : final && !oidn_.empty() ? SPK_DENOISER_OIDN : SPK_DENOISER_SVGF;
	post.oidnLibrary = oidn_.empty() ? nullptr : oidn_.c_str();
	post.temporal = 1;
	pixels_.resize(size_t(shownWidth_) * shownHeight_ * 4);
	if (spkProcessImage(engine_, &post, pixels_.data(), pixels_.size()) != SPK_OK)
		throw std::runtime_error(spkGetLastError());
	if (page && options.ground == Ground::SHADOW && options.denoise)
		smoothShadow(engine_, pixels_, shownWidth_, shownHeight_);
	std::vector<uint8_t> bgra(pixels_.size());
	for (size_t i = 0; i < pixels_.size(); i += 4)
	{
		if (page)
		{
			const float y = float(i / 4 / shownWidth_) / float(shownHeight_), shade = (1.0f - std::clamp(pixels_[i + 3], 0.0f, 1.0f)) * (1.0f - 0.45f * y * y);
			for (size_t k = 0; k < 3; ++k)
				pixels_[i + k] += shade * paper[k];
		}
		bgra[i] = encode(pixels_[i + 2]);
		bgra[i + 1] = encode(pixels_[i + 1]);
		bgra[i + 2] = encode(pixels_[i]);
		bgra[i + 3] = 255;
	}
	std::lock_guard lock(mutex_);
	picture_.width = shownWidth_;
	picture_.height = shownHeight_;
	picture_.bgra = std::move(bgra);
	++serial_;
}

} // namespace octa
