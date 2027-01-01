// Opens Octane scenes (.orbx, .ocs) as Cinema 4D documents. Octane works in metres and a
// right-handed space, so positions are multiplied by (100, 100, -100).
#include "octane_import.h"

#include "c4d_symbols.h"
#include "engine_loader.h"
#include "node_materials.h"
#include "plugin_ids.h"
#include "render_options.h"
#include "tspektracamera.h"
#include "tspektraobject.h"
#include "vpspektra.h"

#include "customgui_bitmapbutton.h"
#include "lib_instanceobject.h"

#include "spektra/spektra_octane.h"

namespace spektra
{

namespace
{

constexpr Float kScale = 100.0;

maxon::String ToString(const char* text) { return text ? String(text, STRINGENCODING::UTF8) : String(); }

Vector ToPoint(const float* p) { return Vector(p[0] * kScale, p[1] * kScale, -p[2] * kScale); }
Vector ToDirection(const float* p) { return Vector(p[0], p[1], -p[2]); }

// S * M * S^-1 with S = scale(100, 100, -100).
Matrix ToMatrix(const float (&t)[12])
{
	Matrix m;
	m.sqmat.v1 = Vector(t[0], t[4], -t[8]);
	m.sqmat.v2 = Vector(t[1], t[5], -t[9]);
	m.sqmat.v3 = Vector(-t[2], -t[6], t[10]);
	m.off = Vector(t[3] * kScale, t[7] * kScale, -t[11] * kScale);
	return m;
}

class Importer
{
public:
	Importer(spkOctaneScene scene, BaseDocument* doc, const Filename& file, SCENEFILTER flags) : _scene(scene), _doc(doc), _file(file), _flags(flags) { }

	maxon::Result<void> Run()
	{
		iferr_scope;
		_colors.Init(_doc);
		spkOctaneInfo info;
		Check(spkOctaneGetInfo(_scene, &info)) iferr_return;
		for (UInt32 i = 0; i < info.imageCount; ++i)
		{
			AddImage(i) iferr_return;
		}
		if (_flags & SCENEFILTER::MATERIALS)
		{
			for (UInt32 i = 0; i < info.materialCount; ++i)
			{
				ReadMaterial(i) iferr_return;
			}
			AddMaterials(info) iferr_return;
		}
		if (_flags & SCENEFILTER::OBJECTS)
		{
			AddObjects(info) iferr_return;
			spkOctaneView view;
			Check(spkOctaneGetView(_scene, &view)) iferr_return;
			AddCamera(view) iferr_return;
			AddEnvironment(view) iferr_return;
			// Merging must not change the settings of the open document.
			if (!(_flags & SCENEFILTER::MERGESCENE))
			{
				AddSettings(view) iferr_return;
			}
		}
		Check(spkOctaneGetInfo(_scene, &info)) iferr_return;
		for (UInt32 i = 0; i < info.warningCount; ++i)
			GePrint(FormatString("Octa: @: @", _file.GetFileString(), ToString(spkOctaneGetWarning(_scene, i))));
		return maxon::OK;
	}

private:
	// Pictures of a package are unpacked next to it, or into the user folder when that fails.
	maxon::Result<void> AddImage(UInt32 index)
	{
		iferr_scope;
		spkOctaneImage image;
		Check(spkOctaneGetImage(_scene, index, &image)) iferr_return;
		const maxon::String name = ToString(image.name);
		Filename path = _file.GetDirectory();
		Int start = 0;
		// Only plain names below the folder: a package must not write anywhere else.
		for (Int i = 0; i <= name.GetLength(); ++i)
			if (i == name.GetLength() || name[i] == '/' || name[i] == '\\')
			{
				const maxon::String part = name.GetPart(start, i - start);
				start = i + 1;
				if (part.IsEmpty() || part == "."_s || part == ".."_s || part.Find(':', nullptr))
					continue;
				path += Filename(part);
			}
		if (!GeFExist(path))
		{
			Filename folder = _file.GetDirectory() + Filename(_file.GetFileString() + "_textures");
			if (!GeFExist(folder, true) && !GeFCreateDir(folder))
			{
				folder = GetUserPath("textures", "spektra_textures");
				GeFCreateDir(folder);
			}
			path = folder + path.GetFile();
			AutoAlloc<BaseFile> file;
			if (!file || !file->Open(path, FILEOPEN::WRITE, FILEDIALOG::NONE) || !file->WriteBytes(image.bytes, Int(image.size)))
				GePrint(FormatString("Octa: cannot write @", path.GetString()));
		}
		_files.Append(path) iferr_return;
		return _pictures.Record(path, image.linear != 0, spkWrapMode(image.wrap));
	}

