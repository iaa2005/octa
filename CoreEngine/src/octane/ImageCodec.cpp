// Picture decoding: Radiance HDR here, everything else through the operating system.
#include "backend/RenderBackend.h"
#include "octane/Exr.h"
#include "spektra/spektra_octane.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <wincodec.h>
#include <wrl/client.h>
#endif

namespace spektra
{

namespace
{

[[noreturn]] void fail(const char* message) { throw Error(SPK_ERROR_INVALID_ARGUMENT, std::string("picture: ") + message); }

void* allocate(uint32_t width, uint32_t height, size_t texel)
{
	if (width == 0 || height == 0 || width > 32768 || height > 32768)
		fail("the size is out of range");
	void* pixels = std::malloc(size_t(width) * height * texel);
	if (!pixels)
		throw std::bad_alloc();
	return pixels;
}

void decodeRadiance(const uint8_t* d, size_t size, spkTextureDesc& desc)
{
	size_t i = 0;
	auto line = [&] {
		std::string s;
		while (i < size && d[i] != '\n')
			s += char(d[i++]);
		++i;
		return s;
	};
	std::string s;
	do
	{
		if (i >= size)
			fail("the HDR header is incomplete");
		s = line();
	} while (!s.empty());
	int width = 0, height = 0;
	if (std::sscanf(line().c_str(), "-Y %d +X %d", &height, &width) != 2 || width < 1 || height < 1)
		fail("unsupported HDR orientation");
	float* out = static_cast<float*>(allocate(uint32_t(width), uint32_t(height), 16));
	std::vector<uint8_t> row(size_t(width) * 4);
	try
	{
		for (int y = 0; y < height; ++y)
		{
			auto need = [&](size_t n) {
				if (n > size - std::min(i, size))
					fail("the HDR data is truncated");
			};
			need(4);
			if (d[i] == 2 && d[i + 1] == 2 && (d[i + 2] << 8 | d[i + 3]) == width)
			{
				i += 4;
				for (int c = 0; c < 4; ++c)
					for (int x = 0; x < width;)
					{
						need(2);
						int count = d[i++];
						const bool run = count > 128;
						count = run ? count - 128 : count;
						if (count == 0 || x + count > width)
							fail("the HDR data is damaged");
						need(run ? 1 : size_t(count));
						for (int k = 0; k < count; ++k)
							row[size_t(x++) * 4 + size_t(c)] = run ? d[i] : d[i + size_t(k)];
						i += run ? 1 : size_t(count);
					}
			}
			else
			{
				need(row.size());
				std::memcpy(row.data(), d + i, row.size());
				i += row.size();
			}
			for (int x = 0; x < width; ++x)
			{
				const uint8_t* p = &row[size_t(x) * 4];
				const float scale = p[3] ? std::ldexp(1.0f, int(p[3]) - 136) : 0.0f;
				float* target = out + (size_t(y) * size_t(width) + size_t(x)) * 4;
				for (int c = 0; c < 3; ++c)
					target[c] = float(p[c]) * scale;
				target[3] = 1.0f;
			}
		}
	}
	catch (...)
	{
		std::free(out);
		throw;
	}
	desc.pixels = out;
	desc.width = uint32_t(width);
	desc.height = uint32_t(height);
	desc.format = SPK_TEXTURE_RGBA32F;
}

} // namespace

void decodeImage(const void* bytes, size_t size, spkTextureDesc& desc)
{
	desc = {};
	const auto* d = static_cast<const uint8_t*>(bytes);
	if (size > 10 && std::memcmp(d, "#?", 2) == 0)
	{
		decodeRadiance(d, size, desc);
		return;
	}
	if (isExr(d, size))
	{
		decodeExr(d, size, desc);
		return;
	}
#if defined(_WIN32)
	using Microsoft::WRL::ComPtr;
	struct Apartment
	{
		HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		~Apartment()
		{
			if (SUCCEEDED(result))
				CoUninitialize();
		}
	} apartment;
	ComPtr<IWICImagingFactory> factory;
	ComPtr<IWICStream> stream;
	ComPtr<IWICBitmapDecoder> decoder;
	ComPtr<IWICBitmapFrameDecode> frame;
	ComPtr<IWICFormatConverter> converter;
	UINT width = 0, height = 0;
	if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))
		|| FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(d), DWORD(size)))
		|| FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))
		|| FAILED(decoder->GetFrame(0, &frame)) || FAILED(factory->CreateFormatConverter(&converter))
		|| FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))
		|| FAILED(converter->GetSize(&width, &height)))
		fail("unsupported or damaged format");
	void* pixels = allocate(width, height, 4);
	if (FAILED(converter->CopyPixels(nullptr, width * 4, width * height * 4, static_cast<BYTE*>(pixels))))
	{
		std::free(pixels);
		fail("the pixel data is damaged");
	}
	desc.pixels = pixels;
	desc.width = width;
	desc.height = height;
	desc.format = SPK_TEXTURE_RGBA8_SRGB;
#else
	fail("unsupported format");
#endif
}

} // namespace spektra
