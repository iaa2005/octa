#include "material/ShaderGraphCompiler.h"

#include "GraphLibrary.h"
#include "SdfLibrary.h"
#include "osl/OslCompiler.h"

#if defined(_WIN32)
#include <windows.h>
#endif

#include <slang/slang-com-ptr.h>
#include <slang/slang.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

namespace spektra
{

namespace
{

struct NodeTraits
{
	uint32_t inputs;
	bool usesTexture;
	bool usesStops;
};

const NodeTraits& traits(spkNodeType type)
{
	static constexpr NodeTraits kTraits[SPK_NODE_TYPE_COUNT] = {
		{ 1, false, false },    // constant
		{ 5, true, false },     // image
		{ 8, false, false },    // noise
		{ 4, false, false },    // falloff
		{ 3, false, false },    // dirt
		{ 3, true, false },     // triplanar
		{ 7, false, false },    // colour correction
		{ 1, false, true },     // gradient
		{ 3, false, false },    // mix
		{ 2, false, false },    // multiply
		{ 2, false, false },    // add
		{ 2, false, false },    // subtract
		{ 3, false, false },    // clamp
		{ 1, false, false },    // invert
		{ 1, false, false },    // random colour
		{ 0, false, false },    // instance colour
		{ 1, false, false },    // instance range
		{ 0, false, false },    // instance weight
		{ 3, false, false },    // w coordinate
		{ 2, false, false },    // polygon side
		{ 6, false, false },    // checks
		{ 0, false, false },    // uv
		{ 8, true, false },      // OSL
		{ 7, false, false },    // image tiles
		{ 2, false, false },    // instance highlight
		{ 6, false, false },    // voronoi
		{ 7, false, false },    // c4d noise
		{ 3, false, false },    // cosine mix
		{ 7, false, false },    // ray switch
		{ 2, false, false },    // channel pick
		{ 4, false, false },    // channel merge
		{ 2, false, false },    // channel invert
		{ 3, false, false },    // curvature
		{ 5, false, false },    // sine wave
		{ 8, false, false },    // image adjustment
		{ 7, false, false },    // ridged fractal
		{ 6, false, false },    // output tint
	};
	return kTraits[type];
}

// First parameter row of every node. Layout per node: unlinked inputs, then one row with the
// texture index and stop count, then the stops.
std::vector<uint32_t> parameterOffsets(const GraphData& graph)
{
	std::vector<uint32_t> offsets;
	uint32_t next = 0;
	for (const spkNode& node : graph.nodes)
	{
		offsets.push_back(next);
		const NodeTraits& t = traits(node.type);
		for (uint32_t i = 0; i < t.inputs; ++i)
			next += node.inputs[i].node == SPK_NONE;
		next += (t.usesTexture || t.usesStops) ? 1u : 0u;
		next += node.tileCount;
		next += t.usesStops ? node.stopCount : 0u;
	}
	return offsets;
}

class Generator
{
public:
	Generator(const GraphData& graph, std::string prefix) : graph_(graph), offsets_(parameterOffsets(graph)), prefix_(std::move(prefix))
	{
		shaders_.resize(graph.nodes.size());
		for (size_t i = 0; i < graph.nodes.size(); ++i)
			if (graph.nodes[i].type == SPK_NODE_OSL)
				shaders_[i] = osl::compile(graph.sources[i], prefix_ + "osl" + std::to_string(i) + "_");
	}

	std::string declarations() const
	{
		std::string code;
		for (const auto& shader : shaders_)
			code += shader.code;
		return code;
	}

	// Function that evaluates everything one node depends on.
	std::string function(const std::string& name, uint32_t node)
	{
		std::string body;
		std::vector<bool> done(graph_.nodes.size(), false);
		emit(node, done, body);
		return "float4 " + name + "(GraphContext c, float4* p)\n{\n" + body + "\treturn n" + std::to_string(node) + ";\n}\n";
	}

