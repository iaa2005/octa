#include "c4d.h"
#include "c4d_symbols.h"

#include "engine_loader.h"
#include "live_viewer.h"
#include "node_editor.h"
#include "node_materials.h"
#include "node_preview.h"
#include "octane_export.h"
#include "octane_import.h"
#include "plugin_ids.h"
#include "render_videopost.h"
#include "tags.h"
#include "vectron.h"

#if API_VERSION >= 2025000
namespace cinema
{
#endif

Bool PluginStart()
{
	// Without the engine (for example without a Vulkan driver) the renderer still registers
	// and reports the reason when it is used, so scenes keep their settings.
	const maxon::String path = GeGetPluginPath().GetString();
	iferr (maxon::BaseArray<Char> folder = path.GetCString())
		return false;
	iferr (folder.Append(0))
		return false;
	if (!spektra::LoadEngine(folder.GetFirst()))
		GePrint("Octa: spektra_engine.dll could not be loaded; is a Vulkan graphics driver installed?"_s);
	return RegisterSpektraRenderer() && RegisterSpektraTags() && RegisterSpektraLiveViewer()
		&& RegisterSpektraNodeCommands() && RegisterSpektraOctaneLoader() && RegisterSpektraOctaneSaver()
		&& RegisterSpektraNodeEditor() && RegisterSpektraVectron();
}

void PluginEnd()
{
	FreeSpektraLiveViewer();
	spektra::FreePreviewEngine();
}

// The menu "Octa" of the main window.
static void BuildMenu()
{
	BaseContainer* main = GetMenuResource("M_EDITOR"_s);
	if (!main)
		return;
	BaseContainer menu;
	menu.InsData(MENURESOURCE_SUBTITLE, maxon::String("Octa"));
	for (Int32 id : { ID_SPEKTRA_LIVE_VIEWER, ID_SPEKTRA_NODE_EDITOR, ID_SPEKTRA_NEW_MATERIAL, ID_SPEKTRA_CONVERT_MATERIALS })
		menu.InsData(MENURESOURCE_COMMAND, FormatString("PLUGIN_CMD_@", id));
	main->InsData(MENURESOURCE_STRING, menu);
}

Bool PluginMessage(Int32 id, void* data)
{
	if (id == C4DPL_INIT_SYS)
		return g_resource.Init();
	if (id == C4DPL_BUILDMENU)
		BuildMenu();
	// Threads have to be gone before the application takes its modules down.
	if (id == C4DPL_ENDACTIVITY)
	{
		FreeSpektraLiveViewer();
		spektra::FreePreviewEngine();
	}
	return false;
}

#if API_VERSION >= 2025000
}
#endif
