// Materials built in the Octa node space.
#pragma once

#include "material_sync.h"

#include "maxon/graph.h"

namespace spektra
{

// Fills build from the material's Octa graph. False when it has none.
// Changes with every edit of the graph; 0 without one.
UInt64 GetNodeStamp(BaseMaterial* material);
maxon::Result<Bool> TranslateNodeMaterial(BaseMaterial* material, MaterialSync& sync, const ColorSpace& colors, MaterialBuild& build);

// Translates one node, or the node of an output port, for a thumbnail. Texture nodes become the
// emission of a black material.
maxon::Result<void> TranslateSubject(const maxon::GraphNode& subject, MaterialSync& sync, const ColorSpace& colors, MaterialBuild& build, Bool& isMaterial);

// Creates an Octa graph that reproduces build. Texture references index the recorded pictures;
// getBuild finds the inputs of mixes and may be empty.
maxon::Result<void> WriteNodeMaterial(BaseMaterial* material, const MaterialSync& pictures, const ColorSpace& colors, const MaterialBuild& build,
	const maxon::Delegate<const MaterialBuild*(UInt32 index)>& getBuild);

// Gives a new material a graph with a single node, for example "net.spektra.node.glossy".
maxon::Result<void> CreateNodeGraph(BaseMaterial* material, const Char* node);

// Gives a standard material an Octa graph that renders the same.
maxon::Result<void> ConvertToNodes(BaseMaterial* material, BaseDocument* doc);

} // namespace spektra

Bool RegisterSpektraNodeCommands();
