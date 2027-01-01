// Saves documents as Octane packages. The scene is collected by the same walk that feeds the
// renderer, so generators, cloners and node materials arrive as they render. Octane works in
// metres and a right-handed space: positions are divided by (100, 100, -100).
#include "octane_export.h"

#include "c4d_symbols.h"
#include "engine_loader.h"
#include "node_materials.h"
#include "plugin_ids.h"
#include "render_options.h"

#include "spektra/spektra_octane.h"

namespace spektra
{

namespace
{

constexpr float kScale = 0.01f;

struct ExportMesh
{
	maxon::BaseArray<float> positions, normals, uvs;
	maxon::BaseArray<UInt32> indices, slots;
};

class Exporter
{
public:
	Exporter(BaseDocument* doc, spkEngine engine) : _doc(doc), _engine(engine), _sync(engine) { }

	maxon::Result<void> Save(const Filename& name)
	{
		iferr_scope;
		_options = ReadDocumentOptions(_doc);
		_sync.GetMaterials().KeepFiles();
		_sync.Sync(_doc, _doc->GetRenderBaseDraw(), _options.sync, nullptr) iferr_return;
		ReadMaterials() iferr_return;
		ReadInstances() iferr_return;
		ReadLights() iferr_return;
		ReadView() iferr_return;

		maxon::BaseArray<spkMaterial> materials;
		maxon::BaseArray<maxon::BaseArray<Char>> names;
		maxon::BaseArray<const char*> namePointers, meshNames;
		for (MaterialBuild& build : _materials)
		{
			build.values.graph = build.GetGraph();
			materials.Append(build.values) iferr_return;
		}
		auto text = [&names](const maxon::String& value) -> maxon::Result<void> {
			iferr_scope;
			maxon::BaseArray<Char> bytes = value.GetCString() iferr_return;
			bytes.Append(0) iferr_return;
			names.Append(std::move(bytes)) iferr_return;
			return maxon::OK;
		};
		for (const maxon::String& value : _materialNames)
		{
			text(value) iferr_return;
		}
		for (const maxon::String& value : _meshNames)
		{
			text(value) iferr_return;
		}
		for (Int i = 0; i < names.GetCount(); ++i)
		{
			(i < _materialNames.GetCount() ? namePointers : meshNames).Append(names[i].GetFirst()) iferr_return;
		}
		maxon::BaseArray<spkMeshDesc> meshes;
		for (const ExportMesh& m : _meshes)
		{
			spkMeshDesc desc = {};
			desc.positions = m.positions.GetFirst();
			desc.vertexCount = UInt32(m.positions.GetCount() / 3);
			desc.indices = m.indices.GetFirst();
			desc.triangleCount = UInt32(m.indices.GetCount() / 3);
			desc.normals = m.normals.GetFirst();
			desc.uvs = m.uvs.GetFirst();
			desc.materialSlots = m.slots.GetFirst();
			meshes.Append(desc) iferr_return;
		}
		maxon::BaseArray<spkOctaneDisplacement> displacements;
		for (const MaterialBuild& build : _materials)
		{
			spkOctaneDisplacement& d = displacements.Append() iferr_return;
			d = {};
			d.image = SPK_NONE;
			const spkDisplacement& v = build.displacement.values;
			if (!build.displacement.IsUsed() || !build.displacement.picture.IsPopulated() || v.levelOfDetail == 0)
				continue;
			d.image = AddImage(build.displacement.picture, build.displacement.linear, v.wrap) iferr_return;
			d.rotation = v.rotation;
			d.invert = v.invert;
			d.height = v.height3d * kScale;
			d.midLevel = v.midLevel;
			d.levelOfDetail = v.levelOfDetail;
			for (Int32 k = 0; k < 2; ++k)
			{
				d.scale[k] = v.scale[k];
				d.offset[k] = v.offset[k];
			}
		}
		maxon::BaseArray<spkOctaneImage> images;
		for (const ExportImage& image : _images)
		{
			images.Append(spkOctaneImage{ image.name.GetFirst(), image.bytes.GetFirst(), size_t(image.bytes.GetCount()), image.linear ? 1u : 0u, UInt32(image.wrap) }) iferr_return;
		}
		spkOctaneExport contents = {};
		contents.displacements = displacements.GetFirst();
		contents.materials = materials.GetFirst();
		contents.materialNames = namePointers.GetFirst();
		contents.materialCount = UInt32(materials.GetCount());
		contents.meshes = meshes.GetFirst();
		contents.meshNames = meshNames.GetFirst();
		contents.meshCount = UInt32(meshes.GetCount());
		contents.instances = _instances.GetFirst();
		contents.instanceCount = UInt32(_instances.GetCount());
		contents.materialTable = _table.GetFirst();
		contents.materialTableCount = UInt32(_table.GetCount());
		contents.images = images.GetFirst();
		contents.imageCount = UInt32(images.GetCount());
		contents.view = &_view;
		const maxon::String path = name.GetString();
		maxon::BaseArray<Char> file = path.GetCString() iferr_return;
		file.Append(0) iferr_return;
		Check(spkOctaneSave(file.GetFirst(), &contents)) iferr_return;
		for (const maxon::String& note : _notes)
			GePrint(FormatString("Octa: @: @", name.GetFileString(), note));
		return maxon::OK;
	}

private:
	struct ExportImage
	{
		maxon::BaseArray<Char> name;
		maxon::BaseArray<UChar> bytes;
		Bool linear = false;
		spkWrapMode wrap = SPK_WRAP_REPEAT;
		Filename source;
	};