	maxon::Result<void> ReadMaterial(UInt32 index)
	{
		iferr_scope;
		MaterialBuild& build = _builds.Append() iferr_return;
		const char* name = nullptr;
		Check(spkOctaneGetMaterial(_scene, index, &build.values, &name)) iferr_return;
		if (const spkGraph* graph = build.values.graph)
		{
			for (UInt32 i = 0; i < graph->nodeCount; ++i)
			{
				spkNode& node = build.nodes.Append(graph->nodes[i]) iferr_return;
				maxon::BaseArray<float>& stops = build.stops.Append() iferr_return;
				if (node.type == SPK_NODE_GRADIENT)
				{
					stops.CopyFrom(maxon::Block<const float>(node.stops, Int(node.stopCount) * 4)) iferr_return;
				}
				// Lengths follow the document units.
				if (node.type == SPK_NODE_DIRT)
					node.inputs[0].value[0] *= float(kScale);
				else if (node.type == SPK_NODE_CURVATURE)
					node.inputs[1].value[0] *= kScale;
				else if ((node.type == SPK_NODE_NOISE || node.type == SPK_NODE_C4D_NOISE || node.type == SPK_NODE_VORONOI) && node.space != 2)
					for (float& v : node.inputs[0].value)
						v /= float(kScale);
				else if (node.type == SPK_NODE_FALLOFF)
					node.inputs[3].value[2] = -node.inputs[3].value[2];
			}
			for (UInt32 i = 0; i < graph->linkCount; ++i)
			{
				build.links.Append(graph->links[i]) iferr_return;
				if (graph->links[i].pin == SPK_PIN_BUMP)
					build.values.normalScale *= float(kScale);
			}
			build.values.graph = nullptr;
		}
		build.values.transmissionDepth *= float(kScale);
		for (float& v : build.values.mediumRadius)
			v *= float(kScale);
		spkOctaneDisplacement d;
		Check(spkOctaneGetDisplacement(_scene, index, &d)) iferr_return;
		if (Int(d.image) < _files.GetCount())
		{
			spkOctaneImage image;
			Check(spkOctaneGetImage(_scene, d.image, &image)) iferr_return;
			Displacement& target = build.displacement;
			target.picture = _files[d.image];
			target.linear = image.linear != 0;
			target.key = 1;
			spkDisplacement& v = target.values;
			v.wrap = spkWrapMode(image.wrap);
			v.rotation = d.rotation;
			v.invert = d.invert;
			v.height3d = d.height * float(kScale);
			v.midLevel = d.midLevel;
			v.levelOfDetail = d.levelOfDetail;
			for (Int32 k = 0; k < 2; ++k)
			{
				v.scale[k] = d.scale[k];
				v.offset[k] = d.offset[k];
			}
		}
		_names.Append(ToString(name)) iferr_return;
		return maxon::OK;
	}

	// Only materials that objects use; the inputs of mixes live inside the graph of the mix.
	maxon::Result<void> AddMaterials(const spkOctaneInfo& info)
	{
		iferr_scope;
		const spkOctaneInstance* instances = nullptr;
		const UInt32* table = nullptr;
		UInt32 tableCount = 0;
		Check(spkOctaneGetInstances(_scene, &instances, &table, &tableCount)) iferr_return;
		_materials.Resize(Int(info.materialCount)) iferr_return;
		for (UInt32 i = 0; i < tableCount; ++i)
			_materials[table[i]] = reinterpret_cast<BaseMaterial*>(1);
		BaseMaterial* last = nullptr;
		for (Int i = 0; i < _materials.GetCount(); ++i)
		{
			if (!_materials[i])
				continue;
			BaseMaterial* material = BaseMaterial::Alloc(Mmaterial);
			_materials[i] = material;
			if (!material)
				return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
			material->SetName(_names[i]);
			_doc->InsertMaterial(material, last);
			last = material;
			WriteNodeMaterial(material, _pictures, _colors, _builds[i], [this](UInt32 index) { return Int(index) < _builds.GetCount() ? &_builds[index] : nullptr; }) iferr_return;
		}
		return maxon::OK;
	}

