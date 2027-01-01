// The library KOMPAS-3D loads: octa.rtw. The number of its name and menu is that of the resources.
#include "guard.h"
#include "window.h"

#include <comdef.h>

#include <cstdio>
#include <cstdlib>
#include <string>

static HINSTANCE g_module;

extern "C" BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
		g_module = module;
	return TRUE;
}

extern "C" __declspec(dllexport) unsigned int WINAPI LIBRARYID() { return 100; }

// Commands for tests come from the file named in OCTA_KOMPAS_SCRIPT: lines "set ...", "save samples seconds path", "close".
static void runScript()
{
	wchar_t name[MAX_PATH];
	if (!GetEnvironmentVariableW(L"OCTA_KOMPAS_SCRIPT", name, MAX_PATH))
		return;
	FILE* file = _wfopen(name, L"r, ccs=UTF-8");
	if (!file)
		return;
	wchar_t line[1024];
	while (fgetws(line, 1024, file))
	{
		std::wstring text(line);
		while (!text.empty() && (text.back() == L'\n' || text.back() == L'\r'))
			text.pop_back();
		if (text.rfind(L"set ", 0) == 0)
			{
			std::string plain;
			for (size_t i = 4; i < text.size(); ++i)
				plain += char(text[i]);
			octa::command(plain.c_str());
		}
		else if (text.rfind(L"save ", 0) == 0)
		{
			unsigned samples = 0;
			double seconds = 0.0;
			int used = 0;
			if (swscanf(text.c_str() + 5, L"%u %lf %n", &samples, &seconds, &used) == 2)
				octa::saveWhenDone(text.c_str() + 5 + used, samples, seconds);
		}
		else if (text == L"close")
			octa::closeWindow();
	}
	fclose(file);
}

static void open(void*)
{
	std::string problem;
	try
	{
		octa::showWindow(g_module);
		return;
	}
	catch (const _com_error& e)
	{
		char code[16];
		snprintf(code, sizeof(code), "%08lX", static_cast<unsigned long>(e.Error()));
		problem = std::string("Windows or KOMPAS refused with ") + code;
	}
	catch (const std::exception& e)
	{
		problem = e.what();
	}
	octa::writeLog("the window did not open: " + problem);
	MessageBoxA(GetActiveWindow(), ("The Live Viewer did not open.\n\n" + problem).c_str(), "Octa", MB_ICONERROR);
}

extern "C" __declspec(dllexport) void WINAPI LIBRARYENTRY(unsigned int command)
{
	if (command == 1)
	{
		octa::writeLog("Octa " OCTA_VERSION ", opening the Live Viewer");
		if (const unsigned long fault = octa::guarded("the start of the Live Viewer", open, nullptr))
			MessageBoxA(GetActiveWindow(), octa::faultText(fault).c_str(), "Octa", MB_ICONERROR);
	}
	else if (command == 2)
		runScript();
}
