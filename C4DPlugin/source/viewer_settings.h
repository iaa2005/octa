// The settings window of the Live Viewer: kernel, environment, camera imager and post processing.
#pragma once

#include "c4d.h"

namespace spektra
{

// Shows the window, or closes it when it is open.
Bool ToggleSettingsWindow();
// For the command that owns the window.
Bool RestoreSettingsWindow(void* secret);
void FreeSettingsWindow();

} // namespace spektra