	maxon::Result<void> Assign(BaseObject* op, UInt32 material, const maxon::String& selection)
	{
		if (Int(material) >= _materials.GetCount() || !_materials[material])
			return maxon::OK;
		TextureTag* tag = static_cast<TextureTag*>(op->MakeTag(Ttexture, op->GetLastTag()));
		if (!tag)
			return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
		tag->SetMaterial(_materials[material]);
		tag->SetParameter(CreateDescID(DescLevel(TEXTURETAG_PROJECTION)), GeData(TEXTURETAG_PROJECTION_UVW), DESCFLAGS_SET::NONE);
		if (!selection.IsEmpty())
			tag->SetParameter(CreateDescID(DescLevel(TEXTURETAG_RESTRICTION)), GeData(selection), DESCFLAGS_SET::NONE);
		return maxon::OK;
	}

	maxon::Result<BaseObject*> CreateObject(const spkOctaneInstance& instance, const UInt32* table)
	{
		iferr_scope;
		spkMeshDesc mesh;
		const char* name = nullptr;
		Check(spkOctaneGetMesh(_scene, instance.mesh, &mesh, &name)) iferr_return;
		if (mesh.vertexCount > UInt32(LIMIT<Int32>::MAX) || mesh.triangleCount > UInt32(LIMIT<Int32>::MAX))
			return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
		PolygonObject* op = PolygonObject::Alloc(Int32(mesh.vertexCount), Int32(mesh.triangleCount));
		if (!op)
			return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
		Bool success = false;
		finally
		{
			if (!success)
				PolygonObject::Free(op);
		};
		op->SetName(ToString(name));
		Vector* points = op->GetPointW();
		for (UInt32 i = 0; i < mesh.vertexCount; ++i)
			points[i] = ToPoint(mesh.positions + Int(i) * 3);
		CPolygon* polygons = op->GetPolygonW();
		// Mirroring turns the triangles over; swapping two corners keeps their front.
		for (UInt32 i = 0; i < mesh.triangleCount; ++i)
		{
			const UInt32* t = mesh.indices + Int(i) * 3;
			polygons[i] = CPolygon(Int32(t[0]), Int32(t[2]), Int32(t[1]));
		}
		if (mesh.normals)
		{
			NormalTag* tag = static_cast<NormalTag*>(op->MakeVariableTag(Tnormal, Int32(mesh.triangleCount)));
			BaseTag* phong = op->MakeTag(Tphong);
			if (!tag || !phong)
				return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
			NormalHandle handle = tag->GetDataAddressW();
			for (UInt32 i = 0; i < mesh.triangleCount; ++i)
			{
				const float* n = mesh.normals + Int(i) * 9;
				NormalStruct s;
				s.a = ToDirection(n);
				s.b = ToDirection(n + 6);
				s.c = s.d = ToDirection(n + 3);
				NormalTag::Set(handle, Int32(i), s);
			}
		}
		if (mesh.uvs)
		{
			UVWTag* tag = static_cast<UVWTag*>(op->MakeVariableTag(Tuvw, Int32(mesh.triangleCount)));
			if (!tag)
				return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
			UVWHandle handle = tag->GetDataAddressW();
			for (UInt32 i = 0; i < mesh.triangleCount; ++i)
			{
				const float* uv = mesh.uvs + Int(i) * 6;
				const Vector a(uv[0], uv[1], 0), b(uv[4], uv[5], 0), c(uv[2], uv[3], 0);
				UVWTag::Set(handle, Int32(i), UVWStruct(a, b, c, c));
			}
		}
		UInt32 slots = 1;
		for (UInt32 i = 0; mesh.materialSlots && i < mesh.triangleCount; ++i)
			slots = maxon::Max(slots, mesh.materialSlots[i] + 1);
		if (slots == 1)
		{
			Assign(op, table[instance.materialOffset], maxon::String()) iferr_return;
		}
		else
		{
			maxon::BaseArray<BaseSelect*> selections;
			for (UInt32 slot = 0; slot < slots; ++slot)
			{
				const maxon::String selection = FormatString("slot@", slot);
				SelectionTag* tag = static_cast<SelectionTag*>(op->MakeTag(Tpolygonselection, op->GetLastTag()));
				if (!tag)
					return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
				tag->SetName(selection);
				selections.Append(tag->GetWritableBaseSelect()) iferr_return;
				Assign(op, table[instance.materialOffset + slot], selection) iferr_return;
			}
			for (UInt32 i = 0; i < mesh.triangleCount; ++i)
				selections[mesh.materialSlots[i]]->Select(Int32(i));
		}
		op->Message(MSG_UPDATE);
		success = true;
		return static_cast<BaseObject*>(op);
	}