	maxon::Result<void> Note(const maxon::String& text)
	{
		iferr_scope;
		for (const maxon::String& known : _notes)
			if (known == text)
				return maxon::OK;
		_notes.Append(text) iferr_return;
		return maxon::OK;
	}

	maxon::Result<UInt32> AddImage(const Filename& source, Bool linear, spkWrapMode wrap)
	{
		iferr_scope;
		for (Int i = 0; i < _images.GetCount(); ++i)
			if (_images[i].source == source && _images[i].linear == linear && _images[i].wrap == wrap)
				return UInt32(i);
		AutoAlloc<BaseFile> file;
		if (!file || !file->Open(source, FILEOPEN::READ, FILEDIALOG::NONE))
		{
			Note(FormatString("the picture @ cannot be read"_s, source.GetString())) iferr_return;
			return UInt32(SPK_NONE);
		}
		ExportImage image;
		image.source = source;
		image.linear = linear;
		image.wrap = wrap;
		image.bytes.Resize(Int(file->GetLength())) iferr_return;
		file->ReadBytes(image.bytes.GetFirst(), image.bytes.GetCount());
		// Pictures of the same name from different folders must not replace each other.
		const maxon::String text = FormatString("@_@", _images.GetCount(), source.GetFileString());
		image.name = text.GetCString() iferr_return;
		image.name.Append(0) iferr_return;
		_images.Append(std::move(image)) iferr_return;
		return UInt32(_images.GetCount() - 1);
	}

