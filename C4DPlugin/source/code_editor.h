// A window for OSL code.
#pragma once

#include "c4d.h"

#include <functional>

namespace spektra
{

// Takes the code when it is valid; false with a message when it cannot.
using CodeReceiver = std::function<Bool(const maxon::String& code, maxon::String& message)>;

// Shows the window with this code; another one that is open is replaced.
Bool OpenCodeEditor(const maxon::String& name, const maxon::String& code, CodeReceiver receiver);
void FreeCodeEditor();

} // namespace spektra