	maxon::Result<void> AddObjects(const spkOctaneInfo& info)
	{
		iferr_scope;
		const spkOctaneInstance* instances = nullptr;
		const UInt32* table = nullptr;
		UInt32 tableCount = 0;
		Check(spkOctaneGetInstances(_scene, &instances, &table, &tableCount)) iferr_return;
		maxon::HashMap<UInt64, BaseObject*> known;
		BaseObject* last = nullptr;
		for (UInt32 i = 0; i < info.instanceCount; ++i)
		{
			const UInt64 key = UInt64(instances[i].mesh) << 32 | instances[i].materialOffset;
			BaseObject* op = nullptr;
			if (const auto* original = known.Find(key))
			{
				op = BaseObject::Alloc(Oinstance);
				if (!op)
					return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
				op->SetName(original->GetValue()->GetName());
				static_cast<InstanceObject*>(op)->SetReferenceObject(original->GetValue()) iferr_return;
				op->SetParameter(CreateDescID(DescLevel(INSTANCEOBJECT_RENDERINSTANCE_MODE)), GeData(INSTANCEOBJECT_RENDERINSTANCE_MODE_SINGLEINSTANCE), DESCFLAGS_SET::NONE);
			}
			else
			{
				op = CreateObject(instances[i], table) iferr_return;
				known.Insert(key, op) iferr_return;
			}
			_doc->InsertObject(op, nullptr, last);
			op->SetMg(ToMatrix(instances[i].transform));
			if (instances[i].hidden)
			{
				BaseTag* tag = op->MakeTag(ID_SPEKTRA_OBJECT_TAG);
				if (!tag)
					return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
				tag->SetParameter(CreateDescID(DescLevel(SPEKTRA_OBJECT_CAMERA)), GeData((instances[i].hidden & SPK_VISIBLE_CAMERA) == 0), DESCFLAGS_SET::NONE);
				tag->SetParameter(CreateDescID(DescLevel(SPEKTRA_OBJECT_SHADOW)), GeData((instances[i].hidden & SPK_VISIBLE_SHADOW) == 0), DESCFLAGS_SET::NONE);
			}
			last = op;
		}
		return maxon::OK;
	}

