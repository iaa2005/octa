// The node editor: a palette of nodes, the graph of the active material and the settings of the
// selected node.
#pragma once

#include "c4d.h"

namespace spektra
{

// Shows the window, or closes it when it is open.
Bool ToggleNodeEditor();
// Stops its previews and closes it; before the preview engine goes away.
void FreeNodeEditor();

} // namespace spektra

Bool RegisterSpektraNodeEditor();
