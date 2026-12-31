// The Octa node space: a set of nodes for the Node Editor.
#pragma once

#include "maxon/node_spaces.h"
#include "maxon/nodes_corenodes_base.h"
#include "maxon/nodesystem_class.h"

namespace spektra
{

MAXON_DEPENDENCY(node_space);

const maxon::Id& GetNodeSpaceId();

// Whether an asset is one of the material nodes.
maxon::Bool IsMaterialNode(const maxon::Id& asset);
maxon::Result<maxon::BaseArray<maxon::Id>> GetMaterialNodes();

class SpektraNodeSystemClass : public maxon::Component<SpektraNodeSystemClass, maxon::nodes::NodeSystemClassInterface>
{
	MAXON_COMPONENT(FINAL, maxon::nodes::BaseCoreNodesNodeSystemClass().GetClass());
};

class SpektraNodeSpace : public maxon::Component<SpektraNodeSpace, maxon::nodes::NodeSpaceInterface>
{
	MAXON_COMPONENT(NORMAL, maxon::nodes::NodeSpaceBaseClass);

public:
	MAXON_METHOD maxon::Result<void> Init(maxon::DataDictionary data);
};

// Colours of the end node for the viewport.
class SpektraViewportMaterial : public maxon::Component<SpektraViewportMaterial, maxon::nodes::MaterialExchangeInterface>
{
	MAXON_COMPONENT(NORMAL);

public:
	MAXON_METHOD maxon::Result<void> Initialize(const maxon::Id& intent, const maxon::Id& materialType, const maxon::nodes::NodesGraphModelRef& graph,
		const maxon::NodePath& endNodePath, const maxon::NodePath& soloNodePath);
	MAXON_METHOD maxon::Result<maxon::DataDictionary> GetMaterialParameters();
	MAXON_METHOD maxon::Result<void> ConfigureTextureProviderRequest(maxon::DataDictionaryObjectRef request);

private:
	maxon::nodes::NodesGraphModelRef _graph;
	maxon::Id _materialType;
	maxon::NodePath _endNode;
};

} // namespace spektra
