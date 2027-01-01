// Keeps faults of Octa or of the graphics driver away from KOMPAS, and writes down what happened.
#pragma once

#include <string>

namespace octa
{

// %LOCALAPPDATA%\Octa\kompas.log, begun anew with every start of KOMPAS.
std::wstring logFile();
void writeLog(const std::string& text);

// Calls work(argument). Returns 0, or the code of the fault that ended it; the log then holds its place, and
// kompas-crash.dmp next to it the state of the threads.
unsigned long guarded(const char* what, void (*work)(void*), void* argument) noexcept;

std::string faultText(unsigned long code);

} // namespace octa
