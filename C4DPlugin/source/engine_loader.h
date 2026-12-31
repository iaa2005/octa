// Loads spektra_engine.dll from the plugin folder. Kept free of Cinema 4D headers because
// windows.h redefines several of their names.
#pragma once

namespace spektra
{

// folder: UTF-8 path of the plugin directory. Safe to call repeatedly.
bool LoadEngine(const char* folder);
bool IsEngineLoaded();

} // namespace spektra