	std::string program(const std::string& name)
	{
		std::string helpers;
		std::string body;
		std::vector<bool> done(graph_.nodes.size(), false);
		auto bump = [&](const spkPinLink& link, const char* helper, const char* target, const char* scale) {
			const std::string height = prefix_ + helper;
			helpers += function(height, link.node);
			body += "\t{\n\t\tfloat step = bumpStep(c);\n\t\tcall." + std::string(target) + " = joinNormals(call." + target + ", bumpNormal(call.material." + scale + " * "
				+ height + "(c, p).x, call.material." + scale + " * " + height + "(c.shifted(step, 0.0), p).x, call.material." + scale + " * "
				+ height + "(c.shifted(0.0, step), p).x, step));\n\t}\n";
		};
		for (const spkPinLink& link : graph_.links)
		{
			if (link.pin == SPK_PIN_BUMP)
			{
				bump(link, "bump", "tangentNormal", "normalScale");
				continue;
			}
			if (link.pin == SPK_PIN_COAT_BUMP)
			{
				bump(link, "coatBump", "coatNormal", "coatNormalScale");
				continue;
			}
			emit(link.node, done, body);
			const std::string n = "n" + std::to_string(link.node);
			auto color = [&](const char* field) { body += "\tcall.material." + std::string(field) + " = max(" + n + ".xyz, 0.0);\n"; };
			auto scalar = [&](const char* field) { body += "\tcall.material." + std::string(field) + " = " + n + ".x;\n"; };
			switch (link.pin)
			{
				case SPK_PIN_BASE_COLOR: color("baseColor"); break;
				case SPK_PIN_METALLIC: scalar("metallic"); break;
				case SPK_PIN_SPECULAR: color("specularColor"); break;
				case SPK_PIN_ROUGHNESS: scalar("roughness"); break;
				case SPK_PIN_ANISOTROPY: scalar("anisotropy"); break;
				case SPK_PIN_ROTATION: body += "\tcall.material.rotation = kTwoPi * " + n + ".x;\n"; break;
				case SPK_PIN_IOR: scalar("ior"); break;
				case SPK_PIN_TRANSMISSION: scalar("transmission"); break;
				case SPK_PIN_TRANSMISSION_COLOR: color("transmissionColor"); break;
				case SPK_PIN_DIFFUSE_TRANSMISSION: scalar("diffuseTransmission"); break;
				case SPK_PIN_DIFFUSE_TRANSMISSION_COLOR: color("diffuseTransmissionColor"); break;
				case SPK_PIN_COAT: scalar("coat"); break;
				case SPK_PIN_COAT_ROUGHNESS: scalar("coatRoughness"); break;
				case SPK_PIN_COAT_IOR: scalar("coatIor"); break;
				case SPK_PIN_SHEEN: color("sheenColor"); break;
				case SPK_PIN_SHEEN_ROUGHNESS: scalar("sheenRoughness"); break;
				case SPK_PIN_FILM_THICKNESS: scalar("filmThickness"); break;
				case SPK_PIN_FILM_IOR: scalar("filmIor"); break;
				case SPK_PIN_MIX_AMOUNT: scalar("mixAmount"); break;
				case SPK_PIN_COAT_COLOR: color("coatColor"); break;
				// Rare kinds share fields with ordinary materials, see SharedTypes.h.
				case SPK_PIN_OUTLINE_COLOR: color("sheenColor"); break;
				case SPK_PIN_OUTLINE_THICKNESS: scalar("sheenRoughness"); break;
				case SPK_PIN_MELANIN: scalar("sheenRoughness"); break;
				case SPK_PIN_PHEOMELANIN: scalar("coat"); break;
				case SPK_PIN_AZIMUTHAL_ROUGHNESS: scalar("coatRoughness"); break;
				case SPK_PIN_CUTICLE_TILT: scalar("rotation"); break;
				case SPK_PIN_EMISSION: body += "\tcall.material.emission *= max(" + n + ".xyz, 0.0);\n"; break;
				case SPK_PIN_MEDIUM_ALBEDO: color("mediumAlbedo"); break;
				case SPK_PIN_MEDIUM_RADIUS: body += "\tcall.material.mediumRadius *= max(" + n + ".xyz, 0.0);\n"; break;
				case SPK_PIN_NORMAL:
					body += "\tcall.tangentNormal = joinNormals(call.tangentNormal, (" + n + ".xyz * 2.0 - 1.0) * float3(call.material.normalScale, call.material.normalScale, 1.0));\n";
					break;
				case SPK_PIN_COAT_NORMAL:
					body += "\tcall.coatNormal = joinNormals(call.coatNormal, (" + n + ".xyz * 2.0 - 1.0) * float3(call.material.coatNormalScale, call.material.coatNormalScale, 1.0));\n";
					break;
				default: break;     // opacity is evaluated by the any-hit programs
			}
		}
		return helpers + "[shader(\"callable\")]\nvoid " + name + "(inout MaterialCall call)\n{\n\tGraphContext c = call.context;\n"
			"\tfloat4* p = gDispatch.frame.graphParameters + call.material.graphParameters;\n" + body + "}\n";
	}

private:
	void emit(uint32_t index, std::vector<bool>& done, std::string& body)
	{
		if (done[index])
			return;
		done[index] = true;
		const spkNode& node = graph_.nodes[index];
		const NodeTraits& t = traits(node.type);
		uint32_t row = offsets_[index];
		std::string in[SPK_NODE_INPUTS];
		for (uint32_t i = 0; i < t.inputs; ++i)
		{
			if (node.inputs[i].node == SPK_NONE)
				in[i] = "p[" + std::to_string(row++) + "]";
			else
			{
				emit(node.inputs[i].node, done, body);
				in[i] = "n" + std::to_string(node.inputs[i].node);
			}
		}
		const std::string extra = "asuint(p[" + std::to_string(row) + "].x)";
		const std::string variant = std::to_string(node.variant) + "u";
		const std::string invert = (node.flags & SPK_NODE_INVERT_FLAG) ? "true" : "false";
		auto call = [&](const std::string& name, std::initializer_list<std::string> arguments) {
			std::string text = name + "(";
			bool first = true;
			for (const std::string& a : arguments)
			{
				text += (first ? "" : ", ") + a;
				first = false;
			}
			return text + ")";
		};
		std::string value;
		switch (node.type)
		{
			case SPK_NODE_CONSTANT: value = in[0]; break;
			case SPK_NODE_IMAGE: value = call("nodeImage", { "c", extra, in[0], in[1], in[2], in[3], in[4], invert }); break;
			case SPK_NODE_IMAGE_TILES:
				value = call("nodeTiles", { "c", "p + " + std::to_string(row), std::to_string(node.tileCount) + "u",
					in[0], in[1], in[2], in[3], in[4], in[5], in[6], invert });
				break;
			case SPK_NODE_NOISE: value = call("nodeNoise", { "c", variant, std::to_string(node.space) + "u", in[0], in[1], in[2], in[3], in[4], in[5], in[6], in[7] }); break;
			case SPK_NODE_FALLOFF: value = call("nodeFalloff", { "c", variant, in[0], in[1], in[2], in[3] }); break;
			case SPK_NODE_DIRT: value = call("nodeDirt", { "c", in[0], in[1], in[2], invert }); break;
			case SPK_NODE_TRIPLANAR: value = call("nodeTriplanar", { "c", extra, in[0], in[1], in[2] }); break;
			case SPK_NODE_COLOR_CORRECTION: value = call("nodeColorCorrection", { in[0], in[1], in[2], in[3], in[4], in[5], in[6], invert }); break;
			case SPK_NODE_GRADIENT:
				value = call("nodeGradient", { "p + " + std::to_string(row + 1), "asuint(p[" + std::to_string(row) + "].y)", variant, in[0] });
				break;
			case SPK_NODE_MIX: value = "lerp(" + in[1] + ", " + in[2] + ", saturate(" + in[0] + ".x))"; break;
			case SPK_NODE_MULTIPLY: value = in[0] + " * " + in[1]; break;
			case SPK_NODE_ADD: value = in[0] + " + " + in[1]; break;
			case SPK_NODE_SUBTRACT: value = in[0] + " - " + in[1]; break;
			case SPK_NODE_CLAMP: value = "clamp(" + in[0] + ", " + in[1] + ", " + in[2] + ")"; break;
			case SPK_NODE_INVERT: value = "1.0 - " + in[0]; break;
			case SPK_NODE_RANDOM_COLOR: value = call("nodeRandomColor", { "c", in[0] }); break;
			case SPK_NODE_INSTANCE_COLOR: value = "float4(c.instanceColor, 1.0)"; break;
			case SPK_NODE_INSTANCE_RANGE: value = call("nodeInstanceRange", { "c", in[0] }); break;
			case SPK_NODE_INSTANCE_WEIGHT: value = "float4(c.weight)"; break;
			case SPK_NODE_W_COORDINATE: value = call("nodeStrand", { "c", in[0], in[1], in[2], invert }); break;
			case SPK_NODE_POLYGON_SIDE: value = call("nodeSide", { "c", in[0], in[1] }); break;
			case SPK_NODE_CHECKS: value = call("nodeChecks", { "c", in[0], in[1], in[2], in[3], in[4], in[5] }); break;
			case SPK_NODE_UV: value = "float4(c.uv, 0.0, 1.0)"; break;
			case SPK_NODE_OSL:
			{
				const auto& shader = shaders_[index];
				const std::string args = "args" + std::to_string(index);
				body += "\tfloat4 " + args + "[8] = {";
				for (uint32_t i = 0; i < SPK_NODE_INPUTS; ++i)
					body += (i ? ", " : "") + in[i];
				body += "};\n";
				value = call(shader.entry, { "osl_globals(c)", args, extra });
				if (shader.entry.ends_with("_distance"))
					value = "float4(" + value + ")";
				break;
			}
			case SPK_NODE_INSTANCE_HIGHLIGHT:
				value = "(c.instanceIndex " + std::string(node.flags & SPK_NODE_INVERT_FLAG ? "!=" : "==") + " " + variant + " ? " + in[0] + " : " + in[1] + ")";
				break;
			case SPK_NODE_VORONOI: value = call("nodeVoronoi", { "c", variant, std::to_string(node.space) + "u", in[0], in[1], in[2], in[3], in[4], in[5] }); break;
			case SPK_NODE_C4D_NOISE: value = call("nodeCinemaNoise", { "c", variant, std::to_string(node.space) + "u", in[0], in[1], in[2], in[3], in[4], in[5], in[6] }); break;
			case SPK_NODE_COSINE_MIX: value = "lerp(" + in[1] + ", " + in[2] + ", 0.5 - 0.5 * cos(kPi * saturate(" + in[0] + ".x)))"; break;
			case SPK_NODE_RAY_SWITCH: value = call("nodeRaySwitch", { "c", in[0], in[1], in[2], in[3], in[4], in[5], in[6] }); break;
			case SPK_NODE_CHANNEL_PICK: value = call("nodeChannelPick", { in[0], in[1] }); break;
			case SPK_NODE_CHANNEL_MERGE: value = call("nodeChannelMerge", { in[0], in[1], in[2], in[3] }); break;
			case SPK_NODE_CHANNEL_INVERT: value = "lerp(" + in[0] + ", 1.0 - " + in[0] + ", " + in[1] + ")"; break;
			case SPK_NODE_CURVATURE: value = call("nodeCurvature", { "c", in[0], in[1], in[2] }); break;
			case SPK_NODE_SINE_WAVE: value = call("nodeWave", { "c", in[0], in[1], in[2], in[3], in[4] }); break;
			case SPK_NODE_IMAGE_ADJUSTMENT: value = call("nodeAdjust", { std::to_string(node.flags) + "u", in[0], in[1], in[2], in[3], in[4], in[5], in[6], in[7] }); break;
			case SPK_NODE_RIDGED_FRACTAL: value = call("nodeRidged", { "c", in[0], in[1], in[2], in[3], in[4], in[5], in[6] }); break;
			case SPK_NODE_OUTPUT_TINT: value = call("nodeOutputTint", { in[0], in[1], in[2], in[3], in[4], in[5] }); break;
			case SPK_NODE_TYPE_COUNT: break;
		}
		body += "\tfloat4 n" + std::to_string(index) + " = " + value + ";\n";
	}

