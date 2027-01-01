// The window of Octa inside KOMPAS.
#pragma once

#include <windows.h>

namespace octa
{

// Opens the window or brings it to the front. Must run in the main thread of KOMPAS.
void showWindow(HINSTANCE module);
void closeWindow();
// For tests: waits for a finished picture of this many samples and saves it. False on errors.
bool saveWhenDone(const wchar_t* path, unsigned samples, double seconds);
// For tests: the same choices the panel offers, as "name value" pairs.
void command(const char* text);

} // namespace octa
