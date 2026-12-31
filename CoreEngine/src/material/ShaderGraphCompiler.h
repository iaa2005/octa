// Turns node graphs into device programs.
//
// Only the structure of a graph becomes code: node types, variants, and links. Values, colour
// stops and textures live in a parameter buffer, so editing them never recompiles anything.
#pragma once

#include "backend/RenderBackend.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace spektra
{

// Self-contained copy of a spkGraph.
struct GraphData
{
	std::vector<spkNode> nodes;                 // stops point into stopData
	std::vector<std::vector<float>> stopData;
	std::vector<std::string> sources;
	std::vector<spkPinLink> links;

	bool hasLink(spkPin pin) const;
	// Any-hit programs have to evaluate parts of the graph.
	bool decidesHits() const { return hasLink(SPK_PIN_OPACITY) || hasLink(SPK_PIN_MIX_AMOUNT); }
};

GraphData copyGraph(const spkGraph& graph);     // validates indices, throws on cycles

// Identifies the generated code: equal keys share one program.
std::string graphKey(const GraphData& graph);

// Parameter rows in the order the generated code reads them.
void appendGraphParameters(const GraphData& graph, std::vector<gpu::float4>& parameters);

class ShaderGraphCompiler
{
public:
	ShaderGraphCompiler();
	~ShaderGraphCompiler();
	ShaderGraphCompiler(const ShaderGraphCompiler&) = delete;
	ShaderGraphCompiler& operator=(const ShaderGraphCompiler&) = delete;

	// One callable program per graph, in order.
	GraphProgram compile(const std::vector<const GraphData*>& graphs);
	// Any-hit programs for the graphs that drive opacity or the amount of a mix, by their index in
	// MaterialRecord::graph.
	GraphProgram compileOpacity(const std::map<uint32_t, const GraphData*>& graphs);
	// Hit programs of distance fields with the scripts of shapes, by their number.
	GraphProgram compileSolids(const std::map<uint32_t, std::string>& scripts);

private:
	GraphProgram build(const std::string& body);

	struct Impl;
	std::unique_ptr<Impl> impl_;
};

} // namespace spektra
