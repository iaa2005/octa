#include "node_preview.h"

#include "node_materials.h"
#include "engine_loader.h"
#include "render_options.h"

#include "maxon/nodesgraph.h"

namespace spektra
{

namespace
{

// One small engine serves all thumbnails, one after another.
struct PreviewEngine
{
	maxon::Spinlock lock;
	spkEngine engine = nullptr;
	maxon::UniqueRef<MaterialSync> materials;
	UInt32 sphere = 0, card = 0;
	Bool failed = false;

	maxon::Result<void> Prepare()
	{
		iferr_scope;
		if (engine)
			return maxon::OK;
		if (failed)
			return maxon::IllegalStateError(MAXON_SOURCE_LOCATION, "No preview engine."_s);
		failed = true;
		engine = CreateEngine(0) iferr_return;
		materials = NewObj(MaterialSync, engine) iferr_return;
		constexpr Int32 kSegments = 64, kRings = 32;
		// Object space textures need the real size, so it is not left to the instances.
		constexpr Float kRadius = 100.0;
		maxon::BaseArray<float> positions, normals, uvs;
		maxon::BaseArray<UInt32> indices;
		auto direction = [=](Int32 ring, Int32 segment) {
			const Float theta = PI * ring / kRings, phi = PI2 * segment / kSegments;
			return Vector(Sin(theta) * Sin(phi), Cos(theta), -Sin(theta) * Cos(phi));
		};
		for (Int32 r = 0; r <= kRings; ++r)
			for (Int32 s = 0; s <= kSegments; ++s)
			{
				const Vector p = direction(r, s) * kRadius;
				for (Float v : { p.x, p.y, p.z })
				{
					positions.Append(float(v)) iferr_return;
				}
			}
		// Normals and texture coordinates belong to the corners of the triangles.
		constexpr Int32 kCorners[6][2] = { { 0, 0 }, { 0, 1 }, { 1, 0 }, { 0, 1 }, { 1, 1 }, { 1, 0 } };
		for (Int32 r = 0; r < kRings; ++r)
			for (Int32 s = 0; s < kSegments; ++s)
				for (const auto& corner : kCorners)
				{
					const Int32 ring = r + corner[0], segment = s + corner[1];
					indices.Append(UInt32(ring * (kSegments + 1) + segment)) iferr_return;
					const Vector n = direction(ring, segment);
					for (Float v : { n.x, n.y, n.z })
					{
						normals.Append(float(v)) iferr_return;
					}
					for (Float v : { Float(segment) * 2.0 / kSegments, Float(ring) / kRings })
					{
						uvs.Append(float(v)) iferr_return;
					}
				}
		spkMeshDesc mesh = {};
		mesh.positions = positions.GetFirst();
		mesh.normals = normals.GetFirst();
		mesh.uvs = uvs.GetFirst();
		mesh.vertexCount = UInt32(positions.GetCount() / 3);
		mesh.indices = indices.GetFirst();
		mesh.triangleCount = UInt32(indices.GetCount() / 3);
		Check(spkCreateMesh(engine, &mesh, &sphere)) iferr_return;
		const float corners[] = { -100, -100, 0, 100, -100, 0, 100, 100, 0, -100, 100, 0 };
		const float cornerUvs[] = { 0, 1, 1, 1, 1, 0, 0, 1, 1, 0, 0, 0 };
		const UInt32 cornerIndices[] = { 0, 1, 2, 0, 2, 3 };
		mesh = {};
		mesh.positions = corners;
		mesh.uvs = cornerUvs;
		mesh.vertexCount = 4;
		mesh.indices = cornerIndices;
		mesh.triangleCount = 2;
		Check(spkCreateMesh(engine, &mesh, &card)) iferr_return;
		failed = false;
		return maxon::OK;
	}
};

PreviewEngine g_preview;

spkInstance MakeInstance(UInt32 geometry, UInt32 material, Float scale, const Vector& position, Float tilt)
{
	spkInstance i = {};
	const Float c = Cos(tilt) * scale, s = Sin(tilt) * scale;
	const Float values[12] = { scale, 0, 0, position.x, 0, c, -s, position.y, 0, s, c, position.z };
	for (Int32 k = 0; k < 12; ++k)
		i.transform[k] = float(values[k]);
	i.geometry = geometry;
	i.materialOffset = material;
	i.visibility = SPK_VISIBLE_ALL;
	i.color[0] = i.color[1] = i.color[2] = 1.0f;
	i.objectId = i.index = material;
	return i;
}

} // namespace

maxon::Result<void> PreviewSubject::Read(const maxon::GraphNode& subject, BaseDocument* doc, const ColorSpace& colors)
{
	iferr_scope;
	MaterialSync recorder(nullptr);
	_builds.Flush();
	_pictures.Flush();
	recorder.Begin(nullptr, colors) iferr_return;
	MaterialBuild subjectBuild;
	TranslateSubject(subject, recorder, colors, subjectBuild, _isMaterial) iferr_return;
	// The inputs of mixes come first, so that their indices stay valid later on.
	for (Int i = 1; i < recorder.GetCount(); ++i)
	{
		MaterialBuild& copy = _builds.Append() iferr_return;
		copy.CopyFrom(recorder.GetBuild(UInt32(i))) iferr_return;
	}
	MaterialBuild& copy = _builds.Append() iferr_return;
	copy.CopyFrom(subjectBuild) iferr_return;
	for (UInt32 i = 0; i < recorder.GetRecordedCount(); ++i)
	{
		MaterialSync::Picture& picture = _pictures.Append(recorder.GetRecorded(i)) iferr_return;
		Filename path;
		if (doc && GenerateTexturePath(doc->GetDocumentPath(), picture.name, Filename(), &path))
			picture.name = path;
	}
	return maxon::OK;
}

maxon::Result<void> PreviewSubject::Render(maxon::IntVector2d size, UInt32 samples, maxon::BaseArray<float>& rgba) const
{
	iferr_scope;
	maxon::ScopedLock guard(g_preview.lock);
	g_preview.Prepare() iferr_return;
	spkEngine engine = g_preview.engine;
	MaterialSync& materials = *g_preview.materials;
	materials.Begin(nullptr, ColorSpace()) iferr_return;
	UInt32 subject = 0;
	for (const MaterialBuild& source : _builds)
	{
		MaterialBuild build;
		build.CopyFrom(source) iferr_return;
		for (spkNode& node : build.nodes)
			if (node.texture != SPK_NONE)
			{
				const MaterialSync::Picture& picture = _pictures[node.texture];
				node.texture = materials.GetPicture(picture.name, picture.data, picture.wrap) iferr_return;
				if (node.texture == SPK_NONE)
					node.type = SPK_NODE_CONSTANT;
			}
		subject = materials.AddBuild(std::move(build)) iferr_return;
	}
	MaterialBuild lamp;
	for (Int32 k = 0; k < 3; ++k)
	{
		lamp.values.baseColor[k] = lamp.values.specular[k] = 0.0f;
		lamp.values.emission[k] = 6.0f;
	}
	const UInt32 light = materials.AddBuild(std::move(lamp)) iferr_return;
	// A chequered room gives polished and transparent materials something to show.
	UInt32 room = 0;
	if (_isMaterial)
	{
		MaterialBuild build;
		const UInt32 checks = build.Add(SPK_NODE_CHECKS) iferr_return;
		build.SetInput(checks, 0, 0.16);
		build.SetInput(checks, 1, 0.42);
		build.SetInput(checks, 2, 16.0);
		build.SetInput(checks, 3, 16.0);
		for (Int32 k = 0; k < 3; ++k)
			build.values.specular[k] = 0.0f;
		build.values.roughness = 1.0f;
		build.Link(SPK_PIN_BASE_COLOR, checks) iferr_return;
		room = materials.AddBuild(std::move(build)) iferr_return;
	}
	materials.Commit() iferr_return;

	maxon::BaseArray<spkInstance> instances;
	spkCamera camera = {};
	camera.right[0] = camera.up[1] = 1.0f;
	camera.forward[2] = _isMaterial ? 1.0f : -1.0f;
	camera.apertureTexture = SPK_NONE;
	camera.focusDistance = 1.0f;
	if (_isMaterial)
	{
		// Thumbnails show a sphere of 100 units, the usual size of an object.
		instances.Append(MakeInstance(g_preview.sphere, subject, 1.0, Vector(), 0.0)) iferr_return;
		instances.Append(MakeInstance(g_preview.card, light, 1.1, Vector(-190, 240, -260), 0.9)) iferr_return;
		// A narrow lamp on the other side outlines the shape.
		instances.Append(MakeInstance(g_preview.card, light, 0.7, Vector(330, 40, -120), 0.0)) iferr_return;
		const float side[3][3] = { { 0.0f, 0.0f, -0.35f }, { 0.0f, 1.0f, 0.0f }, { 0.35f, 0.0f, 0.0f } };
		for (Int32 row = 0; row < 3; ++row)
			for (Int32 column = 0; column < 3; ++column)
				instances[2].transform[row * 4 + column] = side[row][column];
		instances[1].visibility = instances[2].visibility = SPK_VISIBLE_ALL & ~UInt32(SPK_VISIBLE_CAMERA);
		instances.Append(MakeInstance(g_preview.card, room, 8.0, Vector(0, 0, 500), 0.0)) iferr_return;
		instances.Append(MakeInstance(g_preview.card, room, 8.0, Vector(0, -101, 0), PI05)) iferr_return;
		camera.position[2] = -500.0f;
		camera.horizontalFov = 0.42f;
	}
	else
	{
		// A square of 200 units, so that procedural textures show at the scale of an object.
		instances.Append(MakeInstance(g_preview.card, subject, 1.0, Vector(), 0.0)) iferr_return;
		camera.position[2] = 500.0f;
		camera.projection = SPK_ORTHOGRAPHIC;
		camera.horizontalFov = float(maxon::Max(200.0, 200.0 * size.x / size.y));
	}
	maxon::BaseArray<UInt32> table;
	for (Int i = 0; i < materials.GetCount(); ++i)
	{
		table.Append(UInt32(i)) iferr_return;
	}
	Check(spkSetInstances(engine, instances.GetFirst(), UInt32(instances.GetCount()), table.GetFirst(), UInt32(table.GetCount()))) iferr_return;
	Check(spkSetCamera(engine, &camera)) iferr_return;
	spkEnvironment environment = {};
	environment.color[0] = environment.color[1] = environment.color[2] = _isMaterial ? 0.45f : 0.0f;
	Check(spkSetEnvironment(engine, &environment)) iferr_return;
	spkRenderSettings settings = {};
	settings.width = UInt32(size.x);
	settings.height = UInt32(size.y);
	settings.maxDepth = 8;
	settings.rouletteDepth = 4;
	Check(spkSetRenderSettings(engine, &settings)) iferr_return;
	Check(spkRender(engine, samples)) iferr_return;
	rgba.Resize(size.x * size.y * 4) iferr_return;
	spkPostSettings post;
	spkInitPostSettings(&post);
	post.denoiser = _isMaterial ? SPK_DENOISER_SVGF : SPK_DENOISER_NONE;
	Check(spkProcessImage(engine, &post, rgba.GetFirst(), size_t(rgba.GetCount()))) iferr_return;
	materials.ReleaseUnused() iferr_return;
	return maxon::OK;
}

UInt64 PreviewSubject::GetHash() const
{
	iferr_scope_handler
	{
		return 0;
	};
	UInt64 hash = 29;
	for (const MaterialBuild& build : _builds)
		hash = Combine(hash, build.GetHash());
	for (const MaterialSync::Picture& picture : _pictures)
	{
		const maxon::String text = picture.name.GetString();
		const maxon::BaseArray<Char> name = text.GetCString() iferr_return;
		hash = HashArray(name, hash);
		LocalFileTime time;
		if (GeGetFileTime(picture.name, GE_FILETIME_MODIFIED, &time))
			hash = HashBytes(&time, SIZEOF(time), hash);
	}
	return hash;
}

class SpektraPreviewProvider : public maxon::Component<SpektraPreviewProvider, maxon::nodes::PreviewImageProviderInterface>
{
	MAXON_COMPONENT(NORMAL);

public:
	// Copies everything that is needed out of the graph; it may change afterwards.
	MAXON_METHOD maxon::Result<void> Initialize(const maxon::DataDictionaryObjectRef& request, maxon::Int numThreads)
	{
		iferr_scope;
		_size = request.Get(maxon::nodes::PREVIEWIMAGEREQUEST::TEXTURESIZE, maxon::IntVector2d(128));
		_size.x = maxon::ClampValue(_size.x, maxon::Int(1), maxon::Int(1024));
		_size.y = maxon::ClampValue(_size.y, maxon::Int(1), maxon::Int(1024));
		const Bool progressive = request.Get(maxon::nodes::PREVIEWIMAGEREQUEST::PROGRESSIONTHRESHOLD, maxon::Int(1)) != 0;
		const maxon::GraphNode subject = request.Get(maxon::nodes::PREVIEWIMAGEREQUEST::SUBJECT, maxon::GraphNode());
		BaseMaterial* material = subject.IsPopulated() ? NodeMaterial::GetMaterial(maxon::Cast<maxon::nodes::NodesGraphModelRef>(subject.GetGraph())) : nullptr;
		BaseDocument* doc = material ? material->GetDocument() : nullptr;
		ColorSpace colors;
		if (doc)
			colors.Init(doc);
		_subject.Read(subject, doc, colors) iferr_return;
		_iterations = _subject.IsMaterial() && progressive ? 4 : 1;
		_iteration = -1;
		return maxon::OK;
	}

