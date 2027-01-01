#include "node_materials.h"
#include "octane_document.h"
#include "viewer_icons.h"

#include <functional>

#include "c4d_symbols.h"
#include "library.h"
#include "node_preview.h"
#include "node_space.h"
#include "plugin_ids.h"
#include "viewer_create.h"
#include "viewer_settings.h"

#include "maxon/derived_nodeattributes.h"
#include "maxon/graph_helper.h"
#include "maxon/iostreams.h"
#include "maxon/node_undo.h"
#include "maxon/nodesgraph.h"
#include "maxon/nodeslib.h"

namespace spektra
{

namespace
{

using maxon::GraphNode;

// The order matches Octane's colorSpaceConversion pin.
const maxon::Id* ConversionIds()
{
	static const maxon::Id ids[] = { maxon::Id("none"), maxon::Id("tohsv"), maxon::Id("fromhsv"), maxon::Id("tohsl"),
		maxon::Id("fromhsl"), maxon::Id("tosrgb"), maxon::Id("fromsrgb"), maxon::Id("toxyy"), maxon::Id("fromxyy"),
		maxon::Id("toxyz"), maxon::Id("fromxyz") };
	return ids;
}

Int32 Conversion(const maxon::Id& id)
{
	for (Int32 i = 0; i <= 10; ++i)
		if (ConversionIds()[i] == id)
			return i;
	return 0;
}

// ---- Reading -----------------------------------------------------------------------------------

// Node ports hold linear colours, unlike the parameters of standard materials.
Vector PortToLinear(const ColorSpace& colors, const Vector& color) { return colors.ocio ? colors.renderToLinear * color : color; }
Vector LinearToPort(const ColorSpace& colors, const Vector& color) { return colors.ocio ? colors.linearToRender * color : color; }

// A port: a constant, or the result of a node of the engine graph.
struct Input
{
	Bool found = false;
	UInt32 node = SPK_NONE;
	Vector value;
	Bool IsLinked() const { return node != SPK_NONE; }
};

Vector ToVector(const maxon::ConstDataPtr& data, Bool& isColor, Bool& valid)
{
	iferr_scope_handler
	{
		valid = false;
		return Vector();
	};
	const maxon::DataType& type = data.GetType();
	valid = true;
	if (type.Is<maxon::Color64>())
	{
		isColor = true;
		const maxon::Color64& c = data.Get<maxon::Color64>() iferr_return;
		return Vector(c.r, c.g, c.b);
	}
	if (type.Is<maxon::ColorA64>())
	{
		isColor = true;
		const maxon::ColorA64& c = data.Get<maxon::ColorA64>() iferr_return;
		return Vector(c.r, c.g, c.b);
	}
	if (type.Is<maxon::Color32>())
	{
		isColor = true;
		const maxon::Color32& c = data.Get<maxon::Color32>() iferr_return;
		return Vector(c.r, c.g, c.b);
	}
	if (type.Is<maxon::ColorA32>())
	{
		isColor = true;
		const maxon::ColorA32& c = data.Get<maxon::ColorA32>() iferr_return;
		return Vector(c.r, c.g, c.b);
	}
	if (type.Is<maxon::Vector64>())
	{
		isColor = true;         // scripts write colours as vectors
		const maxon::Vector64& v = data.Get<maxon::Vector64>() iferr_return;
		return v;
	}
	if (type.Is<maxon::Float64>())
	{
		const maxon::Float64 v = data.Get<maxon::Float64>() iferr_return;
		return Vector(Float(v));
	}
	if (type.Is<maxon::Float32>())
	{
		const maxon::Float32 v = data.Get<maxon::Float32>() iferr_return;
		return Vector(Float(v));
	}
	if (type.Is<maxon::Int64>())
	{
		const maxon::Int64 v = data.Get<maxon::Int64>() iferr_return;
		return Vector(Float(v));
	}
	if (type.Is<maxon::Int32>())
	{
		const maxon::Int32 v = data.Get<maxon::Int32>() iferr_return;
		return Vector(Float(v));
	}
	if (type.Is<maxon::Bool>())
	{
		const maxon::Bool v = data.Get<maxon::Bool>() iferr_return;
		return Vector(v ? 1.0 : 0.0);
	}
	valid = false;
	return Vector();
}

class GraphReader
{
public:
	GraphReader(MaterialSync& sync, const ColorSpace& colors, MaterialBuild& build) : _sync(sync), _colors(colors), _build(build) { }

	maxon::Result<void> ReadMaterial(const GraphNode& end)
	{
		iferr_scope;
		spkMaterial& m = _build.values;
		const maxon::IdAndVersion asset = ValueOrDefault(end.GetValue(maxon::nodes::AssetId)) iferr_return;
		const maxon::Id kind = asset.Get<0>();
		if (kind == maxon::Id("net.spektra.node.mixmaterial"))
			return ReadMix(end);
		if (kind == maxon::Id("net.spektra.node.composite") || kind == maxon::Id("net.spektra.node.layered"))
			return ReadStack(end, kind == maxon::Id("net.spektra.node.layered"));
		m.priority = Int32(Constant(end, maxon::Id("priority"), 0.0));
		m.roundRadius = float(maxon::Max(Constant(end, maxon::Id("roundRadius"), 0.0), 0.0));
		if (m.roundRadius > 0.0f)
		{
			const maxon::Id mode = Choice(end, maxon::Id("roundMode"));
			m.roundMode = mode == maxon::Id("edges") ? 1 : mode == maxon::Id("corners") ? 2 : 0;
			m.roundSamples = UInt32(maxon::ClampValue(Constant(end, maxon::Id("roundSamples"), 4.0), 1.0, 16.0));
		}
		const Bool standard = kind == maxon::Id("net.spektra.node.standardsurface"), hair = kind == maxon::Id("net.spektra.node.hair");
		if (kind == maxon::Id("net.spektra.node.clipping"))
		{
			m.opacity = 0.0f;       // switched off, the object is not there at all
			if (Constant(end, maxon::Id("enabled"), 1.0) < 0.5)
				return maxon::OK;
			m.opacity = 1.0f;
			m.kind = SPK_KIND_CLIPPING;
			const GraphNode port = FindInput(end, maxon::Id("intersection")) iferr_return;
			const GraphNode source = FindMaterial(port, 0) iferr_return;
			if (source.IsPopulated())
			{
				m.mixFirst = AddChild(source) iferr_return;
			}
			return maxon::OK;
		}
		if (kind == maxon::Id("net.spektra.node.portal") || kind == maxon::Id("net.spektra.node.shadowcatcher"))
		{
			const Bool enabled = Constant(end, maxon::Id("enabled"), 1.0) > 0.5;
			if (kind == maxon::Id("net.spektra.node.shadowcatcher"))
			{
				m.kind = enabled ? SPK_KIND_SHADOW_CATCHER : SPK_KIND_UNIVERSAL;
				return Scalar(end, maxon::Id("opacity"), SPK_PIN_OPACITY, m.opacity);
			}
			m.kind = enabled ? SPK_KIND_PORTAL : SPK_KIND_UNIVERSAL;
			m.opacity = enabled ? 1.0f : 0.0f;
			return maxon::OK;
		}
		if (kind == maxon::Id("net.spektra.node.null"))
		{
			// Light goes straight through; only a medium inside can be seen.
			m.transmission = 1.0f;
			m.ior = 1.0f;
			m.roughness = 0.0f;
			if (Constant(end, maxon::Id("medium"), 0.0) < 0.5 && Constant(end, maxon::Id("transmissionDepth"), 0.0) <= 0.0)
			{
				m.opacity = 0.0f;
				return maxon::OK;
			}
		}
		if (kind == maxon::Id("net.spektra.node.layerdiffuse") || kind == maxon::Id("net.spektra.node.layersheen"))
		{
			m.specular[0] = m.specular[1] = m.specular[2] = 0.0f;
			m.ior = 1.0f;
		}
		if (kind == maxon::Id("net.spektra.node.layermetallic") || kind == maxon::Id("net.spektra.node.layerspecular"))
			m.metallic = 1.0f;
		if (kind == maxon::Id("net.spektra.node.toon"))
		{
			m.kind = SPK_KIND_TOON;
			m.toonLights = Choice(end, maxon::Id("lighting")) == maxon::Id("camera") ? 0 : 1;
			m.diffuseRamp = ReadRamp(end, maxon::Id("diffuseRamp"), false) iferr_return;
			m.specularRamp = ReadRamp(end, maxon::Id("specularRamp"), true) iferr_return;
			Color(end, maxon::Id("outlineColor"), SPK_PIN_OUTLINE_COLOR, m.outlineColor) iferr_return;
			Scalar(end, maxon::Id("outlineThickness"), SPK_PIN_OUTLINE_THICKNESS, m.outlineThickness) iferr_return;
		}
		if (hair)
			return ReadHair(end);
		if (kind == maxon::Id("net.spektra.node.diffuse"))
		{
			m.specular[0] = m.specular[1] = m.specular[2] = 0.0f;
			m.ior = 1.0f;
		}
		else if (kind == maxon::Id("net.spektra.node.specular"))
		{
			m.transmission = 1.0f;
			m.flags |= SPK_MATERIAL_TINT;
		}
		else if (kind == maxon::Id("net.spektra.node.metallic"))
			m.metallic = 1.0f;

		if (standard)
		{
			WeightedColor(end, maxon::Id("baseWeight"), maxon::Id("albedo"), SPK_PIN_BASE_COLOR, m.baseColor) iferr_return;
			WeightedColor(end, maxon::Id("specularWeight"), maxon::Id("specular"), SPK_PIN_SPECULAR, m.specular) iferr_return;
			WeightedColor(end, maxon::Id("sheenWeight"), maxon::Id("sheen"), SPK_PIN_SHEEN, m.sheen) iferr_return;
		}
		else
		{
			Color(end, maxon::Id("albedo"), SPK_PIN_BASE_COLOR, m.baseColor) iferr_return;
			Color(end, maxon::Id("specular"), SPK_PIN_SPECULAR, m.specular) iferr_return;
			Color(end, maxon::Id("sheen"), SPK_PIN_SHEEN, m.sheen) iferr_return;
		}
		Color(end, maxon::Id("coatingColor"), SPK_PIN_COAT_COLOR, m.coatColor) iferr_return;
		Color(end, maxon::Id("diffuseTransmissionColor"), SPK_PIN_DIFFUSE_TRANSMISSION_COLOR, m.diffuseTransmissionColor) iferr_return;
		Color(end, maxon::Id("mediumColor"), SPK_PIN_MEDIUM_ALBEDO, m.mediumAlbedo) iferr_return;
		Scalar(end, maxon::Id("metallic"), SPK_PIN_METALLIC, m.metallic) iferr_return;
		Scalar(end, maxon::Id("roughness"), SPK_PIN_ROUGHNESS, m.roughness) iferr_return;
		Scalar(end, maxon::Id("anisotropy"), SPK_PIN_ANISOTROPY, m.anisotropy) iferr_return;
		Scalar(end, maxon::Id("rotation"), SPK_PIN_ROTATION, m.rotation, 1.0, PI2) iferr_return;       // turns; the constant is in radians
		Scalar(end, maxon::Id("transmission"), SPK_PIN_TRANSMISSION, m.transmission) iferr_return;
		Scalar(end, standard ? maxon::Id("subsurface") : maxon::Id("diffuseTransmission"), SPK_PIN_DIFFUSE_TRANSMISSION, m.diffuseTransmission) iferr_return;
		Scalar(end, maxon::Id("coating"), SPK_PIN_COAT, m.coat) iferr_return;
		Scalar(end, maxon::Id("coatingRoughness"), SPK_PIN_COAT_ROUGHNESS, m.coatRoughness) iferr_return;
		Scalar(end, maxon::Id("coatingIndex"), SPK_PIN_COAT_IOR, m.coatIor) iferr_return;
		Scalar(end, maxon::Id("sheenRoughness"), SPK_PIN_SHEEN_ROUGHNESS, m.sheenRoughness) iferr_return;
		Scalar(end, maxon::Id("filmWidth"), SPK_PIN_FILM_THICKNESS, m.filmThickness, 1000.0, 1000.0) iferr_return;     // micrometres
		Scalar(end, maxon::Id("filmIndex"), SPK_PIN_FILM_IOR, m.filmIor) iferr_return;
		if (!_ignoreOpacity)
		{
			Scalar(end, maxon::Id("opacity"), SPK_PIN_OPACITY, m.opacity) iferr_return;
		}
		if (kind != maxon::Id("net.spektra.node.diffuse") && m.ior > 1.0f)
		{
			Scalar(end, maxon::Id("index"), SPK_PIN_IOR, m.ior) iferr_return;
		}
		m.ior = maxon::Max(m.ior, 1.0f);
		m.dispersion = spkDispersionFromAbbe(m.ior, float(Constant(end, maxon::Id("abbe"), 0.0)));

		m.transmissionDepth = float(Constant(end, maxon::Id("transmissionDepth"), 0.0));
		const Input tint = Read(end, maxon::Id("transmissionColor"), true) iferr_return;
		if (standard && m.transmissionDepth <= 0.0f && m.transmission > 0.999f && !tint.IsLinked())
		{
			// Without a depth the colour tints every surface that light passes.
			m.flags |= SPK_MATERIAL_TINT;
			StorePositive(tint.value, 1.0, m.baseColor);
		}
		if (tint.found && !tint.IsLinked())
			StorePositive(tint.value, 1.0, m.transmissionColor);
		else if (tint.IsLinked())
		{
			_build.Link(SPK_PIN_TRANSMISSION_COLOR, tint.node) iferr_return;
		}
		if (Constant(end, maxon::Id("thinWall"), 0.0) > 0.5)
			m.flags |= SPK_MATERIAL_THIN_WALL;
		if (Constant(end, maxon::Id("medium"), 0.0) > 0.5 || (standard && (m.diffuseTransmission > 0.0f || _build.HasLink(SPK_PIN_DIFFUSE_TRANSMISSION))))
		{
			m.flags |= SPK_MATERIAL_SCATTER;
			const Float scale = Constant(end, maxon::Id("mediumScale"), 1.0);
			const Input radius = Read(end, maxon::Id("mediumRadius"), true) iferr_return;
			if (radius.IsLinked())
			{
				m.mediumRadius[0] = m.mediumRadius[1] = m.mediumRadius[2] = float(scale);
				_build.Link(SPK_PIN_MEDIUM_RADIUS, radius.node) iferr_return;
			}
			else if (radius.found)
				StorePositive(radius.value, scale, m.mediumRadius);
			m.mediumAnisotropy = float(Constant(end, maxon::Id("mediumPhase"), 0.0));
		}

		const Float power = Constant(end, maxon::Id("emissionPower"), 1.0);
		const Input emission = Read(end, maxon::Id("emission"), true) iferr_return;
		if (emission.IsLinked())
		{
			m.emission[0] = m.emission[1] = m.emission[2] = float(power);
			_build.Link(SPK_PIN_EMISSION, emission.node) iferr_return;
		}
		else if (emission.found)
			StorePositive(emission.value, power, m.emission);

		if (Constant(end, maxon::Id("doubleSided"), 1.0) < 0.5)
			m.flags |= SPK_MATERIAL_EMIT_FRONT;
		if (Constant(end, maxon::Id("transparentEmission"), 0.0) > 0.5)
			m.flags |= SPK_MATERIAL_EMIT_TRANSPARENT;

		const Input normal = Read(end, maxon::Id("normal"), false) iferr_return;
		const Input bump = Read(end, maxon::Id("bump"), false) iferr_return;
		if (normal.IsLinked())
		{
			m.normalScale = float(Constant(end, maxon::Id("normalStrength"), 1.0));
			_build.Link(SPK_PIN_NORMAL, normal.node) iferr_return;
		}
		else if (bump.IsLinked())
		{
			m.normalScale = float(Constant(end, maxon::Id("bumpHeight"), 1.0));
			_build.Link(SPK_PIN_BUMP, bump.node) iferr_return;
		}
		const Input coat = Read(end, maxon::Id("coatingNormal"), false) iferr_return;
		if (coat.IsLinked())
		{
			_build.Link(SPK_PIN_COAT_NORMAL, coat.node) iferr_return;
		}
		return ReadDisplacement(end);
	}

