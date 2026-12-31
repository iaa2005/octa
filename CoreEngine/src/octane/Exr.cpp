// OpenEXR scan line pictures: uncompressed, RLE, ZIP and PIZ, half, float and integer channels.
#include "octane/Exr.h"
#include "backend/RenderBackend.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace spektra
{
namespace
{

using Bytes = std::vector<uint8_t>;

[[noreturn]] void fail(const char* message) { throw Error(SPK_ERROR_INVALID_ARGUMENT, std::string("EXR picture: ") + message); }

// Little endian reader with bounds checks.
struct Reader
{
	const uint8_t* data;
	size_t size;
	size_t at = 0;

	const uint8_t* take(size_t n)
	{
		if (n > size - at)
			fail("the data is truncated");
		const uint8_t* p = data + at;
		at += n;
		return p;
	}
	template <typename T>
	T get()
	{
		T v;
		std::memcpy(&v, take(sizeof(T)), sizeof(T));
		return v;
	}
	std::string text()
	{
		std::string s;
		while (const char c = char(*take(1)))
			s += c;
		return s;
	}
};

float halfToFloat(uint16_t h)
{
	const uint32_t sign = uint32_t(h & 0x8000u) << 16, exponent = (h >> 10) & 31u, mantissa = h & 1023u;
	float v;
	if (exponent == 0)
	{
		v = float(mantissa) * (1.0f / 16777216.0f);
		return sign ? -v : v;
	}
	const uint32_t bits = sign | (exponent == 31 ? 0x7F800000u : (exponent + 112) << 23) | mantissa << 13;
	std::memcpy(&v, &bits, 4);
	return v;
}

// ---- DEFLATE ---------------------------------------------------------------------------------

struct Codes
{
	uint16_t count[16] = {};
	uint16_t symbols[288] = {};

	void build(const uint8_t* lengths, int n)
	{
		std::fill(std::begin(count), std::end(count), uint16_t(0));
		for (int i = 0; i < n; ++i)
			++count[lengths[i]];
		count[0] = 0;
		uint16_t offsets[16] = {};
		for (int i = 1; i < 15; ++i)
			offsets[i + 1] = uint16_t(offsets[i] + count[i]);
		for (int i = 0; i < n; ++i)
			if (lengths[i])
				symbols[offsets[lengths[i]]++] = uint16_t(i);
	}
};

struct Inflater
{
	Reader in;
	uint32_t buffer = 0;
	int available = 0;

	uint32_t bits(int n)
	{
		while (available < n)
		{
			buffer |= uint32_t(*in.take(1)) << available;
			available += 8;
		}
		const uint32_t v = buffer & ((1u << n) - 1);
		buffer >>= n;
		available -= n;
		return v;
	}
	int symbol(const Codes& codes)
	{
		int code = 0, first = 0, index = 0;
		for (int length = 1; length < 16; ++length)
		{
			code |= int(bits(1));
			const int count = codes.count[length];
			if (code - first < count)
				return codes.symbols[index + code - first];
			index += count;
			first = (first + count) << 1;
			code <<= 1;
		}
		fail("the compressed data is damaged");
	}
};

Bytes inflate(const uint8_t* data, size_t size, size_t expected)
{
	static constexpr uint16_t lengthBase[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static constexpr uint8_t lengthExtra[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static constexpr uint16_t distanceBase[] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193,
		12289, 16385, 24577 };
	static constexpr uint8_t distanceExtra[] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
	static constexpr uint8_t order[] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
	Inflater s{ { data, size } };
	s.in.take(2);      // zlib header
	Bytes out;
	out.reserve(expected);
	for (bool last = false; !last;)
	{
		last = s.bits(1) != 0;
		const uint32_t kind = s.bits(2);
		if (kind == 0)
		{
			s.buffer = 0;
			s.available = 0;
			const uint16_t length = s.in.get<uint16_t>();
			s.in.take(2);
			const uint8_t* p = s.in.take(length);
			out.insert(out.end(), p, p + length);
			continue;
		}
		if (kind == 3)
			fail("the compressed data is damaged");
		uint8_t lengths[320] = {};
		Codes literals, distances;
		if (kind == 1)
		{
			for (int i = 0; i < 288; ++i)
				lengths[i] = uint8_t(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
			literals.build(lengths, 288);
			std::fill(lengths, lengths + 30, uint8_t(5));
			distances.build(lengths, 30);
		}
		else
		{
			const int nl = int(s.bits(5)) + 257, nd = int(s.bits(5)) + 1, nc = int(s.bits(4)) + 4;
			for (int i = 0; i < nc; ++i)
				lengths[order[i]] = uint8_t(s.bits(3));
			Codes meta;
			meta.build(lengths, 19);
			std::fill(std::begin(lengths), std::end(lengths), uint8_t(0));
			for (int i = 0; i < nl + nd;)
			{
				const int symbol = s.symbol(meta);
				if (symbol < 16)
				{
					lengths[i++] = uint8_t(symbol);
					continue;
				}
				if (symbol == 16 && i == 0)
					fail("the compressed data is damaged");
				const uint8_t value = symbol == 16 ? lengths[i - 1] : uint8_t(0);
				const int repeat = symbol == 16 ? 3 + int(s.bits(2)) : symbol == 17 ? 3 + int(s.bits(3)) : 11 + int(s.bits(7));
				if (i + repeat > nl + nd)
					fail("the compressed data is damaged");
				std::fill(lengths + i, lengths + i + repeat, value);
				i += repeat;
			}
			if (nl > 288 || nd > 32)
				fail("the compressed data is damaged");
			literals.build(lengths, nl);
			distances.build(lengths + nl, nd);
		}
		for (int symbol; (symbol = s.symbol(literals)) != 256;)
		{
			if (symbol < 256)
			{
				out.push_back(uint8_t(symbol));
				continue;
			}
			if (symbol > 285)
				fail("the compressed data is damaged");
			const size_t length = lengthBase[symbol - 257] + s.bits(lengthExtra[symbol - 257]);
			const int d = s.symbol(distances);
			if (d > 29)
				fail("the compressed data is damaged");
			const size_t distance = distanceBase[d] + s.bits(distanceExtra[d]);
			if (distance > out.size() || out.size() + length > expected)
				fail("the compressed data is damaged");
			for (size_t i = 0; i < length; ++i)
				out.push_back(out[out.size() - distance]);
		}
	}
	return out;
}

Bytes runLengths(const uint8_t* data, size_t size, size_t expected)
{
	Reader in{ data, size };
	Bytes out;
	while (in.at < size)
	{
		const int n = in.get<int8_t>();
		if (out.size() + size_t(n < 0 ? -n : n + 1) > expected)
			fail("the compressed data is damaged");
		if (n < 0)
		{
			const uint8_t* p = in.take(size_t(-n));
			out.insert(out.end(), p, p - n);
		}
		else
			out.insert(out.end(), size_t(n) + 1, *in.take(1));
	}
	return out;
}

// Undoes the byte differences and the split into even and odd bytes.
Bytes reorder(Bytes in)
{
	for (size_t i = 1; i < in.size(); ++i)
		in[i] = uint8_t(in[i - 1] + in[i] - 128);
	Bytes out(in.size());
	const size_t half = (in.size() + 1) / 2;
	for (size_t i = 0; i < in.size(); ++i)
		out[i] = i % 2 ? in[half + i / 2] : in[i / 2];
	return out;
}

// ---- PIZ: Huffman coded wavelets ---------------------------------------------------------------

struct BitReader
{
	const uint8_t* data;
	size_t bitCount;
	size_t at = 0;

	// Bits past the end read as zero.
	uint32_t peek(int n) const
	{
		uint32_t v = 0;
		for (int i = 0; i < n;)
		{
			const size_t bit = at + size_t(i);
			const int offset = int(bit & 7), take = std::min(8 - offset, n - i);
			const uint32_t byte = bit < bitCount ? data[bit >> 3] : 0u;
			v = v << take | ((byte >> (8 - offset - take)) & ((1u << take) - 1));
			i += take;
		}
		return v;
	}
	uint32_t get(int n)
	{
		const uint32_t v = peek(n);
		at += size_t(n);
		return v;
	}
};

std::vector<uint16_t> huffman(const uint8_t* data, size_t size, size_t expected)
{
	Reader header{ data, size };
	const uint32_t first = header.get<uint32_t>(), last = header.get<uint32_t>();
	header.take(4);
	const uint32_t bitCount = header.get<uint32_t>();
	header.take(4);
	if (first > last || last > 65536)
		fail("the compressed data is damaged");
	BitReader table{ data + 20, (size - 20) * 8 };
	std::vector<uint8_t> lengths(65537, 0);
	for (uint32_t i = first; i <= last;)
	{
		if (table.at >= table.bitCount)
			fail("the data is truncated");
		const uint32_t l = table.get(6);
		if (l < 59)
		{
			lengths[i++] = uint8_t(l);
			continue;
		}
		i += l == 63 ? table.get(8) + 6 : l - 59 + 2;
	}
	uint64_t codes[59] = {}, starts[59] = {}, counts[59] = {};
	for (uint32_t i = first; i <= last; ++i)
		++counts[lengths[i]];
	uint64_t c = 0;
	for (int l = 58; l > 0; --l)
	{
		starts[l] = codes[l] = c;
		c = (c + counts[l]) >> 1;
	}
	uint32_t offsets[60] = {};
	for (int l = 1; l < 59; ++l)
		offsets[l + 1] = offsets[l] + uint32_t(counts[l]);
	std::vector<uint32_t> symbols(offsets[59]);
	constexpr int kFast = 12;
	std::vector<uint32_t> fast(size_t(1) << kFast, 0);        // symbol << 6 | length
	for (uint32_t i = first; i <= last; ++i)
	{
		const int l = lengths[i];
		if (l == 0)
			continue;
		const uint64_t code = codes[l]++;
		symbols[offsets[l] + uint32_t(code - starts[l])] = i;
		if (l <= kFast && code < (uint64_t(1) << l))
			for (uint64_t k = code << (kFast - l); k < (code + 1) << (kFast - l); ++k)
				fast[k] = i << 6 | uint32_t(l);
	}
	const size_t begin = 20 + (table.at + 7) / 8;
	if (begin + (size_t(bitCount) + 7) / 8 > size)
		fail("the data is truncated");
	BitReader in{ data + begin, bitCount };
	std::vector<uint16_t> out;
	out.reserve(expected);
	while (in.at < bitCount)
	{
		uint32_t symbol = 0;
		if (const uint32_t entry = fast[in.peek(kFast)])
		{
			symbol = entry >> 6;
			in.at += entry & 63;
		}
		else
		{
			uint64_t code = in.get(kFast);
			int l = kFast + 1;
			for (; l < 59; ++l)
			{
				code = code << 1 | in.get(1);
				if (code >= starts[l] && code - starts[l] < counts[l])
					break;
			}
			if (l == 59)
				fail("the compressed data is damaged");
			symbol = symbols[offsets[l] + uint32_t(code - starts[l])];
		}
		if (in.at > bitCount)
			break;
		if (symbol == last)
		{
			const size_t repeat = in.get(8);
			if (out.empty() || out.size() + repeat > expected)
				fail("the compressed data is damaged");
			out.insert(out.end(), repeat, uint16_t(out.back()));
		}
		else
			out.push_back(uint16_t(symbol));
		if (out.size() > expected)
			fail("the compressed data is damaged");
	}
	if (out.size() != expected)
		fail("the compressed data is damaged");
	return out;
}

void unlift(bool small, uint16_t low, uint16_t high, uint16_t& a, uint16_t& b)
{
	if (small)
	{
		const int h = int16_t(high), v = int16_t(low) + (h & 1) + (h >> 1);
		a = uint16_t(v);
		b = uint16_t(v - h);
		return;
	}
	const int m = low, d = high, y = (m - (d >> 1)) & 0xFFFF;
	b = uint16_t(y);
	a = uint16_t((d + y - 0x8000) & 0xFFFF);
}

void wavelet(uint16_t* in, int nx, int ox, int ny, int oy, uint16_t maximum)
{
	const bool small = maximum < (1 << 14);
	int p = 1;
	while (p <= std::min(nx, ny))
		p <<= 1;
	p >>= 1;
	int p2 = p;
	p >>= 1;
	for (; p >= 1; p2 = p, p >>= 1)
	{
		const ptrdiff_t ox1 = ptrdiff_t(ox) * p, oy1 = ptrdiff_t(oy) * p;
		int y = 0;
		for (; y <= ny - p2; y += p2)
		{
			int x = 0;
			for (; x <= nx - p2; x += p2)
			{
				uint16_t* q = in + ptrdiff_t(y) * oy + ptrdiff_t(x) * ox;
				uint16_t i00, i10, i01, i11;
				unlift(small, q[0], q[oy1], i00, i10);
				unlift(small, q[ox1], q[oy1 + ox1], i01, i11);
				unlift(small, i00, i01, q[0], q[ox1]);
				unlift(small, i10, i11, q[oy1], q[oy1 + ox1]);
			}
			if (nx & p)
			{
				uint16_t* q = in + ptrdiff_t(y) * oy + ptrdiff_t(x) * ox;
				unlift(small, q[0], q[oy1], q[0], q[oy1]);
			}
		}
		if (ny & p)
			for (int x = 0; x <= nx - p2; x += p2)
			{
				uint16_t* q = in + ptrdiff_t(y) * oy + ptrdiff_t(x) * ox;
				unlift(small, q[0], q[ox1], q[0], q[ox1]);
			}
	}
}

struct Channel
{
	int target = -1;           // rgba component, -1: ignored
	bool grey = false;
	uint32_t type = 1;         // 0 unsigned, 1 half, 2 float
	int words() const { return type == 1 ? 1 : 2; }
};

Bytes piz(const uint8_t* data, size_t size, const std::vector<Channel>& channels, int nx, int ny, size_t expected)
{
	Reader in{ data, size };
	const uint16_t low = in.get<uint16_t>(), high = in.get<uint16_t>();
	std::vector<uint8_t> bitmap(8192, 0);
	if (high >= bitmap.size())
		fail("the compressed data is damaged");
	if (low <= high)
		std::memcpy(&bitmap[low], in.take(size_t(high - low) + 1), size_t(high - low) + 1);
	std::vector<uint16_t> table(65536, 0);
	uint32_t used = 0;
	for (uint32_t i = 0; i < 65536; ++i)
		if (i == 0 || (bitmap[i >> 3] >> (i & 7) & 1))
			table[used++] = uint16_t(i);
	const uint32_t length = in.get<uint32_t>();
	std::vector<uint16_t> values = huffman(in.take(length), length, expected / 2);
	std::vector<size_t> starts;
	size_t start = 0;
	for (const Channel& c : channels)
	{
		starts.push_back(start);
		for (int j = 0; j < c.words(); ++j)
			wavelet(&values[start + size_t(j)], nx, c.words(), ny, nx * c.words(), uint16_t(used - 1));
		start += size_t(nx) * size_t(ny) * size_t(c.words());
	}
	for (uint16_t& v : values)
		v = table[v];
	Bytes out;
	out.reserve(expected);
	for (int y = 0; y < ny; ++y)
		for (size_t c = 0; c < channels.size(); ++c)
		{
			const size_t row = size_t(nx) * size_t(channels[c].words());
			const auto* p = reinterpret_cast<const uint8_t*>(&values[starts[c] + row * size_t(y)]);
			out.insert(out.end(), p, p + row * 2);
		}
	return out;
}

} // namespace

bool isExr(const void* bytes, size_t size) { return size > 8 && std::memcmp(bytes, "\x76\x2f\x31\x01", 4) == 0; }

void decodeExr(const void* bytes, size_t size, spkTextureDesc& desc)
{
	Reader in{ static_cast<const uint8_t*>(bytes), size };
	in.take(4);
	const uint32_t version = in.get<uint32_t>();
	if ((version & 0xFF) != 2 || (version & 0x1A00))
		fail("tiled, deep and multi-part files are not supported");
	std::vector<Channel> channels;
	int32_t window[4] = { 0, 0, -1, -1 };
	int compression = -1;
	for (std::string name; !(name = in.text()).empty();)
	{
		in.text();     // type
		const uint32_t length = in.get<uint32_t>();
		const size_t end = in.at + length;
		if (name == "channels")
		{
			for (std::string channel; !(channel = in.text()).empty();)
			{
				Channel c;
				c.type = in.get<uint32_t>();
				in.take(4);
				if (c.type > 2 || in.get<int32_t>() != 1 || in.get<int32_t>() != 1)
					fail("subsampled channels are not supported");
				c.grey = channel == "Y";
				c.target = channel == "R" || c.grey ? 0 : channel == "G" ? 1 : channel == "B" ? 2 : channel == "A" ? 3 : -1;
				channels.push_back(c);
			}
		}
		else if (name == "compression")
			compression = in.get<uint8_t>();
		else if (name == "dataWindow")
			for (int32_t& v : window)
				v = in.get<int32_t>();
		in.at = end;
		in.take(0);
		if (end > size)
			fail("the header is damaged");
	}
	const int64_t width = int64_t(window[2]) - window[0] + 1, height = int64_t(window[3]) - window[1] + 1;
	if (width < 1 || height < 1 || width > 32768 || height > 32768 || channels.empty())
		fail("the size is out of range");
	if (compression < 0 || compression > 4)
		fail("this compression is not supported; use ZIP or PIZ");
	const int64_t lines = compression == 3 ? 16 : compression == 4 ? 32 : 1;
	in.take(size_t((height + lines - 1) / lines) * 8);        // offsets; blocks carry their position
	size_t lineBytes = 0;
	for (const Channel& c : channels)
		lineBytes += size_t(width) * size_t(c.words()) * 2;

	std::vector<float> image(size_t(width * height) * 4, 0.0f);
	for (size_t i = 3; i < image.size(); i += 4)
		image[i] = 1.0f;
	for (int64_t block = 0; block < (height + lines - 1) / lines; ++block)
	{
		const int64_t top = int64_t(in.get<int32_t>()) - window[1];
		const uint32_t packed = in.get<uint32_t>();
		const uint8_t* data = in.take(packed);
		if (top < 0 || top >= height)
			fail("a block is out of range");
		const int64_t rows = std::min(lines, height - top);
		const size_t expected = lineBytes * size_t(rows);
		Bytes raw;
		if (packed == expected || compression == 0)
			raw.assign(data, data + packed);
		else if (compression == 1)
			raw = reorder(runLengths(data, packed, expected));
		else if (compression == 4)
			raw = piz(data, packed, channels, int(width), int(rows), expected);
		else
			raw = reorder(inflate(data, packed, expected));
		if (raw.size() != expected)
			fail("a block has the wrong size");
		const uint8_t* p = raw.data();
		for (int64_t y = top; y < top + rows; ++y)
			for (const Channel& c : channels)
				for (int64_t x = 0; x < width; ++x)
				{
					float v = 0.0f;
					if (c.type == 1)
					{
						uint16_t h;
						std::memcpy(&h, p, 2);
						v = halfToFloat(h);
					}
					else if (c.type == 2)
						std::memcpy(&v, p, 4);
					else
					{
						uint32_t u;
						std::memcpy(&u, p, 4);
						v = float(u);
					}
					p += c.words() * 2;
					if (c.target < 0)
						continue;
					float* pixel = &image[size_t(y * width + x) * 4];
					pixel[c.target] = v;
					if (c.grey)
						pixel[1] = pixel[2] = v;
				}
	}
	void* pixels = std::malloc(image.size() * sizeof(float));
	if (!pixels)
		throw std::bad_alloc();
	std::memcpy(pixels, image.data(), image.size() * sizeof(float));
	desc.pixels = pixels;
	desc.width = uint32_t(width);
	desc.height = uint32_t(height);
	desc.format = SPK_TEXTURE_RGBA32F;
}

namespace
{

// zlib stream with one fixed Huffman block and a plain search for repetitions.
Bytes deflate(const Bytes& in)
{
	Bytes out = { 0x78, 0x01 };
	uint64_t bits = 0;
	int filled = 0;
	auto put = [&](uint32_t value, int count) {
		bits |= uint64_t(value) << filled;
		for (filled += count; filled >= 8; filled -= 8, bits >>= 8)
			out.push_back(uint8_t(bits));
	};
	auto code = [&](uint32_t value, int count) {
		uint32_t reversed = 0;      // Huffman codes start with their highest bit
		for (int i = 0; i < count; ++i)
			reversed |= ((value >> i) & 1u) << (count - 1 - i);
		put(reversed, count);
	};
	auto symbol = [&](uint32_t s) {
		if (s < 144)
			code(0x30 + s, 8);
		else if (s < 256)
			code(0x190 + s - 144, 9);
		else if (s < 280)
			code(s - 256, 7);
		else
			code(0xc0 + s - 280, 8);
	};
	static const uint16_t kLengths[] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const uint8_t kLengthBits[] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const uint16_t kDistances[] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	static const uint8_t kDistanceBits[] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
	put(1, 1);
	put(1, 2);
	std::vector<int64_t> last(1u << 15, -1);
	for (size_t i = 0; i < in.size();)
	{
		size_t length = 0, distance = 0;
		if (i + 3 <= in.size())
		{
			const uint32_t key = (uint32_t(in[i]) << 16 | uint32_t(in[i + 1]) << 8 | in[i + 2]) * 2654435761u >> 17;
			const int64_t before = last[key];
			last[key] = int64_t(i);
			if (before >= 0 && i - size_t(before) <= 32768)
			{
				while (length < 258 && i + length < in.size() && in[size_t(before) + length] == in[i + length])
					++length;
				distance = i - size_t(before);
			}
		}
		if (length < 3)
		{
			symbol(in[i++]);
			continue;
		}
		size_t l = std::size(kLengths) - 1, d = std::size(kDistances) - 1;
		while (kLengths[l] > length)
			--l;
		while (kDistances[d] > distance)
			--d;
		symbol(uint32_t(257 + l));
		put(uint32_t(length - kLengths[l]), kLengthBits[l]);
		code(uint32_t(d), 5);
		put(uint32_t(distance - kDistances[d]), kDistanceBits[d]);
		i += length;
	}
	symbol(256);
	if (filled > 0)
		put(0, 8 - filled);
	uint32_t a = 1, b = 0;
	for (const uint8_t v : in)
	{
		a = (a + v) % 65521;
		b = (b + a) % 65521;
	}
	for (const uint32_t v : { b >> 8, b & 255u, a >> 8, a & 255u })
		out.push_back(uint8_t(v));
	return out;
}

// What reorder() undoes: even bytes first, then differences.
Bytes prepare(const Bytes& in)
{
	Bytes out(in.size());
	for (size_t i = 0; i < in.size(); ++i)
		out[i % 2 ? (in.size() + 1) / 2 + i / 2 : i / 2] = in[i];
	for (size_t i = out.size(); i-- > 1;)
		out[i] = uint8_t(out[i] - out[i - 1] + 128);
	return out;
}

} // namespace

void writeDeepExr(const char* path, uint32_t width, uint32_t height, const std::vector<uint32_t>& counts, const std::vector<spkDeepSample>& samples)
{
	Bytes file;
	auto raw = [](Bytes& target, const void* data, size_t size) { target.insert(target.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size); };
	auto number = [&](Bytes& target, auto value) { raw(target, &value, sizeof(value)); };
	auto text = [&](const char* value) { raw(file, value, std::strlen(value) + 1); };
	auto attribute = [&](const char* name, const char* type, const Bytes& value) {
		text(name);
		text(type);
		number(file, int32_t(value.size()));
		raw(file, value.data(), value.size());
	};
	number(file, uint32_t(20000630));
	number(file, uint32_t(2 | 0x800));      // one part of deep data
	static const char* const kChannels[] = { "A", "B", "G", "R", "Z", "ZBack" };
	Bytes channels;
	for (const char* name : kChannels)
	{
		raw(channels, name, std::strlen(name) + 1);
		for (const int32_t v : { 2, 0, 1, 1 })      // 32 bit floats, not perceptually linear, no subsampling
			number(channels, v);
	}
	channels.push_back(0);
	Bytes window, zero, one, center;
	for (const int32_t v : { 0, 0, int32_t(width) - 1, int32_t(height) - 1 })
		number(window, v);
	number(one, 1.0f);
	number(center, 0.0f);
	number(center, 0.0f);
	uint32_t most = 0;
	for (const uint32_t n : counts)
		most = std::max(most, n);
	Bytes chunks, version, largest;
	number(chunks, int32_t(height));
	number(version, int32_t(1));
	number(largest, int32_t(most));
	const char type[] = "deepscanline";
	attribute("channels", "chlist", channels);
	attribute("chunkCount", "int", chunks);
	attribute("compression", "compression", { 2 });
	attribute("dataWindow", "box2i", window);
	attribute("displayWindow", "box2i", window);
	attribute("lineOrder", "lineOrder", { 0 });
	attribute("maxSamplesPerPixel", "int", largest);
	attribute("pixelAspectRatio", "float", one);
	attribute("screenWindowCenter", "v2f", center);
	attribute("screenWindowWidth", "float", one);
	attribute("type", "string", Bytes(type, type + sizeof(type) - 1));
	attribute("version", "int", version);
	file.push_back(0);
	const size_t table = file.size();
	file.resize(table + size_t(height) * 8);

	size_t first = 0;
	for (uint32_t y = 0; y < height; ++y)
	{
		const uint64_t offset = file.size();
		std::memcpy(file.data() + table + size_t(y) * 8, &offset, 8);
		Bytes sizes, data;
		int32_t total = 0;
		for (uint32_t x = 0; x < width; ++x)
		{
			total += int32_t(counts[size_t(y) * width + x]);
			number(sizes, total);
		}
		for (int channel = 0; channel < 6; ++channel)
			for (int32_t i = 0; i < total; ++i)
			{
				const spkDeepSample& s = samples[first + size_t(i)];
				const float values[] = { s.rgba[3], s.rgba[2], s.rgba[1], s.rgba[0], s.front, s.back };
				number(data, values[channel]);
			}
		first += size_t(total);
		// A block that does not get smaller is stored as it is; readers tell by its size.
		Bytes packedSizes = deflate(prepare(sizes)), packedData = data.empty() ? Bytes() : deflate(prepare(data));
		if (packedSizes.size() >= sizes.size())
			packedSizes = sizes;
		if (packedData.size() >= data.size())
			packedData = data;
		number(file, int32_t(y));
		number(file, uint64_t(packedSizes.size()));
		number(file, uint64_t(packedData.size()));
		number(file, uint64_t(data.size()));
		raw(file, packedSizes.data(), packedSizes.size());
		raw(file, packedData.data(), packedData.size());
	}
	const std::string name(path);
	std::ofstream out(std::filesystem::path(std::u8string(name.begin(), name.end())), std::ios::binary);
	out.write(reinterpret_cast<const char*>(file.data()), std::streamsize(file.size()));
	if (!out)
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "the deep image cannot be written");
}

} // namespace spektra