	maxon::Result<void> ReadMaterials()
	{
		iferr_scope;
		const MaterialSync& source = _sync.GetMaterials();
		for (Int i = 0; i < source.GetCount(); ++i)
		{
			MaterialBuild& build = _materials.Append() iferr_return;
			build.CopyFrom(source.GetBuild(UInt32(i))) iferr_return;
			BaseMaterial* material = source.GetSource(UInt32(i));
			_materialNames.Append(material ? material->GetName() : FormatString("Material @", i)) iferr_return;
			spkMaterial& m = build.values;
			// Kinds that this exporter cannot write become the closest ordinary material.
			if (m.kind != SPK_KIND_UNIVERSAL)
			{
				Note("hair, toon, clipping, portal and shadow catcher materials are written as Universal Materials"_s) iferr_return;
				m.kind = SPK_KIND_UNIVERSAL;
				m.diffuseRamp = m.specularRamp = m.mixFirst = m.mixSecond = SPK_NONE;
			}
			if (m.mixLayer != SPK_LAYER_NONE)
			{
				Note("layers are written as Mix Materials"_s) iferr_return;
				// Seen from the front these layers cover about this much.
				if (m.mixLayer != SPK_LAYER_OPAQUE)
					m.mixAmount *= 0.05f;
				m.mixLayer = SPK_LAYER_NONE;
			}
			m.transmissionDepth *= kScale;
			for (float& v : m.mediumRadius)
				v *= kScale;
			for (const spkPinLink& link : build.links)
				if (link.pin == SPK_PIN_BUMP)
					m.normalScale *= kScale;
			for (spkNode& node : build.nodes)
			{
				if (node.type == SPK_NODE_DIRT)
					node.inputs[0].value[0] *= kScale;
				else if (node.type == SPK_NODE_CURVATURE)
					node.inputs[1].value[0] /= kScale;
				else if ((node.type == SPK_NODE_NOISE || node.type == SPK_NODE_C4D_NOISE || node.type == SPK_NODE_VORONOI) && node.space != 2)
					for (float& v : node.inputs[0].value)
						v /= kScale;
				else if (node.type == SPK_NODE_FALLOFF)
					node.inputs[3].value[2] = -node.inputs[3].value[2];
				if (node.texture == SPK_NONE)
					continue;
				const MaterialSync::Picture* picture = source.GetFile(node.texture);
				node.texture = SPK_NONE;
				if (picture)
				{
					node.texture = AddImage(picture->name, picture->data, picture->wrap) iferr_return;
				}
				if (node.texture == SPK_NONE)
					node.type = SPK_NODE_CONSTANT;
			}
			for (const spkNode& node : build.nodes)
				if (node.type == SPK_NODE_TRIPLANAR || (node.type > SPK_NODE_RANDOM_COLOR && node.type < SPK_NODE_W_COORDINATE) || node.type == SPK_NODE_UV || node.type == SPK_NODE_OSL)
				{
					Note(FormatString("@: some of its texture nodes were replaced by grey", _materialNames[i])) iferr_return;
					break;
				}
		}
		return maxon::OK;
	}

	maxon::Result<void> ReadInstances()
	{
		iferr_scope;
		maxon::HashMap<UInt32, UInt32> known;           // engine geometry -> exported mesh
		_table.CopyFrom(_sync.GetMaterialTable()) iferr_return;
		Int skipped = 0;
		for (const spkInstance& source : _sync.GetInstances())
		{
			UInt32 mesh = SPK_NONE;
			if (const auto* entry = known.Find(source.geometry))
				mesh = entry->GetValue();
			else
			{
				spkMeshDesc desc;
				if (spkGetMesh(_engine, source.geometry, &desc) == SPK_OK)
				{
					mesh = UInt32(_meshes.GetCount());
					ReadMesh(desc) iferr_return;
					const Int name = Int(source.objectId) < _sync.GetInstanceNames().GetCount() ? Int(_sync.GetInstanceNames()[source.objectId]) : -1;
					_meshNames.Append(name >= 0 ? _sync.GetObjectNames()[name] : "Mesh"_s) iferr_return;
				}
				known.Insert(source.geometry, mesh) iferr_return;
			}
			if (mesh == SPK_NONE)
			{
				++skipped;
				continue;
			}
			spkOctaneInstance target = {};
			target.mesh = mesh;
			target.materialOffset = source.materialOffset;
			// S^-1 * M * S with S = scale(100, 100, -100).
			for (Int32 row = 0; row < 3; ++row)
				for (Int32 column = 0; column < 4; ++column)
				{
					const float flip = (row == 2) != (column == 2) ? -1.0f : 1.0f;
					target.transform[row * 4 + column] = source.transform[row * 4 + column] * (column == 3 ? kScale * (row == 2 ? -1.0f : 1.0f) : flip);
				}
			target.hidden = ~source.visibility & (SPK_VISIBLE_CAMERA | SPK_VISIBLE_SHADOW);
			if (!(source.visibility & SPK_VISIBLE_INDIRECT))
			{
				Note("objects hidden from reflections are visible there in the exported scene"_s) iferr_return;
			}
			_instances.Append(target) iferr_return;
		}
		if (skipped > 0)
		{
			Note(FormatString("@ curves or volumes were left out", skipped)) iferr_return;
		}
		return maxon::OK;
	}

