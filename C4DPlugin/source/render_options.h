// Settings of the Octa renderer, shared by final renders and the Live Viewer.
#pragma once

#include "scene_sync.h"

namespace spektra
{

struct RenderOptions
{
	SyncOptions sync;
	Bool octaneKernel = true;       // take the kernel from the settings of Octane in the document
	Int32 samples = 128;
	Int32 depth = 16;               // no less than the depths below, or the slower program is used
	spkKernel kernel = SPK_KERNEL_PATH_TRACING;
	Int32 diffuseDepth = 16, specularDepth = 16, scatterDepth = 8;
	spkGiMode giMode = SPK_GI_DIFFUSE;
	Float aoDistance = 100.0;
	spkInfoChannel info = SPK_INFO_SHADING_NORMAL;
	Float infoScale = 1000.0;
	Bool infoBump = true;
	Float filterSize = 1.2;
	Float causticBlur = 0.0;
	Bool nestedGlass = true;        // glass inside glass refracts by the difference of the two
	Bool alphaChannel = false, keepEnvironment = false;
	Bool irradiance = false;
	Bool adaptive = false;
	Float noiseThreshold = 0.03;
	Int32 minSamples = 256;
	Float expectedExposure = 0.0;
	Int32 groupPixels = 2;
	Int32 photonDepth = 6;
	Float photonRadius = 0.0;
	Int32 photonCount = 256;        // thousands per sample
	Float exploration = 0.3;
	Vector toonAmbient = Vector(0.3);
	Bool aiLight = false;
	Float aiLightStrength = 0.8;
	Float clamp = 0.0;
	Int64 memoryLimit = 0;
	spkDenoiser denoiser = SPK_DENOISER_NONE;
	Bool lightPasses = false;
	Bool geometryPasses = false;
	Bool cryptomatte = false;
	Bool deep = false;              // final renders only
	Int32 deepSamples = 8;
	Float deepTolerance = 0.01;
	Filename deepFile;

	UInt32 GetAovMask() const;
	// Everything about the kernel; the size of the picture and its passes are up to the caller.
	void Apply(spkRenderSettings& settings) const;
};

void InitRenderSettings(BaseContainer& data);
// With a document, its settings of Octane come first when that is on.
RenderOptions ReadRenderOptions(const BaseContainer& data, const BaseDocument* doc = nullptr);
// Settings of the active render data; defaults when Octa was never selected.
RenderOptions ReadDocumentOptions(BaseDocument* doc);

// Messages of the engine since Cinema 4D started; also in a file.
Filename GetLogName();
void WriteLog(const maxon::String& text);

maxon::Result<spkEngine> CreateEngine(Int64 memoryLimit, Bool keepMeshes = false, Bool background = false);
// Lets other computers help, when Octa Network runs here. Before the engine gets its scene.
void ShareEngine(spkEngine engine, const maxon::String& job);
// Path of the OpenImageDenoise library that ships with Cinema 4D, UTF-8, zero terminated.
maxon::Result<maxon::BaseArray<Char>> GetOidnPath();

} // namespace spektra