	// Image nodes are read directly, anything else is drawn over the unit square of the texture.
	maxon::Result<void> ReadDisplacement(const GraphNode& end)
	{
		iferr_scope;
		const GraphNode port = FindInput(end, maxon::Id("displacement")) iferr_return;
		const Float height = Constant(end, maxon::Id("displacementHeight"), 0.0);
		if (!port.IsPopulated() || height == 0.0)
			return maxon::OK;
		const GraphNode source = GetSource(port) iferr_return;
		if (!source.IsPopulated())
			return maxon::OK;
		Displacement& target = _build.displacement;
		spkDisplacement& d = target.values;
		d.scale[0] = d.scale[1] = 1.0f;
		d.height3d = float(height);
		d.midLevel = float(Constant(end, maxon::Id("displacementMid"), 0.0));
		const maxon::Id detail = Choice(end, maxon::Id("displacementDetail"));
		d.levelOfDetail = 256;
		for (const auto& option : { maxon::Pair<maxon::Id, UInt32>(maxon::Id("d0"), 0u), maxon::Pair<maxon::Id, UInt32>(maxon::Id("d512"), 512u),
				maxon::Pair<maxon::Id, UInt32>(maxon::Id("d1024"), 1024u), maxon::Pair<maxon::Id, UInt32>(maxon::Id("d2048"), 2048u),
				maxon::Pair<maxon::Id, UInt32>(maxon::Id("d4096"), 4096u), maxon::Pair<maxon::Id, UInt32>(maxon::Id("d8192"), 8192u) })
			if (option.first == detail)
				d.levelOfDetail = option.second;
		const GraphNode node = source.GetAncestor(maxon::NODE_KIND::NODE) iferr_return;
		const maxon::IdAndVersion asset = ValueOrDefault(node.GetValue(maxon::nodes::AssetId)) iferr_return;
		if (asset.Get<0>() == maxon::Id("net.spektra.node.image"))
		{
			const Input power = Read(node, maxon::Id("power"), true) iferr_return;
			if (!power.IsLinked())
			{
				d.wrap = Wrap(node);
				d.invert = Constant(node, maxon::Id("invert"), 0.0) > 0.5 ? 1 : 0;
				d.scale[0] = float(Constant(node, maxon::Id("scaleX"), 1.0));
				d.scale[1] = float(Constant(node, maxon::Id("scaleY"), 1.0));
				d.offset[0] = float(Constant(node, maxon::Id("offsetX"), 0.0));
				d.offset[1] = float(Constant(node, maxon::Id("offsetY"), 0.0));
				d.rotation = float(Constant(node, maxon::Id("rotation"), 0.0) * PI2);
				const Float factor = (power.value.x + power.value.y + power.value.z) / 3.0;
				d.height3d = float(height * factor);
				d.midLevel = factor > 1e-9 ? float(d.midLevel / factor) : 0.0f;
				target.linear = Choice(node, maxon::Id("colorspace")) == maxon::Id("linear");
				return _sync.LoadHeights(GetFile(node), target);
			}
		}
		if (_sync.IsRecording())
			return maxon::OK;
		PreviewSubject subject;
		subject.Read(node, _sync.GetDocument(), _colors) iferr_return;
		const UInt64 key = subject.GetHash();
		if (_sync.FindHeights(key, target))
			return maxon::OK;
		constexpr Int32 kSize = 1024;
		maxon::BaseArray<float> pixels;
		subject.Render(maxon::IntVector2d(kSize), 16, pixels) iferr_return;
		return _sync.StoreHeights(key, std::move(pixels), kSize, kSize, target);
	}

	spkWrapMode Wrap(const GraphNode& node)
	{
		const maxon::Id mode = Choice(node, maxon::Id("wrap"));
		return mode == maxon::Id("mirror") ? SPK_WRAP_MIRROR : mode == maxon::Id("clamp") ? SPK_WRAP_CLAMP
			: mode == maxon::Id("black") ? SPK_WRAP_BLACK : SPK_WRAP_REPEAT;
	}

	// Another material of the list, for mixes, stacks and cuts.
	maxon::Result<UInt32> AddChild(const GraphNode& source, Bool ignoreOpacity = false, Int32 depth = 1)
	{
		iferr_scope;
		MaterialBuild child;
		GraphReader reader(_sync, _colors, child);
		reader._depth = _depth + depth;
		reader._ignoreOpacity = ignoreOpacity;
		if (reader._depth > 14)
			return maxon::IllegalArgumentError(MAXON_SOURCE_LOCATION, "Mix materials are nested too deeply."_s);
		reader.ReadMaterial(source) iferr_return;
		return _sync.AddBuild(std::move(child));
	}

	// Layered and composite materials: every input lies on top of the one before, as opaque as its
	// opacity. Layers that reflect like glass or cloth let the rest of the light pass.
	maxon::Result<void> ReadStack(const GraphNode& end, Bool layered)
	{
		iferr_scope;
		maxon::BaseArray<GraphNode> parts;
		for (Int32 i = layered ? 0 : 1; i <= 8; ++i)
		{
			const maxon::String name = i == 0 ? "base"_s : (layered ? "layer"_s : "material"_s) + maxon::String::IntToString(i);
			const maxon::Id id = maxon::Id::Create(name) iferr_return;
			const GraphNode port = FindInput(end, id) iferr_return;
			const GraphNode source = FindMaterial(port, 0) iferr_return;
			if (source.IsPopulated())
			{
				parts.Append(source) iferr_return;
			}
			else if (i == 0)
			{
				parts.Append(GraphNode()) iferr_return;
			}
		}
		spkMaterial& m = _build.values;
		if (parts.IsEmpty() || (parts.GetCount() == 1 && !parts[0].IsPopulated()))
		{
			for (Int32 i = 0; i < 3; ++i)
				m.baseColor[i] = m.specular[i] = 0.0f;
			return maxon::OK;
		}
		if (parts.GetCount() == 1)
			return ReadMaterial(parts[0]);
		const Int32 count = Int32(parts.GetCount());
		UInt32 below = SPK_NONE;
		if (parts[0].IsPopulated())
		{
			below = AddChild(parts[0], false, count - 1) iferr_return;
		}
		else
		{
			MaterialBuild black;
			for (Int32 i = 0; i < 3; ++i)
				black.values.baseColor[i] = black.values.specular[i] = 0.0f;
			below = _sync.AddBuild(std::move(black)) iferr_return;
		}
		for (Int32 i = 1; i < count; ++i)
		{
			const UInt32 top = AddChild(parts[i], true, count - i) iferr_return;
			MaterialBuild step;
			MaterialBuild& target = i + 1 == count ? _build : step;
			target.values.mixFirst = top;
			target.values.mixSecond = below;
			const maxon::IdAndVersion asset = ValueOrDefault(parts[i].GetValue(maxon::nodes::AssetId)) iferr_return;
			const maxon::Id kind = asset.Get<0>();
			target.values.mixLayer = kind == maxon::Id("net.spektra.node.layerspecular") ? SPK_LAYER_SPECULAR
				: kind == maxon::Id("net.spektra.node.layersheen") ? SPK_LAYER_SHEEN : SPK_LAYER_OPAQUE;
			target.values.mixAmount = 1.0f;
			GraphReader reader(_sync, _colors, target);
			reader.Scalar(parts[i], maxon::Id("opacity"), SPK_PIN_MIX_AMOUNT, target.values.mixAmount) iferr_return;
			if (i + 1 < count)
			{
				below = _sync.AddBuild(std::move(step)) iferr_return;
			}
		}
		return maxon::OK;
	}

	maxon::Result<void> ReadHair(const GraphNode& end)
	{
		iferr_scope;
		spkMaterial& m = _build.values;
		m.kind = SPK_KIND_HAIR;
		Color(end, maxon::Id("specular"), SPK_PIN_SPECULAR, m.specular) iferr_return;
		Scalar(end, maxon::Id("index"), SPK_PIN_IOR, m.ior) iferr_return;
		Scalar(end, maxon::Id("roughness"), SPK_PIN_ROUGHNESS, m.roughness) iferr_return;
		Scalar(end, maxon::Id("azimuthalRoughness"), SPK_PIN_AZIMUTHAL_ROUGHNESS, m.azimuthalRoughness) iferr_return;
		Scalar(end, maxon::Id("offset"), SPK_PIN_CUTICLE_TILT, m.cuticleTilt, DegToRad(1.0), DegToRad(1.0)) iferr_return;
		Scalar(end, maxon::Id("opacity"), SPK_PIN_OPACITY, m.opacity) iferr_return;
		const Float power = Constant(end, maxon::Id("emissionPower"), 1.0);
		const Input emission = Read(end, maxon::Id("emission"), true) iferr_return;
		if (emission.IsLinked())
		{
			m.emission[0] = m.emission[1] = m.emission[2] = float(power);
			_build.Link(SPK_PIN_EMISSION, emission.node) iferr_return;
		}
		else if (emission.found)
			StorePositive(emission.value, power, m.emission);

		// Strands differ by a noise in space, which hardly changes along one hair of a coat.
		const Float intensity = Constant(end, maxon::Id("randomIntensity"), 0.0);
		UInt32 variation = SPK_NONE;
		if (intensity > 0.0)
		{
			const UInt32 noise = _build.Add(SPK_NODE_NOISE) iferr_return;
			_build.SetInput(noise, 0, Constant(end, maxon::Id("randomFrequency"), 1.0));
			_build.SetInput(noise, 1, 2.0);
			_build.SetInput(noise, 2, 2.0);
			_build.SetInput(noise, 3, 0.5);
			_build.SetInput(noise, 4, Constant(end, maxon::Id("randomOffset"), 0.0));
			variation = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
			_build.Connect(noise, variation, 0);
			_build.SetInput(variation, 1, 2.0 * intensity);
		}
		if (Choice(end, maxon::Id("mode")) == maxon::Id("melanin"))
		{
			m.melanin = m.pheomelanin = 0.0f;
			Scalar(end, maxon::Id("melanin"), SPK_PIN_MELANIN, m.melanin) iferr_return;
			Scalar(end, maxon::Id("pheomelanin"), SPK_PIN_PHEOMELANIN, m.pheomelanin) iferr_return;
			if (variation != SPK_NONE && !_build.HasLink(SPK_PIN_MELANIN))
			{
				// From half to one and a half times the pigment at full intensity.
				const UInt32 factor = _build.Add(SPK_NODE_ADD) iferr_return;
				_build.Connect(variation, factor, 0);
				_build.SetInput(factor, 1, 1.0 - 0.5 * intensity);
				const UInt32 amount = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
				_build.Connect(factor, amount, 0);
				_build.SetInput(amount, 1, Float(m.melanin));
				_build.Link(SPK_PIN_MELANIN, amount) iferr_return;
			}
			return maxon::OK;
		}
		if (variation == SPK_NONE)
			return Color(end, maxon::Id("albedo"), SPK_PIN_BASE_COLOR, m.baseColor);
		const UInt32 mix = _build.Add(SPK_NODE_MIX) iferr_return;
		_build.Connect(variation, mix, 0);
		Set(end, maxon::Id("albedo"), true, mix, 1) iferr_return;
		Set(end, maxon::Id("randomAlbedo"), true, mix, 2) iferr_return;
		return _build.Link(SPK_PIN_BASE_COLOR, mix);
	}

	// A ramp from dark to bright: the stops of a connected gradient, or three plain steps.
	maxon::Result<UInt32> ReadRamp(const GraphNode& end, const maxon::Id& id, Bool specular)
	{
		iferr_scope;
		constexpr Int32 kSize = 256;
		maxon::BaseArray<float> pixels;
		pixels.Resize(kSize * 4) iferr_return;
		Vector colors[3] = { Vector(specular ? 0.0 : 0.25), Vector(specular ? 0.0 : 0.6), Vector(1.0) };
		Float middle = 0.45;
		maxon::Id mode = maxon::Id("steps");
		const GraphNode port = FindInput(end, id) iferr_return;
		const GraphNode source = GetSource(port) iferr_return;
		if (source.IsPopulated())
		{
			const GraphNode node = source.GetAncestor(maxon::NODE_KIND::NODE) iferr_return;
			const maxon::IdAndVersion asset = ValueOrDefault(node.GetValue(maxon::nodes::AssetId)) iferr_return;
			if (asset.Get<0>() == maxon::Id("net.spektra.node.gradient"))
			{
				const Input a = Read(node, maxon::Id("start"), true) iferr_return;
				const Input b = Read(node, maxon::Id("middle"), true) iferr_return;
				const Input c = Read(node, maxon::Id("end"), true) iferr_return;
				colors[0] = a.value;
				colors[1] = b.value;
				colors[2] = c.value;
				middle = maxon::Clamp01(Constant(node, maxon::Id("position"), 0.5));
				mode = Choice(node, maxon::Id("interpolation"));
			}
		}
		for (Int32 x = 0; x < kSize; ++x)
		{
			const Float t = (Float(x) + 0.5) / Float(kSize);
			Vector c;
			if (mode == maxon::Id("steps"))
				c = t < 0.05 ? colors[0] : t < middle ? colors[1] : colors[2];
			else
			{
				const Bool upper = t >= middle;
				Float f = upper ? (t - middle) / maxon::Max(1.0 - middle, 1e-6) : t / maxon::Max(middle, 1e-6);
				f = mode == maxon::Id("constant") ? 0.0 : mode == maxon::Id("smooth") ? f * f * (3.0 - 2.0 * f) : f;
				c = Blend(colors[upper ? 1 : 0], colors[upper ? 2 : 1], f);
				if (mode == maxon::Id("constant") && t > 0.98)
					c = colors[2];
			}
			for (Int32 k = 0; k < 3; ++k)
				pixels[x * 4 + k] = float(maxon::Max(c[k], 0.0));
			pixels[x * 4 + 3] = 1.0f;
		}
		return _sync.GetRamp(pixels);
	}

	// The product of a weight and a colour, as Standard Surface describes its lobes.
	maxon::Result<void> WeightedColor(const GraphNode& node, const maxon::Id& weightId, const maxon::Id& colorId, spkPin pin, float (&target)[3])
	{
		iferr_scope;
		const Input weight = Read(node, weightId, false) iferr_return;
		const Input color = Read(node, colorId, true) iferr_return;
		if (!weight.IsLinked() && !color.IsLinked())
		{
			StorePositive(color.value, weight.value.x, target);
			return maxon::OK;
		}
		const UInt32 product = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
		for (Int32 i = 0; i < 2; ++i)
		{
			const Input& input = i == 0 ? weight : color;
			if (input.IsLinked())
				_build.Connect(input.node, product, i);
			else
				_build.SetInput(product, i, input.value);
		}
		return _build.Link(pin, product);
	}

