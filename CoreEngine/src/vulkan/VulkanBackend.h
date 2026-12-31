#pragma once

#include "backend/RenderBackend.h"

#include <memory>
#include <vector>

namespace spektra::vk
{

std::vector<spkDeviceInfo> enumerateDevices();

// One backend per entry of desc.devices, or a single one for the best GPU.
std::vector<std::unique_ptr<RenderBackend>> createBackends(const spkEngineDesc& desc, LogFunction log);

} // namespace spektra::vk
