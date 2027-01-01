// Pictures on their way between computers: averages in half precision, a fifth of the size in memory before packing.
#pragma once

#include "render/Renderer.h"

#include <filesystem>

namespace spektra::net
{

void writeFilm(const std::filesystem::path& path, const Renderer::Film& film);
// Sums again, as the renderer wants them.
Renderer::Film readFilm(const std::filesystem::path& path);

} // namespace spektra::net