	// The inputs become materials of their own. A missing one is black.
	maxon::Result<void> ReadMix(const GraphNode& end)
	{
		iferr_scope;
		spkMaterial& m = _build.values;
		if (_depth >= 7)
			return maxon::IllegalArgumentError(MAXON_SOURCE_LOCATION, "Mix materials are nested too deeply."_s);
		UInt32 inputs[2] = {};
		for (Int32 i = 0; i < 2; ++i)
		{
			MaterialBuild child;
			child.values.baseColor[0] = child.values.baseColor[1] = child.values.baseColor[2] = 0.0f;
			child.values.specular[0] = child.values.specular[1] = child.values.specular[2] = 0.0f;
			const GraphNode port = FindInput(end, i == 0 ? maxon::Id("material1") : maxon::Id("material2")) iferr_return;
			const GraphNode source = FindMaterial(port, 0) iferr_return;
			if (source.IsPopulated())
			{
				child = MaterialBuild();
				GraphReader reader(_sync, _colors, child);
				reader._depth = _depth + 1;
				reader.ReadMaterial(source) iferr_return;
			}
			inputs[i] = _sync.AddBuild(std::move(child)) iferr_return;
		}
		m.mixFirst = inputs[0];
		m.mixSecond = inputs[1];
		return Scalar(end, maxon::Id("amount"), SPK_PIN_MIX_AMOUNT, m.mixAmount);
	}

	maxon::Result<void> ReadTexture(const GraphNode& node, const maxon::Id& asset)
	{
		iferr_scope;
		spkMaterial& m = _build.values;
		const Input input = ReadNode(node, asset, 0) iferr_return;
		for (Int32 i = 0; i < 3; ++i)
		{
			m.baseColor[i] = m.specular[i] = 0.0f;
			m.emission[i] = 1.0f;
		}
		if (input.IsLinked())
			return _build.Link(SPK_PIN_EMISSION, input.node);
		StorePositive(input.value, 1.0, m.emission);
		return maxon::OK;
	}

private:
	// Material node connected to a port, looking through groups.
	maxon::Result<GraphNode> FindMaterial(const GraphNode& port, Int32 depth)
	{
		iferr_scope;
		if (!port.IsPopulated() || depth > 100)
			return GraphNode();
		const GraphNode source = GetSource(port) iferr_return;
		if (!source.IsPopulated())
			return GraphNode();
		const GraphNode node = source.GetAncestor(maxon::NODE_KIND::NODE) iferr_return;
		const maxon::IdAndVersion asset = ValueOrDefault(node.GetValue(maxon::nodes::AssetId)) iferr_return;
		if (IsMaterialNode(asset.Get<0>()))
			return node;
		return FindMaterial(source, depth + 1);
	}

	static maxon::Result<GraphNode> FindInput(const GraphNode& node, const maxon::Id& port)
	{
		iferr_scope;
		const GraphNode inputs = node.GetInputs() iferr_return;
		if (!inputs.IsPopulated())
			return GraphNode();
		return inputs.FindChild(port);
	}

	static maxon::Result<GraphNode> GetSource(const GraphNode& port)
	{
		iferr_scope;
		GraphNode source;
		port.GetConnections(maxon::PORT_DIR::INPUT, [&source](const maxon::GraphConnection& connection) -> maxon::Result<Bool>
			{
				source = connection.first;
				return false;
			}) iferr_return;
		return source;
	}

	// Value of a port that is not used as a texture.
	Float Constant(const GraphNode& node, const maxon::Id& id, Float fallback)
	{
		iferr_scope_handler
		{
			return fallback;
		};
		const GraphNode port = FindInput(node, id) iferr_return;
		if (!port.IsPopulated())
			return fallback;
		Bool isColor = false, valid = false;
		const maxon::ConstDataPtr data = port.GetValue(maxon::EffectivePortValue, maxon::DataType::DefaultValue()) iferr_return;
		const Vector v = ToVector(data, isColor, valid);
		return valid ? v.x : fallback;
	}

	maxon::Id Choice(const GraphNode& node, const maxon::Id& id)
	{
		iferr_scope_handler
		{
			return maxon::Id();
		};
		const GraphNode port = FindInput(node, id) iferr_return;
		if (!port.IsPopulated())
			return maxon::Id();
		const maxon::ConstDataPtr data = port.GetValue(maxon::EffectivePortValue, maxon::DataType::DefaultValue()) iferr_return;
		if (data.GetType().Is<maxon::InternedId>())
		{
			const maxon::InternedId& value = data.Get<maxon::InternedId>() iferr_return;
			return value;
		}
		if (data.GetType().Is<maxon::Id>())
		{
			const maxon::Id& value = data.Get<maxon::Id>() iferr_return;
			return value;
		}
		if (data.GetType().Is<maxon::String>())
		{
			const maxon::String& text = data.Get<maxon::String>() iferr_return;
			const maxon::Id value = maxon::Id::Create(text) iferr_return;
			return value;
		}
		return maxon::Id();
	}

	Filename GetFile(const GraphNode& node)
	{
		iferr_scope_handler
		{
			return Filename();
		};
		const GraphNode port = FindInput(node, maxon::Id("file")) iferr_return;
		if (!port.IsPopulated())
			return Filename();
		const maxon::ConstDataPtr data = port.GetValue(maxon::EffectivePortValue, maxon::DataType::DefaultValue()) iferr_return;
		if (data.GetType().Is<maxon::String>())
		{
			const maxon::String& text = data.Get<maxon::String>() iferr_return;
			return Filename(text);
		}
		if (!data.GetType().Is<maxon::Url>())
			return Filename();
		const maxon::Url& url = data.Get<maxon::Url>() iferr_return;
		return MaxonConvert(url);
	}

	maxon::Result<Input> Read(const GraphNode& node, const maxon::Id& id, Bool color)
	{
		iferr_scope;
		const GraphNode port = FindInput(node, id) iferr_return;
		if (!port.IsPopulated())
			return Input();
		return ReadPort(port, color, 0);
	}

	maxon::Result<Input> ReadPort(const GraphNode& port, Bool color, Int32 depth)
	{
		iferr_scope;
		Input result;
		if (depth > 100)
			return result;
		const GraphNode source = GetSource(port) iferr_return;
		if (source.IsPopulated())
		{
			const GraphNode node = source.GetAncestor(maxon::NODE_KIND::NODE) iferr_return;
			const maxon::IdAndVersion asset = ValueOrDefault(node.GetValue(maxon::nodes::AssetId)) iferr_return;
			if (asset.Get<0>().ToString().StartsWith("net.spektra.node."_s))
			{
				result.found = true;
				return ReadNode(node, asset.Get<0>(), depth);
			}
			// The output of a group has its own source inside; an input of a group has one outside.
			const GraphNode inner = GetSource(source) iferr_return;
			if (inner.IsPopulated())
				return ReadPort(source, color, depth + 1);
			// Value and conversion nodes of the core library: pass on their first input.
			GraphNode first;
			if (source.GetKind() == maxon::NODE_KIND::OUTPORT)
			{
				const GraphNode inputs = node.GetInputs() iferr_return;
				const GraphNode in = inputs.FindChild(maxon::Id("in")) iferr_return;
				const GraphNode input = inputs.FindChild(maxon::Id("input")) iferr_return;
				first = in.IsPopulated() ? in : input;
			}
			else
				first = source;
			if (first.IsPopulated() && !(first == port))
				return ReadPort(first, color, depth + 1);
		}
		const maxon::ConstDataPtr data = port.GetValue(maxon::EffectivePortValue, maxon::DataType::DefaultValue()) iferr_return;
		Bool isColor = false;
		result.value = ToVector(data, isColor, result.found);
		if (color && isColor)
			result.value = PortToLinear(_colors, result.value);
		return result;
	}

	maxon::Result<void> Color(const GraphNode& node, const maxon::Id& id, spkPin pin, float (&target)[3])
	{
		iferr_scope;
		const Input input = Read(node, id, true) iferr_return;
		if (input.IsLinked())
			return _build.Link(pin, input.node);
		if (input.found)
			StorePositive(input.value, 1.0, target);
		return maxon::OK;
	}

	maxon::Result<void> Scalar(const GraphNode& node, const maxon::Id& id, spkPin pin, float& target, Float linkFactor = 1.0, Float constantFactor = 1.0)
	{
		iferr_scope;
		const Input input = Read(node, id, false) iferr_return;
		if (input.IsLinked())
		{
			UInt32 source = input.node;
			if (linkFactor != 1.0)
			{
				const UInt32 scaled = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
				_build.Connect(source, scaled, 0);
				_build.SetInput(scaled, 1, linkFactor);
				source = scaled;
			}
			return _build.Link(pin, source);
		}
		if (input.found)
			target = float(input.value.x * constantFactor);
		return maxon::OK;
	}

	maxon::Result<void> Set(const GraphNode& node, const maxon::Id& id, Bool color, UInt32 target, Int32 input)
	{
		iferr_scope;
		const Input value = Read(node, id, color) iferr_return;
		if (value.IsLinked())
			_build.Connect(value.node, target, input);
		else if (value.found)
			_build.Assign(target, input, value.value.x, value.value.y, value.value.z, 1.0);
		return maxon::OK;
	}