	const GraphData& graph_;
	std::vector<uint32_t> offsets_;
	std::string prefix_;
	std::vector<osl::Shader> shaders_;
};

const spkPinLink* findLink(const GraphData& graph, spkPin pin)
{
	for (const spkPinLink& link : graph.links)
		if (link.pin == pin)
			return &link;
	return nullptr;
}

// The embedded sources, already in include order, without their own include lines.
template <size_t N>
std::string library(const unsigned char (&bytes)[N])
{
	const std::string source(reinterpret_cast<const char*>(bytes), N);
	std::string result;
	for (size_t begin = 0; begin < source.size();)
	{
		const size_t end = std::min(source.find('\n', begin), source.size() - 1) + 1;
		if (source.compare(begin, 10, "#include \"") != 0 && source.compare(begin, 7, "#pragma") != 0)
			result.append(source, begin, end - begin);
		begin = end;
	}
	return result;
}

std::string text(ISlangBlob* blob)
{
	return blob ? std::string(static_cast<const char*>(blob->getBufferPointer()), blob->getBufferSize()) : std::string();
}

} // namespace

bool GraphData::hasLink(spkPin pin) const { return findLink(*this, pin) != nullptr; }

GraphData copyGraph(const spkGraph& source)
{
	auto require = [](bool condition, const char* message) {
		if (!condition)
			throw Error(SPK_ERROR_INVALID_ARGUMENT, message);
	};
	require(source.nodes && source.nodeCount > 0 && source.nodeCount <= 4096, "a node graph has no nodes or too many");
	require(source.links || source.linkCount == 0, "node graph links are missing");
	GraphData graph;
	graph.nodes.assign(source.nodes, source.nodes + source.nodeCount);
	graph.sources.resize(source.nodeCount);
	graph.stopData.resize(source.nodeCount);
	for (uint32_t i = 0; i < source.nodeCount; ++i)
	{
		spkNode& node = graph.nodes[i];
		require(node.type >= 0 && node.type < SPK_NODE_TYPE_COUNT, "a node graph contains an unknown node type");
		const NodeTraits& t = traits(node.type);
		for (uint32_t k = 0; k < t.inputs; ++k)
			require(node.inputs[k].node == SPK_NONE || node.inputs[k].node < source.nodeCount, "a node input is out of range");
		if (node.type != SPK_NODE_IMAGE_TILES)
			node.tileCount = 0;
		if (node.tileCount)
		{
			require(node.firstTile < source.nodeCount && node.tileCount <= source.nodeCount - node.firstTile, "invalid image tile range");
			for (uint32_t j = 0; j < node.tileCount; ++j)
			{
				const auto& tile = graph.nodes[node.firstTile + j];
				require(tile.type == SPK_NODE_IMAGE && (!j || tile.variant > graph.nodes[node.firstTile + j - 1].variant), "expected sorted image tiles");
			}
		}
		if (node.type == SPK_NODE_OSL)
		{
			require(node.code, "missing OSL code");
			graph.sources[i] = node.code;
			const auto shader = osl::compile(graph.sources[i], "validate_");
			uint32_t slot = 0;
			for (const auto& p : shader.parameters)
			{
				if (p.output || p.type == osl::Type::String)
					continue;
				auto& input = node.inputs[slot++];
				if (std::isnan(input.value[0]))
					std::copy(p.values.begin(), p.values.end(), input.value);
			}
			for (; slot < SPK_NODE_INPUTS; ++slot)
				node.inputs[slot].value[0] = 0;
		}
		node.code = nullptr;
		if (t.usesStops)
		{
			require(node.stops && node.stopCount > 0 && node.stopCount <= 256, "a gradient node needs 1 to 256 stops");
			graph.stopData[i].assign(node.stops, node.stops + size_t(node.stopCount) * 4);
			for (uint32_t k = 1; k < node.stopCount; ++k)
				require(graph.stopData[i][k * 4] >= graph.stopData[i][(k - 1) * 4], "gradient stops must be ascending");
		}
		else
			node.stopCount = 0;
		node.stops = nullptr;
	}
	std::vector<int> state(source.nodeCount, 0);
	std::function<void(uint32_t)> visit = [&](uint32_t i) {
		require(state[i] != 1, "a node graph contains a cycle");
		if (state[i] == 2)
			return;
		state[i] = 1;
		for (uint32_t k = 0; k < traits(graph.nodes[i].type).inputs; ++k)
			if (graph.nodes[i].inputs[k].node != SPK_NONE)
				visit(graph.nodes[i].inputs[k].node);
		state[i] = 2;
	};
	for (uint32_t i = 0; i < source.nodeCount; ++i)
		visit(i);
	for (uint32_t i = 0; i < source.linkCount; ++i)
	{
		const spkPinLink& link = source.links[i];
		require(link.pin >= 0 && link.pin < SPK_PIN_COUNT && link.node < source.nodeCount, "a material pin link is out of range");
		require(!findLink(graph, link.pin), "a material pin is linked twice");
		graph.links.push_back(link);
	}
	return graph;
}

std::string graphKey(const GraphData& graph)
{
	std::string key;
	auto add = [&key](uint32_t v) { key += std::to_string(v) + ","; };
	for (size_t i = 0; i < graph.nodes.size(); ++i)
	{
		const auto& node = graph.nodes[i];
		add(node.type);
		if (node.type == SPK_NODE_OSL)
		{
			const auto& source = graph.sources[i];
			key += std::to_string(source.size()) + ":" + source;
		}
		add(node.variant);
		add(node.space);
		add(node.flags);
		add(node.tileCount);
		add(node.stopCount);
		for (uint32_t k = 0; k < traits(node.type).inputs; ++k)
			add(node.inputs[k].node);
		key += ";";
	}
	for (const spkPinLink& link : graph.links)
	{
		add(link.pin);
		add(link.node);
	}
	return key;
}

void appendGraphParameters(const GraphData& graph, std::vector<gpu::float4>& parameters)
{
	for (size_t i = 0; i < graph.nodes.size(); ++i)
	{
		const spkNode& node = graph.nodes[i];
		const NodeTraits& t = traits(node.type);
		for (uint32_t k = 0; k < t.inputs; ++k)
			if (node.inputs[k].node == SPK_NONE)
			{
				const float* v = node.inputs[k].value;
				parameters.push_back({ v[0], v[1], v[2], v[3] });
			}
		if (t.usesTexture || t.usesStops)
		{
			gpu::float4 row{};
			std::memcpy(&row.x, &node.texture, sizeof(uint32_t));
			std::memcpy(&row.y, &node.stopCount, sizeof(uint32_t));
			parameters.push_back(row);
		}
		for (uint32_t j = 0; j < node.tileCount; ++j)
		{
			const auto& tile = graph.nodes[node.firstTile + j];
			gpu::float4 row{};
			std::memcpy(&row.x, &tile.variant, sizeof(uint32_t));
			std::memcpy(&row.y, &tile.texture, sizeof(uint32_t));
			parameters.push_back(row);
		}
		const std::vector<float>& stops = graph.stopData[i];
		for (size_t k = 0; k < stops.size(); k += 4)
			parameters.push_back({ stops[k], stops[k + 1], stops[k + 2], stops[k + 3] });
	}
}

struct ShaderGraphCompiler::Impl
{
	Slang::ComPtr<slang::IGlobalSession> global;
};

ShaderGraphCompiler::ShaderGraphCompiler() : impl_(std::make_unique<Impl>()) { }
ShaderGraphCompiler::~ShaderGraphCompiler() = default;

GraphProgram ShaderGraphCompiler::compile(const std::vector<const GraphData*>& graphs)
{
	std::string code;
	std::vector<std::string> names;
	for (size_t i = 0; i < graphs.size(); ++i)
	{
		Generator generator(*graphs[i], "graph" + std::to_string(i) + "_");
		names.push_back("materialGraph" + std::to_string(i));
		code += generator.declarations();
		code += generator.program(names.back());
	}
	GraphProgram program = build(code);
	program.callables = std::move(names);
	return program;
}

GraphProgram ShaderGraphCompiler::compileOpacity(const std::map<uint32_t, const GraphData*>& graphs)
{
	std::string code;
	std::string opacity, mix;
	for (const auto& [index, graph] : graphs)
	{
		const std::string prefix = "graph" + std::to_string(index) + "_", label = "\t\tcase " + std::to_string(index) + "u: return " + prefix;
		Generator generator(*graph, prefix);
		code += generator.declarations();
		if (const spkPinLink* link = findLink(*graph, SPK_PIN_OPACITY))
		{
			code += generator.function(prefix + "opacity", link->node);
			opacity += label + "opacity(c, p).x;\n";
		}
		if (const spkPinLink* link = findLink(*graph, SPK_PIN_MIX_AMOUNT))
		{
			code += generator.function(prefix + "mix", link->node);
			mix += label + "mix(c, p).x;\n";
		}
	}
	code += "float graphMix(uint graph, GraphContext c, float4* p, float fallback)\n{\n\tswitch (graph)\n\t{\n" + mix
		+ "\t\tdefault: return fallback;\n\t}\n}\n";
	code += "float graphOpacity(uint graph, GraphContext c, float4* p)\n{\n\tswitch (graph)\n\t{\n" + opacity
		+ "\t\tdefault: return 1.0;\n\t}\n}\n" R"(
bool isCutOut(float2 attribute, uint seed, uint rayKind, out float3 through)
{
	InstanceRecord instance = gDispatch.frame.instances[InstanceID()];
	GeometryRecord g = gDispatch.frame.geometries[instance.geometry];
	MaterialRecord m = gDispatch.frame.materials[resolveMaterial(instance, g, PrimitiveIndex())];
	float3 bary = float3(1.0 - attribute.x - attribute.y, attribute.x, attribute.y);
	GraphContext context = anyHitContext(instance, g, PrimitiveIndex(), bary, seed);
	context.rayKind = rayKind;
	for (uint level = 0u; (m.flags & kMaterialMix) != 0u && level < kMaxMixDepth; ++level)
	{
		if (m.mixLayer != kLayerNone)
		{
			// Layers have no holes; what lies below them decides.
			m = gDispatch.frame.materials[m.mixSecond];
			continue;
		}
		float amount = m.mixAmount;
		if (m.graph != kInvalidIndex)
			amount = graphMix(m.graph, context, gDispatch.frame.graphParameters + m.graphParameters, amount);
		m = gDispatch.frame.materials[chooseMix(m, amount, PrimitiveIndex(), InstanceID(), seed, level)];
	}
	through = (m.flags & kMaterialFakeShadow) != 0u ? m.baseColor : float3(0.0);
	float opacity = materialOpacity(m, triangleUv(g, PrimitiveIndex(), bary));
	if ((m.flags & kMaterialGraphOpacity) != 0u)
		opacity *= graphOpacity(m.graph, context,
			gDispatch.frame.graphParameters + m.graphParameters);
	return rejectsHit(opacity, seed);
}

[shader("anyhit")]
void graphAnyHit(inout SurfacePayload payload, in BuiltInTriangleIntersectionAttributes a)
{
	float3 through;
	if (isCutOut(a.barycentrics, payload.seed, 0u, through))
		IgnoreHit();
}

[shader("anyhit")]
void graphShadowAnyHit(inout ShadowPayload payload, in BuiltInTriangleIntersectionAttributes a)
{
	float3 through;
	if (isCutOut(a.barycentrics, payload.seed, 1u, through))
		IgnoreHit();
	if (any(through > 0.0))
	{
		payload.tint *= through;
		IgnoreHit();
	}
}
)";
	GraphProgram program = build(code);
	program.opacity = true;
	return program;
}

