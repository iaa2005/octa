#include "node_editor_graph.h"

#include "node_space.h"
#include "plugin_ids.h"

#include "maxon/datadescription_nodes.h"
#include "maxon/derived_nodeattributes.h"
#include "maxon/graph_helper.h"
#include "maxon/node_undo.h"
#include "maxon/nodeslib.h"

namespace spektra
{

using maxon::GraphNode;

namespace
{

enum
{
	// In a container of the material with the id ID_SPEKTRA_NEW_MATERIAL.
	LAYOUT_ID = 1,
	LAYOUT_X,
	LAYOUT_Y,
	LAYOUT_FOLDED,
	LAYOUT_TOGGLED
};

maxon::Id ToId(const Char* text)
{
	iferr_scope_handler
	{
		return maxon::Id();
	};
	maxon::Id id;
	id.Init(maxon::String(text)) iferr_return;
	return id;
}

const NodeInfo* FindInfo(const maxon::Id& asset)
{
	const maxon::String text = asset.ToString();
	Int32 count = 0;
	const NodeInfo* table = GetNodeTable(count);
	for (Int32 i = 0; i < count; ++i)
		if (text == maxon::String(table[i].id))
			return &table[i];
	return nullptr;
}

maxon::Result<GraphNode> GetInput(const GraphNode& node, const Char* port)
{
	iferr_scope;
	return node.GetInputs().FindChild(ToId(port));
}

// Port values arrive in several types, depending on who wrote them.
Vector ToVector(const maxon::ConstDataPtr& data, Bool& isColor)
{
	iferr_scope_handler
	{
		return Vector();
	};
	const maxon::DataType& type = data.GetType();
	isColor = true;
	if (type.Is<maxon::Color64>())
	{
		const maxon::Color64& c = data.Get<maxon::Color64>() iferr_return;
		return Vector(c.r, c.g, c.b);
	}
	if (type.Is<maxon::Color32>())
	{
		const maxon::Color32& c = data.Get<maxon::Color32>() iferr_return;
		return Vector(c.r, c.g, c.b);
	}
	if (type.Is<maxon::ColorA64>())
	{
		const maxon::ColorA64& c = data.Get<maxon::ColorA64>() iferr_return;
		return Vector(c.r, c.g, c.b);
	}
	if (type.Is<maxon::Vector64>())
	{
		const maxon::Vector64& c = data.Get<maxon::Vector64>() iferr_return;
		return c;
	}
	isColor = false;
	if (type.Is<maxon::Float64>())
	{
		const maxon::Float64 v = data.Get<maxon::Float64>() iferr_return;
		return Vector(v);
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
	return Vector();
}

} // namespace

// Writes the value of a port to the port of the same name of a node, if there is one.
maxon::Result<void> WriteValue(const GraphNode& node, const EditorPort& p, const ColorSpace& colors)
{
	iferr_scope;
	const GraphNode port = GetInput(node, p.info->id) iferr_return;
	if (!port.IsPopulated())
		return maxon::OK;
	switch (p.info->type)
	{
		case NodePort::COLOR:
		{
			Vector c = BasicTransformColor(p.value, COLORSPACETRANSFORMATION::SRGB_TO_LINEAR);
			if (colors.ocio)
				c = colors.linearToRender * c;
			port.SetPortValue(maxon::Color(c.x, c.y, c.z)) iferr_return;
			break;
		}
		case NodePort::NUMBER: port.SetPortValue(maxon::Float(p.value.x)) iferr_return; break;
		case NodePort::INTEGER: port.SetPortValue(maxon::Int(p.value.x)) iferr_return; break;
		case NodePort::FLAG: port.SetPortValue(maxon::Bool(p.value.x > 0.5)) iferr_return; break;
		case NodePort::CHOICE:
		{
			maxon::InternedId id;
			id.Init(ToId(p.info->options[p.option].id)) iferr_return;
			port.SetPortValue(id) iferr_return;
			break;
		}
		case NodePort::FILE:
		{
			const Filename file(p.file);
			port.SetPortValue(file.IsPopulated() ? MaxonConvert(file, MAXONCONVERTMODE::READ) : maxon::Url()) iferr_return;
			break;
		}
		case NodePort::TEXT: port.SetPortValue(p.file) iferr_return; break;
		case NodePort::MATERIAL: break;
	}
	return maxon::OK;
}

// Parameters of an OSL shader that take a port, in order. Empty when the code is wrong.
static maxon::Result<maxon::BaseArray<spkOslParameter>> GetOslInputs(const maxon::String& code)
{
	iferr_scope;
	maxon::BaseArray<spkOslParameter> result;
	maxon::BaseArray<Char> text = code.GetCString() iferr_return;
	text.Append(0) iferr_return;
	spkOslParameter all[32];
	uint32_t count = 0;
	if (spkGetOslParameters(text.GetFirst(), all, 32, &count) != SPK_OK)
		return result;
	for (UInt32 i = 0; i < maxon::Min(count, uint32_t(32)); ++i)
		if (!all[i].output && all[i].type != 4)
		{
			result.Append(all[i]) iferr_return;
		}
	return result;
}

static Bool IsNumber(const spkOslParameter& p) { return p.type <= 1; }

static maxon::Result<void> DescribeOsl(EditorNode& node)
{
	iferr_scope;
	const EditorPort* code = node.Find("code");
	if (!code)
		return maxon::OK;
	const maxon::BaseArray<spkOslParameter> inputs = GetOslInputs(code->file) iferr_return;
	for (Int32 i = 0; i < 8; ++i)
		for (Bool number : { false, true })
		{
			const maxon::String wanted = FormatString(number ? "value@"_s : "input@"_s, i + 1);
			for (EditorPort& p : node.ports)
				if (maxon::String(p.info->id) == wanted)
				{
					p.hidden = i >= inputs.GetCount() || IsNumber(inputs[i]) != number;
					if (p.hidden)
						continue;
					p.label = maxon::String(String(inputs[i].label, STRINGENCODING::UTF8));
					p.low = inputs[i].low;
					p.high = inputs[i].high;
				}
		}
	return maxon::OK;
}

const EditorPort* EditorNode::Find(const Char* port) const
{
	const maxon::String wanted(port);
	for (const EditorPort& p : ports)
		if (wanted == maxon::String(p.info->id))
			return &p;
	return nullptr;
}

Int32 EditorGraph::Find(const maxon::String& id) const
{
	for (Int32 i = 0; i < GetCount(); ++i)
		if (nodes[i].id == id)
			return i;
	return NOTOK;
}

maxon::Result<void> EditorGraph::Load(BaseMaterial* material, BaseDocument* doc)
{
	iferr_scope;
	nodes.Reset();
	_loaded = false;
	_doc = doc;
	_graph = maxon::nodes::NodesGraphModelRef();
	if (_material)
		_material->SetLink(material);
	NodeMaterial* source = material && material->IsInstanceOf(Mmaterial) ? static_cast<NodeMaterial*>(material) : nullptr;
	if (!source || !source->HasSpace(GetNodeSpaceId()))
		return maxon::OK;
	_colors.Init(doc);
	_graph = source->GetGraph(GetNodeSpaceId()) iferr_return;
	const GraphNode root = _graph.GetViewRoot();
	root.GetChildren([this](const GraphNode& node) -> maxon::Result<Bool>
		{
			iferr_scope;
			EditorNode& n = nodes.Append() iferr_return;
			n.node = node;
			n.id = node.GetId().ToString();
			const maxon::IdAndVersion asset = node.GetValue(maxon::nodes::AssetId).GetValueOrDefault() iferr_return;
			n.info = FindInfo(asset.Get<0>());
			const maxon::String name = node.GetValue(maxon::NODE::BASE::NAME).GetValueOrDefault() iferr_return;
			n.name = !name.IsEmpty() ? name : n.info ? maxon::String(n.info->name) : asset.Get<0>().ToString();
			return true;
		}, maxon::NODE_KIND::NODE) iferr_return;

	for (EditorNode& n : nodes)
	{
		for (Int32 i = 0; n.info && i < n.info->portCount; ++i)
		{
			const NodePortInfo& info = n.info->ports[i];
			EditorPort port;
			port.info = &info;
			port.value = Vector(info.initial[0], info.initial[1], info.initial[2]);
			port.port = GetInput(n.node, info.id) iferr_return;
			if (!port.port.IsPopulated())
				continue;
			GraphNode from;
			port.port.GetConnections(maxon::PORT_DIR::INPUT, [&from](const maxon::GraphConnection& connection) -> maxon::Result<Bool>
				{
					iferr_scope;
					from = connection.first.GetAncestor(maxon::NODE_KIND::NODE) iferr_return;
					return false;
				}) iferr_return;
			if (from.IsPopulated())
				for (Int32 k = 0; k < GetCount(); ++k)
					if (nodes[k].node == from)
						port.source = k;
			const maxon::ConstDataPtr data = port.port.GetValue(maxon::EffectivePortValue, maxon::DataType::DefaultValue()) iferr_return;
			if (info.type == NodePort::CHOICE)
			{
				maxon::Id value;
				if (data.GetType().Is<maxon::InternedId>())
				{
					value = data.Get<maxon::InternedId>() iferr_return;
				}
				else if (data.GetType().Is<maxon::Id>())
				{
					value = data.Get<maxon::Id>() iferr_return;
				}
				for (Int32 k = 0; k < info.optionCount; ++k)
					if (value == ToId(info.options[k].id))
						port.option = k;
			}
			else if (info.type == NodePort::TEXT)
			{
				if (data.GetType().Is<maxon::String>())
				{
					port.file = data.Get<maxon::String>() iferr_return;
				}
			}
			else if (info.type == NodePort::FILE)
			{
				if (data.GetType().Is<maxon::Url>())
				{
					const maxon::Url& url = data.Get<maxon::Url>() iferr_return;
					if (!url.IsEmpty())
						port.file = MaxonConvert(url).GetString();
				}
				else if (data.GetType().Is<maxon::String>())
				{
					port.file = data.Get<maxon::String>() iferr_return;
				}
			}
			else if (data.GetType())
			{
				Bool isColor = false;
				port.value = ToVector(data, isColor);
				if (info.type == NodePort::COLOR)
					port.value = BasicTransformColor(_colors.ocio ? _colors.renderToLinear * port.value : port.value, COLORSPACETRANSFORMATION::LINEAR_TO_SRGB);
			}
			n.ports.Append(std::move(port)) iferr_return;
		}
		DescribeOsl(n) iferr_return;
	}
	ReadLayout(material);
	_loaded = true;
	return maxon::OK;
}

void EditorGraph::ReadLayout(BaseMaterial* material)
{
	const BaseContainer* layout = material->GetDataInstanceRef().GetContainerInstance(ID_SPEKTRA_NEW_MATERIAL);
	if (!layout)
		return;
	for (Int32 i = 0;; ++i)
	{
		const BaseContainer* entry = layout->GetContainerInstance(i);
		if (!entry)
			return;
		const Int32 index = Find(entry->GetString(LAYOUT_ID));
		if (index == NOTOK)
			continue;
		EditorNode& n = nodes[index];
		n.position = maxon::Vector2d(entry->GetFloat(LAYOUT_X), entry->GetFloat(LAYOUT_Y));
		n.folded = entry->GetBool(LAYOUT_FOLDED);
		n.toggled = UInt32(entry->GetInt32(LAYOUT_TOGGLED));
		n.placed = true;
	}
}

void EditorGraph::StoreLayout()
{
	BaseMaterial* material = GetMaterial(_doc);
	if (!material || !_loaded)
		return;
	BaseContainer layout;
	for (Int32 i = 0; i < GetCount(); ++i)
	{
		const EditorNode& n = nodes[i];
		BaseContainer entry;
		entry.SetString(LAYOUT_ID, n.id);
		entry.SetFloat(LAYOUT_X, n.position.x);
		entry.SetFloat(LAYOUT_Y, n.position.y);
		entry.SetBool(LAYOUT_FOLDED, n.folded);
		entry.SetInt32(LAYOUT_TOGGLED, Int32(n.toggled));
		layout.SetContainer(i, entry);
	}
	// Written past the parameters, so the material does not count as changed and nothing renders again.
	material->GetDataInstanceRef().SetContainer(ID_SPEKTRA_NEW_MATERIAL, layout);
}

Int32 EditorGraph::GetEnd() const
{
	// Like the renderer: a material node that no other material uses.
	Int32 end = NOTOK;
	for (Int32 i = 0; i < GetCount(); ++i)
	{
		if (!IsMaterial(i))
			continue;
		Bool used = false;
		for (const EditorNode& n : nodes)
			for (const EditorPort& p : n.ports)
				used |= p.source == i;
		if (!used && (end == NOTOK || nodes[i].id == "material"_s))
			end = i;
	}
	return end;
}

Int32 EditorGraph::FindInput(const NodeInfo& target, Bool material)
{
	for (Int32 i = 0; i < target.portCount; ++i)
		if (target.ports[i].IsConnectable() && (target.ports[i].type == NodePort::MATERIAL) == material)
			return i;
	return NOTOK;
}

Bool EditorGraph::CanLink(Int32 source, Int32 target, Int32 port) const
{
	if (source == target || source < 0 || target < 0 || port < 0 || source >= GetCount() || target >= GetCount() || port >= nodes[target].ports.GetCount())
		return false;
	const NodePortInfo& info = *nodes[target].ports[port].info;
	if (!info.IsConnectable() || (info.type == NodePort::MATERIAL) != IsMaterial(source))
		return false;
	// No circles: target must not be among the inputs of source.
	maxon::BaseArray<Int32> open;
	maxon::BaseArray<Bool> seen;
	iferr_scope_handler
	{
		return false;
	};
	seen.Resize(GetCount()) iferr_return;
	open.Append(source) iferr_return;
	while (!open.IsEmpty())
	{
		const Int32 n = open[open.GetCount() - 1];
		open.Pop();
		if (n == target)
			return false;
		if (seen[n])
			continue;
		seen[n] = true;
		for (const EditorPort& p : nodes[n].ports)
			if (p.source != NOTOK)
			{
				open.Append(p.source) iferr_return;
			}
	}
	return true;
}

template <typename CHANGE> maxon::Result<void> EditorGraph::Change(const CHANGE& change, Bool undo)
{
	iferr_scope;
	BaseMaterial* material = GetMaterial(_doc);
	if (!material || !_graph)
		return maxon::IllegalStateError(MAXON_SOURCE_LOCATION, "The material of the node editor is gone."_s);
	// Views and previews read materials in threads of their own.
	StopAllThreads();
	maxon::DataDictionary settings;
	settings.Set(maxon::nodes::UndoMode, undo ? maxon::nodes::UNDO_MODE::START : maxon::nodes::UNDO_MODE::NONE) iferr_return;
	{
		maxon::nodes::GraphSetUndoMode mode(_graph);
		maxon::GraphTransaction transaction = _graph.BeginTransaction(settings) iferr_return;
		change() iferr_return;
		transaction.Commit() iferr_return;
	}
	EventAdd();
	return Load(material, _doc);
}

maxon::Result<GraphNode> EditorGraph::AddNode(const NodeInfo& info)
{
	iferr_scope;
	const maxon::nodes::NodeTemplate node = maxon::nodes::NodesLib::LoadTemplate(maxon::AssetInterface::GetBuiltinRepository(), ToId(info.id)) iferr_return;
	return _graph.AddChild(maxon::Id(), node);
}

maxon::Result<void> EditorGraph::Connect(const GraphNode& source, const GraphNode& target, const Char* port)
{
	iferr_scope;
	const GraphNode out = source.GetOutputs().FindChild(maxon::Id("result")) iferr_return;
	const GraphNode in = GetInput(target, port) iferr_return;
	if (!out.IsPopulated() || !in.IsPopulated())
		return maxon::IllegalArgumentError(MAXON_SOURCE_LOCATION, "These nodes cannot be connected."_s);
	in.RemoveConnections(maxon::PORT_DIR::INPUT) iferr_return;
	out.Connect(in) iferr_return;
	return maxon::OK;
}

maxon::Result<void> EditorGraph::Add(const NodeInfo& info, const maxon::Vector2d& position, maxon::String& id)
{
	iferr_scope;
	Change([&]() -> maxon::Result<void>
		{
			iferr_scope;
			const GraphNode added = AddNode(info) iferr_return;
			id = added.GetId().ToString();
			return maxon::OK;
		}) iferr_return;
	const Int32 index = Find(id);
	if (index != NOTOK)
	{
		nodes[index].position = position;
		nodes[index].placed = true;
	}
	return maxon::OK;
}

maxon::Result<void> EditorGraph::Remove(const maxon::BaseArray<Int32>& which)
{
	const Int32 end = GetEnd();
	return Change([&]() -> maxon::Result<void>
		{
			iferr_scope;
			for (Int32 i : which)
				if (i != end)               // without it there would be no material
				{
					nodes[i].node.Remove() iferr_return;
				}
			return maxon::OK;
		});
}

maxon::Result<void> EditorGraph::Link(Int32 source, Int32 target, Int32 port)
{
	if (!CanLink(source, target, port))
		return maxon::OK;
	return Change([&]() { return Connect(nodes[source].node, nodes[target].node, nodes[target].ports[port].info->id); });
}

maxon::Result<void> EditorGraph::Unlink(Int32 target, Int32 port)
{
	return Change([&]() -> maxon::Result<void> { return nodes[target].ports[port].port.RemoveConnections(maxon::PORT_DIR::INPUT); });
}

maxon::Result<void> EditorGraph::Insert(Int32 node, Int32 target, Int32 port)
{
	const Int32 source = nodes[target].ports[port].source;
	const Bool material = nodes[target].ports[port].info->type == NodePort::MATERIAL;
	if (source == NOTOK || source == node || target == node || !nodes[node].info || IsMaterial(node) != material)
		return maxon::OK;
	const Int32 input = FindInput(*nodes[node].info, material);
	return Change([&]() -> maxon::Result<void>
		{
			iferr_scope;
			if (input != NOTOK)
			{
				Connect(nodes[source].node, nodes[node].node, nodes[node].info->ports[input].id) iferr_return;
			}
			return Connect(nodes[node].node, nodes[target].node, nodes[target].ports[port].info->id);
		});
}

maxon::Result<void> EditorGraph::Detach(Int32 node)
{
	Int32 source = NOTOK;
	for (const EditorPort& p : nodes[node].ports)
		if (source == NOTOK && p.source != NOTOK && IsMaterial(p.source) == IsMaterial(node))
			source = p.source;
	return Change([&]() -> maxon::Result<void>
		{
			iferr_scope;
			for (const EditorPort& p : nodes[node].ports)
				if (p.source != NOTOK)
				{
					p.port.RemoveConnections(maxon::PORT_DIR::INPUT) iferr_return;
				}
			for (const EditorNode& user : nodes)
				for (const EditorPort& p : user.ports)
					if (p.source == node)
					{
						p.port.RemoveConnections(maxon::PORT_DIR::INPUT) iferr_return;
						if (source != NOTOK)
						{
							Connect(nodes[source].node, user.node, p.info->id) iferr_return;
						}
					}
			return maxon::OK;
		});
}

maxon::Result<void> EditorGraph::Duplicate(const maxon::BaseArray<Int32>& which, maxon::BaseArray<maxon::String>& ids)
{
	iferr_scope;
	maxon::BaseArray<maxon::Vector2d> positions;
	Change([&]() -> maxon::Result<void>
		{
			iferr_scope;
			maxon::BaseArray<GraphNode> copies;
			for (Int32 i : which)
			{
				GraphNode copy;
				if (nodes[i].info)
				{
					copy = AddNode(*nodes[i].info) iferr_return;
					for (const EditorPort& p : nodes[i].ports)
					{
						WriteValue(copy, p, _colors) iferr_return;
					}
					ids.Append(copy.GetId().ToString()) iferr_return;
					positions.Append(nodes[i].position + maxon::Vector2d(40.0, 40.0)) iferr_return;
				}
				copies.Append(copy) iferr_return;
			}
			// Links among the copied nodes stay among the copies; others lead to the same source.
			for (Int k = 0; k < which.GetCount(); ++k)
				for (const EditorPort& p : nodes[which[k]].ports)
				{
					if (p.source == NOTOK || !copies[k].IsPopulated())
						continue;
					GraphNode source = nodes[p.source].node;
					for (Int m = 0; m < which.GetCount(); ++m)
						if (which[m] == p.source && copies[m].IsPopulated())
							source = copies[m];
					Connect(source, copies[k], p.info->id) iferr_return;
				}
			return maxon::OK;
		}) iferr_return;
	for (Int k = 0; k < ids.GetCount(); ++k)
	{
		const Int32 index = Find(ids[k]);
		if (index == NOTOK)
			continue;
		nodes[index].position = positions[k];
		nodes[index].placed = true;
	}
	return maxon::OK;
}

maxon::Result<void> EditorGraph::ChangeType(Int32 node, const NodeInfo& info)
{
	iferr_scope;
	const maxon::Vector2d position = nodes[node].position;
	const Bool isEnd = node == GetEnd();
	maxon::String id;
	Change([&]() -> maxon::Result<void>
		{
			iferr_scope;
			const GraphNode created = AddNode(info) iferr_return;
			for (const EditorPort& p : nodes[node].ports)
			{
				WriteValue(created, p, _colors) iferr_return;
				const GraphNode target = GetInput(created, p.info->id) iferr_return;
				if (p.source != NOTOK && target.IsPopulated())
				{
					Connect(nodes[p.source].node, created, p.info->id) iferr_return;
				}
			}
			for (const EditorNode& user : nodes)
				for (const EditorPort& p : user.ports)
					if (p.source == node)
					{
						Connect(created, user.node, p.info->id) iferr_return;
					}
			nodes[node].node.Remove() iferr_return;
			id = created.GetId().ToString();
			return maxon::OK;
		}) iferr_return;
	const Int32 index = Find(id);
	if (index != NOTOK)
	{
		nodes[index].position = position;
		nodes[index].placed = true;
	}
	return isEnd && index == NOTOK ? maxon::Result<void>(maxon::IllegalStateError(MAXON_SOURCE_LOCATION, "The new node is missing."_s)) : maxon::Result<void>(maxon::OK);
}

maxon::Result<void> EditorGraph::SetValue(Int32 node, Int32 port, const Vector& value, Bool undo)
{
	EditorPort& p = nodes[node].ports[port];
	p.value = value;
	return Change([&]() { return WriteValue(nodes[node].node, p, _colors); }, undo);
}

maxon::Result<void> EditorGraph::SetOption(Int32 node, Int32 port, Int32 option)
{
	EditorPort& p = nodes[node].ports[port];
	if (p.info->type != NodePort::CHOICE || option < 0 || option >= p.info->optionCount)
		return maxon::OK;
	p.option = option;
	return Change([&]() { return WriteValue(nodes[node].node, p, _colors); });
}

maxon::Result<void> EditorGraph::SetFile(Int32 node, Int32 port, const Filename& file)
{
	EditorPort& p = nodes[node].ports[port];
	p.file = file.GetString();
	return Change([&]() { return WriteValue(nodes[node].node, p, _colors); });
}

maxon::Result<void> EditorGraph::SetCode(Int32 node, Int32 port, const maxon::String& code)
{
	iferr_scope;
	EditorNode& n = nodes[node];
	const maxon::BaseArray<spkOslParameter> before = GetOslInputs(n.ports[port].file) iferr_return;
	const maxon::BaseArray<spkOslParameter> after = GetOslInputs(code) iferr_return;
	n.ports[port].file = code;
	return Change([&]() -> maxon::Result<void>
		{
			iferr_scope;
			WriteValue(n.node, n.ports[port], _colors) iferr_return;
			for (Int i = 0; i < maxon::Min(after.GetCount(), Int(8)); ++i)
			{
				const spkOslParameter& p = after[i];
				if (i < before.GetCount() && IsNumber(before[i]) == IsNumber(p) && strcmp(before[i].name, p.name) == 0)
					continue;
				const maxon::String wanted = FormatString(IsNumber(p) ? "value@"_s : "input@"_s, i + 1);
				for (EditorPort& target : n.ports)
					if (maxon::String(target.info->id) == wanted)
					{
						target.value = Vector(p.value[0], p.value[1], p.value[2]);
						if (!IsNumber(p))
							target.value = BasicTransformColor(target.value, COLORSPACETRANSFORMATION::LINEAR_TO_SRGB);
						WriteValue(n.node, target, _colors) iferr_return;
					}
			}
			return maxon::OK;
		});
}

maxon::Result<void> EditorGraph::Rename(Int32 node, const maxon::String& name)
{
	return Change([&]() -> maxon::Result<void>
		{
			iferr_scope;
			nodes[node].node.SetValue(maxon::NODE::BASE::NAME, name) iferr_return;
			return maxon::OK;
		});
}

} // namespace spektra
