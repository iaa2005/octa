// Octa object and camera tags.
#pragma once

#include "sync_utils.h"

namespace spektra
{

struct ObjectOptions
{
	UInt32 visibility = SPK_VISIBLE_ALL;
	Int32 layer = 1;
	Bool toonLight = false;
	Int32 lightId = 1;              // 1..8, of emitters
	UInt32 lightMask = 0;           // engine ids of the lights that do not reach it: 0..7, sun, environment
	Bool curves = false;
	Float curveRoot = 0.5, curveTip = 0.5;
	Bool hair = false;              // these sizes go for hair objects as well
	Float volumeDensity = 0.1;
	Vector volumeAlbedo = Vector(0.8);
	Float volumeAnisotropy = 0.0;
	Float volumeEmission = 1.0;
	Float volumeTemperature = 1.0;
};

// Applies an Octa object tag of op, if any. Children inherit the result.
void ReadObjectTag(BaseObject* op, ObjectOptions& options);

struct CameraOptions
{
	Bool depthOfField = false;
	Bool autoFocus = false;
	Float fStop = 2.8;
	Float lensRadius = 0.0;         // scene units; replaces the f-stop
	Float focusDistance = 0.0;      // replaces that of the camera object
	Int32 blades = 0;
	Float bladeRotation = 0.0;
	Float apertureAspect = 1.0;
	Filename apertureImage;
	Float distortion = 0.0;
	Bool panorama = false;
	Filename lut;
	spkPostSettings post;

	CameraOptions() { spkInitPostSettings(&post); }
};

void ReadCameraTag(BaseObject* camera, const ColorSpace& colors, CameraOptions& options);

// 3D .cube file, red varying fastest.
maxon::Result<void> ReadCubeLut(const Filename& name, maxon::BaseArray<float>& values, UInt32& size);

} // namespace spektra

Bool RegisterSpektraTags();