GraphProgram ShaderGraphCompiler::compileSolids(const std::map<uint32_t, std::string>& scripts)
{
	std::string code, choice;
	for (const auto& [index, source] : scripts)
	{
		const osl::Shader shader = osl::compile(source, "solid" + std::to_string(index) + "_");
		code += shader.code;
		choice += "\t\tcase " + std::to_string(index) + "u: return " + shader.entry + "(g, values, kInvalidIndex);\n";
	}
	code += "float sdfScript(uint script, float3 p, float4* inputs)\n{\n"
		"\tOslGlobals g = {};\n\tg.P = p;\n\tfloat4 values[8];\n\tfor (uint i = 0u; i < 8u; ++i)\n\t\tvalues[i] = inputs[i];\n"
		"\tswitch (script)\n\t{\n" + choice + "\t\tdefault: return kInfinity;\n\t}\n}\n";
	GraphProgram program = build(code + library(kSdfLibrary));
	program.solids = true;
	return program;
}

// The compiler lies next to the engine, where Windows does not look by itself when another program is the host.
static void loadCompiler()
{
#if defined(_WIN32)
	HMODULE engine = nullptr;
	wchar_t path[32768];
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<const wchar_t*>(&loadCompiler), &engine);
	const DWORD length = GetModuleFileNameW(engine, path, DWORD(std::size(path)));
	const std::wstring file = std::wstring(path, length).substr(0, std::wstring_view(path, length).rfind(L'\\') + 1) + L"slang-compiler.dll";
	if (!LoadLibraryExW(file.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH))
		throw Error(SPK_ERROR_INTERNAL, "node graph: slang-compiler.dll next to the engine cannot be loaded, error " + std::to_string(GetLastError()));
