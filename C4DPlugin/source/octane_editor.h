// Shows and changes what Octane stored in the document: materials, textures, lights, sky, camera and fog. Nothing is
// converted, the parameters stay where Octane keeps them.
#pragma once

#include "c4d.h"

namespace spektra
{

// A page for a dialog. The caller attaches it and frees it.
SubDialog* CreateOctaneEditor();

// Whether there is something in the active selection that the page can show.
Bool HasOctaneSelection(BaseDocument* doc);

} // namespace spektra