	maxon::Result<Input> ReadNode(const GraphNode& node, const maxon::Id& asset, Int32 depth)
	{
		iferr_scope;
		Input result;
		result.found = true;
		for (const auto& known : _known)
			if (known.first == node)
			{
				result.node = known.second;
				return result;
			}
		auto is = [&asset](const maxon::Id& id) { return asset == id; };
		if (is(maxon::Id("net.spektra.node.rgb")))
			return Read(node, maxon::Id("color"), true);
		if (is(maxon::Id("net.spektra.node.float")))
			return Read(node, maxon::Id("value"), false);

		struct Simple
		{
			maxon::Id id;
			spkNodeType type;
		};
		const Simple simple[] = {
			{ maxon::Id("net.spektra.node.instancehighlight"), SPK_NODE_INSTANCE_HIGHLIGHT },
			{ maxon::Id("net.spektra.node.voronoi"), SPK_NODE_VORONOI },
			{ maxon::Id("net.spektra.node.cinemanoise"), SPK_NODE_C4D_NOISE },
			{ maxon::Id("net.spektra.node.cosinemix"), SPK_NODE_COSINE_MIX },
			{ maxon::Id("net.spektra.node.rayswitch"), SPK_NODE_RAY_SWITCH },
			{ maxon::Id("net.spektra.node.channelpick"), SPK_NODE_CHANNEL_PICK },
			{ maxon::Id("net.spektra.node.channelmerge"), SPK_NODE_CHANNEL_MERGE },
			{ maxon::Id("net.spektra.node.channelinvert"), SPK_NODE_CHANNEL_INVERT },
			{ maxon::Id("net.spektra.node.curvature"), SPK_NODE_CURVATURE },
			{ maxon::Id("net.spektra.node.sinewave"), SPK_NODE_SINE_WAVE },
			{ maxon::Id("net.spektra.node.imageadjustment"), SPK_NODE_IMAGE_ADJUSTMENT },
			{ maxon::Id("net.spektra.node.ridgedfractal"), SPK_NODE_RIDGED_FRACTAL },
			{ maxon::Id("net.spektra.node.outputtint"), SPK_NODE_OUTPUT_TINT },
			{ maxon::Id("net.spektra.node.imagetiles"), SPK_NODE_IMAGE_TILES },
			{ maxon::Id("net.spektra.node.image"), SPK_NODE_IMAGE }, { maxon::Id("net.spektra.node.triplanar"), SPK_NODE_TRIPLANAR },
			{ maxon::Id("net.spektra.node.noise"), SPK_NODE_NOISE }, { maxon::Id("net.spektra.node.checks"), SPK_NODE_CHECKS },
			{ maxon::Id("net.spektra.node.gradient"), SPK_NODE_GRADIENT }, { maxon::Id("net.spektra.node.falloff"), SPK_NODE_FALLOFF },
			{ maxon::Id("net.spektra.node.dirt"), SPK_NODE_DIRT }, { maxon::Id("net.spektra.node.colorcorrection"), SPK_NODE_COLOR_CORRECTION },
			{ maxon::Id("net.spektra.node.mix"), SPK_NODE_MIX }, { maxon::Id("net.spektra.node.multiply"), SPK_NODE_MULTIPLY },
			{ maxon::Id("net.spektra.node.add"), SPK_NODE_ADD }, { maxon::Id("net.spektra.node.subtract"), SPK_NODE_SUBTRACT },
			{ maxon::Id("net.spektra.node.clamp"), SPK_NODE_CLAMP }, { maxon::Id("net.spektra.node.invert"), SPK_NODE_INVERT },
			{ maxon::Id("net.spektra.node.random"), SPK_NODE_RANDOM_COLOR }, { maxon::Id("net.spektra.node.instancecolor"), SPK_NODE_INSTANCE_COLOR },
			{ maxon::Id("net.spektra.node.instancerange"), SPK_NODE_INSTANCE_RANGE }, { maxon::Id("net.spektra.node.instanceweight"), SPK_NODE_INSTANCE_WEIGHT },
			{ maxon::Id("net.spektra.node.wcoordinate"), SPK_NODE_W_COORDINATE }, { maxon::Id("net.spektra.node.side"), SPK_NODE_POLYGON_SIDE },
			{ maxon::Id("net.spektra.node.uv"), SPK_NODE_UV }, { maxon::Id("net.spektra.node.osl"), SPK_NODE_OSL } };
		spkNodeType type = SPK_NODE_TYPE_COUNT;
		for (const Simple& s : simple)
			if (s.id == asset)
				type = s.type;
		if (type == SPK_NODE_TYPE_COUNT || depth > 100)
		{
			result.value = Vector(0.5);
			return result;
		}

		// Inputs are created first: MaterialBuild::Add may move the node array.
		const UInt32 n = _build.Add(type) iferr_return;
		_known.Append(maxon::Pair<GraphNode, UInt32>(node, n)) iferr_return;
		result.node = n;
		auto constant = [&](const maxon::Id& id, Float fallback) { return Constant(node, id, fallback); };
		if (constant(maxon::Id("invert"), 0.0) > 0.5)
			_build.nodes[n].flags |= SPK_NODE_INVERT_FLAG;
		switch (type)
		{
			case SPK_NODE_IMAGE_TILES:
			case SPK_NODE_IMAGE:
			case SPK_NODE_TRIPLANAR:
			{
				const Bool data = Choice(node, maxon::Id("colorspace")) == maxon::Id("linear");
				const Filename file = GetFile(node);
				const Bool tiled = type == SPK_NODE_IMAGE_TILES || (type == SPK_NODE_IMAGE && file.GetString().Find("<UDIM>"_s, nullptr));
				UInt32 texture = SPK_NONE;
				if (tiled)
				{
					_build.nodes[n].type = SPK_NODE_IMAGE_TILES;
					_build.Assign(n, 5, constant(maxon::Id("columns"), 10), constant(maxon::Id("rows"), 100),
						constant(maxon::Id("first"), 1001), constant(maxon::Id("digits"), 4));
					maxon::String files, pattern;
					if (type == SPK_NODE_IMAGE_TILES)
					{
						Set(node, maxon::Id("empty"), true, n, 6) iferr_return;
						for (const auto& id : { maxon::Id("files"), maxon::Id("pattern") })
						{
							const GraphNode port = FindInput(node, id) iferr_return;
							const auto value = port.GetValue(maxon::EffectivePortValue, maxon::DataType::DefaultValue()) iferr_return;
							if (value.GetType().Is<maxon::String>())
							{
								auto& target = id == maxon::Id("files") ? files : pattern;
								target = value.Get<maxon::String>() iferr_return;
							}
						}
					}
					_sync.LoadTiles(_build, n, file, pattern, files, data) iferr_return;
				}
				else
				{
					texture = _sync.GetPicture(file, data, Wrap(node)) iferr_return;
				}
				if (!tiled && texture == SPK_NONE)
				{
					// Without a picture the node is white, like an empty image node.
					_build.nodes[n].type = SPK_NODE_CONSTANT;
					Set(node, maxon::Id("power"), true, n, 0) iferr_return;
					break;
				}
				_build.nodes[n].texture = texture;
				Set(node, maxon::Id("power"), true, n, 0) iferr_return;
				if (type == SPK_NODE_TRIPLANAR)
				{
					_build.SetInput(n, 1, 1.0 / maxon::Max(constant(maxon::Id("size"), 100.0), 1e-6));
					_build.SetInput(n, 2, constant(maxon::Id("blend"), 4.0));
				}
				else
				{
					_build.Assign(n, 1, constant(maxon::Id("scaleX"), 1.0), constant(maxon::Id("scaleY"), 1.0), constant(maxon::Id("offsetX"), 0.0),
						constant(maxon::Id("offsetY"), 0.0));
					_build.SetInput(n, 2, constant(maxon::Id("rotation"), 0.0) * PI2);
				}
				break;
			}
			case SPK_NODE_OSL:
			{
				const GraphNode port = FindInput(node, maxon::Id("code")) iferr_return;
				const maxon::ConstDataPtr data = port.GetValue(maxon::EffectivePortValue, maxon::DataType::DefaultValue()) iferr_return;
				maxon::BaseArray<Char> code;
				if (data.GetType().Is<maxon::String>())
				{
					const maxon::String& text = data.Get<maxon::String>() iferr_return;
					code = text.GetCString() iferr_return;
				}
				code.Append(0) iferr_return;
				spkOslParameter parameters[32];
				uint32_t count = 0;
				if (spkGetOslParameters(code.GetFirst(), parameters, 32, &count) != SPK_OK)
				{
					GePrint(FormatString("Octa: OSL Texture: @", String(spkGetLastError(), STRINGENCODING::UTF8)));
					_build.nodes[n].type = SPK_NODE_CONSTANT;
					break;
				}
				_build.nodes[n].texture = _sync.GetPicture(GetFile(node), Choice(node, maxon::Id("colorspace")) == maxon::Id("linear"), SPK_WRAP_REPEAT) iferr_return;
				for (UInt32 i = 0, slot = 0; i < maxon::Min(count, uint32_t(32)); ++i)
				{
					const spkOslParameter& p = parameters[i];
					if (p.output || p.type == 4)
						continue;
					const maxon::Id id = maxon::Id::Create(FormatString(p.type <= 1 ? "value@"_s : "input@"_s, slot + 1)) iferr_return;
					Set(node, id, p.type == 2, n, Int32(slot)) iferr_return;
					++slot;
				}
				_build.codes[n] = std::move(code);
				break;
			}
			case SPK_NODE_NOISE:
			{
				const maxon::Id kind = Choice(node, maxon::Id("type")), space = Choice(node, maxon::Id("space"));
				_build.nodes[n].variant = kind == maxon::Id("fbm") ? 1u : kind == maxon::Id("turbulence") ? 2u : kind == maxon::Id("ridged") ? 3u
					: kind == maxon::Id("cellular") ? 4u : kind == maxon::Id("marble") ? 5u : 0u;
				_build.nodes[n].space = space == maxon::Id("world") ? 1u : space == maxon::Id("uv") ? 2u : 0u;
				_build.SetInput(n, 0, 1.0 / maxon::Max(constant(maxon::Id("size"), 100.0), 1e-6));
				_build.SetInput(n, 1, constant(maxon::Id("octaves"), 5.0));
				_build.SetInput(n, 2, constant(maxon::Id("lacunarity"), 2.0));
				_build.SetInput(n, 3, constant(maxon::Id("omega"), 0.5));
				_build.SetInput(n, 4, constant(maxon::Id("offset"), 0.0));
				if (_build.nodes[n].variant == 5)
					_build.SetInput(n, 5, constant(maxon::Id("variance"), 0.2));
				const Input power = Read(node, maxon::Id("power"), true) iferr_return;
				if (power.IsLinked() || (power.value - Vector(1.0)).GetSquaredLength() > 1e-12)
				{
					const UInt32 scaled = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
					_build.Connect(n, scaled, 0);
					if (power.IsLinked())
						_build.Connect(power.node, scaled, 1);
					else
						_build.SetInput(scaled, 1, power.value);
					_known[_known.GetCount() - 1].second = scaled;
					result.node = scaled;
				}
				break;
			}
			case SPK_NODE_CHECKS:
				Set(node, maxon::Id("color1"), true, n, 0) iferr_return;
				Set(node, maxon::Id("color2"), true, n, 1) iferr_return;
				_build.Assign(n, 2, constant(maxon::Id("scaleX"), 8.0), constant(maxon::Id("scaleY"), 8.0),
					constant(maxon::Id("offsetX"), 0), constant(maxon::Id("offsetY"), 0));
				_build.SetInput(n, 3, constant(maxon::Id("angle"), 0));
				break;
			case SPK_NODE_GRADIENT:
			{
				Set(node, maxon::Id("input"), false, n, 0) iferr_return;
				const maxon::Id mode = Choice(node, maxon::Id("interpolation"));
				_build.nodes[n].variant = mode == maxon::Id("smooth") ? 1u : mode == maxon::Id("constant") ? 2u : 0u;
				const Input start = Read(node, maxon::Id("start"), true) iferr_return;
				const Input middle = Read(node, maxon::Id("middle"), true) iferr_return;
				const Input end = Read(node, maxon::Id("end"), true) iferr_return;
				const Input* stops[] = { &start, &middle, &end };
				const Float positions[] = { 0.0, maxon::Clamp01(constant(maxon::Id("position"), 0.5)), 1.0 };
				for (Int32 i = 0; i < 3; ++i)
				{
					const Vector& c = stops[i]->value;
					for (Float v : { positions[i], c.x, c.y, c.z })
					{
						_build.stops[n].Append(float(v)) iferr_return;
					}
				}
				_build.nodes[n].stopCount = 3;
				break;
			}
			case SPK_NODE_FALLOFF:
				Set(node, maxon::Id("minimum"), false, n, 0) iferr_return;
				Set(node, maxon::Id("maximum"), false, n, 1) iferr_return;
				Set(node, maxon::Id("skew"), false, n, 2) iferr_return;
				{
					const maxon::Id mode = Choice(node, maxon::Id("mode"));
					_build.nodes[n].variant = mode == maxon::Id("vector90") ? 2 : mode == maxon::Id("vector180") ? 1 : 0;
				}
				_build.SetInput(n, 3, Vector(constant(maxon::Id("directionX"), 0.0), constant(maxon::Id("directionY"), 1.0), constant(maxon::Id("directionZ"), 0.0)));
				break;
			case SPK_NODE_DIRT:
				_build.SetInput(n, 0, constant(maxon::Id("radius"), 10.0));
				_build.SetInput(n, 1, constant(maxon::Id("strength"), 1.0));
				_build.SetInput(n, 2, constant(maxon::Id("spread"), 1.0));
				break;
			case SPK_NODE_COLOR_CORRECTION:
				Set(node, maxon::Id("input"), true, n, 0) iferr_return;
				Set(node, maxon::Id("brightness"), false, n, 1) iferr_return;
				Set(node, maxon::Id("gamma"), false, n, 2) iferr_return;
				Set(node, maxon::Id("contrast"), false, n, 3) iferr_return;
				Set(node, maxon::Id("hue"), false, n, 4) iferr_return;
				Set(node, maxon::Id("saturation"), false, n, 5) iferr_return;
				Set(node, maxon::Id("gain"), false, n, 6) iferr_return;
				break;
			case SPK_NODE_MIX:
				Set(node, maxon::Id("amount"), false, n, 0) iferr_return;
				Set(node, maxon::Id("input1"), true, n, 1) iferr_return;
				Set(node, maxon::Id("input2"), true, n, 2) iferr_return;
				break;
			case SPK_NODE_MULTIPLY:
			case SPK_NODE_ADD:
			case SPK_NODE_SUBTRACT:
				Set(node, maxon::Id("input1"), true, n, 0) iferr_return;
				Set(node, maxon::Id("input2"), true, n, 1) iferr_return;
				break;
			case SPK_NODE_CLAMP:
				Set(node, maxon::Id("input"), true, n, 0) iferr_return;
				Set(node, maxon::Id("minimum"), false, n, 1) iferr_return;
				Set(node, maxon::Id("maximum"), false, n, 2) iferr_return;
				break;
			case SPK_NODE_INVERT:
				Set(node, maxon::Id("input"), true, n, 0) iferr_return;
				_build.nodes[n].flags = 0;
				break;
			case SPK_NODE_RANDOM_COLOR: _build.SetInput(n, 0, constant(maxon::Id("seed"), 0.0)); break;
			case SPK_NODE_INSTANCE_HIGHLIGHT:
				Set(node, maxon::Id("highlight"), true, n, 0) iferr_return;
				Set(node, maxon::Id("regular"), true, n, 1) iferr_return;
				_build.nodes[n].variant = UInt32(constant(maxon::Id("instanceId"), 0));
				break;
			case SPK_NODE_VORONOI:
				_build.nodes[n].variant = Choice(node, maxon::Id("mode")) == maxon::Id("cell") ? 1u : Choice(node, maxon::Id("mode")) == maxon::Id("edges") ? 2u : 0u;
				_build.nodes[n].space = constant(maxon::Id("uv"), 0) > 0.5 ? 2u : 0u;
				_build.SetInput(n, 0, constant(maxon::Id("frequency"), 12));
				_build.SetInput(n, 1, constant(maxon::Id("time"), 0));
				_build.SetInput(n, 2, constant(maxon::Id("glossy"), 0));
				break;
			case SPK_NODE_C4D_NOISE:
			{
				const auto noise = Choice(node, maxon::Id("type"));
				Set(node, maxon::Id("power"), true, n, 4) iferr_return;
				_build.nodes[n].space = constant(maxon::Id("uv"), 0) > 0.5 ? 2u : 0u;
				for (UInt32 i = 0; i <= 32; ++i)
				{
					const auto id = maxon::Id::Create(FormatString("noise@"_s, i)) iferr_return;
					if (noise == id)
						_build.nodes[n].variant = i == 32 ? 2026 : i;
				}
				_build.nodes[n].inputs[0].value[0] = float(constant(maxon::Id("scaleX"), 1));
				_build.nodes[n].inputs[0].value[1] = float(constant(maxon::Id("scaleY"), 1));
				_build.nodes[n].inputs[0].value[2] = float(constant(maxon::Id("scaleZ"), 1));
				_build.nodes[n].inputs[1].value[0] = float(constant(maxon::Id("octaves"), 5));
				_build.nodes[n].inputs[1].value[1] = float(constant(maxon::Id("lacunarity"), 2.1));
				_build.nodes[n].inputs[1].value[2] = float(constant(maxon::Id("gain"), 0.25));
				_build.nodes[n].inputs[1].value[3] = float(constant(maxon::Id("time"), 0));
				_build.nodes[n].inputs[2].value[0] = float(constant(maxon::Id("seed"), 0));
				_build.nodes[n].inputs[2].value[1] = float(constant(maxon::Id("absolute"), 0));
				_build.nodes[n].inputs[2].value[2] = float(constant(maxon::Id("use4d"), 0));
				_build.nodes[n].inputs[2].value[3] = float(constant(maxon::Id("radius"), 0));
				_build.nodes[n].inputs[3].value[0] = float(constant(maxon::Id("offsetX"), 0));
				_build.nodes[n].inputs[3].value[1] = float(constant(maxon::Id("offsetY"), 0));
				_build.nodes[n].inputs[3].value[2] = float(constant(maxon::Id("offsetZ"), 0));
				_build.nodes[n].inputs[3].value[3] = float(constant(maxon::Id("rotation"), 0));
				break;
			}
			case SPK_NODE_COSINE_MIX:
				Set(node, maxon::Id("amount"), true, n, 0) iferr_return;
				Set(node, maxon::Id("first"), true, n, 1) iferr_return;
				Set(node, maxon::Id("second"), true, n, 2) iferr_return;
				break;
			case SPK_NODE_RAY_SWITCH:
				Set(node, maxon::Id("camera"), true, n, 0) iferr_return;
				Set(node, maxon::Id("shadow"), true, n, 1) iferr_return;
				Set(node, maxon::Id("diffuse"), true, n, 2) iferr_return;
				Set(node, maxon::Id("reflection"), true, n, 3) iferr_return;
				Set(node, maxon::Id("refraction"), true, n, 4) iferr_return;
				Set(node, maxon::Id("ao"), true, n, 5) iferr_return;
				Set(node, maxon::Id("photon"), true, n, 6) iferr_return;
				break;
			case SPK_NODE_CHANNEL_PICK:
				Set(node, maxon::Id("input"), true, n, 0) iferr_return;
				_build.nodes[n].inputs[1].value[0] = float(constant(maxon::Id("channel"), 0));
				_build.nodes[n].inputs[1].value[1] = float(Conversion(Choice(node, maxon::Id("conversion"))));
				break;
			case SPK_NODE_CHANNEL_MERGE:
				Set(node, maxon::Id("red"), true, n, 0) iferr_return;
				Set(node, maxon::Id("green"), true, n, 1) iferr_return;
				Set(node, maxon::Id("blue"), true, n, 2) iferr_return;
				_build.nodes[n].inputs[3].value[0] = float(Conversion(Choice(node, maxon::Id("conversion"))));
				break;
			case SPK_NODE_CHANNEL_INVERT:
				Set(node, maxon::Id("input"), true, n, 0) iferr_return;
				_build.nodes[n].inputs[1].value[0] = float(constant(maxon::Id("red"), 0));
				_build.nodes[n].inputs[1].value[1] = float(constant(maxon::Id("green"), 0));
				_build.nodes[n].inputs[1].value[2] = float(constant(maxon::Id("blue"), 0));
				break;
			case SPK_NODE_CURVATURE:
				Set(node, maxon::Id("map"), true, n, 0) iferr_return;
				_build.nodes[n].inputs[1].value[0] = float(constant(maxon::Id("radius"), 1));
				_build.nodes[n].inputs[1].value[1] = float(constant(maxon::Id("strength"), 1));
				_build.nodes[n].inputs[1].value[2] = float(constant(maxon::Id("spread"), 1));
				_build.nodes[n].inputs[1].value[3] = float(constant(maxon::Id("mode"), 2));
				_build.nodes[n].inputs[2].value[0] = float(constant(maxon::Id("tolerance"), 0.5));
				_build.nodes[n].inputs[2].value[1] = float(constant(maxon::Id("offset"), 0.005));
				_build.nodes[n].inputs[2].value[2] = float(constant(maxon::Id("flip"), 0));
				break;
			case SPK_NODE_SINE_WAVE:
				Set(node, maxon::Id("phase"), true, n, 0) iferr_return;
				_build.nodes[n].inputs[1].value[0] = float(constant(maxon::Id("scaleX"), 1));
				_build.nodes[n].inputs[1].value[1] = float(constant(maxon::Id("scaleY"), 1));
				_build.nodes[n].inputs[1].value[2] = float(constant(maxon::Id("offsetX"), 0));
				_build.nodes[n].inputs[1].value[3] = float(constant(maxon::Id("offsetY"), 0));
				_build.nodes[n].inputs[2].value[0] = float(constant(maxon::Id("circular"), 0));
				_build.nodes[n].inputs[2].value[1] = float(constant(maxon::Id("wave"), 0));
				_build.nodes[n].inputs[2].value[2] = float(constant(maxon::Id("angle"), 0));
				break;
			case SPK_NODE_IMAGE_ADJUSTMENT:
				_build.nodes[n].flags = 0;
				Set(node, maxon::Id("input"), true, n, 0) iferr_return;
				Set(node, maxon::Id("tint"), true, n, 1) iferr_return;
				Set(node, maxon::Id("center"), true, n, 2) iferr_return;
				_build.nodes[n].inputs[3].value[0] = float(constant(maxon::Id("strength"), 1));
				_build.nodes[n].inputs[3].value[1] = float(constant(maxon::Id("bypass"), 0));
				_build.nodes[n].inputs[3].value[2] = float(constant(maxon::Id("limitHue"), 0));
				_build.nodes[n].inputs[3].value[3] = float(constant(maxon::Id("width"), 10));
				_build.nodes[n].inputs[4].value[0] = float(constant(maxon::Id("brightness"), 1));
				_build.nodes[n].inputs[4].value[1] = float(constant(maxon::Id("contrast"), 1));
				_build.nodes[n].inputs[4].value[2] = float(constant(maxon::Id("lift"), 0));
				_build.nodes[n].inputs[4].value[3] = float(constant(maxon::Id("pivot"), 0.5));
				_build.nodes[n].inputs[5].value[0] = float(constant(maxon::Id("gamma"), 1));
				_build.nodes[n].inputs[5].value[1] = float(constant(maxon::Id("shift"), 0));
				_build.nodes[n].inputs[5].value[2] = float(constant(maxon::Id("saturation"), 100));
				_build.nodes[n].inputs[5].value[3] = float(constant(maxon::Id("tintStrength"), 0));
				_build.nodes[n].inputs[6].value[0] = float(constant(maxon::Id("mapR"), 0));
				_build.nodes[n].inputs[6].value[1] = float(constant(maxon::Id("mapG"), 1));
				_build.nodes[n].inputs[6].value[2] = float(constant(maxon::Id("mapB"), 2));
				_build.nodes[n].inputs[6].value[3] = float(constant(maxon::Id("softness"), 10));
				_build.nodes[n].inputs[7].value[0] = float(constant(maxon::Id("low"), 0));
				_build.nodes[n].inputs[7].value[1] = float(constant(maxon::Id("high"), 1));
				_build.nodes[n].inputs[7].value[2] = float(constant(maxon::Id("inverse"), 0));
				if (constant(maxon::Id("remap"), 0) > 0.5) _build.nodes[n].flags |= 1u;
				if (constant(maxon::Id("levels"), 1) > 0.5) _build.nodes[n].flags |= 2u;
				if (constant(maxon::Id("colorize"), 0) > 0.5) _build.nodes[n].flags |= 4u;
				if (constant(maxon::Id("clamp"), 1) > 0.5) _build.nodes[n].flags |= 8u;
				_build.nodes[n].inputs[7].value[3] = float(constant(maxon::Id("negative"), 0));
				break;
			case SPK_NODE_RIDGED_FRACTAL:
				Set(node, maxon::Id("power"), true, n, 0) iferr_return;
				Set(node, maxon::Id("ridge"), true, n, 1) iferr_return;
				Set(node, maxon::Id("lacunarity"), true, n, 2) iferr_return;
				_build.nodes[n].inputs[3].value[0] = float(constant(maxon::Id("scaleX"), 1));
				_build.nodes[n].inputs[3].value[1] = float(constant(maxon::Id("scaleY"), 1));
				_build.nodes[n].inputs[3].value[2] = float(constant(maxon::Id("offsetX"), 0));
				_build.nodes[n].inputs[3].value[3] = float(constant(maxon::Id("offsetY"), 0));
				_build.nodes[n].inputs[4].value[0] = float(constant(maxon::Id("octaves"), 5));
				_build.nodes[n].inputs[4].value[1] = float(constant(maxon::Id("omega"), 0.5));
				_build.nodes[n].inputs[4].value[2] = float(constant(maxon::Id("angle"), 0));
				break;
			case SPK_NODE_W_COORDINATE:
				_build.SetInput(n, 0, constant(maxon::Id("translation"), 0));
				_build.SetInput(n, 1, constant(maxon::Id("scale"), 1));
				_build.SetInput(n, 2, constant(maxon::Id("border"), 0));
				break;
			case SPK_NODE_OUTPUT_TINT:
				Set(node, maxon::Id("input"), true, n, 0) iferr_return;
				Set(node, maxon::Id("shadows"), true, n, 1) iferr_return;
				Set(node, maxon::Id("midtones"), true, n, 2) iferr_return;
				Set(node, maxon::Id("highlights"), true, n, 3) iferr_return;
				_build.SetInput(n, 4, constant(maxon::Id("level"), 0.2));
				_build.SetInput(n, 5, constant(maxon::Id("strength"), 1));
				break;
			case SPK_NODE_INSTANCE_RANGE: _build.SetInput(n, 0, constant(maxon::Id("maximum"), 100.0)); break;
			case SPK_NODE_POLYGON_SIDE:
				Set(node, maxon::Id("front"), true, n, 0) iferr_return;
				Set(node, maxon::Id("back"), true, n, 1) iferr_return;
				break;
			default: break;
		}
		return result;
	}

