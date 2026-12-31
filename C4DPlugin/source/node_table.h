// The nodes of Octa with their ports, as shown by the node editor.
#pragma once

#include "c4d.h"

namespace spektra
{

enum class NodeCategory : Int32
{
	MATERIAL,
	TEXTURE,
	GENERATOR,
	MAPPING,
	OTHER,              // nodes of Cinema 4D
	COUNT
};

enum class NodePort : Int32
{
	COLOR,
	NUMBER,
	MATERIAL,           // takes a material; the ports up to here can be connected
	INTEGER,
	FLAG,
	CHOICE,
	FILE,
	TEXT                // code
};

struct NodeOption
{
	const Char* id;
	const Char* name;
};

struct NodePortInfo
{
	const Char* id;
	const Char* name;
	NodePort type;
	Float initial[3];
	Float low, high, step;
	const Char* group;  // null: at the top of the node
	const NodeOption* options;
	Int32 optionCount;

	Bool IsConnectable() const { return type <= NodePort::MATERIAL; }
};

struct NodeInfo
{
	const Char* id;
	const Char* name;
	NodeCategory category;
	const NodePortInfo* ports;
	Int32 portCount;
};

const NodeInfo* GetNodeTable(Int32& count);

} // namespace spektra
