// Vectron objects: solids described by distances instead of polygons.
#pragma once

#include "sync_utils.h"

namespace spektra
{

// A tree of Vectron objects as a program for the engine, in the space of the topmost object.
struct VectronProgram
{
	maxon::BaseArray<spkSdfNode> nodes;
	// For every node; empty for most.
	maxon::BaseArray<maxon::BaseArray<Char>> codes;
	maxon::BaseArray<Filename> pictures;
	maxon::BaseArray<BaseObject*> sources;      // the object behind every material slot
	Vector lo = Vector(1e30), hi = Vector(-1e30);
};

// False when the tree contains no solid.
maxon::Result<Bool> CompileVectron(BaseObject* root, VectronProgram& program);

} // namespace spektra

Bool RegisterSpektraVectron();
