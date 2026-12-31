#include "gpu_monitor.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>

typedef LONG NTSTATUS;
#include <d3dkmthk.h>

#include <stdio.h>
#include <string.h>
#include <wchar.h>

namespace spektra
{

namespace
{

struct Monitor
{
	char name[256] = {};
	PFND3DKMT_QUERYADAPTERINFO query = nullptr;
	D3DKMT_HANDLE adapter = 0;
	wchar_t luid[64] = {};          // as in the names of the counters
	PDH_HQUERY counters = nullptr;
	PDH_HCOUNTER load = nullptr;
	ULONGLONG last = 0;
	GpuReading reading;

	void Open(const char* wanted)
	{
		strncpy_s(name, wanted, _TRUNCATE);
		adapter = 0;
		wchar_t wide[256] = {};
		MultiByteToWideChar(CP_UTF8, 0, wanted, -1, wide, 255);
		const HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
		const auto enumerate = gdi ? reinterpret_cast<PFND3DKMT_ENUMADAPTERS2>(GetProcAddress(gdi, "D3DKMTEnumAdapters2")) : nullptr;
		query = gdi ? reinterpret_cast<PFND3DKMT_QUERYADAPTERINFO>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo")) : nullptr;
		if (enumerate && query)
		{
			D3DKMT_ADAPTERINFO found[16] = {};
			D3DKMT_ENUMADAPTERS2 list = {};
			list.NumAdapters = 16;
			list.pAdapters = found;
			if (enumerate(&list) == 0)
				for (ULONG i = 0; i < list.NumAdapters && !adapter; ++i)
				{
					D3DKMT_ADAPTERREGISTRYINFO info = {};
					if (Ask(found[i].hAdapter, KMTQAITYPE_ADAPTERREGISTRYINFO, &info, sizeof(info)) && _wcsicmp(info.AdapterString, wide) == 0)
					{
						adapter = found[i].hAdapter;
						swprintf_s(luid, L"luid_0x%08X_0x%08X", unsigned(found[i].AdapterLuid.HighPart), unsigned(found[i].AdapterLuid.LowPart));
					}
				}
		}
		if (!counters && PdhOpenQueryW(nullptr, 0, &counters) == ERROR_SUCCESS)
		{
			if (PdhAddEnglishCounterW(counters, L"\\GPU Engine(*)\\Utilization Percentage", 0, &load) != ERROR_SUCCESS)
				load = nullptr;
			else
				PdhCollectQueryData(counters);
		}
	}

	bool Ask(D3DKMT_HANDLE handle, KMTQUERYADAPTERINFOTYPE type, void* data, UINT size) const
	{
		D3DKMT_QUERYADAPTERINFO request = {};
		request.hAdapter = handle;
		request.Type = type;
		request.pPrivateDriverData = data;
		request.PrivateDriverDataSize = size;
		return query(&request) == 0;
	}

	void Update()
	{
		D3DKMT_ADAPTER_PERFDATA data = {};
		reading.temperature = adapter && Ask(adapter, KMTQAITYPE_ADAPTERPERFDATA, &data, sizeof(data)) && data.Temperature > 0 ? int((data.Temperature + 5) / 10) : -1;
		reading.load = -1;
		if (!load || !adapter || PdhCollectQueryData(counters) != ERROR_SUCCESS)
			return;
		DWORD size = 0, count = 0;
		if (PdhGetFormattedCounterArrayW(load, PDH_FMT_DOUBLE, &size, &count, nullptr) != PDH_MORE_DATA)
			return;
		char* memory = static_cast<char*>(HeapAlloc(GetProcessHeap(), 0, size));
		if (!memory)
			return;
		auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(memory);
		if (PdhGetFormattedCounterArrayW(load, PDH_FMT_DOUBLE, &size, &count, items) == ERROR_SUCCESS)
		{
			// Processes add up on one engine; the busiest engine is the load of the card.
			double engines[64] = {};
			for (DWORD i = 0; i < count; ++i)
			{
				const wchar_t* engine = wcsstr(items[i].szName, L"_eng_");
				if (!engine || !wcsstr(items[i].szName, luid) || items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA)
					continue;
				engines[wcstoul(engine + 5, nullptr, 10) % 64] += items[i].FmtValue.doubleValue;
			}
			double busiest = 0.0;
			for (const double value : engines)
				busiest = value > busiest ? value : busiest;
			reading.load = int((busiest < 100.0 ? busiest : 100.0) + 0.5);
		}
		HeapFree(GetProcessHeap(), 0, memory);
	}
};

Monitor g_monitor;

} // namespace

GpuReading ReadGpu(const char* name)
{
	const ULONGLONG now = GetTickCount64();
	if (strcmp(g_monitor.name, name) != 0)
	{
		g_monitor.Open(name);
		g_monitor.last = now;
		return g_monitor.reading;
	}
	if (now - g_monitor.last >= 1000)
	{
		g_monitor.last = now;
		g_monitor.Update();
	}
	return g_monitor.reading;
}

} // namespace spektra