	maxon::Result<void> ReadMesh(const spkMeshDesc& desc)
	{
		iferr_scope;
		ExportMesh& m = _meshes.Append() iferr_return;
		const Int corners = Int(desc.triangleCount) * 3;
		m.positions.Resize(Int(desc.vertexCount) * 3) iferr_return;
		for (Int i = 0; i < m.positions.GetCount(); ++i)
			m.positions[i] = desc.positions[i] * (i % 3 == 2 ? -kScale : kScale);
		m.indices.Resize(corners) iferr_return;
		if (desc.normals)
		{
			m.normals.Resize(corners * 3) iferr_return;
		}
		if (desc.uvs)
		{
			m.uvs.Resize(corners * 2) iferr_return;
		}
		// Mirroring turns the triangles over; swapping two corners keeps their front.
		constexpr Int kOrder[3] = { 0, 2, 1 };
		for (Int i = 0; i < corners; ++i)
		{
			const Int source = i / 3 * 3 + kOrder[i % 3];
			m.indices[i] = desc.indices[source];
			if (desc.normals)
				for (Int k = 0; k < 3; ++k)
					m.normals[i * 3 + k] = desc.normals[source * 3 + k] * (k == 2 ? -1.0f : 1.0f);
			if (desc.uvs)
				for (Int k = 0; k < 2; ++k)
					m.uvs[i * 2 + k] = desc.uvs[source * 2 + k];
		}
		if (desc.materialSlots)
		{
			m.slots.Append(maxon::Block<const UInt32>(desc.materialSlots, Int(desc.triangleCount))) iferr_return;
		}
		return maxon::OK;
	}

	// Octane has no lights without a surface. Points become small spheres of the same intensity.
	maxon::Result<void> ReadLights()
	{
		iferr_scope;
		constexpr Float kRadius = 0.01;
		UInt32 sphere = SPK_NONE;
		for (const spkLight& light : _sync.GetLights())
		{
			if (light.type == SPK_LIGHT_DISTANT)
			{
				if (!_sync.GetEnvironment().isDaylight)
				{
					Note("infinite lights are only exported together with a daylight environment"_s) iferr_return;
				}
				continue;
			}
			if (light.type == SPK_LIGHT_SPOT || light.iesTexture != SPK_NONE)
			{
				Note("spot and photometric lights shine in all directions in the exported scene"_s) iferr_return;
			}
			if (sphere == SPK_NONE)
			{
				sphere = UInt32(_meshes.GetCount());
				AddSphere(kRadius) iferr_return;
			}
			MaterialBuild lamp;
			for (Int32 k = 0; k < 3; ++k)
			{
				lamp.values.baseColor[k] = lamp.values.specular[k] = 0.0f;
				// Intensity is radiance times area, here in square centimetres.
				lamp.values.emission[k] = float(light.intensity[k] * Sqr(Float(kScale)) / (PI * Sqr(kRadius)));
			}
			lamp.values.opacity = 0.0f;
			lamp.values.flags = SPK_MATERIAL_EMIT_FRONT | SPK_MATERIAL_EMIT_TRANSPARENT;
			spkOctaneInstance instance = {};
			instance.transform[0] = instance.transform[5] = instance.transform[10] = 1.0f;
			for (Int32 k = 0; k < 3; ++k)
				instance.transform[k * 4 + 3] = light.position[k] * (k == 2 ? -kScale : kScale);
			instance.mesh = sphere;
			instance.materialOffset = UInt32(_table.GetCount());
			_table.Append(UInt32(_materials.GetCount())) iferr_return;
			_materials.Append(std::move(lamp)) iferr_return;
			_materialNames.Append("Light"_s) iferr_return;
			_instances.Append(instance) iferr_return;
		}
		return maxon::OK;
	}

	maxon::Result<void> AddSphere(Float radius)
	{
		iferr_scope;
		ExportMesh& m = _meshes.Append() iferr_return;
		_meshNames.Append("Light"_s) iferr_return;
		constexpr Int32 kSegments = 16, kRings = 8;
		for (Int32 r = 0; r <= kRings; ++r)
			for (Int32 s = 0; s < kSegments; ++s)
			{
				const Float theta = PI * r / kRings, phi = PI2 * s / kSegments;
				for (Float v : { Sin(theta) * Cos(phi), Cos(theta), Sin(theta) * Sin(phi) })
				{
					m.positions.Append(float(v * radius)) iferr_return;
				}
			}
		for (Int32 r = 0; r < kRings; ++r)
			for (Int32 s = 0; s < kSegments; ++s)
			{
				const UInt32 a = UInt32(r * kSegments + s), b = UInt32(r * kSegments + (s + 1) % kSegments), c = a + kSegments, d = b + kSegments;
				for (UInt32 i : { a, b, c, b, d, c })
				{
					m.indices.Append(i) iferr_return;
				}
			}
		return maxon::OK;
	}

