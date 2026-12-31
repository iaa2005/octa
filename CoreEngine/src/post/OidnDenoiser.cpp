#include "post/OidnDenoiser.h"

#include <algorithm>
#include <filesystem>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace spektra
{

namespace
{

constexpr int kFormatFloat3 = 3;
constexpr int kDeviceTypeCpu = 1;       // results go through host pointers, which only the CPU
                                        // device accepts in every version

void* openLibrary(const std::string& path)
{
#if defined(_WIN32)
	const std::wstring name = path.empty() ? L"OpenImageDenoise.dll"
		: std::filesystem::path(std::u8string(path.begin(), path.end())).make_preferred().wstring();
	// Its own dependencies (tbb12.dll) sit next to it.
	return reinterpret_cast<void*>(LoadLibraryExW(name.c_str(), nullptr,
		path.empty() ? 0 : LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS));
#else
	return dlopen(path.empty() ? "libOpenImageDenoise.so" : path.c_str(), RTLD_NOW);
#endif
}

void* findSymbol(void* library, const char* name)
{
#if defined(_WIN32)
	return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
#else
	return dlsym(library, name);
#endif
}

} // namespace

struct OidnDenoiser::Library
{
	using Handle = void*;
	Handle (*newDevice)(int) = nullptr;
	void (*commitDevice)(Handle) = nullptr;
	void (*releaseDevice)(Handle) = nullptr;
	int (*getDeviceError)(Handle, const char**) = nullptr;
	Handle (*newFilter)(Handle, const char*) = nullptr;
	void (*setImage)(Handle, const char*, void*, int, size_t, size_t, size_t, size_t, size_t) = nullptr;
	void (*setBool)(Handle, const char*, bool) = nullptr;
	void (*commitFilter)(Handle) = nullptr;
	void (*executeFilter)(Handle) = nullptr;
	void (*releaseFilter)(Handle) = nullptr;
	// Missing in some versions.
	void (*setDeviceInt)(Handle, const char*, int) = nullptr;
	void (*setMonitor)(Handle, bool (*)(void*, double), void*) = nullptr;
	Handle device = nullptr;
};

std::unique_ptr<OidnDenoiser> OidnDenoiser::load(const std::string& path, std::string& error)
{
	void* module = openLibrary(path);
	if (!module)
	{
		error = "OpenImageDenoise was not found";
		return nullptr;
	}
	// The module is never unloaded: its worker threads may outlive the last denoising call.
	std::unique_ptr<OidnDenoiser> result(new OidnDenoiser);
	result->library_ = std::make_unique<Library>();
	Library& l = *result->library_;
	bool complete = true;
	auto find = [&](auto& target, const char* name, const char* olderName = nullptr) {
		void* symbol = findSymbol(module, name);
		if (!symbol && olderName)
			symbol = findSymbol(module, olderName);
		target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(symbol);
		complete &= symbol != nullptr;
	};
	find(l.newDevice, "oidnNewDevice");
	find(l.commitDevice, "oidnCommitDevice");
	find(l.releaseDevice, "oidnReleaseDevice");
	find(l.getDeviceError, "oidnGetDeviceError");
	find(l.newFilter, "oidnNewFilter");
	find(l.setImage, "oidnSetSharedFilterImage");
	find(l.setBool, "oidnSetFilterBool", "oidnSetFilter1b");
	find(l.commitFilter, "oidnCommitFilter");
	find(l.executeFilter, "oidnExecuteFilter");
	find(l.releaseFilter, "oidnReleaseFilter");
	if (!complete)
	{
		error = "the OpenImageDenoise library has an unknown interface";
		return nullptr;
	}
	l.setDeviceInt = reinterpret_cast<decltype(l.setDeviceInt)>(findSymbol(module, "oidnSetDeviceInt"));
	if (!l.setDeviceInt)
		l.setDeviceInt = reinterpret_cast<decltype(l.setDeviceInt)>(findSymbol(module, "oidnSetDevice1i"));
	l.setMonitor = reinterpret_cast<decltype(l.setMonitor)>(findSymbol(module, "oidnSetFilterProgressMonitorFunction"));
	l.device = l.newDevice(kDeviceTypeCpu);
	if (l.device)
	{
		// Half of the processor stays with the user.
		if (l.setDeviceInt)
			l.setDeviceInt(l.device, "numThreads", std::max(int(std::thread::hardware_concurrency() / 2), 1));
		l.commitDevice(l.device);
	}
	const char* message = nullptr;
	if (!l.device || l.getDeviceError(l.device, &message) != 0)
	{
		error = std::string("OpenImageDenoise cannot start: ") + (message ? message : "no device");
		return nullptr;
	}
	return result;
}

OidnDenoiser::~OidnDenoiser()
{
	if (library_ && library_->device)
		library_->releaseDevice(library_->device);
}

bool OidnDenoiser::denoise(std::vector<gpu::float4>& color, const std::vector<gpu::float4>& albedo,
	const std::vector<gpu::float4>& normal, uint32_t width, uint32_t height, const std::atomic<bool>& cancel,
	std::string& error)
{
	Library& l = *library_;
	std::vector<gpu::float4> output = color;
	void* filter = l.newFilter(l.device, "RT");
	auto image = [&](const char* name, const std::vector<gpu::float4>& source) {
		l.setImage(filter, name, const_cast<gpu::float4*>(source.data()), kFormatFloat3, width, height, 0, sizeof(gpu::float4), 0);
	};
	image("color", color);
	image("albedo", albedo);
	image("normal", normal);
	image("output", output);
	l.setBool(filter, "hdr", true);
	if (l.setMonitor)
		l.setMonitor(filter, [](void* user, double) { return !static_cast<const std::atomic<bool>*>(user)->load(); }, const_cast<std::atomic<bool>*>(&cancel));
	l.commitFilter(filter);
	l.executeFilter(filter);
	const char* message = nullptr;
	const bool ok = l.getDeviceError(l.device, &message) == 0;
	if (!ok && !cancel)
		error = message ? message : "OpenImageDenoise failed";
	l.releaseFilter(filter);
	if (ok)
		color = std::move(output);
	return ok;
}

} // namespace spektra
