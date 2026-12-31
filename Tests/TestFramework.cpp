#include "TestFramework.h"

#include <algorithm>

int failures = 0;

void expect(bool condition, const char* what, double actual, double expected)
{
	std::printf("    %-52s %10.5f  expected %10.5f  %s\n", what, actual, expected, condition ? "ok" : "FAILED");
	if (!condition)
		++failures;
}

void expectNear(const char* what, double actual, double expected, double tolerance)
{
	expect(std::abs(actual - expected) <= tolerance, what, actual, expected);
}

double mean(const std::vector<float>& image, int channel)
{
	double sum = 0.0;
	for (size_t i = size_t(channel); i < image.size(); i += 4)
		sum += image[i];
	return sum / double(image.size() / 4);
}

double maxDifference(const std::vector<float>& a, const std::vector<float>& b)
{
	double result = 0.0;
	for (size_t i = 0; i < a.size(); ++i)
		result = std::max(result, double(std::abs(a[i] - b[i])));
	return result;
}

void dumpImage(const char* name, const std::vector<float>& image, uint32_t width)
{
	const char* folder = std::getenv("SPEKTRA_DUMP");
	if (!folder)
		return;
	std::FILE* file = std::fopen((std::string(folder) + "/" + name + ".ppm").c_str(), "wb");
	if (!file)
		return;
	std::fprintf(file, "P6 %u %u 255\n", width, uint32_t(image.size() / 4 / width));
	for (size_t i = 0; i < image.size(); ++i)
		if (i % 4 != 3)
			std::fputc(int(255.0f * std::pow(std::clamp(image[i], 0.0f, 1.0f), 1.0f / 2.2f) + 0.5f), file);
	std::fclose(file);
}