	MaterialSync& _sync;
	const ColorSpace& _colors;
	MaterialBuild& _build;
	maxon::BaseArray<maxon::Pair<GraphNode, UInt32>> _known;
	Bool _ignoreOpacity = false;     // the opacity is used by the stack this material belongs to
	Int32 _depth = 0;               // of nested mixes
};

// ---- Writing -----------------------------------------------------------------------------------

class GraphWriter
{
public:
	using GetBuild = maxon::Delegate<const MaterialBuild*(UInt32 index)>;

	// prefix keeps the node names of several materials in one graph apart.
	GraphWriter(const maxon::nodes::NodesGraphModelRef& graph, const MaterialSync& sync, const ColorSpace& colors, const MaterialBuild& build,
		const GetBuild& getBuild, const maxon::String& prefix = maxon::String(), Int32 depth = 0)
		: _graph(graph), _sync(sync), _colors(colors), _build(build), _getBuild(getBuild), _prefix(prefix), _depth(depth) { }

	maxon::Result<GraphNode> Write()
	{
		iferr_scope;
		const spkMaterial& m = _build.values;
		if (m.mixFirst != SPK_NONE && m.mixSecond != SPK_NONE)
			return WriteMix();
		const Bool emits = m.emission[0] + m.emission[1] + m.emission[2] > 0.0f;
		// Glass that multiplies by its colour exists only as a specular material.
		// It has no coating and no sheen, so those keep the universal one and lose the tint instead.
		const Bool specular = (m.flags & SPK_MATERIAL_TINT) && m.transmission > 0.5f && !emits && m.coat <= 0.0f && m.sheen[0] + m.sheen[1] + m.sheen[2] <= 0.0f;
		const GraphNode end = AddNode(specular ? maxon::Id("net.spektra.node.specular") : maxon::Id("net.spektra.node.universal"), "material"_s) iferr_return;
		auto color = [&](const maxon::Id& port, spkPin pin, const float (&value)[3]) -> maxon::Result<void> {
			iferr_scope;
			if (!HasPort(end, port))
				return maxon::OK;
			SetColor(end, port, value) iferr_return;
			return Connect(end, port, pin);
		};
		auto scalar = [&](const maxon::Id& port, spkPin pin, Float value) -> maxon::Result<void> {
			iferr_scope;
			if (!HasPort(end, port))
				return maxon::OK;
			SetFloat(end, port, value) iferr_return;
			return Connect(end, port, pin);
		};
		auto option = [&](const maxon::Id& port, Bool value) -> maxon::Result<void> {
			return HasPort(end, port) ? SetValue(end, port, maxon::Bool(value)) : maxon::Result<void>(maxon::OK);
		};
		color(maxon::Id("albedo"), SPK_PIN_BASE_COLOR, m.baseColor) iferr_return;
		color(maxon::Id("specular"), SPK_PIN_SPECULAR, m.specular) iferr_return;
		scalar(maxon::Id("metallic"), SPK_PIN_METALLIC, m.metallic) iferr_return;
		scalar(maxon::Id("roughness"), SPK_PIN_ROUGHNESS, m.roughness) iferr_return;
		scalar(maxon::Id("anisotropy"), SPK_PIN_ANISOTROPY, m.anisotropy) iferr_return;
		scalar(maxon::Id("rotation"), SPK_PIN_ROTATION, m.rotation / PI2) iferr_return;
		scalar(maxon::Id("index"), SPK_PIN_IOR, m.ior) iferr_return;
		// Inverse of spkDispersionFromAbbe, which is linear in 1 / V.
		const Float unit = spkDispersionFromAbbe(m.ior, 1.0f);
		scalar(maxon::Id("abbe"), SPK_PIN_COUNT, m.dispersion > 0.0f ? unit / m.dispersion : 0.0) iferr_return;
		scalar(maxon::Id("transmission"), SPK_PIN_TRANSMISSION, m.transmission) iferr_return;
		color(maxon::Id("transmissionColor"), SPK_PIN_TRANSMISSION_COLOR, m.transmissionColor) iferr_return;
		scalar(maxon::Id("transmissionDepth"), SPK_PIN_COUNT, m.transmissionDepth) iferr_return;
		option(maxon::Id("thinWall"), (m.flags & SPK_MATERIAL_THIN_WALL) != 0) iferr_return;
		scalar(maxon::Id("diffuseTransmission"), SPK_PIN_DIFFUSE_TRANSMISSION, m.diffuseTransmission) iferr_return;
		color(maxon::Id("diffuseTransmissionColor"), SPK_PIN_DIFFUSE_TRANSMISSION_COLOR, m.diffuseTransmissionColor) iferr_return;
		scalar(maxon::Id("coating"), SPK_PIN_COAT, m.coat) iferr_return;
		scalar(maxon::Id("coatingRoughness"), SPK_PIN_COAT_ROUGHNESS, m.coatRoughness) iferr_return;
		scalar(maxon::Id("coatingIndex"), SPK_PIN_COAT_IOR, m.coatIor) iferr_return;
		color(maxon::Id("sheen"), SPK_PIN_SHEEN, m.sheen) iferr_return;
		scalar(maxon::Id("sheenRoughness"), SPK_PIN_SHEEN_ROUGHNESS, m.sheenRoughness) iferr_return;
		scalar(maxon::Id("filmIndex"), SPK_PIN_FILM_IOR, m.filmIor) iferr_return;
		SetFloat(end, maxon::Id("filmWidth"), m.filmThickness / 1000.0) iferr_return;
		for (const spkPinLink& link : _build.links)
			if (link.pin == SPK_PIN_FILM_THICKNESS)
			{
				// The pin of the engine is in nanometres, the port in micrometres.
				const GraphNode scaled = AddNode(maxon::Id("net.spektra.node.multiply"), "filmscale"_s) iferr_return;
				const float factor[3] = { 0.001f, 0.001f, 0.001f };
				SetColor(scaled, maxon::Id("input2"), factor) iferr_return;
				ConnectNode(scaled, maxon::Id("input1"), link.node) iferr_return;
				ConnectPorts(scaled, end, maxon::Id("filmWidth")) iferr_return;
			}
		if (m.flags & SPK_MATERIAL_SCATTER)
		{
			option(maxon::Id("medium"), true) iferr_return;
			color(maxon::Id("mediumColor"), SPK_PIN_MEDIUM_ALBEDO, m.mediumAlbedo) iferr_return;
			const Float scale = maxon::Max(maxon::Max(m.mediumRadius[0], m.mediumRadius[1]), maxon::Max(m.mediumRadius[2], 1e-6f));
			const float radius[3] = { float(m.mediumRadius[0] / scale), float(m.mediumRadius[1] / scale), float(m.mediumRadius[2] / scale) };
			color(maxon::Id("mediumRadius"), SPK_PIN_MEDIUM_RADIUS, radius) iferr_return;
			SetFloat(end, maxon::Id("mediumScale"), scale) iferr_return;
			SetFloat(end, maxon::Id("mediumPhase"), m.mediumAnisotropy) iferr_return;
		}
		scalar(maxon::Id("opacity"), SPK_PIN_OPACITY, m.opacity) iferr_return;
		if (emits)
		{
			// The node keeps the colour in 0..1 and the brightness apart.
			const float peak = maxon::Max(maxon::Max(m.emission[0], m.emission[1]), m.emission[2]);
			const float tint[3] = { m.emission[0] / peak, m.emission[1] / peak, m.emission[2] / peak };
			color(maxon::Id("emission"), SPK_PIN_EMISSION, tint) iferr_return;
			SetFloat(end, maxon::Id("emissionPower"), peak) iferr_return;
			option(maxon::Id("doubleSided"), (m.flags & SPK_MATERIAL_EMIT_FRONT) == 0) iferr_return;
			option(maxon::Id("transparentEmission"), (m.flags & SPK_MATERIAL_EMIT_TRANSPARENT) != 0) iferr_return;
		}
		SetFloat(end, maxon::Id("normalStrength"), m.normalScale) iferr_return;
		SetFloat(end, maxon::Id("bumpHeight"), m.normalScale) iferr_return;
		Connect(end, maxon::Id("normal"), SPK_PIN_NORMAL) iferr_return;
		Connect(end, maxon::Id("bump"), SPK_PIN_BUMP) iferr_return;
		WriteDisplacement(end) iferr_return;
		return end;
	}

private:
	maxon::Result<void> WriteDisplacement(const GraphNode& end)
	{
		iferr_scope;
		const Displacement& source = _build.displacement;
		if (!source.IsUsed() || !source.picture.IsPopulated())
			return maxon::OK;
		const spkDisplacement& d = source.values;
		const GraphNode image = AddNode(maxon::Id("net.spektra.node.image"), "displacement"_s) iferr_return;
		SetValue(image, maxon::Id("file"), MaxonConvert(source.picture, MAXONCONVERTMODE::READ)) iferr_return;
		SetChoice(image, maxon::Id("colorspace"), source.linear ? maxon::Id("linear") : maxon::Id("srgb")) iferr_return;
		SetFloat(image, maxon::Id("rotation"), d.rotation / PI2) iferr_return;
		spkNode flags = {};
		flags.flags = d.invert ? SPK_NODE_INVERT_FLAG : 0;
		SetFlag(image, flags) iferr_return;
		SetChoice(image, maxon::Id("wrap"), d.wrap == SPK_WRAP_MIRROR ? maxon::Id("mirror") : d.wrap == SPK_WRAP_CLAMP ? maxon::Id("clamp")
			: d.wrap == SPK_WRAP_BLACK ? maxon::Id("black") : maxon::Id("repeat")) iferr_return;
		SetFloat(image, maxon::Id("scaleX"), d.scale[0]) iferr_return;
		SetFloat(image, maxon::Id("scaleY"), d.scale[1]) iferr_return;
		SetFloat(image, maxon::Id("offsetX"), d.offset[0]) iferr_return;
		SetFloat(image, maxon::Id("offsetY"), d.offset[1]) iferr_return;
		SetFloat(end, maxon::Id("displacementHeight"), d.height3d) iferr_return;
		SetFloat(end, maxon::Id("displacementMid"), d.midLevel) iferr_return;
		const maxon::Id details[] = { maxon::Id("d256"), maxon::Id("d512"), maxon::Id("d1024"), maxon::Id("d2048"), maxon::Id("d4096"), maxon::Id("d8192") };
		Int32 detail = 0;
		while (detail < 5 && (256u << detail) < d.levelOfDetail)
			++detail;
		SetChoice(end, maxon::Id("displacementDetail"), d.levelOfDetail == 0 ? maxon::Id("d0") : details[detail]) iferr_return;
		return ConnectPorts(image, end, maxon::Id("displacement"));
	}

