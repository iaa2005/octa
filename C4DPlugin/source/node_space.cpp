#include "node_space.h"

#include "node_preview.h"
#include "plugin_ids.h"

#include "maxon/application.h"
#include "maxon/datadescription_node_spaces.h"
#include "maxon/derived_nodeattributes.h"
#include "maxon/datadescriptiondefinitiondatabase.h"
#include "maxon/nodeslib.h"

namespace spektra
{

static maxon::GenericData g_registration;
static maxon::nodes::NodeSystemClass g_nodeSystemClass;

static maxon::Id GetDatabaseId() { return maxon::Id("net.spektra.nodes"); }

// All nodes of the space are built from their descriptions in res/nodes.
MAXON_DECLARATION_REGISTER(maxon::DescriptionProcessors, "net.spektra.nodespace.descriptionprocessor")
{
	return maxon::nodes::NodesLib::CreateNodeDescriptionProcessor([](const maxon::Id& descriptionId, const maxon::DataDescriptionDefinition& definition,
		const maxon::DataDescription& description) -> maxon::Result<maxon::nodes::NodeTemplate>
	{
		return maxon::nodes::NodesLib::CreateLazyTemplate(descriptionId, [descriptionId]() -> maxon::Result<maxon::nodes::NodeTemplate>
			{
				return maxon::nodes::NodesLib::BuildNodeFromDescription(descriptionId, g_nodeSystemClass);
			}, g_nodeSystemClass);
	});
}

maxon::Result<maxon::BaseArray<maxon::Id>> GetMaterialNodes()
{
	iferr_scope;
	maxon::BaseArray<maxon::Id> ids;
	for (const maxon::Id& id : { maxon::Id("net.spektra.node.universal"), maxon::Id("net.spektra.node.diffuse"), maxon::Id("net.spektra.node.glossy"),
			maxon::Id("net.spektra.node.specular"), maxon::Id("net.spektra.node.metallic"), maxon::Id("net.spektra.node.standardsurface"),
			maxon::Id("net.spektra.node.hair"), maxon::Id("net.spektra.node.toon"), maxon::Id("net.spektra.node.clipping"), maxon::Id("net.spektra.node.null"),
			maxon::Id("net.spektra.node.portal"), maxon::Id("net.spektra.node.shadowcatcher"), maxon::Id("net.spektra.node.layerdiffuse"),
			maxon::Id("net.spektra.node.layermetallic"), maxon::Id("net.spektra.node.layerspecular"), maxon::Id("net.spektra.node.layersheen"),
			maxon::Id("net.spektra.node.mixmaterial"), maxon::Id("net.spektra.node.composite"), maxon::Id("net.spektra.node.layered") })
	{
		ids.Append(id) iferr_return;
	}
	return ids;
}

maxon::Bool IsMaterialNode(const maxon::Id& asset)
{
	iferr_scope_handler
	{
		return false;
	};
	const maxon::BaseArray<maxon::Id> ids = GetMaterialNodes() iferr_return;
	for (const maxon::Id& id : ids)
		if (id == asset)
			return true;
	return false;
}

static maxon::Result<void> CreateMaterialGraph(const maxon::nodes::NodesGraphModelRef& graph)
{
	iferr_scope;
	const maxon::nodes::NodeTemplate end = maxon::nodes::NodesLib::LoadTemplate(maxon::AssetInterface::GetBuiltinRepository(),
		maxon::Id("net.spektra.node.universal")) iferr_return;
	graph.AddChild(maxon::Id("material"), end) iferr_return;
	return maxon::OK;
}

MAXON_METHOD maxon::Result<void> SpektraNodeSpace::Init(maxon::DataDictionary data)
{
	iferr_scope;
	namespace space = maxon::nodes::NODESPACE;
	data.Set(space::CREATEMATERIALGRAPHFUNC, space::CreateMaterialGraphFunc(CreateMaterialGraph)) iferr_return;
	data.Set(space::CONFIGUREPREVIEWIMAGEREQUESTFUNC, space::ConfigurePreviewImageRequestFunc(ConfigurePreview)) iferr_return;
	maxon::BaseArray<maxon::Id> ends = GetMaterialNodes() iferr_return;
	maxon::BaseArray<maxon::Id> previews;
	previews.CopyFrom(ends) iferr_return;
	data.Set(space::MATERIALPREVIEWIDS, std::move(previews)) iferr_return;
	data.Set(space::MATERIALENDNODEIDS, std::move(ends)) iferr_return;
	// Makes this the active space while Octa is the renderer.
	maxon::BaseArray<maxon::Int> renderers;
	renderers.Append(maxon::Int(ID_SPEKTRA_RENDERER)) iferr_return;
	data.Set(space::RENDERERS, std::move(renderers)) iferr_return;
	data.Set(space::NODESYSTEMCLASS, g_nodeSystemClass) iferr_return;
	data.Set(space::IMAGENODEASSETID, maxon::Id("net.spektra.node.image")) iferr_return;
	space::ImageNodePortTuple ports;
	data.Set(space::IMAGENODEPORTS, ports) iferr_return;
	maxon::BaseArray<maxon::Id> exchange;
	exchange.Append(maxon::NODESPACE::EXCHANGE::BUNDLE::VIEWPORTMATERIAL::GetId()) iferr_return;
	data.Set(space::MATERIALEXCHANGEBUNDLEIDS, std::move(exchange)) iferr_return;
	data.Set(space::MATERIALEXCHANGECLASS, SpektraViewportMaterial::GetClass()) iferr_return;
	return super.Init(data);
}

maxon::Result<void> SpektraViewportMaterial::Initialize(const maxon::Id& intent, const maxon::Id& materialType, const maxon::nodes::NodesGraphModelRef& graph,
	const maxon::NodePath& endNodePath, const maxon::NodePath& soloNodePath)
{
	_materialType = materialType;
	_graph = graph;
	_endNode = endNodePath;
	return maxon::OK;
}

maxon::Result<maxon::DataDictionary> SpektraViewportMaterial::GetMaterialParameters()
{
	iferr_scope_handler
	{
		return maxon::nodes::MaterialExchangeInterface::LoadMaterialDefaults(_materialType);
	};
	if (_endNode.IsEmpty())
		return maxon::nodes::MaterialExchangeInterface::LoadMaterialDefaults(_materialType);
	const maxon::GraphNode inputs = _graph.GetNode(_endNode).GetInputs() iferr_return;
	auto number = [&](const maxon::Id& port, maxon::Float fallback) -> maxon::Float {
		iferr_scope_handler { return fallback; };
		const maxon::GraphNode node = inputs.FindChild(port) iferr_return;
		if (!node.IsPopulated())
			return fallback;
		const maxon::Float value = node.GetEffectivePortValue<maxon::Float>().GetValueOr(fallback) iferr_return;
		return value;
	};
	auto color = [&](const maxon::Id& port, const maxon::Color& fallback) -> maxon::Color {
		iferr_scope_handler { return fallback; };
		const maxon::GraphNode node = inputs.FindChild(port) iferr_return;
		if (!node.IsPopulated())
			return fallback;
		const maxon::Color value = node.GetEffectivePortValue<maxon::Color>().GetValueOr(fallback) iferr_return;
		return value;
	};
	namespace view = maxon::NODESPACE::EXCHANGE::BUNDLE::VIEWPORTMATERIAL;
	const maxon::IdAndVersion asset = _graph.GetNode(_endNode).GetValue(maxon::nodes::AssetId).GetValueOrDefault() iferr_return;
	const maxon::Id kind = asset.Get<0>();
	const maxon::Bool metal = kind == maxon::Id("net.spektra.node.metallic") || number(maxon::Id("metallic"), 0.0) > 0.5;
	const maxon::Bool glass = kind == maxon::Id("net.spektra.node.specular");
	const maxon::Color albedo = color(maxon::Id("albedo"), maxon::Color(0.7));
	maxon::DataDictionary p;
	auto insert = [&p](const auto& id, const auto& value) { return maxon::nodes::MaterialExchangeInterface::Insert(p, id, value, true, 0); };
	if (metal)
	{
		insert(view::TYPE, view::TYPE_ENUM_METAL) iferr_return;
	}
	else
	{
		insert(view::TYPE, view::TYPE_ENUM_DIELECTRIC) iferr_return;
	}
	insert(view::SPECULAR_COLOR, metal ? albedo : color(maxon::Id("specular"), maxon::Color(kind == maxon::Id("net.spektra.node.diffuse") ? 0.0 : 1.0))) iferr_return;
	insert(view::SPECULAR_COLOR_WEIGHT, maxon::Float(1.0)) iferr_return;
	insert(view::SPECULAR_ROUGHNESS, number(maxon::Id("roughness"), 0.5)) iferr_return;
	insert(view::SPECULAR_IOR, number(maxon::Id("index"), 1.5)) iferr_return;
	insert(view::BASE_COLOR, albedo) iferr_return;
	insert(view::BASE_COLOR_WEIGHT, maxon::Float(1.0)) iferr_return;
	insert(view::EMISSION_COLOR, color(maxon::Id("emission"), maxon::Color(0.0))) iferr_return;
	insert(view::EMISSION_COLOR_WEIGHT, number(maxon::Id("emissionPower"), 1.0)) iferr_return;
	insert(view::TRANSMISSIVITY, glass ? maxon::Float(1.0) : number(maxon::Id("transmission"), 0.0)) iferr_return;
	insert(view::ALPHA, number(maxon::Id("opacity"), 1.0)) iferr_return;
	return p;
}

maxon::Result<void> SpektraViewportMaterial::ConfigureTextureProviderRequest(maxon::DataDictionaryObjectRef request)
{
	return maxon::OK;        // only constant colours are shown, so no textures are requested
}

MAXON_COMPONENT_CLASS_REGISTER(SpektraNodeSystemClass, "net.spektra.class.nodesystemclass");
MAXON_COMPONENT_OBJECT_REGISTER(SpektraNodeSpace, "net.spektra.nodespace");
MAXON_COMPONENT_CLASS_REGISTER(SpektraViewportMaterial, "net.spektra.class.viewportmaterial");

const maxon::Id& GetNodeSpaceId() { return SpektraNodeSpace::GetDescriptor().GetId(); }

static maxon::Result<void> InitializeNodeSpace()
{
	// The renderer works without its nodes, so a failure is reported and startup continues.
	iferr_scope_handler
	{
		WarningOutput("Octa: the node space is not available: @", err);
		return maxon::OK;
	};
	g_nodeSystemClass = SpektraNodeSystemClass::GetClass().Create() iferr_return;
	const maxon::Url resources = maxon::g_maxon.GetUrl().GetDirectory().Append("res"_s).Append("nodes"_s) iferr_return;
	maxon::DataDescriptionDefinitionDatabaseInterface::RegisterDatabaseWithUrl(GetDatabaseId(), resources) iferr_return;
	const maxon::DataDictionary data = maxon::nodes::NodeSpaceHelpersInterface::LoadDescription(maxon::Id("net.spektra.nodespace.spektra")) iferr_return;
	const maxon::nodes::NodeSpaceRef space = SpektraNodeSpace::CreateInit(data) iferr_return;
	g_registration = maxon::nodes::MaterialNodeSpaces::Register(GetNodeSpaceId(), space) iferr_return;
	return maxon::OK;
}

static void FreeNodeSpace()
{
	iferr_scope_handler
	{
		return;
	};
	g_registration = maxon::GenericData();
	maxon::DataDescriptionDefinitionDatabaseInterface::UnregisterDatabase(GetDatabaseId()) iferr_return;
	g_nodeSystemClass = nullptr;
}

MAXON_INITIALIZATION(InitializeNodeSpace, FreeNodeSpace);

MAXON_DEPENDENCY_REGISTER(node_space);

} // namespace spektra
