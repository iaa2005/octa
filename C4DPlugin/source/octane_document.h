// Reads what OctaneRender for Cinema 4D stored in a document: materials, lights, sky and camera tags.
// Cinema 4D keeps the parameters of plugins it does not have, so Octane need not be installed.
#pragma once

#include "material_sync.h"
#include "tags.h"

#include "customgui_inexclude.h"

namespace spektra
{

Bool IsOctaneMaterial(const BaseMaterial* material);
// Square metres of the surface that shares the power of an emitter; 0 when the power is given for each of them.
Float GetOctaneEmitterArea(BaseMaterial* material, const TextureTag* tag);
maxon::Result<void> TranslateOctaneMaterial(BaseMaterial* material, const TextureTag* tag, MaterialSync& sync, const ColorSpace& colors, MaterialBuild& build);

struct OctaneLight
{
	Vector radiance;                // linear
	Bool visible = true;            // to the camera
	Bool twoSided = false;
};
struct OctaneDaylight
{
	Float turbidity = 1.0, power = 1.0, sunSize = 1.0;
	Float northOffset = 0.0;       // heading about world Y, radians
	Vector skyColor, sunsetColor, groundColor;  // linear
	Bool physical = false;          // one of the models without colours of its own
	Bool mix = false;               // added to the picture of the sky
	// A ball of fog around the camera.
	Float fogRadius = 0.0;          // scene units; 0: none
	Float fogDensity = 0.0;         // extinction per scene unit
	Vector fogAlbedo;
};
struct OctaneSky
{
	Filename picture;
	Vector color = Vector(1.0);     // without a picture, linear
	Float power = 1.0;
	Float rotation = 0.0;           // about the vertical axis, radians
	Float offset = 0.0;             // share of the height of the picture
	Bool background = false;        // the camera sees it, and
	Bool reflected = false, refracted = false;
};

// These are false when the object has no such tag. area in square metres.
Bool ReadOctaneLight(BaseObject* op, Float area, OctaneLight& light);
Bool ReadOctaneDaylight(BaseObject* op, OctaneDaylight& daylight);
Bool ReadOctaneSky(BaseObject* op, OctaneSky& sky);
void ReadOctaneCamera(BaseObject* camera, CameraOptions& options);

// The object tag of Octane: who sees the object, splines and hair, and what particles look like.
void ReadOctaneObjectTag(BaseObject* op, ObjectOptions& options);
struct OctaneParticles
{
	Float size = 1.0;
	const InExcludeData* models = nullptr;      // shown in turn; none: balls
};
Bool ReadOctaneParticles(BaseObject* op, OctaneParticles& particles);

// The fog object of Octane with a file of OpenVDB.
struct OctaneVolume
{
	Filename file;                  // of this frame
	Float unit = 100.0;             // centimetres in a unit of the file
	Int32 densityGrid = 1, flameGrid = 5;       // density, fuel, heat, burn, temperature, velocity x, y, z, smoke
	Float extinction = 1.0;         // per centimetre for a density of one
	Vector albedo;
	Float anisotropy = 0.0;
	Float flame = 0.0;              // radiance of the hottest place where nothing shows through; 0: no fire
	Float kelvin = 0.0;             // there
};
Bool IsOctaneVolume(const BaseObject* op);
Bool ReadOctaneVolume(BaseObject* op, OctaneVolume& volume);

struct OctaneKernel
{
	spkKernel type = SPK_KERNEL_PATH_TRACING;
	spkGiMode giMode = SPK_GI_DIFFUSE;
	Int32 diffuseDepth = 16, specularDepth = 16;
	Float aoDistance = 300.0;       // scene units
	Float causticBlur = 0.0, clamp = 0.0, filterSize = 1.2;
	Bool alphaChannel = false, keepEnvironment = true;
	Bool nestedGlass = false;       // came with version 2020; documents from before do without
};
// False when Octane never saved its settings in the document.
Bool ReadOctaneKernel(const BaseDocument* doc, OctaneKernel& kernel);

} // namespace spektra