	maxon::Result<void> AddCamera(const spkOctaneView& view)
	{
		iferr_scope;
		if (!view.hasCamera)
			return maxon::OK;
		const spkCamera& c = view.camera;
		BaseObject* camera = BaseObject::Alloc(Ocamera);
		if (!camera)
			return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
		camera->SetName("Octane Camera"_s);
		_doc->InsertObject(camera, nullptr, nullptr);
		Matrix m;
		m.off = ToPoint(c.position);
		m.sqmat.v2 = !ToDirection(c.up);
		m.sqmat.v3 = !ToDirection(c.forward);
		m.sqmat.v1 = Cross(m.sqmat.v2, m.sqmat.v3);
		camera->SetMg(m);
		auto set = [camera](Int32 id, const GeData& value) { camera->SetParameter(CreateDescID(DescLevel(id)), value, DESCFLAGS_SET::NONE); };
		if (c.projection == SPK_ORTHOGRAPHIC)
		{
			set(CAMERA_PROJECTION, GeData(Pparallel));
			set(CAMERA_ZOOM, GeData(1024.0 / maxon::Max(Float(c.horizontalFov) * kScale, 1e-6)));
		}
		else
			set(CAMERAOBJECT_FOV, GeData(Float(c.horizontalFov)));
		set(CAMERAOBJECT_TARGETDISTANCE, GeData(Float(c.focusDistance) * kScale));
		set(CAMERAOBJECT_FILM_OFFSET_X, GeData(Float(c.shift[0]) * 0.5));
		set(CAMERAOBJECT_FILM_OFFSET_Y, GeData(Float(c.shift[1]) * -0.5));
		BaseTag* tag = camera->MakeTag(ID_SPEKTRA_CAMERA_TAG);
		if (!tag)
			return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
		auto option = [tag](Int32 id, const GeData& value) { tag->SetParameter(CreateDescID(DescLevel(id)), value, DESCFLAGS_SET::NONE); };
		const Float focal = GetFloat(camera, CAMERA_FOCUS, 36.0);
		option(SPEKTRA_CAMERA_DOF, GeData(c.lensRadius > 0.0f));
		if (c.lensRadius > 0.0f)
			option(SPEKTRA_CAMERA_FSTOP, GeData(0.05 * focal / (c.lensRadius * kScale)));
		option(SPEKTRA_CAMERA_BLADES, GeData(Int32(c.bladeCount)));
		option(SPEKTRA_CAMERA_BLADE_ROTATION, GeData(Float(c.bladeRotation)));
		option(SPEKTRA_CAMERA_APERTURE_ASPECT, GeData(Float(c.apertureAspect)));
		option(SPEKTRA_CAMERA_IMAGER, GeData(true));
		option(SPEKTRA_CAMERA_EXPOSURE, GeData(Float(view.post.exposure)));
		option(SPEKTRA_CAMERA_HIGHLIGHTS, GeData(Float(view.post.highlightCompression)));
		option(SPEKTRA_CAMERA_SATURATION, GeData(Float(view.post.saturation)));
		option(SPEKTRA_CAMERA_VIGNETTING, GeData(Float(view.post.vignetting)));
		option(SPEKTRA_CAMERA_WHITE, GeData(_colors.FromLinear(Vector(view.post.whiteBalance[0], view.post.whiteBalance[1], view.post.whiteBalance[2]))));
		option(SPEKTRA_CAMERA_FILM, GeData(Int32(view.post.film)));
		option(SPEKTRA_CAMERA_FILM_EXPOSURE, GeData(Float(view.post.filmExposure)));
		option(SPEKTRA_CAMERA_FILM_GAMMA, GeData(Float(view.post.filmGamma)));
		option(SPEKTRA_CAMERA_TO_WHITE, GeData(Float(view.post.saturateToWhite)));
		option(SPEKTRA_CAMERA_BLOOM, GeData(Float(view.post.bloom)));
		option(SPEKTRA_CAMERA_GLOW, GeData(Float(view.post.glow)));
		option(SPEKTRA_CAMERA_VEIL, GeData(Float(view.post.veil)));
		option(SPEKTRA_CAMERA_GLARE, GeData(Float(view.post.glare)));
		option(SPEKTRA_CAMERA_GLARE_RAYS, GeData(Int32(view.post.glareRays)));
		option(SPEKTRA_CAMERA_GLARE_ANGLE, GeData(Float(view.post.glareAngle)));
		if (BaseDraw* draw = _doc->GetRenderBaseDraw())
			draw->SetSceneCamera(camera);
		return maxon::OK;
	}