	MAXON_METHOD maxon::Result<void> ComputeIteration(const maxon::JobRef parentThread)
	{
		iferr_scope;
		if (parentThread.IsCancelled())
			return maxon::OK;
		++_iteration;
		maxon::BaseArray<float> pixels;
		const UInt32 samples = _subject.IsMaterial() ? 8u << _iteration : 8u;
		iferr (_subject.Render(_size, samples, pixels))
		{
			if (!IsEngineLoaded() || !DeviceLost())
				return err;
			// The graphics card was reset: the next engine draws it.
			FreePreviewEngine();
			g_preview.failed = false;
			_subject.Render(_size, samples, pixels) iferr_return;
		}

		_result = NewObj(maxon::nodes::SamplesFloat32) iferr_return;
		_result->Resize(_size.x * _size.y) iferr_return;
		// The first row of a thumbnail is the lowest one.
		for (Int y = 0; y < _size.y; ++y)
			for (Int x = 0; x < _size.x; ++x)
			{
				const float* p = &pixels[((_size.y - 1 - y) * _size.x + x) * 4];
				(*_result)[y * _size.x + x] = maxon::nodes::SampleFloat32(maxon::Vector32(p[0], p[1], p[2]), 1.0f);
			}
		return maxon::OK;
	}

	MAXON_METHOD maxon::Result<maxon::nodes::PreviewImageProviderOutput> TakeOutput()
	{
		iferr_scope;
		maxon::nodes::PreviewImageProviderOutput output;
		output._iterationCount = _iterations;
		output._currentIterationIndex = _iteration;
		output._isFinal = _iteration + 1 >= _iterations;
		maxon::nodes::PreviewImageProviderOutputImage image;
		image._imageSize = _size;
		image._samplesFloat32Linear = _result;
		image._isFinal = output._isFinal;
		output.SetResult(image) iferr_return;
		return output;
	}

private:
	maxon::IntVector2d _size;
	PreviewSubject _subject;
	maxon::Int _iterations = 1;
	maxon::Int _iteration = -1;
	maxon::nodes::SamplesFloat32Ref _result;
};

MAXON_COMPONENT_CLASS_REGISTER(SpektraPreviewProvider, "net.spektra.class.previewprovider");

maxon::Result<void> ConfigurePreview(maxon::DataDictionaryObjectRef request)
{
	return request.Set(maxon::nodes::PREVIEWIMAGEREQUEST::PROVIDER, SpektraPreviewProvider::GetClass());
}

void FreePreviewEngine()
{
	maxon::ScopedLock guard(g_preview.lock);
	g_preview.materials = nullptr;
	spkDestroyEngine(g_preview.engine);
	g_preview.engine = nullptr;
	g_preview.failed = true;
}

} // namespace spektra
