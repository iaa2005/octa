#include "tags.h"

#include "c4d_symbols.h"
#include "plugin_ids.h"
#include "tspektracamera.h"
#include "tspektraobject.h"
#include "viewer_icons.h"

class SpektraObjectTag : public TagData
{
	INSTANCEOF(SpektraObjectTag, TagData)

public:
	static NodeData* Alloc() { return NewObjClear(SpektraObjectTag); }

	virtual Bool Init(GeListNode* node, Bool isCloneInit) override
	{
		if (!isCloneInit)
		{
			const spektra::ObjectOptions defaults;
			BaseContainer& data = static_cast<BaseTag*>(node)->GetDataInstanceRef();
			data.SetBool(SPEKTRA_OBJECT_CAMERA, true);
			data.SetBool(SPEKTRA_OBJECT_INDIRECT, true);
			data.SetBool(SPEKTRA_OBJECT_SHADOW, true);
			data.SetInt32(SPEKTRA_OBJECT_LAYER, defaults.layer);
			data.SetBool(SPEKTRA_OBJECT_TOON_LIGHT, false);
			data.SetInt32(SPEKTRA_OBJECT_LIGHT_ID, defaults.lightId);
			data.SetBool(SPEKTRA_OBJECT_LINK_SUN, true);
			data.SetBool(SPEKTRA_OBJECT_LINK_ENVIRONMENT, true);
			for (Int32 i = SPEKTRA_OBJECT_LINK_1; i <= SPEKTRA_OBJECT_LINK_8; ++i)
				data.SetBool(i, true);
			data.SetBool(SPEKTRA_OBJECT_CURVES, false);
			data.SetFloat(SPEKTRA_OBJECT_CURVE_ROOT, defaults.curveRoot);
			data.SetFloat(SPEKTRA_OBJECT_CURVE_TIP, defaults.curveTip);
			data.SetFloat(SPEKTRA_OBJECT_VOLUME_DENSITY, defaults.volumeDensity);
			data.SetVector(SPEKTRA_OBJECT_VOLUME_ALBEDO, defaults.volumeAlbedo);
			data.SetFloat(SPEKTRA_OBJECT_VOLUME_ANISOTROPY, defaults.volumeAnisotropy);
			data.SetFloat(SPEKTRA_OBJECT_VOLUME_EMISSION, defaults.volumeEmission);
			data.SetFloat(SPEKTRA_OBJECT_VOLUME_TEMPERATURE, defaults.volumeTemperature);
		}
		return SUPER::Init(node, isCloneInit);
	}
};

class SpektraCameraTag : public TagData
{
	INSTANCEOF(SpektraCameraTag, TagData)

public:
	static NodeData* Alloc() { return NewObjClear(SpektraCameraTag); }

	virtual Bool Init(GeListNode* node, Bool isCloneInit) override
	{
		if (!isCloneInit)
		{
			BaseContainer& data = static_cast<BaseTag*>(node)->GetDataInstanceRef();
			data.SetBool(SPEKTRA_CAMERA_DOF, false);
			data.SetFloat(SPEKTRA_CAMERA_FSTOP, 2.8);
			data.SetInt32(SPEKTRA_CAMERA_BLADES, 0);
			data.SetFloat(SPEKTRA_CAMERA_BLADE_ROTATION, 0.0);
			data.SetFloat(SPEKTRA_CAMERA_APERTURE_ASPECT, 1.0);
			data.SetFloat(SPEKTRA_CAMERA_DISTORTION, 0.0);
			data.SetBool(SPEKTRA_CAMERA_PANORAMA, false);
			data.SetBool(SPEKTRA_CAMERA_IMAGER, true);
			data.SetFloat(SPEKTRA_CAMERA_EXPOSURE, 1.0);
			data.SetFloat(SPEKTRA_CAMERA_HIGHLIGHTS, 0.0);
			data.SetVector(SPEKTRA_CAMERA_WHITE, Vector(1.0));
			data.SetFloat(SPEKTRA_CAMERA_SATURATION, 1.0);
			data.SetFloat(SPEKTRA_CAMERA_CONTRAST, 1.0);
			data.SetFloat(SPEKTRA_CAMERA_VIGNETTING, 0.0);
			data.SetFloat(SPEKTRA_CAMERA_LUT_STRENGTH, 1.0);
			data.SetInt32(SPEKTRA_CAMERA_FILM, SPEKTRA_CAMERA_FILM_NONE);
			data.SetFloat(SPEKTRA_CAMERA_FILM_GAMMA, 1.0);
			data.SetFloat(SPEKTRA_CAMERA_FILM_EXPOSURE, 1.0);
			data.SetFloat(SPEKTRA_CAMERA_TO_WHITE, 0.0);
			data.SetFloat(SPEKTRA_CAMERA_BLOOM, 0.0);
			data.SetFloat(SPEKTRA_CAMERA_GLOW, 0.0);
			data.SetFloat(SPEKTRA_CAMERA_VEIL, 0.0);
			data.SetFloat(SPEKTRA_CAMERA_GLARE, 0.0);
			data.SetInt32(SPEKTRA_CAMERA_GLARE_RAYS, 6);
			data.SetFloat(SPEKTRA_CAMERA_GLARE_ANGLE, 0.0);
		}
		return SUPER::Init(node, isCloneInit);
	}
};

