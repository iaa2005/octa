#include "render_options.h"

#include "engine_loader.h"
#include "octane_document.h"
#include "plugin_ids.h"
#include "vpspektra.h"

#include <cstdlib>
#include <filesystem>

namespace spektra
{

UInt32 RenderOptions::GetAovMask() const
{
	UInt32 mask = 0;
	if (lightPasses)
		mask |= (1u << (SPK_AOV_ENVIRONMENT + 1)) - 1u;
	if (geometryPasses)
		mask |= (1u << SPK_AOV_UV) | (1u << SPK_AOV_POSITION) | (1u << SPK_AOV_GEOMETRIC_NORMAL);
	return mask;
}

void RenderOptions::Apply(spkRenderSettings& s) const
{
	auto count = [](Int32 v) { return UInt32(maxon::Max(v, Int32(1))); };
	s.kernel = kernel;
	s.giMode = giMode;
	s.maxDepth = UInt32(maxon::Max(depth, Int32(0)));
	s.rouletteDepth = 4;
	s.sampleClamp = float(clamp);
	s.diffuseDepth = count(diffuseDepth);
	s.specularDepth = count(specularDepth);
	s.scatterDepth = count(scatterDepth);
	s.aoDistance = float(aoDistance);
	s.infoChannel = info;
	// Only these channels have a largest value.
	s.infoScale = info == SPK_INFO_Z_DEPTH || info == SPK_INFO_POSITION ? float(infoScale) : 1.0f;
	s.filterSize = float(filterSize);
	s.causticBlur = float(causticBlur);
	s.flags = (alphaChannel && !keepEnvironment ? SPK_RENDER_HIDE_ENVIRONMENT : 0u) | (irradiance ? SPK_RENDER_IRRADIANCE : 0u) | (infoBump ? SPK_RENDER_INFO_BUMP : 0u)
		| (nestedGlass ? 0u : SPK_RENDER_SEPARATE_GLASS);
	s.noiseThreshold = adaptive ? float(maxon::Max(noiseThreshold, 1e-4)) : 0.0f;
	s.minSamples = count(minSamples);
	s.adaptiveGroup = count(groupPixels);
	s.expectedExposure = float(expectedExposure);
	s.photonDepth = count(photonDepth);
	s.photonRadius = float(photonRadius);
	s.photonCount = count(photonCount) * 1024u;
	s.exploration = float(exploration);
	StorePositive(toonAmbient, 1.0, s.toonAmbient);
	s.aiLight = aiLight ? float(maxon::Clamp01(aiLightStrength)) : 0.0f;
}

static maxon::Spinlock g_logLock;

Filename GetLogName() { return GetUserPath("octa.log", "spektra.log"); }

void WriteLog(const maxon::String& text)
{
	maxon::ScopedLock guard(g_logLock);
	static Bool begun = false;
	AutoAlloc<BaseFile> file;
	if (!file || !file->Open(GetLogName(), begun ? FILEOPEN::APPEND : FILEOPEN::WRITE, FILEDIALOG::NONE))
		return;
	begun = true;
	iferr (maxon::BaseArray<Char> line = (text + "\r\n"_s).GetCString())
		return;
	file->WriteBytes(line.GetFirst(), line.GetCount());
}

void InitRenderSettings(BaseContainer& data)
{
	const RenderOptions defaults;
	data.SetBool(VP_SPEKTRA_LOOK, false);
	data.SetFloat(VP_SPEKTRA_LOOK_EV, 0.0);
	data.SetFloat(VP_SPEKTRA_LOOK_CONTRAST, 1.0);
	data.SetVector(VP_SPEKTRA_LOOK_TINT, Vector(1.0));
	data.SetInt32(VP_SPEKTRA_SAMPLES, defaults.samples);
	data.SetBool(VP_SPEKTRA_OCTANE_KERNEL, defaults.octaneKernel);
	data.SetInt32(VP_SPEKTRA_DEPTH, defaults.depth);
	data.SetInt32(VP_SPEKTRA_KERNEL, Int32(defaults.kernel));
	data.SetInt32(VP_SPEKTRA_DIFFUSE_DEPTH, defaults.diffuseDepth);
	data.SetInt32(VP_SPEKTRA_SPECULAR_DEPTH, defaults.specularDepth);
	data.SetInt32(VP_SPEKTRA_SCATTER_DEPTH, defaults.scatterDepth);
	data.SetInt32(VP_SPEKTRA_GI_MODE, Int32(defaults.giMode));
	data.SetFloat(VP_SPEKTRA_AO_DISTANCE, defaults.aoDistance);
	data.SetInt32(VP_SPEKTRA_INFO_CHANNEL, Int32(defaults.info));
	data.SetFloat(VP_SPEKTRA_INFO_SCALE, defaults.infoScale);
	data.SetBool(VP_SPEKTRA_INFO_BUMP, defaults.infoBump);
	data.SetFloat(VP_SPEKTRA_FILTER_SIZE, defaults.filterSize);
	data.SetFloat(VP_SPEKTRA_CAUSTIC_BLUR, defaults.causticBlur);
	data.SetBool(VP_SPEKTRA_ALPHA_CHANNEL, defaults.alphaChannel);
	data.SetBool(VP_SPEKTRA_KEEP_ENVIRONMENT, defaults.keepEnvironment);
	data.SetBool(VP_SPEKTRA_IRRADIANCE, defaults.irradiance);
	data.SetBool(VP_SPEKTRA_ADAPTIVE, defaults.adaptive);
	data.SetFloat(VP_SPEKTRA_NOISE_THRESHOLD, defaults.noiseThreshold);
	data.SetInt32(VP_SPEKTRA_MIN_SAMPLES, defaults.minSamples);
	data.SetFloat(VP_SPEKTRA_EXPECTED_EXPOSURE, defaults.expectedExposure);
	data.SetInt32(VP_SPEKTRA_GROUP_PIXELS, defaults.groupPixels);
	data.SetInt32(VP_SPEKTRA_PHOTON_DEPTH, defaults.photonDepth);
	data.SetFloat(VP_SPEKTRA_PHOTON_RADIUS, defaults.photonRadius);
	data.SetInt32(VP_SPEKTRA_PHOTON_COUNT, defaults.photonCount);
	data.SetFloat(VP_SPEKTRA_EXPLORATION, defaults.exploration);
	data.SetVector(VP_SPEKTRA_TOON_AMBIENT, defaults.toonAmbient);
	data.SetBool(VP_SPEKTRA_AI_LIGHT, defaults.aiLight);
	data.SetFloat(VP_SPEKTRA_AI_LIGHT_STRENGTH, defaults.aiLightStrength);
	data.SetFloat(VP_SPEKTRA_CLAMP, defaults.clamp);
	data.SetInt32(VP_SPEKTRA_DENOISER, VP_SPEKTRA_DENOISER_NONE);
	data.SetInt32(VP_SPEKTRA_MEMORY_LIMIT, 0);
	data.SetInt32(VP_SPEKTRA_ENVIRONMENT_MODE, VP_SPEKTRA_ENVIRONMENT_MODE_COLOR);
	data.SetVector(VP_SPEKTRA_ENVIRONMENT_COLOR, defaults.sync.environmentColor);
	data.SetFloat(VP_SPEKTRA_ENVIRONMENT_POWER, defaults.sync.environmentPower);
	data.SetFloat(VP_SPEKTRA_TURBIDITY, defaults.sync.turbidity);
	data.SetVector(VP_SPEKTRA_SUN_DIRECTION, defaults.sync.sunDirection);
	data.SetFloat(VP_SPEKTRA_SUN_POWER, defaults.sync.sunPower);
	data.SetFloat(VP_SPEKTRA_LIGHT_POWER, defaults.sync.lightPower);
	data.SetBool(VP_SPEKTRA_MOTION_BLUR, false);
	data.SetFloat(VP_SPEKTRA_SHUTTER, 0.5);
	data.SetInt32(VP_SPEKTRA_MOTION_KEYS, defaults.sync.motionKeys);
	data.SetInt32(VP_SPEKTRA_LAYER, 0);
	data.SetFloat(VP_SPEKTRA_HAIR_DETAIL, 1.0);
	data.SetBool(VP_SPEKTRA_AOV_LIGHT, false);
	data.SetBool(VP_SPEKTRA_AOV_GEOMETRY, false);
	data.SetBool(VP_SPEKTRA_AOV_CRYPTOMATTE, false);
	data.SetBool(VP_SPEKTRA_DEEP, defaults.deep);
	data.SetInt32(VP_SPEKTRA_DEEP_SAMPLES, defaults.deepSamples);
	data.SetFloat(VP_SPEKTRA_DEEP_TOLERANCE, defaults.deepTolerance);
}

static void ApplyOctaneKernel(const BaseDocument* doc, RenderOptions& o)
{
	OctaneKernel k;
	if (!o.octaneKernel || o.kernel == SPK_KERNEL_INFO || !ReadOctaneKernel(doc, k))
		return;
	o.kernel = k.type;
	o.giMode = k.giMode;
	o.aoDistance = k.aoDistance;
	o.diffuseDepth = k.diffuseDepth;
	o.specularDepth = k.specularDepth;
	o.depth = maxon::Max(maxon::Max(k.diffuseDepth, k.specularDepth), o.scatterDepth);
	o.causticBlur = k.causticBlur;
	o.nestedGlass = k.nestedGlass;
	o.clamp = k.clamp;
	o.filterSize = k.filterSize;
	o.alphaChannel = k.alphaChannel;
	o.keepEnvironment = k.keepEnvironment;
}

RenderOptions ReadRenderOptions(const BaseContainer& data, const BaseDocument* doc)
{
	RenderOptions o;
	o.samples = maxon::Max(data.GetInt32(VP_SPEKTRA_SAMPLES, o.samples), Int32(1));
	o.depth = maxon::Max(data.GetInt32(VP_SPEKTRA_DEPTH, o.depth), Int32(0));
	o.kernel = spkKernel(maxon::ClampValue(data.GetInt32(VP_SPEKTRA_KERNEL, Int32(o.kernel)), Int32(0), Int32(SPK_KERNEL_PMC)));
	o.diffuseDepth = data.GetInt32(VP_SPEKTRA_DIFFUSE_DEPTH, o.diffuseDepth);
	o.specularDepth = data.GetInt32(VP_SPEKTRA_SPECULAR_DEPTH, o.specularDepth);
	o.scatterDepth = data.GetInt32(VP_SPEKTRA_SCATTER_DEPTH, o.scatterDepth);
	o.giMode = spkGiMode(maxon::ClampValue(data.GetInt32(VP_SPEKTRA_GI_MODE, Int32(o.giMode)), Int32(0), Int32(SPK_GI_DIFFUSE)));
	o.aoDistance = data.GetFloat(VP_SPEKTRA_AO_DISTANCE, o.aoDistance);
	o.info = spkInfoChannel(maxon::ClampValue(data.GetInt32(VP_SPEKTRA_INFO_CHANNEL, Int32(o.info)), Int32(0), Int32(SPK_INFO_COUNT) - 1));
	o.infoScale = data.GetFloat(VP_SPEKTRA_INFO_SCALE, o.infoScale);
	o.infoBump = data.GetBool(VP_SPEKTRA_INFO_BUMP, o.infoBump);
	o.filterSize = data.GetFloat(VP_SPEKTRA_FILTER_SIZE, o.filterSize);
	o.causticBlur = data.GetFloat(VP_SPEKTRA_CAUSTIC_BLUR, o.causticBlur);
	o.alphaChannel = data.GetBool(VP_SPEKTRA_ALPHA_CHANNEL, o.alphaChannel);
	o.keepEnvironment = data.GetBool(VP_SPEKTRA_KEEP_ENVIRONMENT, o.keepEnvironment);
	o.irradiance = data.GetBool(VP_SPEKTRA_IRRADIANCE, o.irradiance);
	o.adaptive = data.GetBool(VP_SPEKTRA_ADAPTIVE, o.adaptive);
	o.noiseThreshold = data.GetFloat(VP_SPEKTRA_NOISE_THRESHOLD, o.noiseThreshold);
	o.minSamples = data.GetInt32(VP_SPEKTRA_MIN_SAMPLES, o.minSamples);
	o.expectedExposure = data.GetFloat(VP_SPEKTRA_EXPECTED_EXPOSURE, o.expectedExposure);
	o.groupPixels = data.GetInt32(VP_SPEKTRA_GROUP_PIXELS, o.groupPixels);
	o.photonDepth = data.GetInt32(VP_SPEKTRA_PHOTON_DEPTH, o.photonDepth);
	o.photonRadius = data.GetFloat(VP_SPEKTRA_PHOTON_RADIUS, o.photonRadius);
	o.photonCount = data.GetInt32(VP_SPEKTRA_PHOTON_COUNT, o.photonCount);
	o.exploration = data.GetFloat(VP_SPEKTRA_EXPLORATION, o.exploration);
	o.toonAmbient = data.GetVector(VP_SPEKTRA_TOON_AMBIENT, o.toonAmbient);
	o.aiLight = data.GetBool(VP_SPEKTRA_AI_LIGHT, o.aiLight);
	o.aiLightStrength = data.GetFloat(VP_SPEKTRA_AI_LIGHT_STRENGTH, o.aiLightStrength);
	o.clamp = data.GetFloat(VP_SPEKTRA_CLAMP, o.clamp);
	o.denoiser = spkDenoiser(maxon::ClampValue(data.GetInt32(VP_SPEKTRA_DENOISER, 0), Int32(0), Int32(2)));
	o.memoryLimit = Int64(data.GetInt32(VP_SPEKTRA_MEMORY_LIMIT, 0)) << 20;
	o.sync.environment = data.GetInt32(VP_SPEKTRA_ENVIRONMENT_MODE, 0) == VP_SPEKTRA_ENVIRONMENT_MODE_DAYLIGHT
		? EnvironmentMode::DAYLIGHT : EnvironmentMode::COLOR;
	o.sync.environmentColor = data.GetVector(VP_SPEKTRA_ENVIRONMENT_COLOR, o.sync.environmentColor);
	o.sync.environmentPower = data.GetFloat(VP_SPEKTRA_ENVIRONMENT_POWER, o.sync.environmentPower);
	o.sync.turbidity = data.GetFloat(VP_SPEKTRA_TURBIDITY, o.sync.turbidity);
	o.sync.sunDirection = data.GetVector(VP_SPEKTRA_SUN_DIRECTION, o.sync.sunDirection);
	o.sync.sunPower = data.GetFloat(VP_SPEKTRA_SUN_POWER, o.sync.sunPower);
	o.sync.lightPower = data.GetFloat(VP_SPEKTRA_LIGHT_POWER, o.sync.lightPower);
	o.sync.shutter = data.GetBool(VP_SPEKTRA_MOTION_BLUR, false) ? data.GetFloat(VP_SPEKTRA_SHUTTER, 0.5) : 0.0;
	o.sync.look = data.GetBool(VP_SPEKTRA_LOOK);
	o.sync.lookEV = data.GetFloat(VP_SPEKTRA_LOOK_EV, 0.0);
	o.sync.lookContrast = data.GetFloat(VP_SPEKTRA_LOOK_CONTRAST, 1.0);
	o.sync.lookTint = data.GetVector(VP_SPEKTRA_LOOK_TINT, Vector(1.0));
	o.sync.motionKeys = data.GetInt32(VP_SPEKTRA_MOTION_KEYS, o.sync.motionKeys);
	o.sync.cameraLayer = data.GetInt32(VP_SPEKTRA_LAYER, 0);
	o.sync.hairDetail = data.GetFloat(VP_SPEKTRA_HAIR_DETAIL, 1.0);
	o.lightPasses = data.GetBool(VP_SPEKTRA_AOV_LIGHT, false);
	o.geometryPasses = data.GetBool(VP_SPEKTRA_AOV_GEOMETRY, false);
	o.cryptomatte = data.GetBool(VP_SPEKTRA_AOV_CRYPTOMATTE, false);
	o.deep = data.GetBool(VP_SPEKTRA_DEEP, o.deep);
	o.deepSamples = data.GetInt32(VP_SPEKTRA_DEEP_SAMPLES, o.deepSamples);
	o.deepTolerance = data.GetFloat(VP_SPEKTRA_DEEP_TOLERANCE, o.deepTolerance);
	o.deepFile = data.GetFilename(VP_SPEKTRA_DEEP_FILE);
	o.octaneKernel = data.GetBool(VP_SPEKTRA_OCTANE_KERNEL, o.octaneKernel);
	ApplyOctaneKernel(doc, o);
	return o;
}

RenderOptions ReadDocumentOptions(BaseDocument* doc)
{
	RenderData* data = doc->GetActiveRenderData();
	for (BaseVideoPost* p = data ? data->GetFirstVideoPost() : nullptr; p; p = p->GetNext())
		if (p->GetType() == ID_SPEKTRA_RENDERER)
			return ReadRenderOptions(p->GetDataInstanceRef(), doc);
	RenderOptions defaults;
	ApplyOctaneKernel(doc, defaults);
	return defaults;
}

maxon::Result<spkEngine> CreateEngine(Int64 memoryLimit, Bool keepMeshes, Bool background)
{
	iferr_scope;
	if (!IsEngineLoaded())
		return maxon::IllegalStateError(MAXON_SOURCE_LOCATION, "spektra_engine.dll is not loaded."_s);
	spkEngineDesc desc = {};
	desc.apiVersion = SPK_API_VERSION;
	desc.deviceMemoryLimit = UInt64(memoryLimit);
	desc.keepMeshes = keepMeshes;
	desc.background = background;
	desc.log = [](int isError, const char* message, void*) {
		WriteLog((isError ? "Error: "_s : maxon::String()) + maxon::String(String(message, STRINGENCODING::UTF8)));
	};
	const maxon::String cachePath = GetUserPath("pipeline.cache", "spektra_pipeline.cache").GetString();
	maxon::BaseArray<Char> cache = cachePath.GetCString() iferr_return;
	cache.Append(0) iferr_return;
	desc.pipelineCacheFile = cache.GetFirst();
	spkEngine engine = nullptr;
	Check(spkCreateEngine(&desc, &engine)) iferr_return;
	return engine;
}

void ShareEngine(spkEngine engine, const maxon::String& job)
{
	iferr_scope_handler { return; };
	// Octa Network says there how it can be reached. Where it never ran nothing is written at all.
	const wchar_t *folder = _wgetenv(L"LOCALAPPDATA"), *other = _wgetenv(L"OCTA_NETWORK");      // the other one is for tests
	if (!folder && !other)
		return;
	const std::filesystem::path network = other ? std::filesystem::path(other) : std::filesystem::path(folder) / L"Octa" / L"network";
	std::error_code error;
	if (!std::filesystem::exists(network / L"service.txt", error))
		return;
	const auto path = network.u8string();      // another type of text since C++20
	maxon::BaseArray<Char> name = job.GetCString() iferr_return;
	name.Append(0) iferr_return;
	if (spkSetNetwork(engine, reinterpret_cast<const char*>(path.c_str()), name.GetFirst()) != SPK_OK)
		GePrint(FormatString("Octa: @", String(spkGetLastError(), STRINGENCODING::UTF8)));
}

maxon::Result<maxon::BaseArray<Char>> GetOidnPath()
{
	iferr_scope;
	// The resource path is that of the base module, "resource/modules/c4d_base".
	const Filename name = GeGetC4DPath(C4D_PATH_RESOURCE).GetDirectory() + Filename("denoiser.module"_s) + Filename("libs"_s)
		+ Filename("win64"_s) + Filename("OpenImageDenoise.dll"_s);
	const maxon::String path = name.GetString();
	maxon::BaseArray<Char> text = path.GetCString() iferr_return;
	text.Append(0) iferr_return;
	return std::move(text);
}

} // namespace spektra
