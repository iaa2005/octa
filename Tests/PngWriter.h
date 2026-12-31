// Minimal picture output for the command line tools.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

// PNG with stored (uncompressed) deflate blocks, which needs no external library.
inline void writePng(const char* path, const std::vector<uint8_t>& rgb, uint32_t width, uint32_t height)
{
	std::array<uint32_t, 256> table;
	for (uint32_t i = 0; i < 256; ++i)
	{
		uint32_t c = i;
		for (int k = 0; k < 8; ++k)
			c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
		table[i] = c;
	}
	auto big = [](std::vector<uint8_t>& out, uint32_t v) {
		for (int shift = 24; shift >= 0; shift -= 8)
			out.push_back(uint8_t(v >> shift));
	};
	std::ofstream file(path, std::ios::binary);
	auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
		std::vector<uint8_t> out;
		big(out, uint32_t(data.size()));
		out.insert(out.end(), type, type + 4);
		out.insert(out.end(), data.begin(), data.end());
		uint32_t crc = 0xffffffffu;
		for (size_t i = 4; i < out.size(); ++i)
			crc = table[(crc ^ out[i]) & 0xff] ^ (crc >> 8);
		big(out, ~crc);
		file.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
	};
	std::vector<uint8_t> raw;
	for (uint32_t y = 0; y < height; ++y)
	{
		raw.push_back(0);
		raw.insert(raw.end(), rgb.begin() + size_t(y) * width * 3, rgb.begin() + size_t(y + 1) * width * 3);
	}
	std::vector<uint8_t> header, data = { 0x78, 0x01 };
	big(header, width);
	big(header, height);
	header.insert(header.end(), { 8, 2, 0, 0, 0 });
	uint32_t a = 1, b = 0;
	for (uint8_t v : raw)
	{
		a = (a + v) % 65521;
		b = (b + a) % 65521;
	}
	for (size_t i = 0; i < raw.size(); i += 65535)
	{
		const size_t n = std::min<size_t>(65535, raw.size() - i);
		data.insert(data.end(), { uint8_t(i + n == raw.size()), uint8_t(n), uint8_t(n >> 8), uint8_t(~n), uint8_t(~n >> 8) });
		data.insert(data.end(), raw.begin() + std::ptrdiff_t(i), raw.begin() + std::ptrdiff_t(i + n));
	}
	big(data, b << 16 | a);
	file.write("\x89PNG\r\n\x1a\n", 8);
	chunk("IHDR", header);
	chunk("IDAT", data);
	chunk("IEND", {});
	if (!file)
		throw std::runtime_error(std::string("cannot write ") + path);
}

// Filmic shoulder and sRGB curve, for previews.
inline std::vector<uint8_t> toneMap(const std::vector<float>& image)
{
	std::vector<uint8_t> rgb;
	for (size_t i = 0; i < image.size(); i += 4)
		for (size_t c = 0; c < 3; ++c)
		{
			const float v = std::max(image[i + c], 0.0f);
			const float t = std::clamp(v * (2.51f * v + 0.03f) / (v * (2.43f * v + 0.59f) + 0.14f), 0.0f, 1.0f);
			const float e = t <= 0.0031308f ? 12.92f * t : 1.055f * std::pow(t, 1 / 2.4f) - 0.055f;
			rgb.push_back(uint8_t(e * 255.0f + 0.5f));
		}
	return rgb;
}