	maxon::Result<GraphNode> WriteMix()
	{
		iferr_scope;
		const GraphNode end = AddNode(maxon::Id("net.spektra.node.mixmaterial"), "material"_s) iferr_return;
		SetFloat(end, maxon::Id("amount"), _build.values.mixAmount) iferr_return;
		Connect(end, maxon::Id("amount"), SPK_PIN_MIX_AMOUNT) iferr_return;
		const UInt32 inputs[2] = { _build.values.mixFirst, _build.values.mixSecond };
		for (Int32 i = 0; i < 2; ++i)
		{
			const MaterialBuild* child = _getBuild ? _getBuild(inputs[i]) : nullptr;
			if (!child || _depth >= 7)
				continue;
			GraphWriter writer(_graph, _sync, _colors, *child, _getBuild, _prefix + (i == 0 ? "a"_s : "b"_s), _depth + 1);
			const GraphNode source = writer.Write() iferr_return;
			ConnectPorts(source, end, i == 0 ? maxon::Id("material1") : maxon::Id("material2")) iferr_return;
		}
		return end;
	}

	maxon::Result<GraphNode> AddNode(const maxon::Id& asset, const maxon::String& name)
	{
		iferr_scope;
		const maxon::nodes::NodeTemplate node = maxon::nodes::NodesLib::LoadTemplate(maxon::AssetInterface::GetBuiltinRepository(), asset) iferr_return;
		const maxon::Id id = maxon::Id::Create(_prefix + name) iferr_return;
		return _graph.AddChild(id, node);
	}
	static Bool HasPort(const GraphNode& node, const maxon::Id& port)
	{
		iferr_scope_handler
		{
			return false;
		};
		const GraphNode found = node.GetInputs().FindChild(port) iferr_return;
		return found.IsPopulated();
	}
	static maxon::Result<void> ConnectPorts(const GraphNode& source, const GraphNode& node, const maxon::Id& port)
	{
		iferr_scope;
		const GraphNode out = source.GetOutputs().FindChild(maxon::Id("result")) iferr_return;
		const GraphNode in = Port(node, port) iferr_return;
		out.Connect(in) iferr_return;
		return maxon::OK;
	}
	static maxon::Result<GraphNode> Port(const GraphNode& node, const maxon::Id& port)
	{
		iferr_scope;
		const GraphNode result = node.GetInputs().FindChild(port) iferr_return;
		if (!result.IsPopulated())
			return maxon::IllegalArgumentError(MAXON_SOURCE_LOCATION, FormatString("The node has no port @.", port));
		return result;
	}
	template <typename T>
	static maxon::Result<void> SetValue(const GraphNode& node, const maxon::Id& port, const T& value)
	{
		iferr_scope;
		const GraphNode target = Port(node, port) iferr_return;
		target.SetPortValue(value) iferr_return;
		return maxon::OK;
	}
	static maxon::Result<void> SetFloat(const GraphNode& node, const maxon::Id& port, Float value) { return SetValue(node, port, maxon::Float(value)); }
	static maxon::Result<void> SetChoice(const GraphNode& node, const maxon::Id& port, const maxon::Id& value)
	{
		iferr_scope;
		maxon::InternedId id;
		id.Init(value) iferr_return;
		return SetValue(node, port, id);
	}
	static maxon::Result<void> SetFlag(const GraphNode& node, const spkNode& n)
	{
		return SetValue(node, maxon::Id("invert"), maxon::Bool((n.flags & SPK_NODE_INVERT_FLAG) != 0));
	}
	maxon::Result<void> SetColor(const GraphNode& node, const maxon::Id& port, const float* linear)
	{
		const Vector c = LinearToPort(_colors, Vector(linear[0], linear[1], linear[2]));
		return SetValue(node, port, maxon::Color(c.x, c.y, c.z));
	}
	maxon::Result<void> Connect(const GraphNode& node, const maxon::Id& port, spkPin pin)
	{
		iferr_scope;
		for (const spkPinLink& link : _build.links)
			if (link.pin == pin)
			{
				ConnectNode(node, port, link.node) iferr_return;
			}
		return maxon::OK;
	}
	maxon::Result<void> ConnectNode(const GraphNode& node, const maxon::Id& port, UInt32 index)
	{
		iferr_scope;
		const GraphNode source = WriteNode(index) iferr_return;
		return ConnectPorts(source, node, port);
	}
	// Port of an engine node: linked, or a constant.
	maxon::Result<void> WriteInput(const GraphNode& node, const maxon::Id& port, UInt32 index, Int32 input, Bool isColor)
	{
		iferr_scope;
		const spkNodeInput& in = _build.nodes[index].inputs[input];
		if (in.node != SPK_NONE)
			return ConnectNode(node, port, in.node);
		return isColor ? SetColor(node, port, in.value) : SetFloat(node, port, in.value[0]);
	}

	// More colours than the gradient node has: every further colour is mixed in over its segment.
	maxon::Result<GraphNode> WriteRamp(UInt32 index, const maxon::String& name)
	{
		iferr_scope;
		const maxon::BaseArray<float>& stops = _build.stops[index];
		const spkNode& n = _build.nodes[index];
		if (n.variant == 1)
			GePrint("Octa: a smooth gradient of more than three colours became linear"_s);
		auto grey = [this](const GraphNode& target, const maxon::Id& port, float v) -> maxon::Result<void> {
			const float color[4] = { v, v, v, 1.0f };
			return SetColor(target, port, color);
		};
		GraphNode result;
		for (Int i = 1; i < stops.GetCount() / 4; ++i)
		{
			const float* from = &stops[(i - 1) * 4];
			const float* to = &stops[i * 4];
			const Bool steps = n.variant == 2;
			const maxon::String part = FormatString("@_@", name, i);
			const GraphNode shift = AddNode(maxon::Id("net.spektra.node.subtract"), part + "a"_s) iferr_return;
			WriteInput(shift, maxon::Id("input1"), index, 0, true) iferr_return;
			grey(shift, maxon::Id("input2"), steps ? to[0] : from[0]) iferr_return;
			const GraphNode scale = AddNode(maxon::Id("net.spektra.node.multiply"), part + "b"_s) iferr_return;
			ConnectPorts(shift, scale, maxon::Id("input1")) iferr_return;
			grey(scale, maxon::Id("input2"), steps ? 1e6f : 1.0f / maxon::Max(to[0] - from[0], 1e-6f)) iferr_return;
			const GraphNode clamp = AddNode(maxon::Id("net.spektra.node.clamp"), part + "c"_s) iferr_return;
			ConnectPorts(scale, clamp, maxon::Id("input")) iferr_return;
			const GraphNode mix = AddNode(maxon::Id("net.spektra.node.mix"), part + "d"_s) iferr_return;
			ConnectPorts(clamp, mix, maxon::Id("amount")) iferr_return;
			if (result.IsPopulated())
			{
				ConnectPorts(result, mix, maxon::Id("input1")) iferr_return;
			}
			else
			{
				SetColor(mix, maxon::Id("input1"), from + 1) iferr_return;
			}
			SetColor(mix, maxon::Id("input2"), to + 1) iferr_return;
			result = mix;
		}
		return result;
	}

