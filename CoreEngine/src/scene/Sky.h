#pragma once

#include "SharedTypes.h"
#include "spektra/spektra.h"

#include <vector>

namespace spektra
{

struct SkyModel
{
	std::vector<float> pixels;      // linear sRGB latitude-longitude map
	uint32_t width = 0;
	uint32_t height = 0;
	float sunIrradiance[3] = {};    // at the ground, perpendicular to the sun
	float sunAngularRadius = 0.0f;
};

// Single scattering in a spherical atmosphere (Nishita et al. 1993) with Rayleigh, Mie and
// ozone, integrated per wavelength. Units: the unattenuated sun has irradiance pi.
SkyModel computeSky(const spkDaylight& daylight);

// The spectral tables shared with the device.
const gpu::SpectralNode* spectralNodes();

} // namespace spektra