	maxon::Result<void> AddEnvironment(const spkOctaneView& view)
	{
		iferr_scope;
		if (view.hasDaylight || Int(view.environmentImage) >= _files.GetCount())
			return maxon::OK;
		BaseObject* sky = BaseObject::Alloc(Osky);
		BaseMaterial* material = BaseMaterial::Alloc(Mmaterial);
		BaseShader* shader = BaseShader::Alloc(Xbitmap);
		if (!sky || !material || !shader)
		{
			BaseObject::Free(sky);
			BaseMaterial::Free(material);
			BaseShader::Free(shader);
			return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
		}
		_doc->InsertObject(sky, nullptr, nullptr);
		_doc->InsertMaterial(material);
		material->SetName("Environment"_s);
		material->InsertShader(shader);
		shader->SetParameter(CreateDescID(DescLevel(BITMAPSHADER_FILENAME)), GeData(_files[view.environmentImage]), DESCFLAGS_SET::NONE);
		auto set = [material](Int32 id, const GeData& value) { material->SetParameter(CreateDescID(DescLevel(id)), value, DESCFLAGS_SET::NONE); };
		set(MATERIAL_USE_COLOR, GeData(false));
		set(MATERIAL_USE_REFLECTION, GeData(false));
		set(MATERIAL_USE_LUMINANCE, GeData(true));
		set(MATERIAL_LUMINANCE_BRIGHTNESS, GeData(Float(view.environmentColor[0])));
		BaseLink* link = BaseLink::Alloc();
		if (!link)
			return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
		link->SetLink(shader);
		set(MATERIAL_LUMINANCE_SHADER, GeData(link));
		BaseLink::Free(link);
		TextureTag* tag = static_cast<TextureTag*>(sky->MakeTag(Ttexture));
		if (!tag)
			return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
		tag->SetMaterial(material);
		sky->SetRelRot(Vector(-Float(view.environmentRotation), 0, 0));
		return maxon::OK;
	}

	maxon::Result<void> AddSettings(const spkOctaneView& view)
	{
		iferr_scope;
		RenderData* data = _doc->GetActiveRenderData();
		if (!data)
			return maxon::OK;
		auto set = [data](Int32 id, const GeData& value) { data->SetParameter(CreateDescID(DescLevel(id)), value, DESCFLAGS_SET::NONE); };
		set(RDATA_XRES, GeData(Float(view.width)));
		set(RDATA_YRES, GeData(Float(view.height)));
		set(RDATA_FILMASPECT, GeData(Float(view.width) / Float(view.height)));
		set(RDATA_RENDERENGINE, GeData(ID_SPEKTRA_RENDERER));
		BaseVideoPost* post = BaseVideoPost::Alloc(ID_SPEKTRA_RENDERER);
		if (!post)
			return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
		data->InsertVideoPostLast(post);
		BaseContainer& options = post->GetDataInstanceRef();
		options.SetInt32(VP_SPEKTRA_SAMPLES, Int32(maxon::Min(view.samples, UInt32(1000000))));
		options.SetInt32(VP_SPEKTRA_DEPTH, Int32(view.maxDepth));
		if (view.hasDaylight)
		{
			options.SetInt32(VP_SPEKTRA_ENVIRONMENT_MODE, VP_SPEKTRA_ENVIRONMENT_MODE_DAYLIGHT);
			options.SetFloat(VP_SPEKTRA_ENVIRONMENT_POWER, view.daylight.power);
			options.SetFloat(VP_SPEKTRA_TURBIDITY, view.daylight.turbidity);
			options.SetVector(VP_SPEKTRA_SUN_DIRECTION, ToDirection(view.daylight.sunDirection));
			options.SetFloat(VP_SPEKTRA_SUN_POWER, view.daylight.sunIntensity);
		}
		else
		{
			const Vector color(view.environmentColor[0], view.environmentColor[1], view.environmentColor[2]);
			const Float peak = maxon::Max(color.GetMax(), 1e-9);
			options.SetVector(VP_SPEKTRA_ENVIRONMENT_COLOR, _colors.FromLinear(color / peak));
			options.SetFloat(VP_SPEKTRA_ENVIRONMENT_POWER, peak);
		}
		return maxon::OK;
	}

	spkOctaneScene _scene;
	BaseDocument* _doc;
	Filename _file;
	SCENEFILTER _flags;
	ColorSpace _colors;
	MaterialSync _pictures = MaterialSync(nullptr);
	maxon::BaseArray<Filename> _files;
	maxon::BaseArray<MaterialBuild> _builds;            // by scene index
	maxon::BaseArray<maxon::String> _names;
	maxon::BaseArray<BaseMaterial*> _materials;         // null when no object uses it
};

class OctaneLoader : public SceneLoaderData
{
	INSTANCEOF(OctaneLoader, SceneLoaderData)

public:
	static NodeData* Alloc() { return NewObjClear(OctaneLoader); }

