// Translates Cinema 4D materials and their textures into engine materials and node graphs.
#pragma once

#include <memory>

#include "sync_utils.h"

namespace spektra
{

// Height map of a material. The pixels belong to the MaterialSync that loaded them.
struct Displacement
{
	spkDisplacement values = {};
	std::shared_ptr<const maxon::BaseArray<float>> owner;   // of the pixels, for work that goes on in the background
	UInt64 key = 0;                 // identifies pixels and parameters; 0: none
	Filename picture;               // only when files are recorded or kept
	Bool linear = true;             // otherwise the picture holds sRGB values
	// How Octane smooths heights, in texels of its map with levelOfDetail texels on a side.
	enum class Filter { NONE, BOX, GAUSSIAN } filter = Filter::NONE;
	float filterRadius = 0.0f;
	Bool reduces = false;           // a larger picture is averaged to that map first

	Bool IsUsed() const { return key != 0; }
};

// A material under construction. Storage for the graph lives here until it is sent.
struct MaterialBuild
{
	spkMaterial values;
	maxon::BaseArray<spkNode> nodes;
	maxon::BaseArray<spkPinLink> links;
	maxon::BaseArray<maxon::BaseArray<float>> stops;    // per node, may be empty
	maxon::BaseArray<maxon::BaseArray<Char>> codes;     // the same, for OSL
	spkGraph graph;
	Displacement displacement;

	MaterialBuild() { spkInitMaterial(&values); }

	maxon::Result<UInt32> Add(spkNodeType type);
	maxon::Result<void> CopyFrom(const MaterialBuild& source);
	void SetInput(UInt32 node, Int32 input, const Vector& value) { Assign(node, input, value.x, value.y, value.z, 1.0); }
	void SetInput(UInt32 node, Int32 input, Float value) { Assign(node, input, value, value, value, value); }
	void Assign(UInt32 node, Int32 input, Float x, Float y, Float z, Float w);
	void Connect(UInt32 from, UInt32 to, Int32 input) { nodes[to].inputs[input].node = from; }
	maxon::Result<void> Link(spkPin pin, UInt32 node);
	Bool HasLink(spkPin pin) const;
	UInt64 GetHash() const;
	// The graph for the engine; it stays valid until the build changes.
	const spkGraph* GetGraph();
};

class MaterialSync
{
public:
	// Without an engine pictures are recorded instead of uploaded; used to convert materials.
	explicit MaterialSync(spkEngine engine) : _engine(engine) { }

	struct Picture
	{
		Filename name;
		Bool data = false;
		spkWrapMode wrap = SPK_WRAP_REPEAT;
	};
	// From now on every texture remembers its file, and baked shaders are written to one. Used for
	// export, which also leaves displacement to the renderer that reads the file.
	void KeepFiles() { _keepFiles = true; }
	Bool IsKeepingFiles() const { return _keepFiles; }
	const Picture* GetFile(UInt32 texture) const;
	maxon::Result<void> Record(const Filename& name, Bool data, spkWrapMode wrap);
	const Picture& GetRecorded(UInt32 id) const { return _recorded[id]; }
	UInt32 GetRecordedCount() const { return UInt32(_recorded.GetCount()); }

	maxon::Result<void> Begin(BaseDocument* doc, const ColorSpace& colors);

	// Index of the translated material. tag provides the texture placement and may be null.
	maxon::Result<UInt32> Get(BaseMaterial* material, const TextureTag* tag);
	maxon::Result<UInt32> AddBuild(MaterialBuild&& build);
	// Translates every material anew next time, even those that seem unchanged.
	void ForgetTranslations() { _translations.Reset(); }
	// Materials known already keep their last translation until this is off again.
	void SetHeld(Bool held) { _held = held; }
	Int GetTextureCount() const { return _textures.GetCount(); }
	// Hair keeps its own material type.
	maxon::Result<UInt32> GetHair(BaseMaterial* material);

	// Sends the materials when anything changed since the last call.
	maxon::Result<Bool> Commit();
	// Frees textures that no longer appear; call after the instances were updated.
	maxon::Result<void> ReleaseUnused();

