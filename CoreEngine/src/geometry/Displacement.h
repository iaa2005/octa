// Turns height maps into geometry before it reaches the acceleration structures.
#pragma once

#include "backend/RenderBackend.h"

#include <string>
#include <vector>

namespace spektra
{

struct DisplacedMesh
{
	std::vector<float> positions, normals, uvs;
	std::vector<uint32_t> indices, slots;
	bool limited = false;           // the triangle limit cut the detail short
};

// slots[i] displaces the triangles of material slot i; null entries leave them as they are.
DisplacedMesh displaceMesh(const spkMeshDesc& mesh, const spkDisplacement* const* slots, uint32_t slotCount, uint32_t maxTriangles,
	const spkDisplacementView* view = nullptr, const volatile uint32_t* cancel = nullptr);

} // namespace spektra