namespace spektra
{

void ReadObjectTag(BaseObject* op, ObjectOptions& options)
{
	const BaseTag* tag = op->GetTag(ID_SPEKTRA_OBJECT_TAG);
	if (!tag)
		return;
	const BaseContainer& data = tag->GetDataInstanceRef();
	options.visibility = (data.GetBool(SPEKTRA_OBJECT_CAMERA) ? SPK_VISIBLE_CAMERA : 0)
		| (data.GetBool(SPEKTRA_OBJECT_INDIRECT) ? SPK_VISIBLE_INDIRECT : 0) | (data.GetBool(SPEKTRA_OBJECT_SHADOW) ? SPK_VISIBLE_SHADOW : 0);
	options.layer = data.GetInt32(SPEKTRA_OBJECT_LAYER);
	options.toonLight = data.GetBool(SPEKTRA_OBJECT_TOON_LIGHT);
	// Tags of older scenes do not have these.
	options.lightId = maxon::ClampValue(data.GetInt32(SPEKTRA_OBJECT_LIGHT_ID, 1), Int32(1), Int32(8));
	options.lightMask = (data.GetBool(SPEKTRA_OBJECT_LINK_SUN, true) ? 0u : 1u << SPK_LIGHT_ID_SUN)
		| (data.GetBool(SPEKTRA_OBJECT_LINK_ENVIRONMENT, true) ? 0u : 1u << SPK_LIGHT_ID_ENVIRONMENT);
	for (Int32 i = 0; i < 8; ++i)
		options.lightMask |= data.GetBool(SPEKTRA_OBJECT_LINK_1 + i, true) ? 0u : 1u << i;
	options.curves = data.GetBool(SPEKTRA_OBJECT_CURVES);
	options.curveRoot = data.GetFloat(SPEKTRA_OBJECT_CURVE_ROOT);
	options.curveTip = data.GetFloat(SPEKTRA_OBJECT_CURVE_TIP);
	options.volumeDensity = data.GetFloat(SPEKTRA_OBJECT_VOLUME_DENSITY);
	options.volumeAlbedo = data.GetVector(SPEKTRA_OBJECT_VOLUME_ALBEDO);
	options.volumeAnisotropy = data.GetFloat(SPEKTRA_OBJECT_VOLUME_ANISOTROPY);
	options.volumeEmission = data.GetFloat(SPEKTRA_OBJECT_VOLUME_EMISSION);
	options.volumeTemperature = data.GetFloat(SPEKTRA_OBJECT_VOLUME_TEMPERATURE);
}

void ReadCameraTag(BaseObject* camera, const ColorSpace& colors, CameraOptions& options)
{
	const BaseTag* tag = camera->GetTag(ID_SPEKTRA_CAMERA_TAG);
	if (!tag)
		return;
	const BaseContainer& data = tag->GetDataInstanceRef();
	options.depthOfField = data.GetBool(SPEKTRA_CAMERA_DOF);
	options.autoFocus = false;
	options.fStop = data.GetFloat(SPEKTRA_CAMERA_FSTOP);
	options.lensRadius = options.focusDistance = 0.0;
	options.blades = data.GetInt32(SPEKTRA_CAMERA_BLADES);
	options.bladeRotation = data.GetFloat(SPEKTRA_CAMERA_BLADE_ROTATION);
	options.apertureAspect = data.GetFloat(SPEKTRA_CAMERA_APERTURE_ASPECT);
	options.apertureImage = data.GetFilename(SPEKTRA_CAMERA_APERTURE_IMAGE);
	options.distortion = data.GetFloat(SPEKTRA_CAMERA_DISTORTION);
	options.panorama = data.GetBool(SPEKTRA_CAMERA_PANORAMA);
	if (data.GetBool(SPEKTRA_CAMERA_IMAGER))
	{
		options.post.exposure = float(data.GetFloat(SPEKTRA_CAMERA_EXPOSURE));
		options.post.highlightCompression = float(data.GetFloat(SPEKTRA_CAMERA_HIGHLIGHTS));
		StorePositive(colors.ToLinear(data.GetVector(SPEKTRA_CAMERA_WHITE)), 1.0, options.post.whiteBalance);
		options.post.saturation = float(data.GetFloat(SPEKTRA_CAMERA_SATURATION));
		options.post.contrast = float(data.GetFloat(SPEKTRA_CAMERA_CONTRAST));
		options.post.vignetting = float(data.GetFloat(SPEKTRA_CAMERA_VIGNETTING));
		options.lut = data.GetFilename(SPEKTRA_CAMERA_LUT);
		options.post.lutStrength = float(data.GetFloat(SPEKTRA_CAMERA_LUT_STRENGTH));
		options.post.film = UInt32(maxon::ClampValue(data.GetInt32(SPEKTRA_CAMERA_FILM), Int32(0), Int32(SPK_FILM_COUNT - 1)));
		options.post.filmExposure = float(data.GetFloat(SPEKTRA_CAMERA_FILM_EXPOSURE, 1.0));
		options.post.filmGamma = float(data.GetFloat(SPEKTRA_CAMERA_FILM_GAMMA, 1.0));
		options.post.saturateToWhite = float(data.GetFloat(SPEKTRA_CAMERA_TO_WHITE));
	}
	options.post.bloom = float(data.GetFloat(SPEKTRA_CAMERA_BLOOM));
	options.post.glow = float(data.GetFloat(SPEKTRA_CAMERA_GLOW));
	options.post.veil = float(data.GetFloat(SPEKTRA_CAMERA_VEIL));
	options.post.glare = float(data.GetFloat(SPEKTRA_CAMERA_GLARE));
	options.post.glareRays = UInt32(data.GetInt32(SPEKTRA_CAMERA_GLARE_RAYS));
	options.post.glareAngle = float(data.GetFloat(SPEKTRA_CAMERA_GLARE_ANGLE));
}

maxon::Result<void> ReadCubeLut(const Filename& name, maxon::BaseArray<float>& values, UInt32& size)
{
	iferr_scope;
	values.Flush();
	size = 0;
	if (!name.IsPopulated())
		return maxon::OK;
	AutoAlloc<BaseFile> file;
	if (!file || !file->Open(name, FILEOPEN::READ, FILEDIALOG::NONE))
		return maxon::IllegalStateError(MAXON_SOURCE_LOCATION, FormatString("cannot open the LUT @", name.GetString()));
	maxon::BaseArray<Char> text;
	text.Resize(Int(file->GetLength())) iferr_return;
	file->ReadBytes(text.GetFirst(), text.GetCount());
	text.Append(0) iferr_return;
	const Char* p = text.GetFirst();
	while (*p)
	{
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
			++p;
		if (strncmp(p, "LUT_3D_SIZE", 11) == 0)
			size = UInt32(strtoul(p + 11, nullptr, 10));
		else if ((*p >= '0' && *p <= '9') || *p == '-' || *p == '.')
		{
			for (Int32 c = 0; c < 3; ++c)
			{
				Char* end = nullptr;
				const float v = strtof(p, &end);
				if (end == p)
					return maxon::IllegalStateError(MAXON_SOURCE_LOCATION, "a LUT row is incomplete"_s);
				values.Append(v) iferr_return;
				p = end;
			}
		}
		while (*p && *p != '\n')
			++p;
	}
	if (size < 2 || size > 128 || values.GetCount() != Int(size) * size * size * 3)
		return maxon::IllegalStateError(MAXON_SOURCE_LOCATION, "only complete 3D .cube tables are supported"_s);
	return maxon::OK;
}

} // namespace spektra

Bool RegisterSpektraTags()
{
	// Cinema 4D copies the pictures.
	BaseBitmap* object = spektra::CreateIcon(spektra::Icon::GEOMETRY, true);
	BaseBitmap* camera = spektra::CreateIcon(spektra::Icon::CAMERA, true);
	const Bool done = RegisterTagPlugin(ID_SPEKTRA_OBJECT_TAG, GeLoadString(IDS_SPEKTRA_OBJECT_TAG), TAG_VISIBLE, SpektraObjectTag::Alloc, "Tspektraobject"_s, object, 0)
		&& RegisterTagPlugin(ID_SPEKTRA_CAMERA_TAG, GeLoadString(IDS_SPEKTRA_CAMERA_TAG), TAG_VISIBLE, SpektraCameraTag::Alloc, "Tspektracamera"_s, camera, 0);
	BaseBitmap::Free(object);
	BaseBitmap::Free(camera);
	return done;
}
