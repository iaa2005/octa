// Cameras, lights and materials offered by the menus of the Live Viewer.
#pragma once

#include "c4d.h"

namespace spektra
{

enum class NewObject : Int32
{
	CAMERA,
	TEXTURE_ENVIRONMENT,
	HDRI_ENVIRONMENT,
	DAYLIGHT,
	AREA_LIGHT,
	TARGETED_AREA_LIGHT,
	IES_LIGHT,
	SPOT_LIGHT,
	POINT_LIGHT,
	DIRECTIONAL_LIGHT,
	SCATTER,
	VDB_VOLUME,
	TOON_POINT_LIGHT,
	TOON_DIRECTIONAL_LIGHT,
	COUNT
};

enum class NewMaterial : Int32
{
	DIFFUSE,
	GLOSSY,
	SPECULAR,
	METALLIC,
	UNIVERSAL,
	MIX,
	STANDARD_SURFACE,
	HAIR,
	TOON,
	COMPOSITE,
	LAYERED,
	CLIPPING,
	NULL_MATERIAL,
	PORTAL,
	SHADOW_CATCHER,
	COUNT
};

// Both insert into the document with undo. file replaces the question for a picture or profile.
BaseObject* CreateObject(BaseDocument* doc, NewObject kind, const Filename& file = Filename());
BaseMaterial* CreateMaterial(BaseDocument* doc, NewMaterial kind);
// type: VECTRON_TYPE_... Operators take the selected Vectron objects below them, solids join a selected operator.
BaseObject* CreateVectron(BaseDocument* doc, Int32 type);

// The settings of Octa in the active render data; created when missing.
BaseVideoPost* GetRenderSettings(BaseDocument* doc, Bool create);

} // namespace spektra