#endif
}

GraphProgram ShaderGraphCompiler::build(const std::string& body)
{
	auto check = [](SlangResult result, const char* what, ISlangBlob* diagnostics) {
		if (SLANG_FAILED(result))
			throw Error(SPK_ERROR_INTERNAL, std::string("node graph: ") + what + " failed: " + text(diagnostics));
	};
	if (!impl_->global)
	{
		loadCompiler();
			check(slang::createGlobalSession(impl_->global.writeRef()), "starting Slang", nullptr);
	}

	const std::string code = library(kGraphLibrary) + "\n" + body;

	slang::CompilerOptionEntry options[3] = {};
	options[0].name = slang::CompilerOptionName::VulkanUseEntryPointName;
	options[0].value.intValue0 = 1;
	options[1].name = slang::CompilerOptionName::GenerateWholeProgram;
	options[1].value.intValue0 = 1;
	options[2].name = slang::CompilerOptionName::Optimization;
	options[2].value.intValue0 = SLANG_OPTIMIZATION_LEVEL_DEFAULT;
	slang::TargetDesc target;
	target.format = SLANG_SPIRV;
	target.profile = impl_->global->findProfile("spirv_1_5");
	target.compilerOptionEntries = options;
	target.compilerOptionEntryCount = uint32_t(std::size(options));
	slang::SessionDesc description;
	description.targets = &target;
	description.targetCount = 1;
	description.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_ROW_MAJOR;
	Slang::ComPtr<slang::ISession> session;
	check(impl_->global->createSession(description, session.writeRef()), "creating a session", nullptr);

	Slang::ComPtr<ISlangBlob> diagnostics;
	slang::IModule* module = session->loadModuleFromSourceString("spektraGraph", "spektraGraph.slang", code.c_str(), diagnostics.writeRef());
	check(module ? SLANG_OK : SLANG_FAIL, "compiling", diagnostics);
	std::vector<Slang::ComPtr<slang::IEntryPoint>> entries(size_t(module->getDefinedEntryPointCount()));
	std::vector<slang::IComponentType*> parts = { module };
	for (size_t i = 0; i < entries.size(); ++i)
	{
		check(module->getDefinedEntryPoint(SlangInt32(i), entries[i].writeRef()), "finding an entry point", nullptr);
		parts.push_back(entries[i]);
	}
	Slang::ComPtr<slang::IComponentType> composite, linked;
	check(session->createCompositeComponentType(parts.data(), SlangInt(parts.size()), composite.writeRef(), diagnostics.writeRef()), "composing", diagnostics);
	check(composite->link(linked.writeRef(), diagnostics.writeRef()), "linking", diagnostics);
	Slang::ComPtr<ISlangBlob> spirv;
	check(linked->getTargetCode(0, spirv.writeRef(), diagnostics.writeRef()), "generating SPIR-V", diagnostics);

	GraphProgram program;
	program.spirv.resize(spirv->getBufferSize() / sizeof(uint32_t));
	std::memcpy(program.spirv.data(), spirv->getBufferPointer(), program.spirv.size() * sizeof(uint32_t));
	return program;
}

} // namespace spektra
