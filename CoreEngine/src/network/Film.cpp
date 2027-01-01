#include "network/Film.h"

#include "network/SceneLog.h"

#include <cmath>
#include <cstring>
#include <immintrin.h>

namespace spektra::net
{

namespace
{

constexpr uint32_t kMagic = 0x3146434f;      // "OCF1"

struct Header
{
	uint32_t magic, width, height, layers, samples;
};

// Distances reach further than a half does, so they travel as logarithms.
float packDistance(float d) { return d > 0.0f ? std::log2(1.0f + d) : 0.0f; }
float unpackDistance(float d) { return std::exp2(d) - 1.0f; }

void pack(const std::vector<gpu::float4>& values, float scale, bool distance, std::vector<uint8_t>& out)
{
	// Low and high bytes apart: neighbours then resemble each other, and it packs better.
	const size_t count = values.size() * 4, start = out.size();
	out.resize(start + count * 2);
	uint8_t *low = out.data() + start, *high = low + count;
	for (size_t i = 0; i < values.size(); ++i)
	{
		const float v[4] = { values[i].x * scale, values[i].y * scale, values[i].z * scale, distance ? packDistance(values[i].w * scale) : values[i].w * scale };
		__m128 f = _mm_loadu_ps(v);
		f = _mm_min_ps(_mm_max_ps(_mm_and_ps(f, _mm_cmpord_ps(f, f)), _mm_set1_ps(-65504.0f)), _mm_set1_ps(65504.0f));
		uint16_t h[8];
		_mm_storeu_si128(reinterpret_cast<__m128i*>(h), _mm_cvtps_ph(f, _MM_FROUND_TO_NEAREST_INT));
		for (size_t k = 0; k < 4; ++k)
		{
			// One after another by channel.
			low[k * values.size() + i] = uint8_t(h[k]);
			high[k * values.size() + i] = uint8_t(h[k] >> 8);
		}
	}
}

const uint8_t* unpack(const uint8_t* in, size_t pixels, float scale, bool distance, std::vector<gpu::float4>& values)
{
	const uint8_t *low = in, *high = in + pixels * 4;
	values.resize(pixels);
	for (size_t i = 0; i < pixels; ++i)
	{
		uint16_t h[8] = {};
		for (size_t k = 0; k < 4; ++k)
			h[k] = uint16_t(low[k * pixels + i] | high[k * pixels + i] << 8);
		float v[4];
		_mm_storeu_ps(v, _mm_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(h))));
		for (float& f : v)
			f = std::isfinite(f) ? f : 0.0f;
		values[i] = { v[0] * scale, v[1] * scale, v[2] * scale, (distance ? unpackDistance(v[3]) : v[3]) * scale };
	}
	return in + pixels * 8;
}

} // namespace

void writeFilm(const std::filesystem::path& path, const Renderer::Film& film)
{
	const Header header{ kMagic, film.width, film.height, film.layers, film.samples };
	std::vector<uint8_t> bytes(sizeof(header));
	std::memcpy(bytes.data(), &header, sizeof(header));
	const float scale = 1.0f / float(std::max(film.samples, 1u));
	pack(film.data.color, scale, false, bytes);
	pack(film.data.albedo, scale, false, bytes);
	pack(film.data.normalDepth, scale, true, bytes);
	pack(film.data.aovs, scale, false, bytes);
	writeFile(path, bytes.data(), bytes.size());
}

Renderer::Film readFilm(const std::filesystem::path& path)
{
	const std::vector<uint8_t> bytes = readFile(path);
	Header header{};
	if (bytes.size() >= sizeof(header))
		std::memcpy(&header, bytes.data(), sizeof(header));
	const size_t pixels = size_t(header.width) * header.height;
	if (header.magic != kMagic || header.width > 32768 || header.height > 32768 || header.layers > gpu::kAovCount || !header.samples || header.samples > (1u << 30)
		|| bytes.size() != sizeof(header) + pixels * 8 * (3 + size_t(header.layers)))
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "a picture from another computer is damaged");
	Renderer::Film film;
	film.width = header.width;
	film.height = header.height;
	film.layers = header.layers;
	film.samples = header.samples;
	const float scale = float(header.samples);
	const uint8_t* in = bytes.data() + sizeof(header);
	in = unpack(in, pixels, scale, false, film.data.color);
	in = unpack(in, pixels, scale, false, film.data.albedo);
	in = unpack(in, pixels, scale, true, film.data.normalDepth);
	// The layers lie one after another, each packed like one picture.
	unpack(in, pixels * header.layers, scale, false, film.data.aovs);
	return film;
}

} // namespace spektra::net
