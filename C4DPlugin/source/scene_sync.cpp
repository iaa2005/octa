#include "scene_sync.h"

#include "collect.h"
#include "plugin_ids.h"
#include "vectron.h"

#include "c4d_baseeffectordata.h"
#include "c4d_particleobject.h"
#if API_VERSION >= 2025000
#include "lib_particlegroupobject.h"
#endif
#include "customgui_inexclude.h"
#include "lib_hair.h"
#include "lib_instanceobject.h"
#include "lib_volumeobject.h"
#include <algorithm>
#include "maxon/volumeaccessors.h"
#include "maxon/volumeiterators.h"
#include "maxon/volumetools.h"

#include "ddoc.h"
#include "mhairmaterial.h"
#include "mmaterial.h"
#include "ocamera.h"
#include "ohair.h"
#include "oinstance.h"
#include "olight.h"
#include "osphere.h"
#include "ttexture.h"
#include "xbitmap.h"

namespace spektra
{

static constexpr Int32 kMaxHierarchyDepth = 256;
static constexpr Int32 kPhysicalSky = 1011146;
static constexpr Int32 kMatrixObject = 1018545;
static constexpr Int kMaxVolumeCells = 512 * 512 * 512;

// Position of an object among its siblings.
static UInt64 SiblingIndex(const BaseObject* op)
{
	UInt64 index = 0;
	for (const BaseObject* p = op->GetPred(); p; p = p->GetPred())
		++index;
	return index;
}

static UInt64 MarkerHash(const BaseObject* op)
{
	void* data = nullptr;
	Int32 size = 0;
	op->GetMarker().GetMemory(data, size);
	return HashBytes(data, size);
}

static UInt64 DirtyOf(const BaseObject* op)
{
	return UInt64(op->GetDirty(DIRTYFLAGS::DATA | DIRTYFLAGS::CACHE));
}

// Mirrors the bookkeeping of Walk() for objects that are reached through a reference.
SceneSync::Pose SceneSync::GetPose(const BaseObject* op) const
{
	const BaseObject* root = op;
	while (root->GetUp())
		root = root->GetUp();
	const BaseObject* generator = root->GetCacheParent();
	if (!generator)
		return { MarkerHash(op), DirtyOf(op) };
	Pose pose = GetPose(generator);
	pose.key = Combine(pose.key, 'c');
	// Path from the cache root down to op.
	const BaseObject* path[kMaxHierarchyDepth];
	Int32 count = 0;
	for (const BaseObject* p = op; p && count < kMaxHierarchyDepth; p = p->GetUp())
		path[count++] = p;
	while (count > 0)
		pose.key = Combine(pose.key, SiblingIndex(path[--count]));
	pose.stamp = Combine(pose.stamp, DirtyOf(op));
	return pose;
}

maxon::Result<SceneSync::Geometry*> SceneSync::Touch(UInt64 key, UInt64 stamp, Bool& extract)
{
	iferr_scope;
	auto* entry = _geometries.Find(key);
	if (!entry)
	{
		auto created = NewObj(Geometry) iferr_return;
		entry = &_geometries.Insert(key, std::move(created)) iferr_return;
	}
	Geometry* geometry = entry->GetValue().GetPointer();
	extract = !geometry->used && (geometry->id == SPK_NONE || geometry->stamp != stamp);
	if (_options.holdGeometry && geometry->id != SPK_NONE)
	{
		// The old stamp stays, so the change is found once updates are on again.
		extract = false;
		geometry->used = true;
		return geometry;
	}
	// Motion blur compares later poses with the first one, so that one has to be at hand.
	extract |= !geometry->used && _options.shutter > 0.0 && geometry->basePositions.IsEmpty();
	geometry->stamp = stamp;
	geometry->used = true;
	return geometry;
}

maxon::Result<UInt32> SceneSync::GetObjectName(const BaseObject* op)
{
	iferr_scope;
	if (const auto* known = _nameIds.Find(op))
		return known->GetValue();
	const UInt32 id = UInt32(_objectNames.GetCount());
	_objectNames.Append(op->GetName()) iferr_return;
	_namedObjects.Append(op) iferr_return;
	_nameIds.Insert(op, id) iferr_return;
	return id;
}

maxon::Result<SyncStats> SceneSync::Sync(BaseDocument* doc, BaseDraw* view, const SyncOptions& options, BaseThread* thread)
{
	iferr_scope;
	const maxon::TimeValue start = maxon::TimeValue::GetTime();
	_doc = doc;
	_view = view;
	_thread = thread;
	_options = options;
	_stats = SyncStats();
	_colors.Init(doc);
	_materials.SetHeld(options.holdMaterials);
	_materials.Begin(doc, _colors) iferr_return;
	_instances.Flush();
	_materialTable.Flush();
	_lights.Flush();
	_objectNames.Flush();
	_namedObjects.Flush();
	_instanceNames.Flush();
	_nameIds.Reset();
	_hasSun = _hasDaylight = _hasSky = _hasOctaneDaylight = _skyIsBackground = false;
	_skyOffset = 0.0;
	for (auto& entry : _geometries)
	{
		entry.GetValue()->used = false;
		entry.GetValue()->moving = false;
		entry.GetValue()->motionPositions.Flush();
	}

	WalkDocument() iferr_return;
	if (_stats.geometryRead > 0)
		_stats.meshMilliseconds = (maxon::TimeValue::GetTime() - start).GetMilliseconds();
	SendCamera() iferr_return;

	const Bool materials = _materials.Commit() iferr_return;
	const UInt64 scene = HashArray(_materialTable, HashArray(_instances));
	if (scene != _sentScene || materials)
	{
		Check(spkSetInstances(_engine, _instances.GetFirst(), UInt32(_instances.GetCount()),
			_materialTable.GetFirst(), UInt32(_materialTable.GetCount()))) iferr_return;
		_sentMotion = 0;
		_stats.changed = true;
		_stats.materials = materials;
		_stats.scene = scene != _sentScene;
		_sentScene = scene;
	}
	const UInt64 lights = HashArray(_lights, 1);
	if (lights != _sentLights && !(_options.holdLights && _sentLights != 0))
	{
		Check(spkSetLights(_engine, _lights.GetFirst(), UInt32(_lights.GetCount()))) iferr_return;
		_sentLights = lights;
		_stats.changed = _stats.lights = true;
	}
	if (!_options.holdLights || _sentEnvironment == 0)
	{
		SendEnvironment() iferr_return;
	}
	if (_options.shutter > 0.0)
	{
		ReadMotion(_stats.changed) iferr_return;
	}

	// Nothing refers to the old geometry any more.
	maxon::BaseArray<UInt64> unused;
	for (const auto& entry : _geometries)
	{
		if (!entry.GetValue()->used)
		{
			unused.Append(entry.GetKey()) iferr_return;
		}
	}
	for (const UInt64& key : unused)
	{
		const UInt32 id = _geometries.Find(key)->GetValue()->id;
		if (id != SPK_NONE)
		{
			Check(spkDestroyGeometry(_engine, id)) iferr_return;
		}
		if (_geometries.Find(key)->GetValue()->source)
			_relief.drop(key);
		_geometries.Erase(key) iferr_return;
	}
	_materials.ReleaseUnused() iferr_return;
	_stats.instances = Int32(_instances.GetCount());
	_stats.milliseconds = (maxon::TimeValue::GetTime() - start).GetMilliseconds();
	return _stats;
}

maxon::Result<void> SceneSync::WalkDocument()
{
	iferr_scope;
	_linkedLights.Flush();
	_listings.Reset();
	ReadLightLists(_doc->GetFirstObject(), 1) iferr_return;
	const Binding none;
	Context root;
	root.binding = &none;
	Walk(_doc->GetFirstObject(), root, true) iferr_return;
	return AddFog();
}

// Engine ids 0..7 are the ids of the tags. Lights with lists get the ones from here on.
constexpr UInt32 kFirstLinkedId = 8;

maxon::Result<void> SceneSync::ReadLightLists(BaseObject* first, Int32 lightId)
{
	iferr_scope;
	for (BaseObject* op = first; op; op = op->GetNext())
	{
		ObjectOptions options;
		options.lightId = lightId;
		ReadOctaneObjectTag(op, options);
		ReadObjectTag(op, options);
		ReadLightLists(op->GetDown(), options.lightId) iferr_return;
		if (!op->IsInstanceOf(Olight))
			continue;
		GeData data;
		GetData(op, LIGHT_EXCLUSION_LIST, data);
		const InExcludeData* list = data.GetCustomDataType<InExcludeData>();
		const Bool include = GetInt(op, LIGHT_EXCLUSION_MODE, LIGHT_EXCLUSION_MODE_EXCLUDE) == LIGHT_EXCLUSION_MODE_INCLUDE;
		const Int32 count = list ? list->GetObjectCount() : 0;
		if (count == 0 && !include)
			continue;
		if (kFirstLinkedId + UInt32(_linkedLights.GetCount()) >= SPK_LIGHT_ID_SUN)
		{
			if (!_tooManyLinks)
				GePrint(FormatString("Octa: only @ lights can have include or exclude lists; the lists of the others are ignored", SPK_LIGHT_ID_SUN - kFirstLinkedId));
			_tooManyLinks = true;
			return maxon::OK;
		}
		const UInt32 bit = 1u << UInt32(_linkedLights.GetCount());
		_linkedLights.Append(LinkedLight{ op, include, options.lightId }) iferr_return;
		for (Int32 i = 0; i < count; ++i)
		{
			const BaseList2D* object = list->ObjectFromIndex(static_cast<const BaseDocument*>(_doc), i);
			if (!object)
				continue;
			Listing& listing = _listings.InsertKey(object) iferr_return;
			listing.own |= bit;
			if (list->GetFlags(i) & 8)      // "hierarchy" of the list in the Attribute Manager
				listing.below |= bit;
		}
	}
	return maxon::OK;
}

UInt32 SceneSync::GetLightId(const BaseObject* light, const Context& context) const
{
	for (Int i = 0; i < _linkedLights.GetCount(); ++i)
		if (_linkedLights[i].light == light)
			return kFirstLinkedId + UInt32(i);
	return UInt32(context.options.lightId - 1);
}

UInt32 SceneSync::GetExcludedLights(const Context& context) const
{
	UInt32 mask = context.options.lightMask;
	for (Int i = 0; i < _linkedLights.GetCount(); ++i)
	{
		const LinkedLight& linked = _linkedLights[i];
		const Bool listed = (context.listed >> UInt32(i)) & 1u;
		if (listed != linked.include || ((context.options.lightMask >> UInt32(linked.userId - 1)) & 1u))
			mask |= 1u << (kFirstLinkedId + UInt32(i));
	}
	return mask;
}

maxon::Result<void> SceneSync::Walk(BaseObject* first, const Context& parent, Bool siblings)
{
	iferr_scope;
	if (parent.depth > kMaxHierarchyDepth)
		return maxon::IllegalStateError(MAXON_SOURCE_LOCATION, "The object hierarchy is too deep or refers to itself."_s);

	UInt64 sibling = siblings || !first ? 0 : SiblingIndex(first);
	for (BaseObject* op = first; op; op = siblings ? op->GetNext() : nullptr, ++sibling)
	{
		Context context = parent;
		++context.depth;
		const Int32 mode = op->GetRenderMode();
		if (mode == MODE_ON)
			context.visible = true;
		else if (mode == MODE_OFF && siblings)      // a referenced object may itself be hidden
			context.visible = false;
		if (context.cached)
		{
			context.key = Combine(parent.key, sibling);
			context.stamp = Combine(parent.stamp, DirtyOf(op));
		}
		else
		{
			context.key = MarkerHash(op);
			context.stamp = DirtyOf(op);
			context.name = GetObjectName(op) iferr_return;
			const auto* listing = _listings.Find(op);
			context.listed = parent.listedBelow | (listing ? listing->GetValue().own : 0u);
			context.listedBelow = parent.listedBelow | (listing ? listing->GetValue().below : 0u);
		}
		ReadOctaneObjectTag(op, context.options);
		ReadObjectTag(op, context.options);
		ObjectColorProperties color;
		op->GetColorProperties(&color);
		if (color.usecolor != ID_BASEOBJECT_USECOLOR_OFF)
		{
			context.color = color.color;
			context.hasColor = true;
		}

		Binding binding;
		binding.base = parent.binding->base;
		binding.material = parent.binding->material;
		binding.restricted.CopyFrom(parent.binding->restricted) iferr_return;
		Bool replaced = false;
		for (BaseTag* tag = op->GetFirstTag(); tag; tag = tag->GetNext())
		{
			if (!tag->IsInstanceOf(Ttexture))
				continue;
			// Own tags replace the inherited assignment as a whole.
			if (!replaced)
			{
				binding.base = nullptr;
				binding.restricted.Flush();
				replaced = true;
			}
			const TextureTag* texture = static_cast<const TextureTag*>(tag);
			GeData restriction;
			GetData(tag, TEXTURETAG_RESTRICTION, restriction);
			if (restriction.GetString().IsEmpty())
				binding.base = texture;
			else
			{
				binding.restricted.Append(texture) iferr_return;
			}
		}
		context.binding = &binding;

		// Children keep the identity of the document unless we are inside a cache.
		Context inner = context;
		inner.cached = true;
		inner.key = Combine(context.key, 'c');
		BaseObject* deformed = op->GetDeformCache();
		BaseObject* cache = op->GetCache();
		OctaneParticles particles;
		const Bool generatesVolume = op->IsInstanceOf(Ovolume) || op->IsInstanceOf(Opyro);
		if (op->IsInstanceOf(Osky) || op->GetType() == kPhysicalSky)
		{
			if (context.visible)
			{
				ReadSky(op, context) iferr_return;
			}
			if (op->GetType() == kPhysicalSky && cache)
			{
				Walk(cache, inner, true) iferr_return;
			}
		}
		else if (op->GetType() == 1035961 && op->GetDataInstanceRef().GetInt32(10002) == 1)
		{
			if (context.visible)
			{
				AddScatter(op, context) iferr_return;
			}
			continue; // the children are prototypes
		}
		else if (op->IsInstanceOf(Oinstance) && GetInt(op, INSTANCEOBJECT_RENDERINSTANCE_MODE, INSTANCEOBJECT_RENDERINSTANCE_MODE_NONE)
			!= INSTANCEOBJECT_RENDERINSTANCE_MODE_NONE)
		{
			if (context.visible)
			{
				AddInstances(op, context) iferr_return;
			}
		}
#if API_VERSION >= 2025000
		else if (op->GetType() == Ofpgroup && context.visible)
		{
			if (!ReadOctaneParticles(op, particles))
			{
				particles.size = 1.0;
				particles.models = nullptr;
			}
			AddParticles(op, particles, context) iferr_return;
		}
#endif
		else if ((op->IsInstanceOf(Oparticle) || op->GetType() == kMatrixObject) && context.visible && ReadOctaneParticles(op, particles))
		{
			AddParticles(op, particles, context) iferr_return;
		}
		else if (IsOctaneVolume(op))
		{
			if (context.visible)
			{
				AddOctaneVolume(op, context) iferr_return;
			}
		}
		else if (op->GetType() == ID_SPEKTRA_VECTRON)
		{
			// The whole tree becomes one solid.
			if (context.visible)
			{
				AddVectron(op, context) iferr_return;
			}
			continue;
		}
		else if (op->IsInstanceOf(Ohair))
		{
			if (context.visible)
			{
				AddHair(op, context) iferr_return;
			}
		}
		else if (context.visible && context.options.curves && op->GetRealSpline())
		{
			AddSpline(op->GetRealSpline(), context) iferr_return;
		}
		else if (deformed)
		{
			Walk(deformed, inner, true) iferr_return;
		}
		else if (op->IsInstanceOf(Osphere) && cache && cache->GetBit(BIT_CONTROLOBJECT) && !op->GetBit(BIT_CONTROLOBJECT) && GetInt(op, PRIM_SPHERE_PERFECT, 1))
		{
			// "Render Perfect": the polygons are only meant for the viewport.
			if (context.visible)
			{
				UInt32 material = binding.material;
				if (material == SPK_NONE)
				{
					material = _materials.Get(binding.base ? const_cast<TextureTag*>(binding.base)->GetMaterial() : nullptr, binding.base) iferr_return;
				}
				AddPrimitiveSphere(context.transform * op->GetMg() * MatrixScale(Vector(GetFloat(op, PRIM_SPHERE_RAD, 100.0))), context, material) iferr_return;
			}
		}
		else if (generatesVolume && !cache)
		{
			// Sibling volumes of one cache belong together: density, temperature, ...
			if (context.visible && (!context.cached || !op->GetPred() || !op->GetPred()->IsInstanceOf(Ovolume)))
			{
				AddVolumes(op, context) iferr_return;
			}
		}
		else if (cache)
		{
			Walk(cache, inner, true) iferr_return;
		}
		else if (context.visible && !op->GetBit(BIT_CONTROLOBJECT))
		{
			if (op->IsInstanceOf(Opolygon))
			{
				AddPolygons(ToPoly(op), context) iferr_return;
			}
			else if (op->IsInstanceOf(Olight))
			{
				AddLight(op, context) iferr_return;
			}
		}
		Walk(op->GetDown(), context, true) iferr_return;
	}
	return maxon::OK;
}

// Render and multi-instances reuse the geometry of the referenced hierarchy.
maxon::Result<void> SceneSync::AddInstances(BaseObject* op, const Context& context)
{
	iferr_scope;
	const InstanceObject* instance = static_cast<const InstanceObject*>(op);
	BaseObject* reference = const_cast<BaseObject*>(instance->GetReferenceObject(_doc));
	if (!reference)
		return maxon::OK;
	const Matrix toLocal = ~reference->GetMg();
	Context inner = context;
	// Identity comes from the reference, so that all instances share its geometry. Walk()
	// derives it again for document objects; cached ones need the parent's half.
	const BaseObject* root = reference;
	while (root->GetUp())
		root = root->GetUp();
	inner.cached = root->GetCacheParent() != nullptr;
	if (inner.cached)
	{
		const BaseObject* up = reference->GetUp();
		const Pose pose = up ? GetPose(up) : GetPose(root->GetCacheParent());
		inner.key = up ? pose.key : Combine(pose.key, 'c');
		inner.stamp = pose.stamp;
	}
	const UInt32 name = context.name;
	if (!instance->IsMultiInstance())
	{
		inner.transform = context.transform * op->GetMg() * toLocal;
		inner.name = name;
		Walk(reference, inner, false) iferr_return;
		return maxon::OK;
	}
	const UInt count = instance->GetInstanceCount();
	const maxon::BaseArray<maxon::Color64>* colors = instance->GetInstanceColors();
	for (UInt i = 0; i < count; ++i)
	{
		inner.transform = context.transform * instance->GetInstanceMatrix(i) * toLocal;
		inner.index = UInt32(i);
		if (colors && Int(i) < colors->GetCount())
		{
			inner.color = (*colors)[Int(i)].GetVector();
			inner.hasColor = true;
		}
		Walk(reference, inner, false) iferr_return;
	}
	return maxon::OK;
}

maxon::Result<UInt32> SceneSync::AddMaterialSlot(UInt32 material)
{
	iferr_scope;
	// Runs of instances with the same material share one table entry.
	if (_materialTable.GetCount() > 0 && *_materialTable.GetLast() == material)
		return UInt32(_materialTable.GetCount() - 1);
	_materialTable.Append(material) iferr_return;
	return UInt32(_materialTable.GetCount() - 1);
}

static void StoreMatrix(const Matrix& m, float* t)
{
	const Vector columns[4] = { m.sqmat.v1, m.sqmat.v2, m.sqmat.v3, m.off };
	for (Int32 column = 0; column < 4; ++column)
	{
		t[column] = float(columns[column].x);
		t[4 + column] = float(columns[column].y);
		t[8 + column] = float(columns[column].z);
	}
}

maxon::Result<void> SceneSync::AddInstance(UInt32 geometry, const Matrix& m, UInt32 materialOffset, const Context& context, UInt32 visibility)
{
	iferr_scope;
	if (IsMotionPass())
	{
		// Later shutter keys list the same instances in the same order.
		if (_motionCursor < _instances.GetCount() && _instances[_motionCursor].geometry == geometry)
		{
			float t[12];
			StoreMatrix(m, t);
			_motionTransforms.Append(maxon::Block<const float>(t, 12)) iferr_return;
		}
		else
			_motionValid = false;
		++_motionCursor;
		return maxon::OK;
	}
	spkInstance instance = {};
	StoreMatrix(m, instance.transform);
	instance.geometry = geometry;
	instance.materialOffset = materialOffset;
	instance.objectId = UInt32(_instances.GetCount());
	instance.visibility = visibility;
	if (_options.cameraLayer != 0 && context.options.layer != _options.cameraLayer)
		instance.visibility &= ~SPK_VISIBLE_CAMERA;
	Store(context.hasColor ? _colors.ToLinear(context.color) : Vector(1.0), 1.0, instance.color);
	instance.index = context.index;
	instance.weight = 1.0f;
	instance.lightExclude = GetExcludedLights(context);
	instance.lightId = context.lightId != SPK_NONE ? context.lightId : UInt32(context.options.lightId - 1);
	_instances.Append(instance) iferr_return;
	_instanceNames.Append(context.name) iferr_return;
	return maxon::OK;
}

// Surface distribution (ScatterObject.h). Pick a triangle by world area and
// sample it uniformly. Child geometry is shared just as for multi-instances.
maxon::Result<void> SceneSync::AddScatter(BaseObject* op, const Context& context)
{
	iferr_scope;
	const BaseContainer& data = op->GetDataInstanceRef();
	BaseObject* surface = static_cast<BaseObject*>(data.GetLink(10000, _doc, Obase));
	if (!surface || !op->GetDown() || data.GetInt32(10002) != 1)
		return maxon::OK;
	for (Int32 i = 0; i < kMaxHierarchyDepth && surface; ++i)
	{
		if (surface->GetDeformCache())
			surface = surface->GetDeformCache();
		else if (surface->IsInstanceOf(Opolygon))
			break;
		else
			surface = surface->GetCache();
	}
	if (!surface || !surface->IsInstanceOf(Opolygon))
		return maxon::OK;

	const auto* mesh = ToPoly(surface);
	const auto* points = mesh->GetPointR();
	const auto* faces = mesh->GetPolygonR();
	const Matrix world = surface->GetMg();
	Vector up = data.GetVector(10049, Vector(0, 1, 0));
	up = up.IsZero() ? Vector(0, 1, 0) : !up;
	const Float low = data.GetFloat(10011), high = data.GetFloat(10012, PI2);
	struct Face { Vector a, ab, ac, normal; Float end; Int32 polygon, corner; };
	maxon::BaseArray<Face> triangles;
	Float total = 0.0;
	for (Int32 i = 0; i < mesh->GetPolygonCount(); ++i)
	{
		const CPolygon& f = faces[i];
		const Int32 ids[] = { f.a, f.b, f.c, f.d };
		const Vector a = world * points[f.a];
		for (Int32 j = 1; j <= (f.c == f.d ? 1 : 2); ++j)
		{
			const Vector ab = world * points[ids[j]] - a, ac = world * points[ids[j + 1]] - a;
			const Vector n = Cross(ab, ac);
			const Float area = n.GetLength();
			if (area <= 1e-12)
				continue;
			const Float angle = ACos(ClampValue(Dot(n / area, up), -1.0, 1.0));
			if (angle < low || angle > high)
				continue;
			total += area;
			triangles.Append(Face{ a, ab, ac, n / area, total, i, j }) iferr_return;
		}
	}
	if (triangles.IsEmpty())
		return maxon::OK;

	struct Prototype
	{
		BaseObject* child;
		Int first = -1;
	};
	maxon::BaseArray<Prototype> children;
	for (BaseObject* child = op->GetDown(); child; child = child->GetNext())
	{
		children.Append(Prototype{ child }) iferr_return;
	}
	const Int32 count = data.GetInt32(10004);
	const Float align = Clamp01(data.GetFloat(10010)), separation = data.GetFloat(10041);
	const Vector offset = data.GetVector(10043), scale = data.GetVector(10023, Vector(1.0));
	const Matrix local = HPBToMatrix(data.GetVector(10028), ROTATIONORDER::HPB) * MatrixScale(scale);
	UInt32 seed = UInt32(Int64(data.GetFloat(10019)));
	auto sample = [&]() {
		seed = seed * 1664525u + 1013904223u;
		return Float(seed) / 4294967296.0;
	};
	const UVWTag* uvw = static_cast<const UVWTag*>(mesh->GetTag(Tuvw));
	BaseShader* mask = static_cast<BaseShader*>(data.GetLink(10007, _doc, Xbase));
	InitRenderStruct init(_doc);
	if (!uvw || !mask || mask->GetType() != Xnoise || mask->InitRender(init) != INITRENDERRESULT::OK)
		mask = nullptr;
	finally { if (mask) mask->FreeRender(); };
	ChannelData channel;
	channel.t = _doc->GetTime().Get();
	channel.n = Vector(0, 0, 1);
	channel.d = Vector(0.0);
	channel.off = channel.scale = 0.0;
	channel.texflag = 0;
	// Only populated with a nonzero keep-away distance.
	struct Entry { Vector point; Int next; };
	maxon::BaseArray<Entry> accepted;
	maxon::HashMap<UInt64, Int> cells;
	auto cell = [](Int64 x, Int64 y, Int64 z) {
		return UInt64(x) * 73856093u ^ UInt64(y) * 19349663u ^ UInt64(z) * 83492791u;
	};
	Context inner = context;
	inner.cached = false;
	for (Int32 i = 0; i < count; ++i)
	{
		const Float pick = sample() * total;
		const Face& f = *std::upper_bound(triangles.GetFirst(), triangles.GetFirst() + triangles.GetCount(), pick,
			[](Float v, const Face& face) { return v < face.end; });
		const Float u = Sqrt(sample()), v = sample() * u;
		const Vector point = f.a + (u - v) * f.ab + v * f.ac;
		if (mask)
		{
			UVWStruct coords;
			UVWTag::Get(uvw->GetDataAddressR(), f.polygon, coords);
			channel.p = (1.0 - u) * coords.a + (u - v) * (f.corner == 1 ? coords.b : coords.c) + v * (f.corner == 1 ? coords.c : coords.d);
			const Float weight = mask->Sample(&channel).GetAverage();
			if (weight < data.GetFloat(10008) || weight > data.GetFloat(10009, 1.0) || weight < sample())
				continue;
		}
		if (separation > 0.0)
		{
			const Int64 x = Int64(Floor(point.x / separation)), y = Int64(Floor(point.y / separation)), z = Int64(Floor(point.z / separation));
			Bool close = false;
			for (Int32 k = -1; k <= 1 && !close; ++k)
				for (Int32 j = -1; j <= 1 && !close; ++j)
					for (Int32 h = -1; h <= 1 && !close; ++h)
						if (const auto* bucket = cells.Find(cell(x + h, y + j, z + k)))
							for (Int n = bucket->GetValue(); n >= 0; n = accepted[n].next)
								if ((point - accepted[n].point).GetSquaredLength() < separation * separation)
								{
									close = true;
									break;
								}
			if (close)
				continue;
			const UInt64 key = cell(x, y, z);
			auto* bucket = cells.Find(key);
			accepted.Append(Entry{ point, bucket ? bucket->GetValue() : -1 }) iferr_return;
			if (bucket)
				bucket->GetValue() = accepted.GetCount() - 1;
			else
			{
				cells.Insert(key, accepted.GetCount() - 1) iferr_return;
			}
		}
		Matrix frame;
		Vector y = up * (1.0 - align) + f.normal * align;
		frame.sqmat.v2 = y.IsZero() ? up : !y;
		frame.sqmat.v1 = !Cross(frame.sqmat.v2, Abs(frame.sqmat.v2.z) < 0.99 ? Vector(0, 0, 1) : Vector(1, 0, 0));
		frame.sqmat.v3 = Cross(frame.sqmat.v1, frame.sqmat.v2);
		frame.off = point + frame.sqmat * offset;
		Prototype& model = children[Int(sample() * children.GetCount())];
		const Matrix placement = context.transform * frame * local * MatrixScale(model.child->GetAbsScale());
		if (model.first >= 0)
		{
			// A single polygon mesh needs no repeated hierarchy or tag traversal.
			spkInstance copy = _instances[model.first];
			StoreMatrix(placement, copy.transform);
			copy.objectId = UInt32(_instances.GetCount());
			copy.index = UInt32(i);
			const UInt32 name = _instanceNames[model.first];
			_instances.Append(copy) iferr_return;
			_instanceNames.Append(name) iferr_return;
			continue;
		}
		const Int first = _instances.GetCount();
		inner.transform = placement * ~model.child->GetMg();
		inner.index = UInt32(i);
		Walk(model.child, inner, false) iferr_return;
		if (_options.shutter <= 0.0 && model.child->IsInstanceOf(Opolygon) && !model.child->GetDeformCache()
			&& !model.child->GetCache() && !model.child->GetDown() && _instances.GetCount() == first + 1)
			model.first = first;
	}
	return maxon::OK;
}

static BaseObject* FindCamera(BaseDocument* doc, BaseDraw* view)
{
	if (!view)
		return nullptr;
	BaseObject* camera = view->GetSceneCamera(doc);
	return camera ? camera : view->GetEditorCamera();
}

// Subdivision stops here; a mesh this size takes about a gigabyte with its acceleration structure.
constexpr UInt32 kMaxDisplacedTriangles = 8000000;
// For a picture someone works on. The memory of a notebook has to hold Cinema 4D and the graphics as well.
constexpr UInt32 kMaxEditedTriangles = 2000000;
constexpr float kEditedPixels = 1.5f;       // length of the edges

// Texture coordinates of a polygon as Cinema 4D projects them; the offset and the length of the tag come later.
static void Project(Int32 kind, const Matrix& toTexture, const Vector* points, const Int32 (&corners)[4], Vector (&uv)[4])
{
	Vector d[4];
	for (Int32 i = 0; i < 4; ++i)
		d[i] = toTexture * points[corners[i]];
	if (kind == TEXTURETAG_PROJECTION_CUBIC)
	{
		// The side of the box that the polygon faces.
		const Vector n = Cross(d[2] - d[0], d[3] - d[1]), size(Abs(n.x), Abs(n.y), Abs(n.z));
		for (Int32 i = 0; i < 4; ++i)
			if (size.x > size.y && size.x > size.z)
				uv[i] = Vector(0.5 + (n.x < 0.0 ? -0.5 : 0.5) * d[i].z, 0.5 - 0.5 * d[i].y, 0.0);
			else if (size.x <= size.y && size.y > size.z)
				uv[i] = Vector(0.5 + 0.5 * d[i].x, 0.5 + (n.y < 0.0 ? 0.5 : -0.5) * d[i].z, 0.0);
			else
				uv[i] = Vector(0.5 + (n.z < 0.0 ? 0.5 : -0.5) * d[i].x, 0.5 - 0.5 * d[i].y, 0.0);
		return;
	}
	if (kind != TEXTURETAG_PROJECTION_SPHERICAL && kind != TEXTURETAG_PROJECTION_CYLINDRICAL)
	{
		for (Int32 i = 0; i < 4; ++i)
			uv[i] = Vector(0.5 + 0.5 * d[i].x, 0.5 - 0.5 * d[i].y, 0.0);
		return;
	}
	for (Int32 i = 0; i < 4; ++i)
	{
		const Float radius = Sqrt(d[i].x * d[i].x + d[i].z * d[i].z);
		Float u = radius > 0.0 ? ACos(ClampValue(d[i].x / radius, -1.0, 1.0)) / PI2 : 0.0;
		if (d[i].z < 0.0)
			u = 1.0 - u;
		// A polygon across the seam goes on beyond it.
		if (i > 0)
			u += Floor(uv[0].x - u + 0.5);
		uv[i] = Vector(u, kind == TEXTURETAG_PROJECTION_CYLINDRICAL ? 0.5 - 0.5 * d[i].y : 0.5 - (radius > 0.0 ? ATan(d[i].y / radius) / PI : d[i].y > 0.0 ? 0.5 : -0.5), 0.0);
	}
}

maxon::Result<void> SceneSync::ReadPolygons(PolygonObject* op, const maxon::BaseArray<const BaseSelect*>& selections,
	const maxon::BaseArray<const spkDisplacement*>& displacements, const maxon::BaseArray<Projection>& projections, const spkDisplacementView* view, PolygonData& data)
{
	iferr_scope;
	const Int32 polygonCount = op->GetPolygonCount();
	const Int32 pointCount = op->GetPointCount();
	const Vector* points = op->GetPointR();
	const CPolygon* polygons = op->GetPolygonR();
	maxon::BaseArray<float>&positions = data.positions, &normals = data.normals, &uvs = data.uvs;
	maxon::BaseArray<UInt32>&indices = data.indices, &slots = data.slots;
	positions.Resize(Int(pointCount) * 3) iferr_return;
	for (Int32 i = 0; i < pointCount; ++i)
	{
		positions[Int(i) * 3] = float(points[i].x);
		positions[Int(i) * 3 + 1] = float(points[i].y);
		positions[Int(i) * 3 + 2] = float(points[i].z);
	}
	Vector32* phong = op->CreatePhongNormals();
	finally { DeleteMem(phong); };
	const UVWTag* uvw = static_cast<const UVWTag*>(op->GetTag(Tuvw));
	const ConstUVWHandle ownData = uvw ? uvw->GetDataAddressR() : nullptr;
	Bool uvwData = ownData != nullptr;
	for (const Projection& projection : projections)
		uvwData |= projection.kind != NOTOK;
	Int triangleCount = 0;
	for (Int32 p = 0; p < polygonCount; ++p)
		triangleCount += polygons[p].c == polygons[p].d ? 1 : 2;
	indices.EnsureCapacity(triangleCount * 3) iferr_return;
	if (phong)
	{
		normals.EnsureCapacity(triangleCount * 9) iferr_return;
	}
	if (uvwData)
	{
		uvs.EnsureCapacity(triangleCount * 6) iferr_return;
	}
	for (Int32 p = 0; p < polygonCount; ++p)
	{
		const CPolygon& polygon = polygons[p];
		const Int32 corners[4] = { polygon.a, polygon.b, polygon.c, polygon.d };
		UInt32 slot = 0;
		for (Int s = 0; s < selections.GetCount(); ++s)
			if (selections[s] && selections[s]->IsSelected(p))
				slot = UInt32(s + 1);
		UVWStruct uvwPolygon;
		if (ownData)
			UVWTag::Get(ownData, p, uvwPolygon);
		Vector uvCorners[4] = { uvwPolygon.a, uvwPolygon.b, uvwPolygon.c, uvwPolygon.d };
		if (Int(slot) < projections.GetCount() && projections[slot].kind != NOTOK)
			Project(projections[slot].kind, projections[slot].toTexture, points, corners, uvCorners);
		for (Int32 triangle = 0; triangle < (polygon.c == polygon.d ? 1 : 2); ++triangle)
		{
			const Int32 order[3] = { 0, triangle + 1, triangle + 2 };
			for (Int32 corner : order)
			{
				indices.Append(UInt32(corners[corner])) iferr_return;
				if (phong)
				{
					const Vector32& n = phong[Int(p) * 4 + corner];
					normals.Append(maxon::Block<const float>(&n.x, 3)) iferr_return;
				}
				if (uvwData)
				{
					uvs.Append(float(uvCorners[corner].x)) iferr_return;
					uvs.Append(float(uvCorners[corner].y)) iferr_return;
				}
			}
			if (selections.GetCount() > 0)
			{
				slots.Append(slot) iferr_return;
			}
		}
	}

	Bool displaced = false;
	for (const spkDisplacement* d : displacements)
		displaced |= d != nullptr;
	if (!displaced || !uvwData)
		return maxon::OK;
	spkMeshDesc source = {}, result = {};
	source.positions = positions.GetFirst();
	source.vertexCount = UInt32(pointCount);
	source.indices = indices.GetFirst();
	source.triangleCount = UInt32(indices.GetCount() / 3);
	source.normals = normals.GetFirst();
	source.uvs = uvs.GetFirst();
	source.materialSlots = slots.GetFirst();
	UInt32 limited = 0;
	Check(spkDisplaceMesh(&source, displacements.GetFirst(), UInt32(displacements.GetCount()), kMaxDisplacedTriangles, view, &result, &limited, nullptr)) iferr_return;
	finally { spkFreeMesh(&result); };
	if (limited)
		GePrint(FormatString("Octa: the displacement of @ was simplified, it needs more than @ triangles", op->GetName(), kMaxDisplacedTriangles));
	const Int corners = Int(result.triangleCount) * 3;
	const Bool useSlots = !slots.IsEmpty();
	positions.Flush();
	normals.Flush();
	uvs.Flush();
	indices.Flush();
	slots.Flush();
	positions.Append(maxon::Block<const float>(result.positions, Int(result.vertexCount) * 3)) iferr_return;
	normals.Append(maxon::Block<const float>(result.normals, corners * 3)) iferr_return;
	uvs.Append(maxon::Block<const float>(result.uvs, corners * 2)) iferr_return;
	indices.Append(maxon::Block<const UInt32>(result.indices, corners)) iferr_return;
	if (useSlots)
	{
		slots.Append(maxon::Block<const UInt32>(result.materialSlots, Int(result.triangleCount))) iferr_return;
	}
	return maxon::OK;
}

Bool SceneSync::GetDisplacementView(UInt64 key, PolygonObject* op, const Matrix& world, spkDisplacementView& view, UInt64& stamp)
{
	// The keys of motion blur need the same points.
	BaseObject* camera = _options.pictureWidth > 0 && _options.pictureHeight > 0 && _options.shutter <= 0.0 ? FindCamera(_doc, _view) : nullptr;
	if (!camera)
		return false;
	const Matrix toCamera = ~camera->GetMg() * world;
	const Vector rows[3] = { Vector(toCamera.sqmat.v1.x, toCamera.sqmat.v2.x, toCamera.sqmat.v3.x), Vector(toCamera.sqmat.v1.y, toCamera.sqmat.v2.y, toCamera.sqmat.v3.y),
		Vector(toCamera.sqmat.v1.z, toCamera.sqmat.v2.z, toCamera.sqmat.v3.z) };
	for (Int32 i = 0; i < 3; ++i)
	{
		for (Int32 k = 0; k < 3; ++k)
			view.toCamera[i * 4 + k] = float(rows[i][k]);
		view.toCamera[i * 4 + 3] = float(toCamera.off[i]);
	}
	const Bool perspective = GetInt(camera, CAMERA_PROJECTION, Pperspective) == Pperspective;
	view.orthographic = perspective ? 0 : 1;
	const Float half = perspective ? Tan(0.5 * ClampValue(GetFloat(camera, CAMERAOBJECT_FOV, 0.93), 0.01, 3.0)) : 512.0 / maxon::Max(GetFloat(camera, CAMERA_ZOOM, 1.0), 1e-6);
	view.pixel = float(2.0 * half / _options.pictureWidth);
	if (_options.finalPicture && !_cameraOptions.panorama)
	{
		const Float x = half * (1.0 + 2.0 * Abs(GetFloat(camera, CAMERAOBJECT_FILM_OFFSET_X, 0.0)));
		const Float y = half * _options.pictureHeight / _options.pictureWidth * (1.0 + 2.0 * Abs(GetFloat(camera, CAMERAOBJECT_FILM_OFFSET_Y, 0.0)));
		view.left = float(-x);
		view.right = float(x);
		view.bottom = float(-y);
		view.top = float(y);
	}
	if (_options.finalPicture)
	{
		stamp = Combine(stamp, HashBytes(&view, SIZEOF(view)));
		return true;
	}
	// While someone works, a new mesh has to be worth the wait: when the picture needs about half as much again.
	const Float radius = maxon::Max((world.sqmat * op->GetRad()).GetLength(), 1e-3);
	const Vector way = ~camera->GetMg() * (world * op->GetMp());
	const Float distance = perspective ? maxon::Max(way.GetLength() / radius, 0.05) : 1.0;
	const Float detail = Ln(distance / view.pixel);
	// Compared with the view it was last built for, so that it never goes back and forth around a limit.
	ReliefView& last = _reliefViews[key];
	if (last.detail == 0.0 || Abs(detail - last.detail) > 0.4 || (perspective && distance < 2.0 && (way - last.way).GetLength() > 0.25 * radius))
		last = { way, detail };
	stamp = Combine(stamp, HashBytes(&last.detail, SIZEOF(last.detail)));
	if (perspective && distance < 2.0)
		stamp = Combine(stamp, HashBytes(&last.way, SIZEOF(last.way)));
	return true;
}

maxon::Result<void> SceneSync::SendMesh(UInt64 key, Geometry& geometry, const spkMeshDesc& mesh, Bool deformable)
{
	iferr_scope;
	spkMeshDesc desc = mesh;
	desc.deformable = deformable;
	const UInt32 old = geometry.id;
	Check(spkCreateMesh(_engine, &desc, &geometry.id)) iferr_return;
	geometry.deformable = deformable;
	++_stats.geometrySent;
	_stats.changed = true;
	if (old != SPK_NONE)
	{
		// Still instanced until spkSetInstances: hand it to the clean-up at the end.
		auto retired = NewObj(Geometry) iferr_return;
		retired->id = old;
		_geometries.Insert(Combine(HashBytes(&old, SIZEOF(old), key), 'r'), std::move(retired)) iferr_return;
	}
	return maxon::OK;
}

maxon::Result<void> SceneSync::AddPolygons(PolygonObject* op, const Context& context)
{
	iferr_scope;
	const Int32 polygonCount = op->GetPolygonCount();
	const Int32 pointCount = op->GetPointCount();
	if (polygonCount == 0 || pointCount == 0)
		return maxon::OK;

	// Selections that restrict a tag and exist on this object, in tag order.
	maxon::BaseArray<const BaseSelect*> selections;
	maxon::BaseArray<UInt32> slotMaterials;
	maxon::BaseArray<const TextureTag*> used;
	const Binding& binding = *context.binding;
	UInt64 key = context.key, stamp = context.stamp;
	auto material = [&](const TextureTag* tag) -> maxon::Result<UInt32> {
		return _materials.Get(tag ? const_cast<TextureTag*>(tag)->GetMaterial() : nullptr, tag);
	};
	if (binding.material != SPK_NONE)
	{
		slotMaterials.Append(binding.material) iferr_return;
	}
	else
	{
		const UInt32 base = material(binding.base) iferr_return;
		slotMaterials.Append(base) iferr_return;
		for (const TextureTag* texture : binding.restricted)
		{
			GeData restriction;
			GetData(texture, TEXTURETAG_RESTRICTION, restriction);
			for (BaseTag* tag = op->GetFirstTag(); tag; tag = tag->GetNext())
			{
				if (tag->IsInstanceOf(Tpolygonselection) && tag->GetName() == restriction.GetString())
				{
					selections.Append(static_cast<const SelectionTag*>(tag)->GetBaseSelect()) iferr_return;
					const UInt32 slot = material(texture) iferr_return;
					slotMaterials.Append(slot) iferr_return;
					used.Append(texture) iferr_return;
					// Which polygons belong to a slot is part of the geometry.
					key = Combine(key, UInt64(selections.GetCount()));
					stamp = Combine(stamp, UInt64(tag->GetDirty(DIRTYFLAGS::ALL)));
					break;
				}
			}
		}
	}
	for (Int32 type : { Tphong, Tuvw, Tnormal })
		if (const BaseTag* tag = op->GetTag(type))
			stamp = Combine(stamp, UInt64(tag->GetDirty(DIRTYFLAGS::ALL)));

	maxon::BaseArray<const spkDisplacement*> displacements;
	for (UInt32 id : slotMaterials)
	{
		const Displacement& d = _materials.GetBuild(id).displacement;
		if (d.IsUsed())
			stamp = Combine(stamp, d.key);
		// Exported displacement stays a parameter, unless it only moves the points that are there.
		const Bool exported = _materials.IsKeepingFiles() && d.picture.IsPopulated() && d.values.levelOfDetail > 0;
		displacements.Append(d.IsUsed() && !exported && op->GetTag(Tuvw) ? &d.values : nullptr) iferr_return;
	}

	const Matrix world = context.transform * op->GetMg();
	spkDisplacementView view = {};
	Bool seen = false;
	for (const spkDisplacement* d : displacements)
		seen |= d && d->levelOfDetail > 0;
	UInt64 viewStamp = 0;
	seen = seen && GetDisplacementView(context.key, op, world, view, viewStamp);

	// Scenes of Octane count on the projection of the texture tag, such as a box around the object.
	maxon::BaseArray<Projection> projections;
	if (binding.material == SPK_NONE)
	{
		auto project = [&](const TextureTag* tag) {
			Projection projection;
			const Int32 kind = tag ? GetInt(tag, TEXTURETAG_PROJECTION, TEXTURETAG_PROJECTION_UVW) : TEXTURETAG_PROJECTION_UVW;
			const Bool known = kind == TEXTURETAG_PROJECTION_CUBIC || kind == TEXTURETAG_PROJECTION_FLAT || kind == TEXTURETAG_PROJECTION_SPATIAL
				|| kind == TEXTURETAG_PROJECTION_SPHERICAL || kind == TEXTURETAG_PROJECTION_CYLINDRICAL;
			if (known && IsOctaneMaterial(const_cast<TextureTag*>(tag)->GetMaterial()))
			{
				const BaseObject* owner = const_cast<TextureTag*>(tag)->GetObject();
				projection.kind = kind;
				projection.toTexture = ~((!owner || owner == op ? world : owner->GetMg()) * tag->GetMl()) * world;
				stamp = Combine(stamp, HashBytes(&projection.toTexture, SIZEOF(Matrix), UInt64(kind)));
			}
			return projections.Append(projection);
		};
		project(binding.base) iferr_return;
		for (const TextureTag* texture : used)
		{
			project(texture) iferr_return;
		}
	}

	// What takes long is left to the background: the surface shows without its relief, or with the last one, until it is there.
	Bool hasRelief = false, hasUvs = op->GetTag(Tuvw) != nullptr;
	for (const spkDisplacement* d : displacements)
		hasRelief |= d && d->levelOfDetail > 0;
	for (const Projection& projection : projections)
		hasUvs |= projection.kind != NOTOK;
	const Bool background = _options.background && hasRelief && hasUvs && _options.shutter <= 0.0;
	if (background)
		view.pixel *= kEditedPixels;
	const UInt64 sourceStamp = stamp;
	stamp = Combine(stamp, viewStamp);

	UInt32 materialOffset = 0;
	if (slotMaterials.GetCount() == 1)
	{
		materialOffset = AddMaterialSlot(slotMaterials[0]) iferr_return;
	}
	else
	{
		materialOffset = UInt32(_materialTable.GetCount());
		_materialTable.Append(slotMaterials) iferr_return;
	}

	if (IsMotionPass())
	{
		auto* entry = _geometries.Find(key);
		if (!entry || (!entry->GetValue()->displaced && entry->GetValue()->floats != Int(pointCount) * 3))
		{
			_motionValid = false;
			return maxon::OK;
		}
		Geometry& geometry = *entry->GetValue();
		const Int start = Int(_motionKey - 1) * geometry.floats;
		if (geometry.motionPositions.GetCount() <= start && geometry.displaced)
		{
			PolygonData data;
			ReadPolygons(op, selections, displacements, projections, seen ? &view : nullptr, data) iferr_return;
			if (data.positions.GetCount() != geometry.floats)
			{
				_motionValid = false;
				return maxon::OK;
			}
			geometry.moving |= HashArray(data.positions) != HashArray(geometry.basePositions);
			geometry.motionPositions.Append(data.positions) iferr_return;
		}
		else if (geometry.motionPositions.GetCount() <= start)
		{
			const Vector* points = op->GetPointR();
			for (Int32 i = 0; i < pointCount; ++i)
			{
				const float p[3] = { float(points[i].x), float(points[i].y), float(points[i].z) };
				geometry.motionPositions.Append(maxon::Block<const float>(p, 3)) iferr_return;
				const float* base = &geometry.basePositions[Int(i) * 3];
				geometry.moving |= p[0] != base[0] || p[1] != base[1] || p[2] != base[2];
			}
		}
		return AddInstance(geometry.id, world, 0, context, 0);
	}

	Bool extract = false;
	Geometry* geometry = Touch(key, stamp, extract) iferr_return;
	if (background)
	{
		if (extract)
		{
			++_stats.geometryRead;
			if (!geometry->source || geometry->sourceStamp != sourceStamp)
			{
				PolygonData data;
				ReadPolygons(op, selections, maxon::BaseArray<const spkDisplacement*>(), projections, nullptr, data) iferr_return;
				if (geometry->id == SPK_NONE)
				{
					spkMeshDesc plain = {};
					plain.positions = data.positions.GetFirst();
					plain.vertexCount = UInt32(data.positions.GetCount() / 3);
					plain.indices = data.indices.GetFirst();
					plain.triangleCount = UInt32(data.indices.GetCount() / 3);
					plain.normals = data.normals.GetFirst();
					plain.uvs = data.uvs.GetFirst();
					plain.materialSlots = data.slots.GetFirst();
					SendMesh(key, *geometry, plain, false) iferr_return;
				}
				auto source = std::make_shared<ReliefSource>();
				auto copy = [](auto& target, const auto& values) { target.assign(values.Begin(), values.End()); };
				copy(source->positions, data.positions);
				copy(source->normals, data.normals);
				copy(source->uvs, data.uvs);
				copy(source->indices, data.indices);
				copy(source->slots, data.slots);
				for (Int i = 0; i < displacements.GetCount(); ++i)
				{
					source->displacements.push_back(displacements[i] ? *displacements[i] : spkDisplacement{});
					source->pixels.push_back(displacements[i] ? _materials.GetBuild(slotMaterials[i]).displacement.owner : nullptr);
				}
				source->maxTriangles = kMaxEditedTriangles;
				geometry->source = std::move(source);
				geometry->sourceStamp = sourceStamp;
			}
			_relief.request(key, geometry->source, seen ? &view : nullptr);
			geometry->displaced = true;
			geometry->deformable = false;
			geometry->topology = geometry->shape = 0;
			geometry->basePositions.Reset();
		}
		if (const std::unique_ptr<ReliefWorker::Result> relief = _options.holdGeometry ? nullptr : _relief.take(key))
		{
			if (relief->failed)
				GePrint(FormatString("Octa: the displacement of @ cannot be built", op->GetName()));
			else
			{
				SendMesh(key, *geometry, relief->mesh, false) iferr_return;
			}
		}
		return AddInstance(geometry->id, world, materialOffset, context, context.options.visibility);
	}
	if (geometry->source)
	{
		geometry->source = nullptr;
		_relief.drop(key);
	}
	if (extract)
	{
		++_stats.geometryRead;
		PolygonData data;
		ReadPolygons(op, selections, displacements, projections, seen ? &view : nullptr, data) iferr_return;
		maxon::BaseArray<float>&positions = data.positions, &normals = data.normals, &uvs = data.uvs;
		maxon::BaseArray<UInt32>&indices = data.indices, &slots = data.slots;

		const UInt64 topology = HashArray(slots, HashArray(uvs, HashArray(indices, UInt64(positions.GetCount()) * 2 + (normals.IsEmpty() ? 0 : 1))));
		const UInt64 shape = HashArray(normals, HashArray(positions));
		if (geometry->id == SPK_NONE || topology != geometry->topology || (shape != geometry->shape && !geometry->deformable))
		{
			// An object that changes its shape once will probably do so again.
			const Bool deformable = geometry->id != SPK_NONE && topology == geometry->topology;
			spkMeshDesc desc = {};
			desc.positions = positions.GetFirst();
			desc.vertexCount = UInt32(positions.GetCount() / 3);
			desc.indices = indices.GetFirst();
			desc.triangleCount = UInt32(indices.GetCount() / 3);
			desc.normals = normals.GetFirst();
			desc.uvs = uvs.GetFirst();
			desc.materialSlots = slots.GetFirst();
			desc.deformable = deformable;
			SendMesh(key, *geometry, desc, deformable) iferr_return;
		}
		else if (shape != geometry->shape)
		{
			Check(spkUpdatePositions(_engine, geometry->id, positions.GetFirst(), normals.GetFirst())) iferr_return;
			++_stats.geometrySent;
			++_stats.geometryRefitted;
			_stats.changed = true;
		}
		geometry->topology = topology;
		geometry->shape = shape;
		geometry->floats = positions.GetCount();
		geometry->displaced = false;
		for (const spkDisplacement* d : displacements)
			geometry->displaced |= d != nullptr;
		if (_options.shutter > 0.0)
			geometry->basePositions = std::move(positions);
	}
	return AddInstance(geometry->id, world, materialOffset, context, context.options.visibility);
}

maxon::Result<void> SceneSync::AddPrimitiveSphere(const Matrix& transform, const Context& context, UInt32 material)
{
	iferr_scope;
	if (_unitSphere == SPK_NONE)
	{
		constexpr UInt32 segments = 256, rings = 128;
		maxon::BaseArray<float> positions, normals, uvs;
		maxon::BaseArray<UInt32> indices;
		for (UInt32 y = 0; y <= rings; ++y)
		{
			for (UInt32 x = 0; x <= segments; ++x)
			{
				const Float phi = PI2 * Float(x % segments) / Float(segments);
				const Float theta = PI * Float(y) / Float(rings);
				const float p[3] = { float(Sin(theta) * Cos(phi)), float(Cos(theta)), float(Sin(theta) * Sin(phi)) };
				positions.Append(maxon::Block<const float>(p, 3)) iferr_return;
			}
		}
		constexpr UInt32 stride = segments + 1;
		for (UInt32 y = 0; y < rings; ++y)
		{
			for (UInt32 x = 0; x < segments; ++x)
			{
				const UInt32 a = y * stride + x;
				const UInt32 corners[6] = { a, a + 1, a + stride, a + 1, a + stride + 1, a + stride };
				// The first and the last ring consist of single triangles at the poles.
				for (Int32 i = (y == 0 ? 3 : 0); i < (y + 1 == rings ? 3 : 6); ++i)
				{
					indices.Append(corners[i]) iferr_return;
				}
			}
		}
		for (UInt32 index : indices)
		{
			normals.Append(maxon::Block<const float>(&positions[Int(index) * 3], 3)) iferr_return;
			uvs.Append(float(index % stride) / float(segments)) iferr_return;
			uvs.Append(float(index / stride) / float(rings)) iferr_return;
		}
		spkMeshDesc desc = {};
		desc.positions = positions.GetFirst();
		desc.vertexCount = UInt32(positions.GetCount() / 3);
		desc.indices = indices.GetFirst();
		desc.triangleCount = UInt32(indices.GetCount() / 3);
		desc.normals = normals.GetFirst();
		desc.uvs = uvs.GetFirst();
		Check(spkCreateMesh(_engine, &desc, &_unitSphere)) iferr_return;
	}
	const UInt32 slot = AddMaterialSlot(material) iferr_return;
	return AddInstance(_unitSphere, transform, slot, context, context.options.visibility);
}

maxon::Result<void> SceneSync::AddCurves(const maxon::BaseArray<float>& points, const maxon::BaseArray<UInt32>& segments, UInt32 degree,
	UInt32 segmentsPerStrand, const Context& context, UInt32 material)
{
	iferr_scope;
	if (segments.IsEmpty())
		return maxon::OK;
	Bool extract = false;
	const UInt64 stamp = HashArray(segments, HashArray(points, UInt64(degree)));
	Geometry* geometry = Touch(Combine(context.key, 'h'), stamp, extract) iferr_return;
	if (extract && (geometry->id == SPK_NONE || geometry->shape != stamp))
	{
		++_stats.geometryRead;
		++_stats.geometrySent;
		_stats.changed = true;
		spkCurvesDesc desc = {};
		desc.points = points.GetFirst();
		desc.pointCount = UInt32(points.GetCount() / 4);
		desc.segments = segments.GetFirst();
		desc.segmentCount = UInt32(segments.GetCount());
		desc.degree = degree;
		desc.segmentsPerStrand = segmentsPerStrand;
		const UInt32 old = geometry->id;
		Check(spkCreateCurves(_engine, &desc, &geometry->id)) iferr_return;
		geometry->shape = stamp;
		if (old != SPK_NONE)
		{
			auto retired = NewObj(Geometry) iferr_return;
			retired->id = old;
			_geometries.Insert(Combine(HashBytes(&old, SIZEOF(old), context.key), 'r'), std::move(retired)) iferr_return;
		}
	}
	const UInt32 slot = AddMaterialSlot(material) iferr_return;
	return AddInstance(geometry->id, context.transform, slot, context, context.options.visibility);
}

maxon::Result<void> SceneSync::AddVectron(BaseObject* op, const Context& context)
{
	iferr_scope;
	VectronProgram program;
	const Bool any = CompileVectron(op, program) iferr_return;
	if (!any)
		return maxon::OK;
	for (Int i = 0; i < program.nodes.GetCount(); ++i)
		if (program.pictures[i].IsPopulated())
		{
			spkSdfNode& node = program.nodes[i];
			node.texture = _materials.GetPicture(program.pictures[i], true, SPK_WRAP_REPEAT) iferr_return;
			if (node.texture == SPK_NONE)
			{
				// No picture, no relief.
				node.op = SPK_SDF_OFFSET;
				node.a[0] = 0.0f;
			}
		}
	UInt64 stamp = HashArray(program.nodes);
	for (Int i = 0; i < program.nodes.GetCount(); ++i)
	{
		stamp = HashArray(program.codes[i], stamp);
		program.nodes[i].code = program.codes[i].IsEmpty() ? nullptr : program.codes[i].GetFirst();
	}
	stamp = HashBytes(&program.lo, SIZEOF(Vector), HashBytes(&program.hi, SIZEOF(Vector), stamp));
	Bool extract = false;
	Geometry* geometry = Touch(Combine(context.key, 'v'), stamp, extract) iferr_return;
	if (extract && (geometry->id == SPK_NONE || geometry->shape != stamp))
	{
		++_stats.geometryRead;
		++_stats.geometrySent;
		_stats.changed = true;
		spkSdfDesc desc = {};
		desc.nodes = program.nodes.GetFirst();
		desc.nodeCount = UInt32(program.nodes.GetCount());
		Store(program.lo, 1.0, desc.boundsMin);
		Store(program.hi, 1.0, desc.boundsMax);
		const UInt32 old = geometry->id;
		Check(spkCreateSdf(_engine, &desc, &geometry->id)) iferr_return;
		geometry->shape = stamp;
		if (old != SPK_NONE)
		{
			auto retired = NewObj(Geometry) iferr_return;
			retired->id = old;
			_geometries.Insert(Combine(HashBytes(&old, SIZEOF(old), context.key), 'r'), std::move(retired)) iferr_return;
		}
	}
	// Every primitive has the material of the nearest tag above it.
	const TextureTag* inherited = context.binding->base;
	UInt32 offset = SPK_NONE;
	for (BaseObject* source : program.sources)
	{
		const TextureTag* tag = nullptr;
		for (BaseObject* o = source; o && !tag; o = o == op ? nullptr : o->GetUp())
			tag = static_cast<const TextureTag*>(o->GetTag(Ttexture));
		if (!tag)
			tag = inherited;
		UInt32 material = context.binding->material;
		if (material == SPK_NONE)
		{
			material = _materials.Get(tag ? const_cast<TextureTag*>(tag)->GetMaterial() : nullptr, tag) iferr_return;
		}
		_materialTable.Append(material) iferr_return;
		if (offset == SPK_NONE)
			offset = UInt32(_materialTable.GetCount() - 1);
	}
	return AddInstance(geometry->id, context.transform * op->GetMg(), offset, context, context.options.visibility);
}

maxon::Result<void> SceneSync::AddSpline(SplineObject* op, const Context& context)
{
	iferr_scope;
	if (IsMotionPass())
		return maxon::OK;
	LineObject* line = op->GetLineObject(_doc, 1.0, _thread);
	if (!line)
		return maxon::OK;
	finally { LineObject::Free(line); };
	const Vector* source = line->GetPointR();
	const Segment* parts = line->GetSegmentR();
	const Int32 partCount = line->GetSegmentCount();
	const Matrix mg = op->GetMg();
	maxon::BaseArray<float> points;
	maxon::BaseArray<UInt32> segments;
	Int32 first = 0;
	for (Int32 part = 0; part < maxon::Max(partCount, Int32(1)); ++part)
	{
		const Int32 count = partCount > 0 ? parts[part].cnt : line->GetPointCount();
		const Bool closed = partCount > 0 ? parts[part].closed : op->IsClosed();
		const Int32 total = count + (closed ? 1 : 0);
		const UInt32 base = UInt32(points.GetCount() / 4);
		for (Int32 i = 0; i < total; ++i)
		{
			const Vector p = mg * source[first + i % count];
			const Float t = total > 1 ? Float(i) / Float(total - 1) : 0.0;
			const float point[4] = { float(p.x), float(p.y), float(p.z),
				float(maxon::Blend(context.options.curveRoot, context.options.curveTip, t)) };
			points.Append(maxon::Block<const float>(point, 4)) iferr_return;
			if (i > 0)
			{
				segments.Append(base + UInt32(i - 1)) iferr_return;
			}
		}
		first += count;
	}
	const TextureTag* tag = context.binding->base;
	const UInt32 material = _materials.Get(tag ? const_cast<TextureTag*>(tag)->GetMaterial() : nullptr, tag) iferr_return;
	return AddCurves(points, segments, 1, partCount <= 1 ? UInt32(segments.GetCount()) : 0, context, material);
}

maxon::Result<void> SceneSync::AddHair(BaseObject* op, const Context& context)
{
	iferr_scope;
	if (IsMotionPass())
		return maxon::OK;
	HairObject* hair = static_cast<HairObject*>(op);
	if (!hair->Lock(_doc, _thread, false, 0))
		return maxon::OK;
	finally { hair->Unlock(); };
	const Int32 count = Int32(maxon::Max(1.0, GetInt(op, HAIRSTYLE_HAIR_COUNT, 5000) * Clamp01(_options.hairDetail)));
	HairGuides* strands = hair->GenerateHair(HAIR_GENERATE_FLAGS_NO_MATERIAL, count, GetInt(op, HAIRSTYLE_HAIR_SEGMENTS, 12));
	if (!strands)
		return maxon::OK;
	finally { HairGuides::Free(strands); };

	const TextureTag* tag = context.binding->base;
	BaseMaterial* source = tag ? const_cast<TextureTag*>(tag)->GetMaterial() : nullptr;
	Float root = 0.5, tip = 0.1;
	if (source && source->IsInstanceOf(Mhair))
	{
		root = 0.5 * GetFloat(source, HAIRMATERIAL_THICKNESS_ROOT, 1.0);
		tip = 0.5 * GetFloat(source, HAIRMATERIAL_THICKNESS_TIP, 0.1);
	}
	if (context.options.hair)
	{
		root = context.options.curveRoot;
		tip = context.options.curveTip;
	}
	const Vector* guides = strands->GetPoints();
	const Int32 perStrand = strands->GetGuidePointCount();
	const Int32 strandCount = strands->GetCount();
	const Matrix mg = op->GetMg();
	maxon::BaseArray<float> points;
	maxon::BaseArray<UInt32> segments;
	points.EnsureCapacity(Int(strandCount) * (perStrand + 2) * 4) iferr_return;
	for (Int32 s = 0; s < strandCount && perStrand > 1; ++s)
	{
		const Vector* p = guides + Int(s) * perStrand;
		const UInt32 base = UInt32(points.GetCount() / 4);
		// Reflected end points make the cubic B-spline start and end on the strand.
		for (Int32 i = -1; i <= perStrand; ++i)
		{
			const Vector q = mg * (i < 0 ? p[0] * 2.0 - p[1] : i == perStrand ? p[perStrand - 1] * 2.0 - p[perStrand - 2] : p[i]);
			const Float t = Clamp01(Float(i) / Float(perStrand - 1));
			const float point[4] = { float(q.x), float(q.y), float(q.z), float(maxon::Blend(root, tip, t)) };
			points.Append(maxon::Block<const float>(point, 4)) iferr_return;
		}
		for (Int32 i = 0; i < perStrand - 1; ++i)
		{
			segments.Append(base + UInt32(i)) iferr_return;
		}
	}
	const UInt32 material = _materials.GetHair(source) iferr_return;
	return AddCurves(points, segments, 3, UInt32(perStrand - 1), context, material);
}

maxon::Result<void> SceneSync::AddVolumes(BaseObject* first, const Context& context)
{
	iferr_scope;
	if (IsMotionPass())
		return maxon::OK;
	// Collect the scalar fog grids among the siblings.
	const maxon::VolumeInterface* density = nullptr;
	const maxon::VolumeInterface* temperature = nullptr;
	const BaseObject* densityObject = nullptr;
	for (BaseObject* op = first; op; op = context.cached ? op->GetNext() : nullptr)
	{
		if (!op->IsInstanceOf(Ovolume))
			continue;
		const maxon::VolumeInterface* volume = static_cast<const VolumeObject*>(op)->GetVolume();
		if (!volume || volume->GetGridType() != maxon::GRIDTYPE::FLOAT || volume->GetGridClass() == maxon::GRIDCLASS::SDF)
			continue;
		const maxon::String name = volume->GetGridName().ToLower();
		if (name.Find("temp"_s, nullptr))
			temperature = volume;
		else if (!density || name.Find("dens"_s, nullptr) || name.Find("smoke"_s, nullptr))
		{
			density = volume;
			densityObject = op;
		}
	}
	if (!density || density->GetActiveVoxelCount() == 0)
		return maxon::OK;

	Bool extract = false;
	const UInt64 stamp = Combine(HashBytes(&density, SIZEOF(density), context.stamp), UInt64(density->GetActiveVoxelCount()));
	Geometry* geometry = Touch(Combine(context.key, 'v'), stamp, extract) iferr_return;
	if (extract)
	{
		SendVolume(context.key, *geometry, *density, temperature, context.options.volumeTemperature) iferr_return;
	}
	if (geometry->id == SPK_NONE)
		return maxon::OK;
	MaterialBuild build;
	StorePositive(_colors.ToLinear(context.options.volumeAlbedo), 1.0, build.values.baseColor);
	build.values.volumeDensity = float(context.options.volumeDensity);
	build.values.volumeAnisotropy = float(context.options.volumeAnisotropy);
	build.values.volumeEmission = temperature ? float(context.options.volumeEmission) : 0.0f;
	const UInt32 material = _materials.AddBuild(std::move(build)) iferr_return;
	const UInt32 slot = AddMaterialSlot(material) iferr_return;
	// The matrix of a volume object already contains the transformation of its grid.
	return AddInstance(geometry->id, context.transform * densityObject->GetMg() * geometry->cube, slot, context, SPK_VISIBLE_ALL);
}

// Gives the engine the grids as boxes of numbers. Both have to share their lattice; those of one file do.
maxon::Result<void> SceneSync::SendVolume(UInt64 key, Geometry& geometry, const maxon::VolumeInterface& density, const maxon::VolumeInterface* temperature, Float temperatureScale)
{
	iferr_scope;
	++_stats.geometryRead;
	// Despite its name this is the range of active voxel indices.
	const maxon::Range<Vector> bounds = density.GetWorldBoundingBox();
	using Iterator = maxon::GridIteratorRef<Float32, maxon::ITERATORTYPE::ON>;
	const maxon::IntVector32 lo(Int32(Floor(bounds.GetMin().x + 0.5)), Int32(Floor(bounds.GetMin().y + 0.5)), Int32(Floor(bounds.GetMin().z + 0.5)));
	const maxon::IntVector32 hi(Int32(Floor(bounds.GetMax().x + 0.5)), Int32(Floor(bounds.GetMax().y + 0.5)), Int32(Floor(bounds.GetMax().z + 0.5)));
	const maxon::IntVector32 full(hi.x - lo.x + 1, hi.y - lo.y + 1, hi.z - lo.z + 1);
	if (full.x < 1 || full.y < 1 || full.z < 1)
		return maxon::OK;
	// A grid that is too large comes with voxels of twice the size, or more.
	Int32 step = 1;
	maxon::IntVector32 size = full;
	while (Int(size.x) * size.y * size.z > kMaxVolumeCells || size.x > 4096 || size.y > 4096 || size.z > 4096)
	{
		++step;
		size = maxon::IntVector32((full.x + step - 1) / step, (full.y + step - 1) / step, (full.z + step - 1) / step);
	}
	if (step > 1)
		GePrint(FormatString("Octa: a volume of @ x @ x @ voxels is read with every @ of them as one", full.x, full.y, full.z, step));
	const Int cells = Int(size.x) * size.y * size.z;
	auto read = [&](const maxon::VolumeInterface& source, maxon::BaseArray<float>& target) -> maxon::Result<void> {
		iferr_scope;
		target.Resize(cells, maxon::COLLECTION_RESIZE_FLAGS::ON_GROW_FIT_TO_SIZE) iferr_return;
		ClearMemType(target.GetFirst(), target.GetCount());
		const float share = 1.0f / float(step * step * step);
		Iterator voxels = Iterator::Create() iferr_return;
		voxels.Init(maxon::Volume(&source)) iferr_return;
		for (; voxels.IsNotAtEnd(); voxels.StepNext())
		{
			const maxon::IntVector32 c = voxels.GetCoords();
			// Uniform tiles stand for whole blocks of voxels.
			const Int32 extent = voxels.GetVoxelLevel() == maxon::TREEVOXELLEVEL::LEAF ? 1 : 8;
			const float value = voxels.GetValue() * share;
			for (Int32 z = maxon::Max(c.z, lo.z); z < maxon::Min(c.z + extent, hi.z + 1); ++z)
				for (Int32 y = maxon::Max(c.y, lo.y); y < maxon::Min(c.y + extent, hi.y + 1); ++y)
					for (Int32 x = maxon::Max(c.x, lo.x); x < maxon::Min(c.x + extent, hi.x + 1); ++x)
						target[(Int((z - lo.z) / step) * size.y + (y - lo.y) / step) * size.x + (x - lo.x) / step] += value;
		}
		return maxon::OK;
	};
	maxon::BaseArray<float> densities, temperatures;
	read(density, densities) iferr_return;
	if (temperature)
	{
		read(*temperature, temperatures) iferr_return;
		Float scale = temperatureScale;
		if (scale < 0.0)
		{
			float hottest = 0.0f;
			for (float t : temperatures)
				hottest = maxon::Max(hottest, t);
			scale = hottest > 0.0f ? -scale / hottest : 0.0;
		}
		for (float& t : temperatures)
			t *= float(scale);
	}
	spkVolumeDesc desc = {};
	desc.density = densities.GetFirst();
	desc.temperature = temperatures.GetFirst();
	desc.sizeX = UInt32(size.x);
	desc.sizeY = UInt32(size.y);
	desc.sizeZ = UInt32(size.z);
	const UInt32 old = geometry.id;
	Check(spkCreateVolume(_engine, &desc, &geometry.id)) iferr_return;
	++_stats.geometrySent;
	_stats.changed = true;
	if (old != SPK_NONE)
	{
		auto retired = NewObj(Geometry) iferr_return;
		retired->id = old;
		_geometries.Insert(Combine(HashBytes(&old, SIZEOF(old), key), 'r'), std::move(retired)) iferr_return;
	}
	// Unit cube -> voxel indices (cell i covers i - 0.5 .. i + 0.5).
	geometry.cube = Matrix();
	geometry.cube.off = Vector(lo.x - 0.5, lo.y - 0.5, lo.z - 0.5);
	geometry.cube.sqmat.v1 = Vector(size.x * step, 0, 0);
	geometry.cube.sqmat.v2 = Vector(0, size.y * step, 0);
	geometry.cube.sqmat.v3 = Vector(0, 0, size.z * step);
	return maxon::OK;
}

// Balls or objects in place of the particles of an emitter or the points of a matrix object.
maxon::Result<void> SceneSync::AddParticles(BaseObject* op, const OctaneParticles& particles, const Context& context)
{
	iferr_scope;
	maxon::BaseArray<BaseObject*> models;
	for (Int32 i = 0; particles.models && i < particles.models->GetObjectCount(); ++i)
		if (BaseList2D* model = const_cast<BaseList2D*>(particles.models->ObjectFromIndex(static_cast<const BaseDocument*>(_doc), i)))
			if (model->IsInstanceOf(Obase))
			{
				models.Append(static_cast<BaseObject*>(model)) iferr_return;
			}
	const Binding& binding = *context.binding;
	UInt32 material = binding.material;
	if (models.IsEmpty() && material == SPK_NONE)
	{
		material = _materials.Get(binding.base ? const_cast<TextureTag*>(binding.base)->GetMaterial() : nullptr, binding.base) iferr_return;
	}
	auto place = [&](Int i, const Matrix& transform, Context inner) -> maxon::Result<void> {
		inner.index = UInt32(i);
		const Matrix m = transform * MatrixScale(Vector(particles.size));
		if (models.IsEmpty())
			return AddPrimitiveSphere(m, inner, material);
		BaseObject* model = models[i % models.GetCount()];
		inner.transform = m * ~model->GetMg();
		return Walk(model, inner, false);
	};
#if API_VERSION >= 2025000
	if (op->GetType() == Ofpgroup)
	{
		const auto* group = static_cast<const ParticleGroupObject*>(op);
		const auto positions = group->GetParticlePositionsR();
		const auto radii = group->GetParticleRadiiR();
		const auto alignments = group->GetParticleAlignmentsR();
		const auto colors = group->GetParticleColorsR();
		const Matrix world = context.transform * op->GetMg();
		for (Int i = 0; i < positions.GetCount(); ++i)
		{
			const Float radius = i < radii.GetCount() ? radii[i] : 1.0;
			if (radius <= 0.0)
				continue;
			Matrix m;
			if (i < alignments.GetCount())
			{
				const auto rotation = alignments[i].GetMatrix();
				m.sqmat.v1 = Vector(rotation.v1);
				m.sqmat.v2 = Vector(rotation.v2);
				m.sqmat.v3 = Vector(rotation.v3);
			}
			m.off = positions[i];
			Context inner = context;
			if (i < colors.GetCount())
			{
				inner.color = Vector(colors[i].r, colors[i].g, colors[i].b);
				inner.hasColor = true;
			}
			place(i, world * m * MatrixScale(Vector(radius)), inner) iferr_return;
		}
		return maxon::OK;
	}
#endif
	maxon::BaseArray<Matrix> places;
	if (op->IsInstanceOf(Oparticle))
	{
		ParticleObject* emitter = static_cast<ParticleObject*>(op);
		ParticleTag* tag = static_cast<ParticleTag*>(op->GetTag(Tparticle));
		const Int32 count = tag ? emitter->GetParticleCount() : 0;
		for (Int32 i = 0; i < count; ++i)
		{
			const Particle* p = emitter->GetParticleR(tag, i);
			if (!p || !(p->bits & PARTICLEFLAGS::VISIBLE))
				continue;
			// Particles live in the world and look where they fly.
			Matrix m;
			m.off = p->off;
			if (!p->v3.IsZero())
			{
				m.sqmat.v3 = !p->v3;
				m.sqmat.v1 = !Cross(Abs(m.sqmat.v3.y) < 0.99 ? Vector(0, 1, 0) : Vector(1, 0, 0), m.sqmat.v3);
				m.sqmat.v2 = Cross(m.sqmat.v3, m.sqmat.v1);
			}
			places.Append(context.transform * m) iferr_return;
		}
	}
	else if (BaseTag* tag = op->GetTag(ID_MOTAGDATA))
	{
		GetMoDataMessage message;
		tag->Message(MSG_GET_MODATA, &message);
		if (message.modata)
		{
			const Matrix* matrices = static_cast<const Matrix*>(message.modata->GetArray(MODATA_MATRIX));
			const Int32* flags = static_cast<const Int32*>(message.modata->GetArray(MODATA_FLAGS));
			for (Int32 i = 0; matrices && i < message.modata->GetCount(); ++i)
				if (!flags || ((flags[i] & MOGENFLAG_CLONE_ON) && !(flags[i] & MOGENFLAG_DISABLE)))
				{
					places.Append(context.transform * op->GetMg() * matrices[i]) iferr_return;
				}
		}
	}
	for (Int i = 0; i < places.GetCount(); ++i)
	{
		place(i, places[i], context) iferr_return;
	}
	return maxon::OK;
}

maxon::Result<void> SceneSync::AddOctaneVolume(BaseObject* op, const Context& context)
{
	iferr_scope;
	OctaneVolume volume;
	if (IsMotionPass() || !ReadOctaneVolume(op, volume))
		return maxon::OK;
	const maxon::String path = volume.file.GetString();
	const maxon::BaseArray<Char> bytes = path.GetCString() iferr_return;
	const Int32 grids[2] = { volume.densityGrid, volume.flame > 0.0 ? volume.flameGrid : 0 };
	UInt64 stamp = HashBytes(grids, SIZEOF(grids), HashArray(bytes, 41));
	stamp = HashBytes(&volume.kelvin, SIZEOF(volume.kelvin), HashBytes(&volume.unit, SIZEOF(volume.unit), stamp));
	LocalFileTime time;
	if (GeGetFileTime(volume.file, GE_FILETIME_MODIFIED, &time))
		stamp = HashBytes(&time, SIZEOF(time), stamp);
	const BaseContainer& data = op->GetDataInstanceRef();
	const Bool generated = data.GetInt32(10031) == 1;
	auto* shader = static_cast<BaseShader*>(data.GetLink(10002, op->GetDocument(), Xbase));
	if (generated)
	{
		stamp = Combine(stamp, DirtyOf(op));
		if (shader)
			stamp = Combine(stamp, shader->GetDirty(DIRTYFLAGS::ALL));
	}
	Bool extract = false;
	Geometry* geometry = Touch(Combine(context.key, 'v'), stamp, extract) iferr_return;
	if (extract && generated)
	{
		const Vector size = data.GetVector(10000, Vector(100));
		if (size.GetMin() <= 0.0)
			return maxon::OK;
		const Float spacing = maxon::Max(data.GetFloat(10033, 1.0), 0.001);
		const Float feather = data.GetFloat(10010), gamma = maxon::Max(data.GetFloat(10045, 1.0), 0.001);
		const Int32 coordinates = data.GetInt32(10044, 1);
		const Int32 type = shader ? shader->GetType() : 0;
		const BaseContainer& texture = shader ? shader->GetDataInstanceRef() : data;
		const Bool noise = type == 1033698 || type == 1058853 || type == 1029522;
		// Cinema 4D knows its own shaders best.
		InitRenderStruct init(_doc);
		const Bool sampled = shader && !noise && type != 1029506 && type != 1029504 && shader->InitRender(init) == INITRENDERRESULT::OK;
		finally
		{
			if (sampled)
				shader->FreeRender();
		};
		ChannelData channel = {};
		channel.n = Vector(0, 1, 0);
		channel.t = _doc->GetTime().Get();
		const Int32 n = Int32(maxon::ClampValue(Ceil(size.GetMax() / spacing), 64.0, sampled ? 96.0 : 160.0));
		const Float constant = type == 1029506 ? texture.GetFloat(1080) : type == 1029504 ? texture.GetVector(1200).GetAverage() : 1.0;
		const Bool cinema = type == 1058853;
		const Float frequency = cinema ? 1.0 / maxon::Max(texture.GetFloat(2006, 1.0), 0.001) : 1.0;
		const Int32 octaves = maxon::ClampValue(cinema ? Int32(texture.GetFloat(2003, 5)) : texture.GetInt32(type == 1029522 ? 1222 : 1225, 5), Int32(1), Int32(16));
		maxon::Volume grid = maxon::VolumeToolsInterface::CreateNewFloat32Volume(0.0f) iferr_return;
		{
			auto access = maxon::GridAccessorRef<Float32>::Create() iferr_return;
			access.InitWithWriteAccess(grid) iferr_return;
			for (Int32 z = 0; z < n; ++z)
				for (Int32 y = 0; y < n; ++y)
					for (Int32 x = 0; x < n; ++x)
					{
						const Vector uv = Vector(x + 0.5, y + 0.5, z + 0.5) / Float(n);
						const Vector local = uv - Vector(0.5);
						Float value = constant;
						if (noise)
						{
							Vector p = coordinates == 1 ? uv : coordinates == 2 ? local * 2.0 : Vector(local.x * size.x, local.y * size.y, local.z * size.z);
							p *= frequency;
							Float sum = 0.0, weight = 1.0;
							value = 0.0;
							for (Int32 i = 0; i < octaves; ++i)
							{
								const Float sample = Noise(p);
								value += weight * (type == 1029522 ? Abs(2.0 * sample - 1.0) : sample);
								sum += weight;
								p *= 2.0;
								weight *= 0.5;
							}
							value /= sum;
						}
						else if (sampled)
						{
							channel.p = uv;
							// Octane gets such shaders as pictures with a gamma.
							value = Pow(maxon::Max(shader->Sample(&channel).GetAverage(), 0.0), 2.2);
						}
						value = Pow(maxon::Max(value, 0.0), gamma);
						if (feather > 0.0)
							value *= maxon::Clamp01(maxon::Min(uv.GetMin(), 1.0 - uv.GetMax()) / feather);
						access.SetValue(maxon::IntVector32(x, y, z), Float32(value)) iferr_return;
					}
		}
		SendVolume(context.key, *geometry, *grid.GetPointer(), nullptr, 0.0) iferr_return;
		geometry->cube = Matrix();
		geometry->cube.off = size * -0.5;
		geometry->cube.sqmat.v1.x = size.x;
		geometry->cube.sqmat.v2.y = size.y;
		geometry->cube.sqmat.v3.z = size.z;
		geometry->burns = false;
	}
	else if (extract)
	{
		maxon::BaseArray<maxon::String> names;
		iferr (const maxon::BaseArray<maxon::Volume> volumes = maxon::VolumeToolsInterface::LoadVDBFile(MaxonConvert(volume.file, MAXONCONVERTMODE::READ), volume.unit, &names))
		{
			GePrint(FormatString("Octa: cannot read the volume @: @", path, err));
			return maxon::OK;
		}
		auto find = [&](Int32 wanted) -> const maxon::VolumeInterface* {
			constexpr const Char* kNames[][3] = { { "", "", "" }, { "dens", "smoke", "" }, { "fuel", "", "" }, { "heat", "temp", "" }, { "burn", "flame", "fire" }, { "temp", "heat", "flame" },
				{ "vel.x", "vel_x", "" }, { "vel.y", "vel_y", "" }, { "vel.z", "vel_z", "" }, { "smoke", "dens", "" } };
			if (wanted < 1 || wanted >= Int32(SIZEOF(kNames) / SIZEOF(kNames[0])))
				return nullptr;
			for (const Char* part : kNames[wanted])
				for (const maxon::Volume& v : volumes)
					if (part[0] && v && v.GetGridType() == maxon::GRIDTYPE::FLOAT && v.GetGridClass() != maxon::GRIDCLASS::SDF && v.GetGridName().ToLower().Find(maxon::String(part), nullptr))
						return v.GetPointer();
			return nullptr;
		};
		const maxon::VolumeInterface* density = find(volume.densityGrid);
		for (const maxon::Volume& v : volumes)
			if (!density && v && v.GetGridType() == maxon::GRIDTYPE::FLOAT && v.GetGridClass() != maxon::GRIDCLASS::SDF)
				density = v.GetPointer();
		if (!density || density->GetActiveVoxelCount() == 0)
		{
			GePrint(FormatString("Octa: the volume @ has no grid with a density", path));
			return maxon::OK;
		}
		// The hottest place gets the temperature of the emission, whatever unit the simulation used.
		const maxon::VolumeInterface* flame = volume.flame > 0.0 ? find(volume.flameGrid) : nullptr;
		SendVolume(context.key, *geometry, *density, flame, -volume.kelvin) iferr_return;
		geometry->cube = density->GetGridTransform() * geometry->cube;
		geometry->burns = flame != nullptr;
	}
	if (geometry->id == SPK_NONE)
		return maxon::OK;
	MaterialBuild build;
	StorePositive(volume.albedo, 1.0, build.values.baseColor);
	build.values.volumeDensity = float(volume.extinction);
	build.values.volumeAnisotropy = float(volume.anisotropy);
	// The engine measures black bodies against one of 6500 kelvin at 560 nanometres. Here the temperature only gives the colour.
	auto planck = [](Float kelvin) { return Exp(1.438776877e7 / (560.0 * maxon::ClampValue(kelvin, 800.0, 20000.0))) - 1.0; };
	build.values.volumeEmission = geometry->burns ? float(volume.flame * planck(volume.kelvin) / planck(6500.0)) : 0.0f;
	const UInt32 material = _materials.AddBuild(std::move(build)) iferr_return;
	const UInt32 slot = AddMaterialSlot(material) iferr_return;
	return AddInstance(geometry->id, context.transform * op->GetMg() * geometry->cube, slot, context, SPK_VISIBLE_ALL);
}

// Emission of area lights is radiance; point and spot lights shine like one square metre of
// such a surface seen face on. Infinite lights give a white wall the radiance of their colour.
maxon::Result<void> SceneSync::AddLight(BaseObject* op, const Context& context)
{
	iferr_scope;
	// Whatever is switched off neither shines nor makes a sky.
	if (!op->GetDeformMode())
		return maxon::OK;
	const Matrix m = context.transform * op->GetMg();
	const Vector axis = !m.sqmat.v3;
	const Int32 type = GetInt(op, LIGHT_TYPE, LIGHT_TYPE_OMNI);
	Vector color = _colors.ToLinear(GetVector(op, LIGHT_COLOR, Vector(1.0)));
	Float brightness = GetFloat(op, LIGHT_BRIGHTNESS, 1.0);
	if (ReadOctaneDaylight(op, _octaneDaylight))
	{
		// The sun belongs to the sky of the daylight, unless a picture takes its place.
		_sunDirection = -axis;
		_hasSun = _hasOctaneDaylight = true;
		return maxon::OK;
	}
	OctaneLight octane;
	const Vector lampSize(GetFloat(op, LIGHT_AREADETAILS_SIZEX, 200.0) * m.sqmat.v1.GetLength(), GetFloat(op, LIGHT_AREADETAILS_SIZEY, 200.0) * m.sqmat.v2.GetLength(), 0.0);
	const Bool fromOctane = type == LIGHT_TYPE_AREA && ReadOctaneLight(op, lampSize.x * lampSize.y * 1e-4, octane);
	if (fromOctane)
	{
		// The default of Light Power stands for no change.
		color = octane.radiance;
		brightness = 1.0 / SyncOptions().lightPower;
	}
	if ((type == LIGHT_TYPE_DISTANT || type == LIGHT_TYPE_PARALLEL) && !context.options.toonLight)
	{
		if (!_hasSun)
			_sunDirection = -axis;
		_hasSun = true;
	}
	if (brightness <= 0.0 || GetInt(op, LIGHT_NOLIGHTRADIATION, 0))
		return maxon::OK;

	if (type != LIGHT_TYPE_AREA && type != LIGHT_TYPE_TUBE)
	{
		if (IsMotionPass())
			return maxon::OK;
		spkLight light = {};
		light.iesTexture = SPK_NONE;
		light.id = GetLightId(op, context);
		Store(m.off, 1.0, light.position);
		Store(axis, 1.0, light.direction);
		Store(!m.sqmat.v1, 1.0, light.tangent);
		Float power = brightness * _options.lightPower * 1e4;
		switch (type)
		{
			case LIGHT_TYPE_DISTANT:
			case LIGHT_TYPE_PARALLEL:
				light.type = context.options.toonLight ? SPK_LIGHT_TOON_DISTANT : SPK_LIGHT_DISTANT;
				light.angularRadius = 0.00465f;
				power = brightness * PI;
				break;
			case LIGHT_TYPE_SPOT:
			case LIGHT_TYPE_SPOTRECT:
			case LIGHT_TYPE_PARSPOT:
			case LIGHT_TYPE_PARSPOTRECT:
				light.type = SPK_LIGHT_SPOT;
				light.coneOuter = float(0.5 * GetFloat(op, LIGHT_DETAILS_OUTERANGLE, 1.0));
				light.coneInner = GetInt(op, LIGHT_DETAILS_INNERCONE, 1) ? float(0.5 * GetFloat(op, LIGHT_DETAILS_INNERANGLE, 0.5)) : 0.0f;
				break;
			case LIGHT_TYPE_PHOTOMETRIC:
			{
				light.type = SPK_LIGHT_POINT;
				Float candela = 1.0;
				if (GetInt(op, LIGHT_PHOTOMETRIC_DATA, 1))
				{
					light.iesTexture = _materials.GetIes(GetFilename(op, LIGHT_PHOTOMETRIC_FILE), candela) iferr_return;
				}
				break;
			}
			default:
				light.type = SPK_LIGHT_POINT;
				break;
		}
		// Toon lights do not fade: their brightness is what a surface facing them shows.
		if (context.options.toonLight)
		{
			if (light.type != SPK_LIGHT_TOON_DISTANT)
				light.type = SPK_LIGHT_TOON_POINT;
			power = brightness;
		}
		StorePositive(color, power, light.intensity);
		_lights.Append(light) iferr_return;
		return maxon::OK;
	}

	MaterialBuild build;
	build.values.baseColor[0] = build.values.baseColor[1] = build.values.baseColor[2] = 0.0f;
	build.values.specular[0] = build.values.specular[1] = build.values.specular[2] = 0.0f;
	StorePositive(color, brightness * _options.lightPower, build.values.emission);
	const Int32 shape = type == LIGHT_TYPE_TUBE ? LIGHT_AREADETAILS_SHAPE_LINE
		: GetInt(op, LIGHT_AREADETAILS_SHAPE, LIGHT_AREADETAILS_SHAPE_RECTANGLE);
	const Bool flat = shape == LIGHT_AREADETAILS_SHAPE_RECTANGLE || shape == LIGHT_AREADETAILS_SHAPE_DISC;
	build.values.flags = fromOctane && octane.twoSided ? 0u : SPK_MATERIAL_EMIT_FRONT;
	const Bool hiddenLamp = fromOctane && !octane.visible;
	if (hiddenLamp)
	{
		// Reflections show its light and, through it, what is behind.
		build.values.flags |= SPK_MATERIAL_THIN_WALL;
		build.values.transmission = 1.0f;
		build.values.ior = 1.0f;
		build.values.roughness = 0.0f;
		std::fill_n(build.values.baseColor, 3, 1.0f);
	}
	UInt32 material = 0;
	if (!IsMotionPass())
	{
		material = _materials.AddBuild(std::move(build)) iferr_return;
	}
	Context emitter = context;
	emitter.lightId = GetLightId(op, context);
	emitter.options.visibility = SPK_VISIBLE_INDIRECT | (hiddenLamp ? SPK_VISIBLE_SHADOW : 0) | ((fromOctane ? octane.visible : GetInt(op, LIGHT_AREADETAILS_SHOWINRENDER, 0) != 0) ? SPK_VISIBLE_CAMERA : 0);

	if (shape == LIGHT_AREADETAILS_SHAPE_OBJECT)
	{
		GeData link;
		GetData(op, LIGHT_AREADETAILS_OBJECT, link);
		BaseObject* source = static_cast<BaseObject*>(link.GetLink(_doc, Obase));
		if (!source)
			return maxon::OK;
		Binding override;
		override.material = material;
		emitter.binding = &override;
		emitter.transform = context.transform;
		return Walk(source, emitter, false);
	}

	const Vector half(0.5 * GetFloat(op, LIGHT_AREADETAILS_SIZEX, 200.0), 0.5 * GetFloat(op, LIGHT_AREADETAILS_SIZEY, 200.0),
		0.5 * GetFloat(op, LIGHT_AREADETAILS_SIZEZ, 200.0));
	if (shape == LIGHT_AREADETAILS_SHAPE_SPHERE)
		return AddPrimitiveSphere(m * MatrixScale(half), emitter, material);

	// The remaining shapes are small meshes in the light's own space, facing outwards.
	maxon::BaseArray<float> positions;
	maxon::BaseArray<UInt32> indices;
	auto vertex = [&](Float x, Float y, Float z) -> maxon::Result<UInt32> {
		iferr_scope;
		const float p[3] = { float(x), float(y), float(z) };
		positions.Append(maxon::Block<const float>(p, 3)) iferr_return;
		return UInt32(positions.GetCount() / 3 - 1);
	};
	auto triangle = [&](UInt32 a, UInt32 b, UInt32 c) -> maxon::Result<void> {
		iferr_scope;
		const UInt32 t[3] = { a, b, c };
		indices.Append(maxon::Block<const UInt32>(t, 3)) iferr_return;
		return maxon::OK;
	};
	constexpr Int32 sides = 48;
	if (flat && shape == LIGHT_AREADETAILS_SHAPE_RECTANGLE)
	{
		const UInt32 a = vertex(-half.x, -half.y, 0) iferr_return;
		vertex(half.x, -half.y, 0) iferr_return;
		vertex(half.x, half.y, 0) iferr_return;
		vertex(-half.x, half.y, 0) iferr_return;
		triangle(a, a + 1, a + 2) iferr_return;
		triangle(a, a + 2, a + 3) iferr_return;
	}
	else if (flat)
	{
		const UInt32 center = vertex(0, 0, 0) iferr_return;
		for (Int32 i = 0; i < sides; ++i)
		{
			const Float angle = PI2 * i / sides;
			vertex(half.x * Cos(angle), half.y * Sin(angle), 0) iferr_return;
		}
		for (Int32 i = 0; i < sides; ++i)
		{
			triangle(center, center + 1 + UInt32(i), center + 1 + UInt32((i + 1) % sides)) iferr_return;
		}
	}
	else if (shape == LIGHT_AREADETAILS_SHAPE_CUBE)
	{
		for (Int32 i = 0; i < 8; ++i)
		{
			vertex((i & 1) ? half.x : -half.x, (i & 2) ? half.y : -half.y, (i & 4) ? half.z : -half.z) iferr_return;
		}
		const UInt32 faces[6][4] = { { 0, 2, 3, 1 }, { 5, 7, 6, 4 }, { 4, 6, 2, 0 }, { 1, 3, 7, 5 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 } };
		for (const auto& f : faces)
		{
			triangle(f[0], f[1], f[2]) iferr_return;
			triangle(f[0], f[2], f[3]) iferr_return;
		}
	}
	else if (shape == LIGHT_AREADETAILS_SHAPE_HEMISPHERE)
	{
		constexpr Int32 rings = 12;
		for (Int32 y = 0; y <= rings; ++y)
		{
			for (Int32 x = 0; x < sides; ++x)
			{
				const Float theta = PI05 * y / rings, phi = PI2 * x / sides;
				vertex(half.x * Sin(theta) * Cos(phi), half.y * Sin(theta) * Sin(phi), half.z * Cos(theta)) iferr_return;
			}
		}
		for (Int32 y = 0; y < rings; ++y)
		{
			for (Int32 x = 0; x < sides; ++x)
			{
				const UInt32 a = UInt32(y * sides + x), b = UInt32(y * sides + (x + 1) % sides), c = a + sides, d = b + sides;
				triangle(a, c, d) iferr_return;
				if (y > 0)
				{
					triangle(a, d, b) iferr_return;
				}
			}
		}
	}
	else
	{
		// Cylinders and tubes along Z.
		const Bool line = shape == LIGHT_AREADETAILS_SHAPE_LINE;
		const Float rx = line ? 1.0 : half.x, ry = line ? 1.0 : half.y, rz = line ? maxon::Max(half.x, half.z) : half.z;
		for (Int32 end = 0; end < 2; ++end)
		{
			for (Int32 i = 0; i < sides; ++i)
			{
				const Float angle = PI2 * i / sides;
				vertex(rx * Cos(angle), ry * Sin(angle), end ? rz : -rz) iferr_return;
			}
		}
		for (Int32 i = 0; i < sides; ++i)
		{
			const UInt32 a = UInt32(i), b = UInt32((i + 1) % sides);
			triangle(a, b, b + sides) iferr_return;
			triangle(a, b + sides, a + sides) iferr_return;
			if (i > 0 && i + 1 < sides)
			{
				triangle(0, b, a) iferr_return;
				triangle(sides, a + sides, b + sides) iferr_return;
			}
		}
	}

	Bool extract = false;
	const UInt64 stamp = HashArray(indices, HashArray(positions));
	const UInt64 key = Combine(context.key, 'l');
	if (IsMotionPass())
	{
		auto* entry = _geometries.Find(key);
		return AddInstance(entry ? entry->GetValue()->id : SPK_NONE, m, 0, emitter, 0);
	}
	Geometry* geometry = Touch(key, stamp, extract) iferr_return;
	if (geometry->id == SPK_NONE || geometry->shape != stamp)
	{
		spkMeshDesc desc = {};
		desc.positions = positions.GetFirst();
		desc.vertexCount = UInt32(positions.GetCount() / 3);
		desc.indices = indices.GetFirst();
		desc.triangleCount = UInt32(indices.GetCount() / 3);
		const UInt32 old = geometry->id;
		Check(spkCreateMesh(_engine, &desc, &geometry->id)) iferr_return;
		geometry->shape = stamp;
		_stats.changed = true;
		if (old != SPK_NONE)
		{
			auto retired = NewObj(Geometry) iferr_return;
			retired->id = old;
			_geometries.Insert(Combine(HashBytes(&old, SIZEOF(old), key), 'r'), std::move(retired)) iferr_return;
		}
	}
	const UInt32 slot = AddMaterialSlot(material) iferr_return;
	return AddInstance(geometry->id, m, slot, emitter, emitter.options.visibility);
}

maxon::Result<void> SceneSync::ReadSky(BaseObject* op, const Context& context)
{
	iferr_scope;
	if (op->GetType() == kPhysicalSky)
	{
		_hasDaylight = true;
		return maxon::OK;
	}
	OctaneSky octane;
	if (op->GetDeformMode() && ReadOctaneSky(op, octane))
	{
		_hasSky = true;
		_skyPicture = octane.picture;
		_skyColor = octane.color * octane.power;
		_skyRotation = octane.rotation;
		_skyOffset = octane.offset;
		_skyIsBackground = octane.background;
		_skyInReflections = octane.reflected;
		_skyInRefractions = octane.refracted;
		return maxon::OK;
	}
	const TextureTag* tag = context.binding->base;
	BaseMaterial* material = tag ? const_cast<TextureTag*>(tag)->GetMaterial() : nullptr;
	if (!material || !material->IsInstanceOf(Mmaterial))
		return maxon::OK;
	// The luminance channel wins over the colour channel, as in Cinema 4D's own renderer.
	const Bool luminance = GetInt(material, MATERIAL_USE_LUMINANCE, 0) != 0;
	if (!luminance && !GetInt(material, MATERIAL_USE_COLOR, 1))
		return maxon::OK;
	_hasSky = true;
	_skyColor = _colors.ToLinear(GetVector(material, luminance ? MATERIAL_LUMINANCE_COLOR : MATERIAL_COLOR_COLOR, Vector(1.0)))
		* GetFloat(material, luminance ? MATERIAL_LUMINANCE_BRIGHTNESS : MATERIAL_COLOR_BRIGHTNESS, 1.0);
	_skyPicture = Filename();
	GeData link;
	GetData(material, luminance ? MATERIAL_LUMINANCE_SHADER : MATERIAL_COLOR_SHADER, link);
	if (BaseShader* shader = static_cast<BaseShader*>(link.GetLink(_doc, Xbase)))
	{
		if (shader->IsInstanceOf(Xbitmap))
		{
			_skyPicture = GetFilename(shader, BITMAPSHADER_FILENAME);
			_skyColor = Vector(GetFloat(material, luminance ? MATERIAL_LUMINANCE_BRIGHTNESS : MATERIAL_COLOR_BRIGHTNESS, 1.0));
		}
	}
	_skyRotation = MatrixToHPB(context.transform * op->GetMg(), ROTATIONORDER::HPB).x;
	return maxon::OK;
}

maxon::Result<void> SceneSync::SendEnvironment()
{
	iferr_scope;
	spkDaylight d;
	spkInitDaylight(&d);
	Vector sun = _hasSun ? _sunDirection : _options.sunDirection;
	if (_hasOctaneDaylight)
	{
		// The tag turns the compass independently of the light's pitch and heading.
		const Float c = Cos(_octaneDaylight.northOffset), s = Sin(_octaneDaylight.northOffset);
		sun = Vector(c * sun.x - s * sun.z, sun.y, s * sun.x + c * sun.z);
	}
	if (sun.GetSquaredLength() > 1e-12)
		Store(!sun, 1.0, d.sunDirection);
	d.turbidity = float(_options.turbidity);
	d.power = float(_options.environmentPower);
	// An infinite light in the scene is already sent as a light of its own.
	d.sunIntensity = _hasSun ? 0.0f : float(_options.sunPower);
	if (_hasOctaneDaylight)
	{
		// Measured on finished pictures: next to the sun, the sky of Octane is far brighter than a real one.
		// The physical models are the textbook ones: sun and sky in their natural proportion, haze of 21e-6 per metre, no ozone.
		const Bool physical = _octaneDaylight.physical;
		d.sunIntensity = float(_options.sunPower * (physical ? 3.3 : 0.45));
		d.skyIntensity = physical ? 3.3f : 3.2f;
		d.turbidity = float(_octaneDaylight.turbidity * (physical ? 5.25 : 1.0));
		if (physical)
			d.ozone = 0.0f;
		d.power = float(_octaneDaylight.power);
		d.sunSize = float(_octaneDaylight.sunSize);
		if (!_octaneDaylight.physical)
			StorePositive(_octaneDaylight.skyColor, 1.0, d.skyColor);
		StorePositive(_octaneDaylight.sunsetColor, 1.0, d.sunsetColor);
		StorePositive(_octaneDaylight.groundColor, 1.0, d.groundColor);
	}

	// A picture that only the camera sees.
	spkBackplate plate = { SPK_NONE };
	if (_hasSky && _skyIsBackground)
	{
		plate.texture = _materials.GetPicture(_skyPicture, false, SPK_WRAP_REPEAT) iferr_return;
		StorePositive(_skyColor, 1.0, plate.color);
		plate.rotation = float(_skyRotation);
		plate.offset = float(_skyOffset);
		plate.inReflections = _skyInReflections;
		plate.inRefractions = _skyInRefractions;
	}
	const UInt64 plateHash = HashBytes(&plate, SIZEOF(plate), 7);
	if (plateHash != _sentBackplate && (plate.texture != SPK_NONE || _sentBackplate != 0))
	{
		Check(spkSetBackplate(_engine, &plate)) iferr_return;
		_sentBackplate = plateHash;
		_stats.changed = true;
	}

	const Bool hasPicture = _hasSky && !_skyIsBackground;
	const Bool mixed = hasPicture && _hasOctaneDaylight && _octaneDaylight.mix;
	const Bool daylight = _hasDaylight || (_hasOctaneDaylight && !mixed) || (_options.environment == EnvironmentMode::DAYLIGHT && !_hasSky);
	if (daylight)
	{
		const UInt64 hash = HashBytes(&d, SIZEOF(d), 3);
		if (hash == _sentEnvironment)
			return maxon::OK;
		Check(spkSetDaylight(_engine, &d)) iferr_return;
		_environment = EnvironmentState();
		_environment.isDaylight = true;
		_environment.daylight = d;
		_sentEnvironment = hash;
		_stats.changed = true;
		return maxon::OK;
	}

	// Next to a picture that is only seen, Octane lights with its own white surroundings.
	const Vector color = hasPicture ? _skyColor : _hasSky ? Vector(1.0) : _colors.ToLinear(_options.environmentColor) * _options.environmentPower;
	const maxon::String text = hasPicture ? _skyPicture.GetString() : maxon::String();
	const maxon::BaseArray<Char> name = text.GetCString() iferr_return;
	const Float values[5] = { color.x, color.y, color.z, hasPicture ? _skyRotation : 0.0, hasPicture ? _skyOffset : 0.0 };
	const UInt64 hash = HashArray(name, HashBytes(values, SIZEOF(values), mixed ? HashBytes(&d, SIZEOF(d), 5) : 5));
	if (hash == _sentEnvironment)
		return maxon::OK;
	spkEnvironment environment = {};
	StorePositive(color, 1.0, environment.color);
	environment.rotation = float(values[3]);
	environment.offset = float(values[4]);
	environment.daylight = mixed ? &d : nullptr;
	_environment = EnvironmentState();
	for (Int32 k = 0; k < 3; ++k)
		_environment.color[k] = environment.color[k];
	_environment.rotation = environment.rotation;
	maxon::BaseArray<float> pixels;
	if (hasPicture && _skyPicture.IsPopulated())
	{
		const Filename path = FindFile(_doc, _skyPicture);
		AutoAlloc<BaseBitmap> bitmap;
		if (bitmap && bitmap->Init(path) == IMAGERESULT::OK)
		{
			const Int32 width = bitmap->GetBw(), height = bitmap->GetBh();
			const Bool encoded = bitmap->GetBt() <= 64;
			_environment.picture = path;
			_environment.linear = !encoded;
			pixels.Resize(Int(width) * height * 3) iferr_return;
			for (Int32 y = 0; y < height; ++y)
			{
				Vector32* row = reinterpret_cast<Vector32*>(&pixels[Int(y) * width * 3]);
				bitmap->GetPixelCnt(0, y, width, reinterpret_cast<UChar*>(row), SIZEOF(Vector32), COLORMODE::RGBf, PIXELCNT::NONE);
				if (encoded)
					BasicTransformColors(row, width, COLORSPACETRANSFORMATION::SRGB_TO_LINEAR);
			}
			environment.pixels = pixels.GetFirst();
			environment.width = UInt32(width);
			environment.height = UInt32(height);
		}
		else
			GePrint(FormatString("Octa: cannot read the sky picture @", text));
	}
	Check(spkSetEnvironment(_engine, &environment)) iferr_return;
	_sentEnvironment = hash;
	_stats.changed = true;
	return maxon::OK;
}

maxon::Result<spkCamera> SceneSync::ReadCamera(BaseObject* camera)
{
	iferr_scope;
	const Matrix m = camera->GetMg();
	spkCamera c = {};
	Store(m.off, 1.0, c.position);
	Store(!m.sqmat.v1, 1.0, c.right);
	Store(!m.sqmat.v2, 1.0, c.up);
	Store(!m.sqmat.v3, 1.0, c.forward);
	c.apertureTexture = SPK_NONE;
	c.focusDistance = float(maxon::Max(_cameraOptions.focusDistance > 0.0 ? _cameraOptions.focusDistance : GetFloat(camera, CAMERAOBJECT_TARGETDISTANCE, 1000.0), 1e-3));
	if (_cameraOptions.panorama)
		c.projection = SPK_SPHERICAL;
	else if (GetInt(camera, CAMERA_PROJECTION, Pperspective) == Pperspective)
	{
		c.projection = SPK_PERSPECTIVE;
		c.horizontalFov = float(GetFloat(camera, CAMERAOBJECT_FOV, 0.93));
	}
	else
	{
		// Every parallel projection is defined by the axes of the camera. At zoom 1 the frame
		// is 1024 units wide.
		c.projection = SPK_ORTHOGRAPHIC;
		c.horizontalFov = float(1024.0 / maxon::Max(GetFloat(camera, CAMERA_ZOOM, 1.0), 1e-6));
	}
	// Film offsets are fractions of the frame; positive Y moves the picture up.
	c.shift[0] = float(2.0 * GetFloat(camera, CAMERAOBJECT_FILM_OFFSET_X, 0.0));
	c.shift[1] = float(-2.0 * GetFloat(camera, CAMERAOBJECT_FILM_OFFSET_Y, 0.0));
	if (_cameraOptions.depthOfField)
	{
		// Focal length in millimetres; a document unit is taken as a centimetre.
		const Float focal = GetFloat(camera, CAMERA_FOCUS, 36.0);
		c.lensRadius = float(_cameraOptions.lensRadius > 0.0 ? _cameraOptions.lensRadius : 0.05 * focal / maxon::Max(_cameraOptions.fStop, 0.01));
		c.bladeCount = UInt32(maxon::Max(_cameraOptions.blades, Int32(0)));
		c.bladeRotation = float(_cameraOptions.bladeRotation);
		c.apertureAspect = float(_cameraOptions.apertureAspect);
		c.autoFocus = _cameraOptions.autoFocus ? 1u : 0u;
		c.apertureTexture = _materials.GetPicture(_cameraOptions.apertureImage, true, SPK_WRAP_BLACK) iferr_return;
	}
	c.distortion = float(_cameraOptions.distortion);
	return c;
}

// The fog of an Octane environment: an even ball around the camera.
maxon::Result<void> SceneSync::AddFog()
{
	iferr_scope;
	const BaseObject* camera = FindCamera(_doc, _view);
	if (!_hasOctaneDaylight || _octaneDaylight.fogRadius <= 0.0 || !camera)
		return maxon::OK;
	Bool extract = false;
	Geometry* geometry = Touch(0x666f67ull, 1, extract) iferr_return;
	if (geometry->id == SPK_NONE)
	{
		constexpr Int32 kSize = 24;
		maxon::BaseArray<float> density;
		density.Resize(kSize * kSize * kSize) iferr_return;
		auto along = [&](Int32 i) { return (i + 0.5) / kSize * 2.0 - 1.0; };
		for (Int32 i = 0; i < density.GetCount(); ++i)
			density[i] = Vector(along(i % kSize), along(i / kSize % kSize), along(i / (kSize * kSize))).GetSquaredLength() < 1.0 ? 1.0f : 0.0f;
		spkVolumeDesc desc = {};
		desc.density = density.GetFirst();
		desc.sizeX = desc.sizeY = desc.sizeZ = UInt32(kSize);
		Check(spkCreateVolume(_engine, &desc, &geometry->id)) iferr_return;
		_stats.changed = true;
	}
	MaterialBuild build;
	StorePositive(_octaneDaylight.fogAlbedo, 1.0, build.values.baseColor);
	build.values.volumeDensity = float(_octaneDaylight.fogDensity);
	const UInt32 material = _materials.AddBuild(std::move(build)) iferr_return;
	const UInt32 slot = AddMaterialSlot(material) iferr_return;
	const Float edge = 2.0 * _octaneDaylight.fogRadius;
	Matrix m;
	m.sqmat.v1 = Vector(edge, 0, 0);
	m.sqmat.v2 = Vector(0, edge, 0);
	m.sqmat.v3 = Vector(0, 0, edge);
	m.off = camera->GetMg().off - Vector(0.5 * edge);
	const Binding none;
	Context context;
	context.binding = &none;
	return AddInstance(geometry->id, m, slot, context, SPK_VISIBLE_ALL);
}

maxon::Result<void> SceneSync::SendCamera()
{
	iferr_scope;
	BaseObject* camera = FindCamera(_doc, _view);
	if (!camera)
		return maxon::IllegalStateError(MAXON_SOURCE_LOCATION, "The document has no render camera."_s);
	_cameraOptions = CameraOptions();
	ReadOctaneCamera(camera, _cameraOptions);
	ReadCameraTag(camera, _colors, _cameraOptions);
	// A look composes with the document imager, including its response and gamma.
	if (_options.look)
	{
		auto& post = _cameraOptions.post;
		post.exposure *= float(Pow(2.0, _options.lookEV));
		post.contrast *= float(_options.lookContrast);
		// The engine divides by white and normalizes the gains to unit
		// luminance. Undo that normalization so tint can also darken a channel.
		const Vector tint = _colors.ToLinear(_options.lookTint);
		const Vector luma(0.2126390, 0.7151687, 0.0721923);
		Vector gains, tinted;
		for (Int32 k = 0; k < 3; ++k)
		{
			gains[k] = 1.0 / maxon::Max(Float(post.whiteBalance[k]), 1e-3);
			tinted[k] = gains[k] * maxon::Max(tint[k], 0.0);
			post.whiteBalance[k] = float(1.0 / maxon::Max(tinted[k], 1e-12));
		}
		post.exposure *= float(Dot(luma, tinted) / Dot(luma, gains));
	}
	if (_cameraOptions.lut != _lutName)
	{
		_lutName = _cameraOptions.lut;
		iferr (ReadCubeLut(_lutName, _lut, _lutSize))
		{
			GePrint(FormatString("Octa: @", err));
			_lut.Flush();
			_lutSize = 0;
		}
	}
	const spkCamera c = ReadCamera(camera) iferr_return;
	_camera = c;
	const UInt64 hash = HashBytes(&c, SIZEOF(c));
	if (hash != _sentCamera && !(_options.holdCamera && _sentCamera != 0))
	{
		Check(spkSetCamera(_engine, &c)) iferr_return;
		_sentCamera = hash;
		_sentMotion = 0;
		_stats.changed = _stats.camera = true;
	}
	return maxon::OK;
}

// Evaluates the document at the remaining shutter keys and restores its time afterwards.
maxon::Result<void> SceneSync::ReadMotion(Bool& changed)
{
	iferr_scope;
	const BaseTime now = _doc->GetTime();
	const Int32 keys = maxon::ClampValue(_options.motionKeys, Int32(2), Int32(16));
	_motionTransforms.Flush();
	_motionCameras.Flush();
	_motionValid = true;
	finally
	{
		_motionKey = 0;
		_doc->SetTime(now);
		_doc->ExecutePasses(_thread, true, true, true, BUILDFLAGS::EXTERNALRENDERER);
	};
	for (_motionKey = 1; _motionKey < keys && _motionValid; ++_motionKey)
	{
		const Float offset = _options.shutter * _motionKey / Float(keys - 1) / Float(_doc->GetFps());
		_doc->SetTime(BaseTime(now.Get() + offset));
		_doc->ExecutePasses(_thread, true, true, true, BUILDFLAGS::EXTERNALRENDERER);
		_motionCursor = 0;
		WalkDocument() iferr_return;
		_motionValid &= _motionCursor == _instances.GetCount();
		if (BaseObject* camera = FindCamera(_doc, _view))
		{
			const spkCamera c = ReadCamera(camera) iferr_return;
			_motionCameras.Append(c) iferr_return;
		}
	}
	if (!_motionValid)
	{
		GePrint("Octa: objects appear or disappear within the shutter; this frame has no motion blur"_s);
		return maxon::OK;
	}
	for (auto& entry : _geometries)
	{
		Geometry& geometry = *entry.GetValue();
		if (geometry.used && geometry.moving)
		{
			Check(spkSetGeometryMotion(_engine, geometry.id, geometry.motionPositions.GetFirst(), nullptr, UInt32(keys))) iferr_return;
		}
	}
	Check(spkSetInstanceMotion(_engine, _motionTransforms.GetFirst(), UInt32(keys))) iferr_return;
	Check(spkSetCameraMotion(_engine, _motionCameras.GetFirst(), UInt32(_motionCameras.GetCount() + 1))) iferr_return;
	changed = true;
	return maxon::OK;
}

} // namespace spektra
