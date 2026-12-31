#include "scene/Ies.h"

#include "backend/RenderBackend.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>

namespace spektra
{

IesProfile parseIes(const char* text, size_t length)
{
	const std::string source(text, length);
	auto fail = [](const char* message) -> Error { return Error(SPK_ERROR_INVALID_ARGUMENT, std::string("IES profile: ") + message); };
	const size_t tilt = source.find("TILT=");
	if (tilt == std::string::npos)
		throw fail("the TILT line is missing");
	size_t begin = source.find('\n', tilt);
	if (begin == std::string::npos)
		throw fail("the file ends after TILT");
	std::string numbers = source.substr(begin + 1);
	std::replace(numbers.begin(), numbers.end(), ',', ' ');
	std::istringstream stream(numbers);
	auto next = [&]() {
		double value = 0.0;
		if (!(stream >> value) || !std::isfinite(value))
			throw fail("a number is missing or malformed");
		return value;
	};
	if (source.compare(tilt, 12, "TILT=INCLUDE") == 0)
	{
		next();
		const int pairs = int(next());
		for (int i = 0; i < pairs * 2; ++i)
			next();
	}
	next();                             // lamp count
	next();                             // lumens per lamp
	const double multiplier = next();
	const int verticalCount = int(next()), horizontalCount = int(next());
	const int type = int(next());
	for (int i = 0; i < 4; ++i)
		next();                         // units, width, length, height
	const double ballast = next();
	next();                             // future use
	next();                             // input watts
	if (type != 1)
		throw fail("only type C photometry is supported");
	if (verticalCount < 2 || horizontalCount < 1 || verticalCount > 4096 || horizontalCount > 4096)
		throw fail("the angle counts are out of range");
	std::vector<double> vertical, horizontal;
	for (int i = 0; i < verticalCount; ++i)
		vertical.push_back(next());
	for (int i = 0; i < horizontalCount; ++i)
		horizontal.push_back(next());
	if (!std::is_sorted(vertical.begin(), vertical.end()) || !std::is_sorted(horizontal.begin(), horizontal.end()))
		throw fail("angles must be ascending");
	std::vector<double> candela;
	double peak = 0.0;
	for (int i = 0; i < verticalCount * horizontalCount; ++i)
	{
		candela.push_back(std::max(next(), 0.0) * multiplier * ballast);
		peak = std::max(peak, candela.back());
	}
	if (peak <= 0.0)
		throw fail("the profile emits no light");

	// Fractional index of an angle, or -1 outside the measured range.
	auto locate = [](const std::vector<double>& angles, double angle) {
		if (angle < angles.front() - 1e-6 || angle > angles.back() + 1e-6)
			return -1.0;
		for (size_t i = 1; i < angles.size(); ++i)
			if (angle <= angles[i])
				return double(i - 1) + std::clamp((angle - angles[i - 1]) / std::max(angles[i] - angles[i - 1], 1e-9), 0.0, 1.0);
		return double(angles.size() - 1);
	};
	const double span = horizontal.back();
	IesProfile profile;
	profile.width = 256;
	profile.height = horizontalCount == 1 ? 1 : 256;
	profile.peakCandela = float(peak);
	profile.texels.resize(size_t(profile.width) * profile.height * 4);
	for (uint32_t y = 0; y < profile.height; ++y)
	{
		double azimuth = (y + 0.5) / profile.height * 360.0;
		// Files may cover only one symmetric part of the circle.
		if (horizontalCount == 1)
			azimuth = horizontal.front();
		else if (span <= 90.0 + 1e-3)
		{
			azimuth = std::fmod(azimuth, 180.0);
			azimuth = azimuth > 90.0 ? 180.0 - azimuth : azimuth;
		}
		else if (span <= 180.0 + 1e-3)
			azimuth = azimuth > 180.0 ? 360.0 - azimuth : azimuth;
		const double h = std::max(locate(horizontal, azimuth), 0.0);
		for (uint32_t x = 0; x < profile.width; ++x)
		{
			const double v = locate(vertical, (x + 0.5) / profile.width * 180.0);
			double value = 0.0;
			if (v >= 0.0)
			{
				auto at = [&](size_t hi, size_t vi) {
					return candela[std::min(hi, horizontal.size() - 1) * size_t(verticalCount) + std::min(vi, vertical.size() - 1)];
				};
				const size_t h0 = size_t(h), v0 = size_t(v);
				const double fh = h - double(h0), fv = v - double(v0);
				value = (at(h0, v0) * (1 - fv) + at(h0, v0 + 1) * fv) * (1 - fh) + (at(h0 + 1, v0) * (1 - fv) + at(h0 + 1, v0 + 1) * fv) * fh;
			}
			float* texel = profile.texels.data() + (size_t(y) * profile.width + x) * 4;
			texel[0] = texel[1] = texel[2] = float(value / peak);
			texel[3] = 1.0f;
		}
	}
	return profile;
}

} // namespace spektra
