#include "guard.h"

#include <windows.h>
#include <dbghelp.h>

#include <cstdio>
#include <mutex>

namespace octa
{

namespace
{

std::wstring folder()
{
	wchar_t path[MAX_PATH];
	if (!GetEnvironmentVariableW(L"LOCALAPPDATA", path, MAX_PATH))
		return {};
	const std::wstring result = std::wstring(path) + L"\\Octa";
	CreateDirectoryW(result.c_str(), nullptr);
	return result;
}

// Runs while the process may be damaged: no memory from the heap, no locks.
long record(EXCEPTION_POINTERS* state, const char* what)
{
	const EXCEPTION_RECORD& fault = *state->ExceptionRecord;
	if (fault.ExceptionCode == EXCEPTION_BREAKPOINT || fault.ExceptionCode == EXCEPTION_SINGLE_STEP)
		return EXCEPTION_CONTINUE_SEARCH;
	wchar_t base[MAX_PATH] = {}, name[MAX_PATH] = L"?", path[MAX_PATH + 32];
	GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
	HMODULE module = nullptr;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<const wchar_t*>(fault.ExceptionAddress), &module))
		GetModuleFileNameW(module, name, MAX_PATH);
	char line[1024];
	const int length = snprintf(line, sizeof(line), "FAULT in %s: %08lX at %ls+0x%llX, information %llX %llX\r\n", what, fault.ExceptionCode, name,
		static_cast<unsigned long long>(static_cast<const char*>(fault.ExceptionAddress) - reinterpret_cast<const char*>(module)),
		static_cast<unsigned long long>(fault.NumberParameters > 0 ? fault.ExceptionInformation[0] : 0),
		static_cast<unsigned long long>(fault.NumberParameters > 1 ? fault.ExceptionInformation[1] : 0));
	_snwprintf_s(path, _TRUNCATE, L"%s\\Octa\\kompas.log", base);
	HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file != INVALID_HANDLE_VALUE)
	{
		DWORD written;
		if (length > 0)
			WriteFile(file, line, DWORD(length < int(sizeof(line)) ? length : int(sizeof(line)) - 1), &written, nullptr);
		CloseHandle(file);
	}
	using Write = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
	const HMODULE helper = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	const Write write = helper ? reinterpret_cast<Write>(GetProcAddress(helper, "MiniDumpWriteDump")) : nullptr;
	_snwprintf_s(path, _TRUNCATE, L"%s\\Octa\\kompas-crash.dmp", base);
	file = write ? CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr) : INVALID_HANDLE_VALUE;
	if (file != INVALID_HANDLE_VALUE)
	{
		MINIDUMP_EXCEPTION_INFORMATION information{ GetCurrentThreadId(), state, FALSE };
		write(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal, &information, nullptr, nullptr);
		CloseHandle(file);
	}
	return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace

std::wstring logFile()
{
	const std::wstring path = folder();
	return path.empty() ? path : path + L"\\kompas.log";
}

void writeLog(const std::string& text)
{
	static std::mutex mutex;
	static bool begun = false;
	std::lock_guard lock(mutex);
	FILE* file = _wfopen(logFile().c_str(), begun ? L"ab" : L"wb");
	if (!file)
		return;
	begun = true;
	SYSTEMTIME t;
	GetLocalTime(&t);
	fprintf(file, "%02d:%02d:%02d.%03d  %s\r\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, text.c_str());
	fclose(file);
}

unsigned long guarded(const char* what, void (*work)(void*), void* argument) noexcept
{
	__try
	{
		work(argument);
		return 0;
	}
	__except (record(GetExceptionInformation(), what))
	{
		return GetExceptionCode();
	}
}

std::string faultText(unsigned long code)
{
	char text[160];
	snprintf(text, sizeof(text), "Rendering stopped: fault %08lX. Details are in %%LOCALAPPDATA%%\\Octa\\kompas.log", code);
	return text;
}

} // namespace octa
