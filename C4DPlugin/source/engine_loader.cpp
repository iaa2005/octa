#include "engine_loader.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdlib.h>
#include <wchar.h>

namespace spektra
{

static HMODULE g_engine = nullptr;

bool LoadEngine(const char* folder)
{
	if (g_engine)
		return true;
	static const wchar_t name[] = L"\\spektra_engine.dll";
	wchar_t path[4096];
	const int capacity = int(_countof(path) - _countof(name));
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, folder, -1, path, capacity) == 0)
		return false;
	wcscat_s(path, name);
	// Delayed imports bind to an already loaded module of the same name. The module stays
	// loaded for the life of the process: drivers keep threads that must not lose their code.
	g_engine = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
	return g_engine != nullptr;
}

bool IsEngineLoaded() { return g_engine != nullptr; }

} // namespace spektra