	maxon::Result<GraphNode> WriteNode(UInt32 index)
	{
		iferr_scope;
		for (const auto& known : _known)
			if (known.first == index)
				return known.second;
		const spkNode& n = _build.nodes[index];
		const maxon::String name = FormatString("node@", index);
		GraphNode node;
		switch (n.type)
		{
			case SPK_NODE_IMAGE_TILES:
			case SPK_NODE_IMAGE:
			case SPK_NODE_TRIPLANAR:
			{
				const Bool triplanar = n.type == SPK_NODE_TRIPLANAR;
				const Bool tiled = n.type == SPK_NODE_IMAGE_TILES;
				node = AddNode(tiled ? maxon::Id("net.spektra.node.imagetiles") : triplanar ? maxon::Id("net.spektra.node.triplanar") : maxon::Id("net.spektra.node.image"), name) iferr_return;
				MaterialSync::Picture picture{};
				if (tiled)
				{
					const char* fields[] = { "columns", "rows", "first", "digits" };
					for (Int32 i = 0; i < 4; ++i)
					{
						const auto id = maxon::Id::Create(String(fields[i])) iferr_return;
						SetValue(node, id, maxon::Int(n.inputs[5].value[i])) iferr_return;
					}
					WriteInput(node, maxon::Id("empty"), index, 6, true) iferr_return;
					maxon::String files;
					UInt32 cursor = 0;
					for (UInt32 i = 0; i < n.tileCount; ++i)
					{
						const spkNode& tile = _build.nodes[n.firstTile + i];
						picture = _sync.GetRecorded(tile.texture);
						while (cursor < tile.variant)
						{
							files += ";"_s;
							++cursor;
						}
						files += picture.name.GetString();
					}
					SetValue(node, maxon::Id("files"), files) iferr_return;
				}
				else
				{
					picture = _sync.GetRecorded(n.texture);
					SetValue(node, maxon::Id("file"), MaxonConvert(picture.name, MAXONCONVERTMODE::READ)) iferr_return;
				}
				SetChoice(node, maxon::Id("colorspace"), picture.data ? maxon::Id("linear") : maxon::Id("srgb")) iferr_return;
				WriteInput(node, maxon::Id("power"), index, 0, true) iferr_return;
				if (triplanar)
				{
					SetFloat(node, maxon::Id("size"), 1.0 / maxon::Max(Float(n.inputs[1].value[0]), 1e-9)) iferr_return;
					SetFloat(node, maxon::Id("blend"), n.inputs[2].value[0]) iferr_return;
				}
				else
				{
					SetFloat(node, maxon::Id("scaleX"), n.inputs[1].value[0]) iferr_return;
					SetFloat(node, maxon::Id("scaleY"), n.inputs[1].value[1]) iferr_return;
					SetFloat(node, maxon::Id("offsetX"), n.inputs[1].value[2]) iferr_return;
					SetFloat(node, maxon::Id("offsetY"), n.inputs[1].value[3]) iferr_return;
					SetFloat(node, maxon::Id("rotation"), n.inputs[2].value[0] / PI2) iferr_return;
					SetFlag(node, n) iferr_return;
					if (!tiled)
					{
						SetChoice(node, maxon::Id("wrap"), picture.wrap == SPK_WRAP_MIRROR ? maxon::Id("mirror") : picture.wrap == SPK_WRAP_CLAMP ? maxon::Id("clamp")
						: picture.wrap == SPK_WRAP_BLACK ? maxon::Id("black") : maxon::Id("repeat")) iferr_return;
					}
				}
				break;
			}
			case SPK_NODE_MIX:
				node = AddNode(maxon::Id("net.spektra.node.mix"), name) iferr_return;
				WriteInput(node, maxon::Id("amount"), index, 0, false) iferr_return;
				WriteInput(node, maxon::Id("input1"), index, 1, true) iferr_return;
				WriteInput(node, maxon::Id("input2"), index, 2, true) iferr_return;
				break;
			case SPK_NODE_INVERT:
				node = AddNode(maxon::Id("net.spektra.node.invert"), name) iferr_return;
				WriteInput(node, maxon::Id("input"), index, 0, true) iferr_return;
				break;
			case SPK_NODE_CONSTANT:
				node = AddNode(maxon::Id("net.spektra.node.rgb"), name) iferr_return;
				SetColor(node, maxon::Id("color"), n.inputs[0].value) iferr_return;
				break;
			case SPK_NODE_MULTIPLY:
			case SPK_NODE_ADD:
			case SPK_NODE_SUBTRACT:
				node = AddNode(n.type == SPK_NODE_MULTIPLY ? maxon::Id("net.spektra.node.multiply") : n.type == SPK_NODE_ADD ? maxon::Id("net.spektra.node.add")
					: maxon::Id("net.spektra.node.subtract"), name) iferr_return;
				WriteInput(node, maxon::Id("input1"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("input2"), index, 1, true) iferr_return;
				break;
			case SPK_NODE_CLAMP:
				node = AddNode(maxon::Id("net.spektra.node.clamp"), name) iferr_return;
				WriteInput(node, maxon::Id("input"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("minimum"), index, 1, false) iferr_return;
				WriteInput(node, maxon::Id("maximum"), index, 2, false) iferr_return;
				break;
			case SPK_NODE_COLOR_CORRECTION:
				node = AddNode(maxon::Id("net.spektra.node.colorcorrection"), name) iferr_return;
				WriteInput(node, maxon::Id("input"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("brightness"), index, 1, false) iferr_return;
				WriteInput(node, maxon::Id("gamma"), index, 2, false) iferr_return;
				WriteInput(node, maxon::Id("contrast"), index, 3, false) iferr_return;
				WriteInput(node, maxon::Id("hue"), index, 4, false) iferr_return;
				WriteInput(node, maxon::Id("saturation"), index, 5, false) iferr_return;
				WriteInput(node, maxon::Id("gain"), index, 6, false) iferr_return;
				SetFlag(node, n) iferr_return;
				break;
			case SPK_NODE_DIRT:
				node = AddNode(maxon::Id("net.spektra.node.dirt"), name) iferr_return;
				SetFloat(node, maxon::Id("radius"), n.inputs[0].value[0]) iferr_return;
				SetFloat(node, maxon::Id("strength"), n.inputs[1].value[0]) iferr_return;
				SetFloat(node, maxon::Id("spread"), n.inputs[2].value[0]) iferr_return;
				SetFlag(node, n) iferr_return;
				break;
			case SPK_NODE_NOISE:
			{
				node = AddNode(maxon::Id("net.spektra.node.noise"), name) iferr_return;
				const maxon::Id types[] = { maxon::Id("perlin"), maxon::Id("fbm"), maxon::Id("turbulence"), maxon::Id("ridged"), maxon::Id("cellular"), maxon::Id("marble") };
				const maxon::Id spaces[] = { maxon::Id("object"), maxon::Id("world"), maxon::Id("uv") };
				SetChoice(node, maxon::Id("type"), types[maxon::Min(n.variant, UInt32(5))]) iferr_return;
				SetChoice(node, maxon::Id("space"), spaces[maxon::Min(n.space, UInt32(2))]) iferr_return;
				SetFloat(node, maxon::Id("size"), 1.0 / maxon::Max(Float(n.inputs[0].value[0]), 1e-9)) iferr_return;
				SetValue(node, maxon::Id("octaves"), maxon::Int(n.inputs[1].value[0])) iferr_return;
				SetFloat(node, maxon::Id("lacunarity"), n.inputs[2].value[0]) iferr_return;
				SetFloat(node, maxon::Id("omega"), n.inputs[3].value[0]) iferr_return;
				SetFloat(node, maxon::Id("offset"), n.inputs[4].value[1]) iferr_return;
				SetFloat(node, maxon::Id("variance"), n.variant == 5 ? n.inputs[5].value[0] : 0.2) iferr_return;
				break;
			}
			case SPK_NODE_FALLOFF:
				node = AddNode(maxon::Id("net.spektra.node.falloff"), name) iferr_return;
				WriteInput(node, maxon::Id("minimum"), index, 0, false) iferr_return;
				WriteInput(node, maxon::Id("maximum"), index, 1, false) iferr_return;
				WriteInput(node, maxon::Id("skew"), index, 2, false) iferr_return;
				SetChoice(node, maxon::Id("mode"), n.variant == 0 ? maxon::Id("eye") : n.variant == 2 ? maxon::Id("vector90") : maxon::Id("vector180")) iferr_return;
				SetFloat(node, maxon::Id("directionX"), n.inputs[3].value[0]) iferr_return;
				SetFloat(node, maxon::Id("directionY"), n.inputs[3].value[1]) iferr_return;
				SetFloat(node, maxon::Id("directionZ"), n.inputs[3].value[2]) iferr_return;
				break;
			case SPK_NODE_INSTANCE_HIGHLIGHT:
				node = AddNode(maxon::Id("net.spektra.node.instancehighlight"), name) iferr_return;
				WriteInput(node, maxon::Id("highlight"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("regular"), index, 1, true) iferr_return;
				SetValue(node, maxon::Id("instanceId"), maxon::Int(n.variant)) iferr_return;
				SetFlag(node, n) iferr_return;
				break;
			case SPK_NODE_VORONOI:
				node = AddNode(maxon::Id("net.spektra.node.voronoi"), name) iferr_return;
				SetChoice(node, maxon::Id("mode"), n.variant == 1 ? maxon::Id("cell") : n.variant == 2 ? maxon::Id("edges") : maxon::Id("distance")) iferr_return;
				SetFloat(node, maxon::Id("frequency"), n.inputs[0].value[0]) iferr_return;
				SetFloat(node, maxon::Id("time"), n.inputs[1].value[0]) iferr_return;
				SetValue(node, maxon::Id("glossy"), n.inputs[2].value[0] > 0.5f) iferr_return;
				SetValue(node, maxon::Id("uv"), n.space == 2) iferr_return;
				break;
			case SPK_NODE_C4D_NOISE:
				node = AddNode(maxon::Id("net.spektra.node.cinemanoise"), name) iferr_return;
				WriteInput(node, maxon::Id("power"), index, 4, true) iferr_return;
				SetValue(node, maxon::Id("uv"), n.space == 2) iferr_return;
				{
					const auto id = maxon::Id::Create(FormatString("noise@"_s, n.variant == 2026 ? 32u : n.variant)) iferr_return;
					SetChoice(node, maxon::Id("type"), id) iferr_return;
				}
				SetFloat(node, maxon::Id("scaleX"), n.inputs[0].value[0]) iferr_return;
				SetFloat(node, maxon::Id("scaleY"), n.inputs[0].value[1]) iferr_return;
				SetFloat(node, maxon::Id("scaleZ"), n.inputs[0].value[2]) iferr_return;
				SetFloat(node, maxon::Id("octaves"), n.inputs[1].value[0]) iferr_return;
				SetFloat(node, maxon::Id("lacunarity"), n.inputs[1].value[1]) iferr_return;
				SetFloat(node, maxon::Id("gain"), n.inputs[1].value[2]) iferr_return;
				SetFloat(node, maxon::Id("time"), n.inputs[1].value[3]) iferr_return;
				SetValue(node, maxon::Id("seed"), maxon::Int(n.inputs[2].value[0])) iferr_return;
				SetValue(node, maxon::Id("absolute"), n.inputs[2].value[1] > 0.5f) iferr_return;
				SetValue(node, maxon::Id("use4d"), n.inputs[2].value[2] > 0.5f) iferr_return;
				SetFloat(node, maxon::Id("radius"), n.inputs[2].value[3]) iferr_return;
				SetFloat(node, maxon::Id("offsetX"), n.inputs[3].value[0]) iferr_return;
				SetFloat(node, maxon::Id("offsetY"), n.inputs[3].value[1]) iferr_return;
				SetFloat(node, maxon::Id("offsetZ"), n.inputs[3].value[2]) iferr_return;
				SetFloat(node, maxon::Id("rotation"), n.inputs[3].value[3]) iferr_return;
				break;
			case SPK_NODE_COSINE_MIX:
				node = AddNode(maxon::Id("net.spektra.node.cosinemix"), name) iferr_return;
				WriteInput(node, maxon::Id("amount"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("first"), index, 1, true) iferr_return;
				WriteInput(node, maxon::Id("second"), index, 2, true) iferr_return;
				break;
			case SPK_NODE_RAY_SWITCH:
				node = AddNode(maxon::Id("net.spektra.node.rayswitch"), name) iferr_return;
				WriteInput(node, maxon::Id("camera"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("shadow"), index, 1, true) iferr_return;
				WriteInput(node, maxon::Id("diffuse"), index, 2, true) iferr_return;
				WriteInput(node, maxon::Id("reflection"), index, 3, true) iferr_return;
				WriteInput(node, maxon::Id("refraction"), index, 4, true) iferr_return;
				WriteInput(node, maxon::Id("ao"), index, 5, true) iferr_return;
				WriteInput(node, maxon::Id("photon"), index, 6, true) iferr_return;
				break;
			case SPK_NODE_CHANNEL_PICK:
				node = AddNode(maxon::Id("net.spektra.node.channelpick"), name) iferr_return;
				WriteInput(node, maxon::Id("input"), index, 0, true) iferr_return;
				SetValue(node, maxon::Id("channel"), maxon::Int(n.inputs[1].value[0])) iferr_return;
				SetChoice(node, maxon::Id("conversion"), ConversionIds()[maxon::ClampValue(Int32(n.inputs[1].value[1]), 0, 10)]) iferr_return;
				break;
			case SPK_NODE_CHANNEL_MERGE:
				node = AddNode(maxon::Id("net.spektra.node.channelmerge"), name) iferr_return;
				WriteInput(node, maxon::Id("red"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("green"), index, 1, true) iferr_return;
				WriteInput(node, maxon::Id("blue"), index, 2, true) iferr_return;
				SetChoice(node, maxon::Id("conversion"), ConversionIds()[maxon::ClampValue(Int32(n.inputs[3].value[0]), 0, 10)]) iferr_return;
				break;
			case SPK_NODE_CHANNEL_INVERT:
				node = AddNode(maxon::Id("net.spektra.node.channelinvert"), name) iferr_return;
				WriteInput(node, maxon::Id("input"), index, 0, true) iferr_return;
				SetValue(node, maxon::Id("red"), n.inputs[1].value[0] > 0.5f) iferr_return;
				SetValue(node, maxon::Id("green"), n.inputs[1].value[1] > 0.5f) iferr_return;
				SetValue(node, maxon::Id("blue"), n.inputs[1].value[2] > 0.5f) iferr_return;
				break;
			case SPK_NODE_CURVATURE:
				node = AddNode(maxon::Id("net.spektra.node.curvature"), name) iferr_return;
				WriteInput(node, maxon::Id("map"), index, 0, true) iferr_return;
				SetFloat(node, maxon::Id("radius"), n.inputs[1].value[0]) iferr_return;
				SetFloat(node, maxon::Id("strength"), n.inputs[1].value[1]) iferr_return;
				SetFloat(node, maxon::Id("spread"), n.inputs[1].value[2]) iferr_return;
				SetValue(node, maxon::Id("mode"), maxon::Int(n.inputs[1].value[3])) iferr_return;
				SetFloat(node, maxon::Id("tolerance"), n.inputs[2].value[0]) iferr_return;
				SetFloat(node, maxon::Id("offset"), n.inputs[2].value[1]) iferr_return;
				SetValue(node, maxon::Id("flip"), n.inputs[2].value[2] > 0.5f) iferr_return;
				break;
			case SPK_NODE_SINE_WAVE:
				node = AddNode(maxon::Id("net.spektra.node.sinewave"), name) iferr_return;
				WriteInput(node, maxon::Id("phase"), index, 0, true) iferr_return;
				SetFloat(node, maxon::Id("scaleX"), n.inputs[1].value[0]) iferr_return;
				SetFloat(node, maxon::Id("scaleY"), n.inputs[1].value[1]) iferr_return;
				SetFloat(node, maxon::Id("offsetX"), n.inputs[1].value[2]) iferr_return;
				SetFloat(node, maxon::Id("offsetY"), n.inputs[1].value[3]) iferr_return;
				SetValue(node, maxon::Id("circular"), n.inputs[2].value[0] > 0.5f) iferr_return;
				SetValue(node, maxon::Id("wave"), maxon::Int(n.inputs[2].value[1])) iferr_return;
				SetFloat(node, maxon::Id("angle"), n.inputs[2].value[2]) iferr_return;
				break;
			case SPK_NODE_IMAGE_ADJUSTMENT:
				node = AddNode(maxon::Id("net.spektra.node.imageadjustment"), name) iferr_return;
				WriteInput(node, maxon::Id("input"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("tint"), index, 1, true) iferr_return;
				WriteInput(node, maxon::Id("center"), index, 2, true) iferr_return;
				SetFloat(node, maxon::Id("strength"), n.inputs[3].value[0]) iferr_return;
				SetValue(node, maxon::Id("bypass"), n.inputs[3].value[1] > 0.5f) iferr_return;
				SetValue(node, maxon::Id("limitHue"), n.inputs[3].value[2] > 0.5f) iferr_return;
				SetFloat(node, maxon::Id("width"), n.inputs[3].value[3]) iferr_return;
				SetFloat(node, maxon::Id("brightness"), n.inputs[4].value[0]) iferr_return;
				SetFloat(node, maxon::Id("contrast"), n.inputs[4].value[1]) iferr_return;
				SetFloat(node, maxon::Id("lift"), n.inputs[4].value[2]) iferr_return;
				SetFloat(node, maxon::Id("pivot"), n.inputs[4].value[3]) iferr_return;
				SetFloat(node, maxon::Id("gamma"), n.inputs[5].value[0]) iferr_return;
				SetFloat(node, maxon::Id("shift"), n.inputs[5].value[1]) iferr_return;
				SetFloat(node, maxon::Id("saturation"), n.inputs[5].value[2]) iferr_return;
				SetFloat(node, maxon::Id("tintStrength"), n.inputs[5].value[3]) iferr_return;
				SetValue(node, maxon::Id("mapR"), maxon::Int(n.inputs[6].value[0])) iferr_return;
				SetValue(node, maxon::Id("mapG"), maxon::Int(n.inputs[6].value[1])) iferr_return;
				SetValue(node, maxon::Id("mapB"), maxon::Int(n.inputs[6].value[2])) iferr_return;
				SetFloat(node, maxon::Id("softness"), n.inputs[6].value[3]) iferr_return;
				SetFloat(node, maxon::Id("low"), n.inputs[7].value[0]) iferr_return;
				SetFloat(node, maxon::Id("high"), n.inputs[7].value[1]) iferr_return;
				SetValue(node, maxon::Id("inverse"), n.inputs[7].value[2] > 0.5f) iferr_return;
				SetValue(node, maxon::Id("remap"), (n.flags & 1u) != 0) iferr_return;
				SetValue(node, maxon::Id("levels"), (n.flags & 2u) != 0) iferr_return;
				SetValue(node, maxon::Id("colorize"), (n.flags & 4u) != 0) iferr_return;
				SetValue(node, maxon::Id("clamp"), (n.flags & 8u) != 0) iferr_return;
				SetValue(node, maxon::Id("negative"), n.inputs[7].value[3] > 0.5f) iferr_return;
				break;
			case SPK_NODE_RIDGED_FRACTAL:
				node = AddNode(maxon::Id("net.spektra.node.ridgedfractal"), name) iferr_return;
				WriteInput(node, maxon::Id("power"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("ridge"), index, 1, true) iferr_return;
				WriteInput(node, maxon::Id("lacunarity"), index, 2, true) iferr_return;
				SetFloat(node, maxon::Id("scaleX"), n.inputs[3].value[0]) iferr_return;
				SetFloat(node, maxon::Id("scaleY"), n.inputs[3].value[1]) iferr_return;
				SetFloat(node, maxon::Id("offsetX"), n.inputs[3].value[2]) iferr_return;
				SetFloat(node, maxon::Id("offsetY"), n.inputs[3].value[3]) iferr_return;
				SetFloat(node, maxon::Id("octaves"), n.inputs[4].value[0]) iferr_return;
				SetFloat(node, maxon::Id("omega"), n.inputs[4].value[1]) iferr_return;
				SetFloat(node, maxon::Id("angle"), n.inputs[4].value[2]) iferr_return;
				break;
			case SPK_NODE_W_COORDINATE:
				node = AddNode(maxon::Id("net.spektra.node.wcoordinate"), name) iferr_return;
				SetFloat(node, maxon::Id("translation"), n.inputs[0].value[0]) iferr_return;
				SetFloat(node, maxon::Id("scale"), n.inputs[1].value[0]) iferr_return;
				SetValue(node, maxon::Id("border"), maxon::Int(n.inputs[2].value[0])) iferr_return;
				SetFlag(node, n) iferr_return;
				break;
			case SPK_NODE_POLYGON_SIDE:
				node = AddNode(maxon::Id("net.spektra.node.side"), name) iferr_return;
				WriteInput(node, maxon::Id("front"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("back"), index, 1, true) iferr_return;
				break;
			case SPK_NODE_CHECKS:
				node = AddNode(maxon::Id("net.spektra.node.checks"), name) iferr_return;
				WriteInput(node, maxon::Id("color1"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("color2"), index, 1, true) iferr_return;
				SetFloat(node, maxon::Id("scaleX"), n.inputs[2].value[0]) iferr_return;
				SetFloat(node, maxon::Id("scaleY"), n.inputs[2].value[1]) iferr_return;
				SetFloat(node, maxon::Id("offsetX"), n.inputs[2].value[2]) iferr_return;
				SetFloat(node, maxon::Id("offsetY"), n.inputs[2].value[3]) iferr_return;
				SetFloat(node, maxon::Id("angle"), n.inputs[3].value[0]) iferr_return;
				break;
			case SPK_NODE_OUTPUT_TINT:
				node = AddNode(maxon::Id("net.spektra.node.outputtint"), name) iferr_return;
				WriteInput(node, maxon::Id("input"), index, 0, true) iferr_return;
				WriteInput(node, maxon::Id("shadows"), index, 1, true) iferr_return;
				WriteInput(node, maxon::Id("midtones"), index, 2, true) iferr_return;
				WriteInput(node, maxon::Id("highlights"), index, 3, true) iferr_return;
				SetFloat(node, maxon::Id("level"), n.inputs[4].value[0]) iferr_return;
				SetFloat(node, maxon::Id("strength"), n.inputs[5].value[0]) iferr_return;
				break;
			case SPK_NODE_RANDOM_COLOR:
				node = AddNode(maxon::Id("net.spektra.node.random"), name) iferr_return;
				SetValue(node, maxon::Id("seed"), maxon::Int(n.inputs[0].value[0])) iferr_return;
				break;
			case SPK_NODE_GRADIENT:
			{
				// The node has three colours. Two of them fit exactly with the middle at the end.
				const maxon::BaseArray<float>& stops = _build.stops[index];
				const Int count = stops.GetCount() / 4;
				if (count == 2 || count == 3)
				{
					node = AddNode(maxon::Id("net.spektra.node.gradient"), name) iferr_return;
					WriteInput(node, maxon::Id("input"), index, 0, true) iferr_return;
					SetColor(node, maxon::Id("start"), &stops[1]) iferr_return;
					SetColor(node, maxon::Id("middle"), &stops[5]) iferr_return;
					SetFloat(node, maxon::Id("position"), stops[4]) iferr_return;
					SetColor(node, maxon::Id("end"), &stops[count * 4 - 3]) iferr_return;
					SetChoice(node, maxon::Id("interpolation"), n.variant == 1 ? maxon::Id("smooth") : n.variant == 2 ? maxon::Id("constant") : maxon::Id("linear")) iferr_return;
					break;
				}
				if (count > 3)
				{
					node = WriteRamp(index, name) iferr_return;
					break;
				}
			}
			// falls through
			default:
			{
				GePrint("Octa: a texture without a matching node was replaced by grey"_s);
				const float grey[4] = { 0.5f, 0.5f, 0.5f, 1.0f };
				node = AddNode(maxon::Id("net.spektra.node.rgb"), name) iferr_return;
				SetColor(node, maxon::Id("color"), grey) iferr_return;
				break;
			}
		}
		_known.Append(maxon::Pair<UInt32, GraphNode>(index, node)) iferr_return;
		return node;
	}

	const maxon::nodes::NodesGraphModelRef& _graph;
	const MaterialSync& _sync;
	const ColorSpace& _colors;
	const MaterialBuild& _build;
	const GetBuild& _getBuild;
	const maxon::String _prefix;
	const Int32 _depth;
	maxon::BaseArray<maxon::Pair<UInt32, GraphNode>> _known;
};

NodeMaterial* GetNodeMaterial(BaseMaterial* material)
{
	return material && material->IsInstanceOf(Mmaterial) ? static_cast<NodeMaterial*>(material) : nullptr;
}

} // namespace

UInt64 GetNodeStamp(BaseMaterial* material)
{
	iferr_scope_handler
	{
		return UInt64(0);
	};
	NodeMaterial* source = GetNodeMaterial(material);
	if (!source || !source->HasSpace(GetNodeSpaceId()))
		return 0;
	const maxon::nodes::NodesGraphModelRef& graph = source->GetGraph(GetNodeSpaceId()) iferr_return;
	return UInt64(graph.GetModificationStamp()) + 1;
}

maxon::Result<Bool> TranslateNodeMaterial(BaseMaterial* material, MaterialSync& sync, const ColorSpace& colors, MaterialBuild& build)
{
	iferr_scope;
	NodeMaterial* source = GetNodeMaterial(material);
	if (!source || !source->HasSpace(GetNodeSpaceId()))
		return false;
	const maxon::nodes::NodesGraphModelRef& graph = source->GetGraph(GetNodeSpaceId()) iferr_return;
	maxon::NodePath path;
	source->GetMaterialNodePath(GetNodeSpaceId(), path) iferr_return;
	GraphNode end;
	if (!path.IsEmpty())
		end = graph.GetNode(path);
	if (!end.IsValid())
	{
		const maxon::BaseArray<maxon::Id> kinds = GetMaterialNodes() iferr_return;
		for (const maxon::Id& id : kinds)
		{
			maxon::GraphModelHelper::FindNodesByAssetId(graph, id, true, [&end](const GraphNode& node) -> maxon::Result<Bool>
				{
					end = node;
					return false;
				}) iferr_return;
			if (end.IsValid())
				break;
		}
	}
	if (!end.IsValid())
		return true;            // an empty graph is a default material
	// Any material node may have been found, but only the outermost mix is the material.
	for (Int32 level = 0; level < 16; ++level)
	{
		const GraphNode output = end.GetOutputs().FindChild(maxon::Id("result")) iferr_return;
		GraphNode user;
		if (output.IsPopulated())
		{
			output.GetConnections(maxon::PORT_DIR::OUTPUT, [&user](const maxon::GraphConnection& connection) -> maxon::Result<Bool>
				{
					iferr_scope;
					const GraphNode node = connection.first.GetAncestor(maxon::NODE_KIND::NODE) iferr_return;
					const maxon::IdAndVersion asset = ValueOrDefault(node.GetValue(maxon::nodes::AssetId)) iferr_return;
					if (!IsMaterialNode(asset.Get<0>()))
						return true;
					user = node;
					return false;
				}) iferr_return;
		}
		if (!user.IsPopulated())
			break;
		end = user;
	}
	GraphReader reader(sync, colors, build);
	reader.ReadMaterial(end) iferr_return;
	return true;
}

maxon::Result<void> TranslateSubject(const maxon::GraphNode& subject, MaterialSync& sync, const ColorSpace& colors, MaterialBuild& build, Bool& isMaterial)
{
	iferr_scope;
	isMaterial = false;
	if (!subject.IsValid())
		return maxon::IllegalArgumentError(MAXON_SOURCE_LOCATION, "The preview has no subject."_s);
	const GraphNode node = subject.GetAncestor(maxon::NODE_KIND::NODE) iferr_return;
	const maxon::IdAndVersion asset = ValueOrDefault(node.GetValue(maxon::nodes::AssetId)) iferr_return;
	isMaterial = IsMaterialNode(asset.Get<0>());
	GraphReader reader(sync, colors, build);
	if (isMaterial)
		return reader.ReadMaterial(node);
	return reader.ReadTexture(node, asset.Get<0>());
}

maxon::Result<void> WriteNodeMaterial(BaseMaterial* material, const MaterialSync& pictures, const ColorSpace& colors, const MaterialBuild& build,
	const maxon::Delegate<const MaterialBuild*(UInt32 index)>& getBuild)
{
	iferr_scope;
	NodeMaterial* target = GetNodeMaterial(material);
	if (!target)
		return maxon::UnsupportedOperationError(MAXON_SOURCE_LOCATION, "This material type has no node graph."_s);
	target->CreateEmptyGraph(GetNodeSpaceId()) iferr_return;
	const maxon::nodes::NodesGraphModelRef& graph = target->GetGraph(GetNodeSpaceId()) iferr_return;
	maxon::GraphTransaction transaction = graph.BeginTransaction() iferr_return;
	GraphWriter writer(graph, pictures, colors, build, getBuild);
	writer.Write() iferr_return;
	transaction.Commit() iferr_return;
	return maxon::OK;
}

maxon::Result<void> CreateNodeGraph(BaseMaterial* material, const Char* node)
{
	iferr_scope;
	NodeMaterial* target = GetNodeMaterial(material);
	if (!target)
		return maxon::UnsupportedOperationError(MAXON_SOURCE_LOCATION, "This material type has no node graph."_s);
	const maxon::Id asset = maxon::Id::Create(maxon::CharToBlock(node)) iferr_return;
	const maxon::nodes::NodeTemplate end = maxon::nodes::NodesLib::LoadTemplate(maxon::AssetInterface::GetBuiltinRepository(), asset) iferr_return;
	target->CreateEmptyGraph(GetNodeSpaceId()) iferr_return;
	const maxon::nodes::NodesGraphModelRef& graph = target->GetGraph(GetNodeSpaceId()) iferr_return;
	// New materials enter the history of the document as a whole.
	maxon::DataDictionary settings;
	settings.Set(maxon::nodes::UndoMode, maxon::nodes::UNDO_MODE::NONE) iferr_return;
	maxon::GraphTransaction transaction = graph.BeginTransaction(settings) iferr_return;
	graph.AddChild(maxon::Id("material"), end) iferr_return;
	transaction.Commit() iferr_return;
	return maxon::OK;
}

// Octane's materials cannot hold a node graph, so new ones take their place everywhere. Node materials
// know no tiling of tags: every tiling in use gets a material of its own.
static maxon::Result<void> ReplaceOctaneMaterial(BaseMaterial* material, BaseDocument* doc, BaseMaterial*& last)
{
	iferr_scope;
	maxon::BaseArray<TextureTag*> tags;
	std::function<maxon::Result<void>(BaseObject*)> collect = [&](BaseObject* first) -> maxon::Result<void> {
		iferr_scope;
		for (BaseObject* op = first; op; op = op->GetNext())
		{
			for (BaseTag* tag = op->GetFirstTag(); tag; tag = tag->GetNext())
				if (tag->IsInstanceOf(Ttexture) && static_cast<TextureTag*>(tag)->GetMaterial() == material)
				{
					tags.Append(static_cast<TextureTag*>(tag)) iferr_return;
				}
			collect(op->GetDown()) iferr_return;
		}
		return maxon::OK;
	};
	collect(doc->GetFirstObject()) iferr_return;
	auto same = [](const TextureTag* a, const TextureTag* b) {
		for (const auto& value : { maxon::Pair<Int32, Float>(TEXTURETAG_LENGTHX, 1.0), maxon::Pair<Int32, Float>(TEXTURETAG_LENGTHY, 1.0),
				maxon::Pair<Int32, Float>(TEXTURETAG_OFFSETX, 0.0), maxon::Pair<Int32, Float>(TEXTURETAG_OFFSETY, 0.0) })
			if (Abs(GetFloat(a, value.first, value.second) - GetFloat(b, value.first, value.second)) > 1e-6)
				return false;
		return true;
	};
	ColorSpace colors;
	colors.Init(doc);
	Int32 number = 0;
	do
	{
		const TextureTag* placement = tags.IsEmpty() ? nullptr : tags[0];
		MaterialSync recorder(nullptr);
		recorder.Begin(doc, colors) iferr_return;
		MaterialBuild build;
		TranslateOctaneMaterial(material, placement, recorder, colors, build) iferr_return;
		BaseMaterial* target = BaseMaterial::Alloc(Mmaterial);
		if (!target)
			return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
		++number;
		target->SetName(number == 1 ? maxon::String(material->GetName()) : FormatString("@ @", material->GetName(), number));
		iferr (WriteNodeMaterial(target, recorder, colors, build, [&recorder](UInt32 index) { return &recorder.GetBuild(index); }))
		{
			BaseMaterial::Free(target);
			return err;
		}
		doc->InsertMaterial(target, last ? last : material);
		doc->AddUndo(UNDOTYPE::NEWOBJ, target);
		last = target;
		maxon::BaseArray<TextureTag*> rest;
		for (TextureTag* tag : tags)
		{
			if (!same(tag, placement))
			{
				rest.Append(tag) iferr_return;
				continue;
			}
			doc->AddUndo(UNDOTYPE::CHANGE, tag);
			tag->SetMaterial(target);
		}
		tags = std::move(rest);
	}
	while (!tags.IsEmpty());
	return maxon::OK;
}

maxon::Result<void> ConvertToNodes(BaseMaterial* material, BaseDocument* doc)
{
	iferr_scope;
	NodeMaterial* target = GetNodeMaterial(material);
	if (!target)
		return maxon::UnsupportedOperationError(MAXON_SOURCE_LOCATION, "Only standard materials can be converted."_s);
	if (target->HasSpace(GetNodeSpaceId()))
		return maxon::OK;
	ColorSpace colors;
	colors.Init(doc);
	// Without an engine the translator records the pictures instead of uploading them.
	MaterialSync recorder(nullptr);
	recorder.Begin(doc, colors) iferr_return;
	MaterialBuild build;
	recorder.TranslateStandard(material, nullptr, build) iferr_return;
	return WriteNodeMaterial(material, recorder, colors, build, maxon::Delegate<const MaterialBuild*(UInt32)>());
}

// ---- Commands ----------------------------------------------------------------------------------

namespace
{

class NewMaterialCommand : public CommandData
{
	INSTANCEOF(NewMaterialCommand, CommandData)

public:
	// The material library borrows the id of this command, see plugin_ids.h.
	virtual Bool RestoreLayout(void* secret) override { return RestoreLibrary(secret); }
	virtual Bool Execute(BaseDocument* doc, GeDialog* parentManager) override
	{
		return CreateMaterial(doc, NewMaterial::UNIVERSAL) != nullptr;
	}
};

class ConvertCommand : public CommandData
{
	INSTANCEOF(ConvertCommand, CommandData)

public:
	// The settings window borrows the id of this command, see plugin_ids.h.
	virtual Bool RestoreLayout(void* secret) override { return RestoreSettingsWindow(secret); }
	// Converts the selected materials, or all of them when none is selected.
	virtual Bool Execute(BaseDocument* doc, GeDialog* parentManager) override
	{
		StopAllThreads();
		Bool selection = false;
		for (BaseMaterial* m = doc->GetFirstMaterial(); m; m = m->GetNext())
			selection |= m->GetBit(BIT_ACTIVE);
		doc->StartUndo();
		for (BaseMaterial* m = doc->GetFirstMaterial(); m; m = m->GetNext())
		{
			if (selection && !m->GetBit(BIT_ACTIVE))
				continue;
			if (IsOctaneMaterial(m))
			{
				BaseMaterial* replacement = nullptr;
				Bool complete = true;
				iferr (ReplaceOctaneMaterial(m, doc, replacement))
				{
					GePrint(FormatString("Octa: @: @", m->GetName(), err));
					complete = false;
				}
				if (replacement && complete)
				{
					doc->AddUndo(UNDOTYPE::DELETEOBJ, m);
					m->Remove();
					BaseMaterial::Free(m);
					m = replacement;
				}
				continue;
			}
			if (!m->IsInstanceOf(Mmaterial))
				continue;
			doc->AddUndo(UNDOTYPE::CHANGE, m);
			iferr (ConvertToNodes(m, doc))
				GePrint(FormatString("Octa: @: @", m->GetName(), err));
		}
		doc->EndUndo();
		EventAdd();
		return true;
	}
};

} // namespace
} // namespace spektra

Bool RegisterSpektraNodeCommands()
{
	return spektra::RegisterCommand(ID_SPEKTRA_NEW_MATERIAL, GeLoadString(IDS_SPEKTRA_NEW_MATERIAL), GeLoadString(IDS_SPEKTRA_NEW_MATERIAL_HELP),
			NewObjClear(spektra::NewMaterialCommand))
		&& spektra::RegisterCommand(ID_SPEKTRA_CONVERT_MATERIALS, GeLoadString(IDS_SPEKTRA_CONVERT), GeLoadString(IDS_SPEKTRA_CONVERT_HELP),
			NewObjClear(spektra::ConvertCommand));
}
