// Puts the files of a scene next to it, so that its folder can be handed on as it is.
#pragma once

#include "c4d.h"

namespace spektra
{

// Copies pictures, volumes and light files from other places into the folder "tex" next to the scene. The scene is not
// changed: a file that is missing at its old place is looked for by its name next to the scene. Returns how many were copied.
maxon::Result<Int32> CollectFiles(BaseDocument* doc);

// The file a scene means: where it says, or else one of this name next to the scene.
Filename FindFile(const BaseDocument* doc, const Filename& name);

} // namespace spektra
