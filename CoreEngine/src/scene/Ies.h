#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace spektra
{

struct IesProfile
{
	std::vector<float> texels;      // RGBA; u = vertical angle / pi, v = azimuth / 2 pi
	uint32_t width = 0;
	uint32_t height = 0;
	float peakCandela = 0.0f;
};

// IESNA LM-63 photometry, type C. Throws spektra::Error on malformed files.
IesProfile parseIes(const char* text, size_t length);

} // namespace spektra