	virtual Bool Identify(BaseSceneLoader* node, const Filename& name, UChar* probe, Int32 size) override
	{
		if (size < 8)
			return false;
		// Packages start with 0e 02 "OX", scenes with an XML element.
		if (probe[0] == 0x0E && probe[1] == 0x02 && probe[2] == 'O' && probe[3] == 'X')
			return true;
		if (!name.CheckSuffix("ocs"_s))
			return false;
		for (Int32 i = 0; i + 5 <= size; ++i)
			if (probe[i] == '<' && probe[i + 1] == 'O' && probe[i + 2] == 'C' && probe[i + 3] == 'S' && probe[i + 4] == '2')
				return true;
		return false;
	}

	virtual FILEERROR Load(BaseSceneLoader* node, const Filename& name, BaseDocument* doc, SCENEFILTER flags, maxon::String* error, BaseThread* bt) override
	{
		iferr_scope_handler
		{
			if (error)
				*error = err.GetMessage();
			GePrint(FormatString("Octa: @", err));
			return FILEERROR::UNKNOWN_VALUE;
		};
		if (!IsEngineLoaded())
		{
			if (error)
				*error = "spektra_engine.dll is not loaded."_s;
			return FILEERROR::UNKNOWN_VALUE;
		}
		const maxon::String path = name.GetString();
		maxon::BaseArray<Char> text = path.GetCString() iferr_return;
		text.Append(0) iferr_return;
		spkOctaneScene scene = nullptr;
		Check(spkOctaneOpen(text.GetFirst(), &scene)) iferr_return;
		finally { spkOctaneClose(scene); };
		SelectTarget(scene, flags) iferr_return;
		Importer importer(scene, doc, name, flags);
		importer.Run() iferr_return;
		return FILEERROR::NONE;
	}

private:
	// A package may hold several render targets. The user chooses when a dialog is allowed;
	// otherwise the world container may name one, or the first path traced target is taken.
	static maxon::Result<void> SelectTarget(spkOctaneScene scene, SCENEFILTER flags)
	{
		iferr_scope;
		spkOctaneInfo info;
		Check(spkOctaneGetInfo(scene, &info)) iferr_return;
		const UInt32 count = info.targetCount;
		maxon::String wanted;
		if (const BaseContainer* world = GetWorldPluginData(ID_SPEKTRA_OCTANE_LOADER))
			wanted = world->GetString(1000);
		UInt32 best = 0;
		Int32 bestScore = -1;
		BaseContainer menu;
		for (UInt32 target = 0; target < count; ++target)
		{
			Check(spkOctaneSelectTarget(scene, target)) iferr_return;
			Check(spkOctaneGetInfo(scene, &info)) iferr_return;
			spkOctaneView view;
			Check(spkOctaneGetView(scene, &view)) iferr_return;
			const maxon::String name = ToString(spkOctaneGetTargetName(scene, target));
			if (info.instanceCount > 0)
				menu.SetString(FIRST_POPUP_ID + Int32(target), name);
			const Int32 score = info.instanceCount == 0 ? 0 : name == wanted ? 4 : view.kernel == SPK_OCTANE_KERNEL_PATH_TRACING ? 3
				: view.kernel == SPK_OCTANE_KERNEL_INFO ? 1 : 2;
			if (score > bestScore)
			{
				best = target;
				bestScore = score;
			}
		}
		if ((flags & SCENEFILTER::DIALOGSALLOWED) && bestScore < 4 && menu.GetIndexId(1) != NOTOK)
		{
			const Int32 choice = ShowPopupMenu(nullptr, MOUSEPOS, MOUSEPOS, menu);
			if (choice >= FIRST_POPUP_ID && UInt32(choice - FIRST_POPUP_ID) < count)
				best = UInt32(choice - FIRST_POPUP_ID);
		}
		return Check(spkOctaneSelectTarget(scene, best));
	}
};

} // namespace
} // namespace spektra

Bool RegisterSpektraOctaneLoader()
{
	return RegisterSceneLoaderPlugin(ID_SPEKTRA_OCTANE_LOADER, GeLoadString(IDS_SPEKTRA_OCTANE), 0, spektra::OctaneLoader::Alloc, ""_s);
}
