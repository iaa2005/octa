// Intel Open Image Denoise, loaded at run time. Versions 1.x and 2.x are supported; nothing
// fails when the library is absent.
#pragma once

#include "SharedTypes.h"

#include <cstdint>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace spektra
{

class OidnDenoiser
{
public:
	// path: UTF-8, may be empty to use the default search order. Null when unavailable; the
	// reason goes to error.
	static std::unique_ptr<OidnDenoiser> load(const std::string& path, std::string& error);
	~OidnDenoiser();
	OidnDenoiser(const OidnDenoiser&) = delete;
	OidnDenoiser& operator=(const OidnDenoiser&) = delete;

	// Returns false without an error message when cancelled.
	// color: linear sRGB, alpha is passed through. albedo and normal: noise free averages.
	bool denoise(std::vector<gpu::float4>& color, const std::vector<gpu::float4>& albedo,
		const std::vector<gpu::float4>& normal, uint32_t width, uint32_t height,
		const std::atomic<bool>& cancel, std::string& error);

private:
	OidnDenoiser() = default;
	struct Library;
	std::unique_ptr<Library> library_;
};

} // namespace spektra
