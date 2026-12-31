// The graph of a material as the node editor shows it: a flat list of nodes with positions, values
// and links. Every change goes through a transaction of the graph and one undo step.
#pragma once

#include "node_table.h"
#include "sync_utils.h"

#include "maxon/nodesgraph.h"

namespace spektra
{

struct EditorPort
{
	const NodePortInfo* info = nullptr;
	maxon::GraphNode port;
	Int32 source = NOTOK;           // index of the linked node
	Vector value;                   // colours as shown on the screen, numbers in x
	Int32 option = 0;
	maxon::String file;             // or code
	// Ports of an OSL node follow the parameters of its code.
	maxon::String label;
	Bool hidden = false;
	Float low = 0.0, high = 0.0;

	maxon::String GetName() const { return label.IsEmpty() ? maxon::String(info->name) : label; }
};

// Writes a value to the port of the same name of a node, if there is one.
maxon::Result<void> WriteValue(const maxon::GraphNode& node, const EditorPort& value, const ColorSpace& colors);

struct EditorNode
{
	maxon::GraphNode node;
	const NodeInfo* info = nullptr;
	maxon::String id, name;
	maxon::Vector2d position;
	Bool placed = false;            // the position was stored or is known otherwise
	Bool folded = false;
	UInt32 toggled = 0;             // groups that are not in their usual state
	maxon::BaseArray<EditorPort> ports;

	const EditorPort* Find(const Char* port) const;
};

class EditorGraph
{
public:
	// Reads the graph of material; null or a material without one empties the list.
	maxon::Result<void> Load(BaseMaterial* material, BaseDocument* doc);
	Bool IsLoaded() const { return _loaded; }
	BaseMaterial* GetMaterial(BaseDocument* doc) const { return _material ? static_cast<BaseMaterial*>(_material->GetLink(doc, Mmaterial)) : nullptr; }

	Int32 GetCount() const { return Int32(nodes.GetCount()); }
	Bool CanLink(Int32 source, Int32 target, Int32 port) const;
	// First port of a kind of node that takes the output of source; NOTOK without one.
	static Int32 FindInput(const NodeInfo& target, Bool material);
	Bool IsMaterial(Int32 node) const { return nodes[node].info && nodes[node].info->category == NodeCategory::MATERIAL; }
	// The node that is the material itself.
	Int32 GetEnd() const;

	// These change the document and read the graph again. The indices of nodes may change.
	maxon::Result<void> Add(const NodeInfo& info, const maxon::Vector2d& position, maxon::String& id);
	maxon::Result<void> Remove(const maxon::BaseArray<Int32>& which);
	maxon::Result<void> Link(Int32 source, Int32 target, Int32 port);
	maxon::Result<void> Unlink(Int32 target, Int32 port);
	// Puts a node into an existing link, or takes it out and closes the gap.
	maxon::Result<void> Insert(Int32 node, Int32 target, Int32 port);
	maxon::Result<void> Detach(Int32 node);
	maxon::Result<void> Duplicate(const maxon::BaseArray<Int32>& which, maxon::BaseArray<maxon::String>& ids);
	// Another kind of material with the values and links both have.
	maxon::Result<void> ChangeType(Int32 node, const NodeInfo& info);
	// undo: false for the changes in the middle of a drag.
	maxon::Result<void> SetValue(Int32 node, Int32 port, const Vector& value, Bool undo);
	maxon::Result<void> SetOption(Int32 node, Int32 port, Int32 option);
	maxon::Result<void> SetFile(Int32 node, Int32 port, const Filename& file);
	// New code for an OSL node; parameters it did not have before get their default values.
	maxon::Result<void> SetCode(Int32 node, Int32 port, const maxon::String& code);
	maxon::Result<void> Rename(Int32 node, const maxon::String& name);
	// Positions and folding, kept in the material.
	void StoreLayout();

	Int32 Find(const maxon::String& id) const;

	maxon::BaseArray<EditorNode> nodes;

private:
	template <typename CHANGE> maxon::Result<void> Change(const CHANGE& change, Bool undo = true);
	maxon::Result<maxon::GraphNode> AddNode(const NodeInfo& info);
	maxon::Result<void> Connect(const maxon::GraphNode& source, const maxon::GraphNode& target, const Char* port);
	void ReadLayout(BaseMaterial* material);

	AutoAlloc<BaseLink> _material;
	BaseDocument* _doc = nullptr;
	maxon::nodes::NodesGraphModelRef _graph;
	ColorSpace _colors;
	Bool _loaded = false;
};

} // namespace spektra
