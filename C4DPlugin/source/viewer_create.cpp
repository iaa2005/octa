#include "viewer_create.h"

#include "node_materials.h"
#include "plugin_ids.h"

#include "ospektravectron.h"
#include "tspektracamera.h"
#include "tspektraobject.h"
#include "vpspektra.h"

#include "mgobject.h"
#include "obasemogen.h"
#include "olight.h"
#include "omograph_cloner.h"
#include "ovolume.h"
#include "ttargetexpression.h"
#include "xbitmap.h"

namespace spektra
{

namespace
{

GeData ToData(const BaseLink& link)
{
	GeData data;
	data.SetBaseLink(link);
	return data;
}

template <typename T> void Set(BaseList2D* node, Int32 id, const T& value)
{
	node->SetParameter(CreateDescID(DescLevel(id)), GeData(value), DESCFLAGS_SET::NONE);
}

void SetLink(BaseList2D* node, Int32 id, C4DAtomGoal* target)
{
	AutoAlloc<BaseLink> link;
	if (!link || !target)
		return;
	link->SetLink(target);
	node->SetParameter(CreateDescID(DescLevel(id)), ToData(*link), DESCFLAGS_SET::NONE);
}

BaseObject* AllocLight(Int32 type)
{
	BaseObject* light = BaseObject::Alloc(Olight);
	if (light)
		Set(light, LIGHT_TYPE, type);
	return light;
}

// A sky whose material shines with a colour or a picture.
BaseObject* AllocSky(BaseDocument* doc, const maxon::String& name, const Filename& picture)
{
	BaseObject* sky = BaseObject::Alloc(Osky);
	BaseMaterial* material = BaseMaterial::Alloc(Mmaterial);
	if (!sky || !material)
	{
		BaseObject::Free(sky);
		BaseMaterial::Free(material);
		return nullptr;
	}
	material->SetName(name);
	Set(material, MATERIAL_USE_COLOR, false);
	Set(material, MATERIAL_USE_REFLECTION, false);
	Set(material, MATERIAL_USE_LUMINANCE, true);
	if (picture.IsPopulated())
		if (BaseShader* shader = BaseShader::Alloc(Xbitmap))
		{
			Set(shader, BITMAPSHADER_FILENAME, picture);
			material->InsertShader(shader);
			SetLink(material, MATERIAL_LUMINANCE_SHADER, shader);
		}
	doc->InsertMaterial(material);
	doc->AddUndo(UNDOTYPE::NEWOBJ, material);
	if (TextureTag* tag = static_cast<TextureTag*>(sky->MakeTag(Ttexture)))
		tag->SetMaterial(material);
	return sky;
}

} // namespace

BaseVideoPost* GetRenderSettings(BaseDocument* doc, Bool create)
{
	RenderData* data = doc ? doc->GetActiveRenderData() : nullptr;
	if (!data)
		return nullptr;
	for (BaseVideoPost* p = data->GetFirstVideoPost(); p; p = p->GetNext())
		if (p->GetType() == ID_SPEKTRA_RENDERER)
			return p;
	BaseVideoPost* post = create ? BaseVideoPost::Alloc(ID_SPEKTRA_RENDERER) : nullptr;
	if (post)
	{
		StopAllThreads();
		doc->AddUndo(UNDOTYPE::CHANGE, data);
		data->InsertVideoPost(post);
	}
	return post;
}

BaseObject* CreateObject(BaseDocument* doc, NewObject kind, const Filename& file)
{
	if (!doc)
		return nullptr;
	Filename source = file;
	if ((kind == NewObject::HDRI_ENVIRONMENT || kind == NewObject::IES_LIGHT) && !source.IsPopulated())
		if (!source.FileSelect(kind == NewObject::IES_LIGHT ? FILESELECTTYPE::ANYTHING : FILESELECTTYPE::IMAGES, FILESELECT::LOAD,
			kind == NewObject::IES_LIGHT ? "IES Profile"_s : "Environment Picture"_s))
			return nullptr;
	StopAllThreads();
	BaseObject* selected = doc->GetActiveObject();
	doc->StartUndo();
	BaseObject* object = nullptr;
	maxon::String name;
	switch (kind)
	{
		case NewObject::CAMERA:
		{
			name = "Octa Camera"_s;
			object = BaseObject::Alloc(Ocamera);
			BaseDraw* view = doc->GetRenderBaseDraw();
			if (!object || !view)
				break;
			// Continues from what the viewport shows.
			BaseObject* current = view->GetSceneCamera(doc);
			if (!current)
				current = view->GetEditorCamera();
			if (current)
			{
				object->SetMg(current->GetMg());
				for (Int32 id : { CAMERA_FOCUS, CAMERAOBJECT_APERTURE, CAMERAOBJECT_TARGETDISTANCE })
				{
					GeData value;
					if (current->GetParameter(CreateDescID(DescLevel(id)), value, DESCFLAGS_GET::NONE))
						object->SetParameter(CreateDescID(DescLevel(id)), value, DESCFLAGS_SET::NONE);
				}
			}
			object->MakeTag(ID_SPEKTRA_CAMERA_TAG);
			break;
		}
		case NewObject::TEXTURE_ENVIRONMENT:
			name = "Octa Texture Environment"_s;
			object = AllocSky(doc, name, Filename());
			break;
		case NewObject::HDRI_ENVIRONMENT:
			name = "Octa HDRI Environment"_s;
			object = AllocSky(doc, name, source);
			break;
		case NewObject::DAYLIGHT:
			name = "Octa Daylight"_s;
			object = AllocLight(LIGHT_TYPE_DISTANT);
			if (object)
				object->SetRelRot(Vector(DegToRad(35.0), DegToRad(-40.0), 0.0));
			if (BaseVideoPost* post = GetRenderSettings(doc, true))
			{
				doc->AddUndo(UNDOTYPE::CHANGE_SMALL, post);
				Set(post, VP_SPEKTRA_ENVIRONMENT_MODE, Int32(VP_SPEKTRA_ENVIRONMENT_MODE_DAYLIGHT));
			}
			break;
		case NewObject::AREA_LIGHT:
		case NewObject::TARGETED_AREA_LIGHT:
			name = kind == NewObject::AREA_LIGHT ? "Octa Arealight"_s : "Octa Targeted Arealight"_s;
			object = AllocLight(LIGHT_TYPE_AREA);
			if (object && kind == NewObject::TARGETED_AREA_LIGHT)
				if (BaseTag* target = object->MakeTag(Ttargetexpression))
				{
					SetLink(target, TARGETEXPRESSIONTAG_LINK, selected);
					object->SetRelPos((selected ? selected->GetMg().off : Vector()) + Vector(200.0, 300.0, -300.0));
				}
			break;
		case NewObject::IES_LIGHT:
			name = "Octa IES Light"_s;
			object = AllocLight(LIGHT_TYPE_PHOTOMETRIC);
			if (object)
			{
				Set(object, LIGHT_PHOTOMETRIC_DATA, true);
				Set(object, LIGHT_PHOTOMETRIC_FILE, source);
			}
			break;
		case NewObject::SPOT_LIGHT:
			name = "Octa Spot Light"_s;
			object = AllocLight(LIGHT_TYPE_SPOT);
			break;
		case NewObject::POINT_LIGHT:
			name = "Octa Point Light"_s;
			object = AllocLight(LIGHT_TYPE_OMNI);
			break;
		case NewObject::DIRECTIONAL_LIGHT:
			name = "Octa Directional Light"_s;
			object = AllocLight(LIGHT_TYPE_DISTANT);
			break;
		case NewObject::TOON_POINT_LIGHT:
		case NewObject::TOON_DIRECTIONAL_LIGHT:
			name = kind == NewObject::TOON_POINT_LIGHT ? "Octa Toon Point Light"_s : "Octa Toon Directional Light"_s;
			object = AllocLight(kind == NewObject::TOON_POINT_LIGHT ? LIGHT_TYPE_OMNI : LIGHT_TYPE_DISTANT);
			if (BaseTag* tag = object ? object->MakeTag(ID_SPEKTRA_OBJECT_TAG) : nullptr)
				Set(tag, SPEKTRA_OBJECT_TOON_LIGHT, true);
			break;
		case NewObject::SCATTER:
			// Clones of the children on the surface of an object, as instances the renderer keeps once.
			name = "Octa Scatter"_s;
			object = BaseObject::Alloc(Omgcloner);
			if (object)
			{
				Set(object, ID_MG_MOTIONGENERATOR_MODE, Int32(ID_MG_MOTIONGENERATOR_MODE_OBJECT));
				Set(object, MGCLONER_VOLUMEINSTANCES_MODE, Int32(MGCLONER_VOLUMEINSTANCES_MODE_RENDERMULTIINSTANCE));
				SetLink(object, MG_OBJECT_LINK, selected);
			}
			break;
		case NewObject::VDB_VOLUME:
			name = "Octa VDB Volume"_s;
			object = BaseObject::Alloc(Ovolumeloader);
			if (object)
				object->MakeTag(ID_SPEKTRA_OBJECT_TAG);
			break;
		default:
			break;
	}
	if (object)
	{
		object->SetName(name);
		doc->InsertObject(object, nullptr, nullptr);
		doc->AddUndo(UNDOTYPE::NEWOBJ, object);
		doc->SetActiveObject(object);
	}
	doc->EndUndo();
	EventAdd();
	return object;
}

BaseObject* CreateVectron(BaseDocument* doc, Int32 type)
{
	BaseObject* object = doc ? BaseObject::Alloc(ID_SPEKTRA_VECTRON) : nullptr;
	if (!object)
		return nullptr;
	StopAllThreads();
	static const Char* const operators[] = { "Vectron", "Vectron Union", "Vectron Intersect", "Vectron Subtract", "Vectron Ink", "Vectron Inset", "Vectron Offset",
		"Vectron Clip", "Vectron Domain Transform", "Vectron Displacement" };
	static const Char* const solids[] = { "Vectron Box", "Vectron Capsule", "Vectron Cylinder", "Vectron Prism", "Vectron Sphere", "Vectron Torus", "Vectron Tube", "Vectron Script" };
	const Bool solid = type >= VECTRON_TYPE_BOX;
	object->SetName(maxon::String(solid ? solids[maxon::Min(type - VECTRON_TYPE_BOX, Int32(7))] : operators[maxon::ClampValue(type, Int32(0), Int32(9))]));
	Set(object, VECTRON_TYPE, type);
	if (type == VECTRON_TYPE_INSET || type == VECTRON_TYPE_OFFSET)
		Set(object, VECTRON_RADIUS, 10.0);
	doc->StartUndo();
	AutoAlloc<AtomArray> selection;
	BaseObject* active = doc->GetActiveObject();
	const Bool vectron = active && active->GetType() == ID_SPEKTRA_VECTRON;
	if (vectron && solid && GetInt(active, VECTRON_TYPE, 0) < VECTRON_TYPE_BOX)
		doc->InsertObject(object, active, active->GetDownLast());
	else if (!solid && selection)
	{
		doc->GetActiveObjects(*selection, GETACTIVEOBJECTFLAGS::NONE);
		doc->InsertObject(object, vectron ? active->GetUp() : nullptr, vectron ? active->GetPred() : nullptr);
		for (Int32 i = 0; vectron && i < selection->GetCount(); ++i)
		{
			BaseObject* child = static_cast<BaseObject*>(selection->GetIndex(i));
			if (!child || child->GetType() != ID_SPEKTRA_VECTRON)
				continue;
			const Matrix m = child->GetMg();
			doc->AddUndo(UNDOTYPE::CHANGE, child);
			child->Remove();
			child->InsertUnderLast(object);
			child->SetMg(m);
		}
	}
	else
		doc->InsertObject(object, nullptr, nullptr);
	doc->AddUndo(UNDOTYPE::NEWOBJ, object);
	doc->SetActiveObject(object);
	doc->EndUndo();
	EventAdd();
	return object;
}

BaseMaterial* CreateMaterial(BaseDocument* doc, NewMaterial kind)
{
	struct Kind
	{
		const Char* node;
		const Char* name;
	};
	static const Kind kinds[] = { { "net.spektra.node.diffuse", "Octa Diffuse" }, { "net.spektra.node.glossy", "Octa Glossy" },
		{ "net.spektra.node.specular", "Octa Specular" }, { "net.spektra.node.metallic", "Octa Metallic" },
		{ "net.spektra.node.universal", "Octa Universal" }, { "net.spektra.node.mixmaterial", "Octa Mix" },
		{ "net.spektra.node.standardsurface", "Octa Standard Surface" }, { "net.spektra.node.hair", "Octa Hair" }, { "net.spektra.node.toon", "Octa Toon" },
		{ "net.spektra.node.composite", "Octa Composite" }, { "net.spektra.node.layered", "Octa Layered" }, { "net.spektra.node.clipping", "Octa Clipping" },
		{ "net.spektra.node.null", "Octa Null" }, { "net.spektra.node.portal", "Octa Portal" }, { "net.spektra.node.shadowcatcher", "Octa Shadow Catcher" } };
	if (!doc || Int32(kind) < 0 || kind >= NewMaterial::COUNT)
		return nullptr;
	StopAllThreads();
	BaseMaterial* material = BaseMaterial::Alloc(Mmaterial);
	if (!material)
		return nullptr;
	material->SetName(maxon::String(kinds[Int32(kind)].name));
	// Creating the graph writes an undo step of its own, which belongs to this one.
	doc->StartUndo();
	iferr (CreateNodeGraph(material, kinds[Int32(kind)].node))
	{
		doc->EndUndo();
		GePrint(FormatString("Octa: @", err));
		BaseMaterial::Free(material);
		return nullptr;
	}
	doc->InsertMaterial(material);
	doc->AddUndo(UNDOTYPE::NEWOBJ, material);
	doc->SetActiveMaterial(material);
	doc->EndUndo();
	EventAdd();
	return material;
}

} // namespace spektra
