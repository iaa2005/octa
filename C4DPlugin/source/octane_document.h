// Reads what OctaneRender for Cinema 4D stored in a document: materials, lights, sky and camera tags.
// Cinema 4D keeps the parameters of plugins it does not have, so Octane need not be installed.
#pragma once

#include "material_sync.h"
#include "tags.h"

namespace spektra
{

Bool IsOctaneMaterial(const BaseMaterial* material);
maxon::Result<void> TranslateOctaneMaterial(BaseMaterial* material, const TextureTag* tag, MaterialSync& sync, const ColorSpace& colors, MaterialBuild& build);

struct OctaneLight
{
	Vector radiance;                // linear
	Bool visible = true;            // to the camera
};
struct OctaneDaylight
{
	Float turbidity = 1.0, power = 1.0, sunSize = 1.0;
};
struct OctaneSky
{
	Filename picture;
	Float power = 1.0;
	Float rotation = 0.0;           // about the vertical axis, radians
};

// These are false when the object has no such tag. area in square metres.
Bool ReadOctaneLight(BaseObject* op, Float area, OctaneLight& light);
Bool ReadOctaneDaylight(BaseObject* op, OctaneDaylight& daylight);
Bool ReadOctaneSky(BaseObject* op, OctaneSky& sky);
void ReadOctaneCamera(BaseObject* camera, CameraOptions& options);

} // namespace spektra
