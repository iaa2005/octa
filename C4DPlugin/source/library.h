// Ready materials: recipes in text files, shown in a window with categories and thumbnails.
//
// Every folder below "library" next to the plugin, below "user/library" there, or below "spektra_library" in the preferences,
// may hold a file materials.txt. A line describes one material, its fields are separated by tabs:
//
//     category/path <tab> name <tab> kind of material <tab> port=value <tab> ...
//
// A value is a number, a colour "r,g,b" as seen on the screen, an option such as "smooth", a file
// "@wood.jpg" relative to the folder, or "#name" for the output of a node. Nodes are fields too:
//
//     name=noise:size=20;octaves=6
#pragma once

#include "c4d.h"

namespace spektra
{

// Shows the window, or closes it when it is open.
Bool ToggleLibrary();
// For the command that owns the window.
Bool RestoreLibrary(void* secret);
void FreeLibrary();

// Turns the fields of a recipe into the graph of a new material. folder is where its files are.
maxon::Result<void> BuildRecipe(BaseMaterial* material, BaseDocument* doc, const maxon::String& kind, const maxon::BaseArray<maxon::String>& fields, const Filename& folder);

} // namespace spektra
