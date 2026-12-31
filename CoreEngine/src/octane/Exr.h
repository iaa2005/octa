#pragma once

#include "spektra/spektra.h"

#include <cstddef>
#include <vector>

namespace spektra
{

bool isExr(const void* bytes, size_t size);
// Allocates RGBA float pixels with malloc. Throws Error for damaged or unsupported files.
void decodeExr(const void* bytes, size_t size, spkTextureDesc& desc);

// Deep scan lines, compressed one by one (ZIPS).
void writeDeepExr(const char* path, uint32_t width, uint32_t height, const std::vector<uint32_t>& counts, const std::vector<spkDeepSample>& samples);

} // namespace spektra