	maxon::Result<void> ReadView()
	{
		iferr_scope;
		_view = {};
		_view.kernel = SPK_OCTANE_KERNEL_PATH_TRACING;
		_view.hasCamera = 1;
		_view.camera = _sync.GetCamera();
		for (float (*v)[3] : { &_view.camera.right, &_view.camera.up, &_view.camera.forward })
			(*v)[2] = -(*v)[2];
		for (Int32 k = 0; k < 3; ++k)
			_view.camera.position[k] *= k == 2 ? -kScale : kScale;
		_view.camera.focusDistance *= kScale;
		_view.camera.lensRadius *= kScale;
		if (_view.camera.projection == SPK_ORTHOGRAPHIC)
			_view.camera.horizontalFov *= kScale;
		_view.camera.apertureTexture = SPK_NONE;
		_view.post = _sync.GetCameraOptions().post;
		_view.environmentImage = SPK_NONE;
		const EnvironmentState& environment = _sync.GetEnvironment();
		if (environment.isDaylight)
		{
			_view.hasDaylight = 1;
			_view.daylight = environment.daylight;
			_view.daylight.sunDirection[2] = -_view.daylight.sunDirection[2];
			// A sun light of its own takes the place of the sun of the sky.
			if (_view.daylight.sunIntensity <= 0.0f && !_sync.GetLights().IsEmpty())
				_view.daylight.sunIntensity = 1.0f;
		}
		else
		{
			for (Int32 k = 0; k < 3; ++k)
				_view.environmentColor[k] = environment.color[k];
			_view.environmentRotation = -environment.rotation;
			if (environment.picture.IsPopulated())
			{
				_view.environmentImage = AddImage(environment.picture, environment.linear, SPK_WRAP_REPEAT) iferr_return;
			}
		}
		_view.width = 1280;
		_view.height = 720;
		if (RenderData* data = _doc->GetActiveRenderData())
		{
			_view.width = UInt32(maxon::Max(data->GetDataInstanceRef().GetFloat(RDATA_XRES, 1280.0), 1.0));
			_view.height = UInt32(maxon::Max(data->GetDataInstanceRef().GetFloat(RDATA_YRES, 720.0), 1.0));
		}
		_view.samples = UInt32(_options.samples);
		_view.maxDepth = UInt32(maxon::Max(_options.depth, Int32(1)));
		return maxon::OK;
	}

	BaseDocument* _doc;
	spkEngine _engine;
	SceneSync _sync;
	RenderOptions _options;
	maxon::BaseArray<MaterialBuild> _materials;
	maxon::BaseArray<maxon::String> _materialNames, _meshNames, _notes;
	maxon::BaseArray<ExportMesh> _meshes;
	maxon::BaseArray<ExportImage> _images;
	maxon::BaseArray<spkOctaneInstance> _instances;
	maxon::BaseArray<UInt32> _table;
	spkOctaneView _view;
};

class OctaneSaver : public SceneSaverData
{
	INSTANCEOF(OctaneSaver, SceneSaverData)

public:
	static NodeData* Alloc() { return NewObjClear(OctaneSaver); }

	virtual FILEERROR Save(BaseSceneSaver* node, const Filename& name, BaseDocument* doc, SCENEFILTER flags) override
	{
		iferr_scope_handler
		{
			GePrint(FormatString("Octa: @", err));
			return FILEERROR::UNKNOWN_VALUE;
		};
		if (GeIsMainThread())
			StopAllThreads();
		doc->ExecutePasses(nullptr, true, true, true, BUILDFLAGS::NONE);
		spkEngine engine = CreateEngine(0, true) iferr_return;
		finally { spkDestroyEngine(engine); };
		{
			Exporter exporter(doc, engine);
			exporter.Save(name) iferr_return;
		}
		return FILEERROR::NONE;
	}
};

} // namespace
} // namespace spektra

Bool RegisterSpektraOctaneSaver()
{
	return RegisterSceneSaverPlugin(ID_SPEKTRA_OCTANE_SAVER, GeLoadString(IDS_SPEKTRA_OCTANE_SAVER), 0, spektra::OctaneSaver::Alloc, ""_s, "orbx"_s);
}
