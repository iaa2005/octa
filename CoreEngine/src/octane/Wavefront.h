#pragma once

#include "spektra/spektra.h"

#include <cstdint>
#include <string>
#include <vector>

namespace spektra
{

struct WavefrontMesh
{
	std::vector<float> positions;
	std::vector<uint32_t> indices;
	std::vector<float> normals;             // per corner, empty without
	std::vector<float> uvs;                 // per corner, v pointing down as in pictures
	std::vector<uint32_t> slots;            // per triangle
	std::vector<std::string> slotNames;     // usemtl names in order of appearance
};

WavefrontMesh readWavefront(const char* text, size_t size);
std::string writeWavefront(const spkMeshDesc& mesh, const std::vector<std::string>& slotNames);

} // namespace spektra
