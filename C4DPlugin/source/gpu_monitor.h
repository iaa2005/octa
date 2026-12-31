// Load and temperature of the graphics card as Windows reports them, for any manufacturer.
#pragma once

namespace spektra
{

struct GpuReading
{
	int load = -1;              // percent; negative: unknown
	int temperature = -1;       // degrees Celsius; negative: unknown
};

// name (UTF-8) is what the driver calls the card. Asks Windows about once a second and returns the last
// answer in between.
GpuReading ReadGpu(const char* name);

} // namespace spektra