	// Texture of a picture file, or SPK_NONE when it cannot be read.
	maxon::Result<void> LoadTiles(MaterialBuild& build, UInt32 node, const Filename& file, const maxon::String& pattern,
		const maxon::String& files, Bool linear);
	maxon::Result<UInt32> GetPicture(const Filename& name, Bool data, spkWrapMode wrap);
	// Fill in the pixels of a displacement. The remaining parameters have to be set before.
	maxon::Result<void> LoadHeights(const Filename& name, Displacement& target);
	maxon::Result<void> LoadShaderHeights(BaseShader* shader, Displacement& target);
	maxon::Result<void> StoreHeights(UInt64 key, maxon::BaseArray<float>&& rgba, Int32 width, Int32 height, Displacement& target);
	Bool FindHeights(UInt64 key, Displacement& target);
	// Texture of one row for toon materials.
	maxon::Result<UInt32> GetRamp(const maxon::BaseArray<float>& rgba);
	maxon::Result<UInt32> GetIes(const Filename& name, Float& candela);

	// Document material behind an engine index, for the material picker.
	BaseMaterial* GetSource(UInt32 index) const;
	Int GetCount() const { return _builds.GetCount(); }
	const MaterialBuild& GetBuild(UInt32 index) const { return _builds[index]; }

	maxon::Result<void> TranslateStandard(BaseMaterial* material, const TextureTag* tag, MaterialBuild& build);
	// Picture of any other shader, or SPK_NONE when it cannot be evaluated.
	maxon::Result<UInt32> Bake(BaseShader* shader, Bool data);
	BaseDocument* GetDocument() const { return _doc; }
	Bool IsRecording() const { return !_engine; }

private:
	struct HeightMap
	{
		std::shared_ptr<maxon::BaseArray<float>> pixels;    // RGBA, or one height each
		Int32 width = 0, height = 0;
		Filename picture;
		Bool used = true;
	};
	struct Texture
	{
		UInt32 id = SPK_NONE;
		Float scale = 1.0;
		Bool used = false;
		Picture source;             // only with KeepFiles()
	};

	// Result of an earlier translation. Reading a node graph takes milliseconds, so materials that
	// did not change since are taken from here.
	struct Translation
	{
		UInt64 stamp = 0;
		MaterialBuild build;
		Bool used = true;
	};
	UInt64 GetStamp(BaseMaterial* material) const;
	// Keeps the pictures of a build that was not translated again.
	void MarkUsed(const MaterialBuild& build);

	// Adds nodes for a channel shader; SPK_NONE without one.
	maxon::Result<UInt32> AddShader(BaseMaterial* material, Int32 shaderId, const TextureTag* tag, Bool data, const Vector& multiplier, MaterialBuild& build);
	// Evaluates a shader over the unit square; false when it cannot be evaluated.
	maxon::Result<Bool> SampleShader(BaseShader* shader, Bool data, Int32 size, maxon::BaseArray<float>& pixels, Bool sharp = false);
	maxon::Result<void> TranslateDisplacement(BaseMaterial* material, const TextureTag* tag, MaterialBuild& build);
	maxon::Result<UInt32> RecordBaked(const maxon::BaseArray<float>& pixels, Bool data, Int32 size);
	maxon::Result<Filename> SaveBaked(const maxon::BaseArray<float>& pixels, Int32 width, Int32 height);
	maxon::Result<UInt32> Upload(UInt64 key, const spkTextureDesc& desc, const Picture& source);

	spkEngine _engine;
	BaseDocument* _doc = nullptr;
	ColorSpace _colors;
	maxon::BaseArray<MaterialBuild> _builds;
	maxon::BaseArray<const BaseMaterial*> _sources;
	maxon::HashMap<UInt64, UInt32> _known;
	maxon::HashMap<UInt64, maxon::UniqueRef<Translation>> _translations;
	maxon::HashMap<UInt64, Texture> _textures;
	Bool _held = false;
	maxon::HashMap<UInt64, maxon::UniqueRef<HeightMap>> _heights;
	UInt64 _sentHash = 0;
	maxon::BaseArray<Picture> _recorded;
	Bool _keepFiles = false;
};

} // namespace spektra
