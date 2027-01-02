#include "material_sync.h"

#include "collect.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "node_materials.h"
#include "octane_document.h"

#include "maxon/iostreams.h"

#include "c4d_reflection.h"
#include "customgui_gradient.h"
#include "lib_hair.h"
#include "ddoc.h"
#include "mhairmaterial.h"
#include "mmaterial.h"
#include "ttexture.h"
#include "xbitmap.h"

namespace spektra
{

static constexpr Int32 kBakeSize = 512;

void ColorSpace::Init(const BaseDocument* doc)
{
	ocio = GetInt(doc, DOCUMENT_COLOR_MANAGEMENT, DOCUMENT_COLOR_MANAGEMENT_BASIC) == DOCUMENT_COLOR_MANAGEMENT_OCIO;
	linearWorkflow = GetInt(doc, DOCUMENT_LINEARWORKFLOW, 1) != 0;
	linearToRender = renderToLinear = maxon::SquareMatrix64();
	if (!ocio)
		return;
	// The converter's own LINEAR transformations also apply the sRGB curve. That curve leaves
	// 0 and 1 unchanged, so the converted sRGB primaries are the columns of the wanted matrix.
	const OcioConverterRef& converter = doc->GetColorConverter();
	linearToRender = maxon::SquareMatrix64(
		converter->TransformColor(Vector(1, 0, 0), COLORSPACETRANSFORMATION::OCIO_SRGB_TO_RENDERING),
		converter->TransformColor(Vector(0, 1, 0), COLORSPACETRANSFORMATION::OCIO_SRGB_TO_RENDERING),
		converter->TransformColor(Vector(0, 0, 1), COLORSPACETRANSFORMATION::OCIO_SRGB_TO_RENDERING));
	renderToLinear = ~linearToRender;
}

// OCIO documents keep their colours in the render space; basic colour management stores them
// gamma encoded when the linear workflow is on.
Vector ColorSpace::ToLinear(const Vector& color) const
{
	if (ocio)
		return renderToLinear * color;
	return linearWorkflow ? BasicTransformColor(color, COLORSPACETRANSFORMATION::SRGB_TO_LINEAR) : color;
}

Vector ColorSpace::FromLinear(const Vector& color) const
{
	if (ocio)
		return linearToRender * color;
	return linearWorkflow ? BasicTransformColor(color, COLORSPACETRANSFORMATION::LINEAR_TO_SRGB) : color;
}

// ---- MaterialBuild -------------------------------------------------------------------------

maxon::Result<UInt32> MaterialBuild::Add(spkNodeType type)
{
	iferr_scope;
	spkNode& node = nodes.Append() iferr_return;
	spkInitNode(&node, type);
	stops.Append() iferr_return;
	codes.Append() iferr_return;
	return UInt32(nodes.GetCount() - 1);
}

maxon::Result<void> MaterialBuild::CopyFrom(const MaterialBuild& source)
{
	iferr_scope;
	values = source.values;
	values.graph = nullptr;
	nodes.CopyFrom(source.nodes) iferr_return;
	links.CopyFrom(source.links) iferr_return;
	stops.CopyFrom(source.stops) iferr_return;
	codes.CopyFrom(source.codes) iferr_return;
	displacement = source.displacement;
	return maxon::OK;
}

void MaterialBuild::Assign(UInt32 node, Int32 input, Float x, Float y, Float z, Float w)
{
	float* v = nodes[node].inputs[input].value;
	v[0] = float(x);
	v[1] = float(y);
	v[2] = float(z);
	v[3] = float(w);
}

maxon::Result<void> MaterialBuild::Link(spkPin pin, UInt32 node)
{
	iferr_scope;
	if (node != SPK_NONE)
	{
		links.Append(spkPinLink{ pin, node }) iferr_return;
	}
	return maxon::OK;
}

UInt64 MaterialBuild::GetHash() const
{
	spkMaterial plain = values;
	plain.graph = nullptr;
	UInt64 h = HashBytes(&plain, SIZEOF(plain));
	for (spkNode node : nodes)
	{
		node.stops = nullptr;
		node.code = nullptr;
		h = HashBytes(&node, SIZEOF(node), h);
	}
	h = HashArray(links, h);
	for (const maxon::BaseArray<float>& list : stops)
		h = HashArray(list, h);
	for (const maxon::BaseArray<Char>& code : codes)
		h = HashArray(code, h);
	return h;
}

const spkGraph* MaterialBuild::GetGraph()
{
	if (links.IsEmpty())
		return nullptr;
	for (Int i = 0; i < nodes.GetCount(); ++i)
	{
		nodes[i].stops = stops[i].GetFirst();
		nodes[i].code = codes[i].IsEmpty() ? nullptr : codes[i].GetFirst();
	}
	graph = { nodes.GetFirst(), UInt32(nodes.GetCount()), links.GetFirst(), UInt32(links.GetCount()) };
	return &graph;
}

// ---- MaterialSync ----------------------------------------------------------------------------

maxon::Result<void> MaterialSync::Begin(BaseDocument* doc, const ColorSpace& colors)
{
	iferr_scope;
	_doc = doc;
	_colors = colors;
	_builds.Flush();
	_sources.Flush();
	_known.Reset();
	for (auto& entry : _textures)
		entry.GetValue().used = false;
	for (auto& entry : _heights)
		entry.GetValue()->used = false;
	for (auto& entry : _translations)
		entry.GetValue()->used = false;
	// Material 0: objects without a texture tag.
	AddBuild(MaterialBuild()) iferr_return;
	return maxon::OK;
}

maxon::Result<UInt32> MaterialSync::AddBuild(MaterialBuild&& build)
{
	iferr_scope;
	_builds.Append(std::move(build)) iferr_return;
	_sources.Append(nullptr) iferr_return;
	return UInt32(_builds.GetCount() - 1);
}

BaseMaterial* MaterialSync::GetSource(UInt32 index) const
{
	const BaseMaterial* wanted = Int(index) < _sources.GetCount() ? _sources[index] : nullptr;
	// Only hand out materials that still exist.
	for (BaseMaterial* m = _doc ? _doc->GetFirstMaterial() : nullptr; m && wanted; m = m->GetNext())
		if (m == wanted)
			return m;
	return nullptr;
}

const MaterialSync::Picture* MaterialSync::GetFile(UInt32 texture) const
{
	for (const auto& entry : _textures)
		if (entry.GetValue().id == texture && entry.GetValue().source.name.IsPopulated())
			return &entry.GetValue().source;
	return nullptr;
}

maxon::Result<UInt32> MaterialSync::Upload(UInt64 key, const spkTextureDesc& desc, const Picture& source)
{
	iferr_scope;
	Texture texture;
	if (_keepFiles)
		texture.source = source;
	texture.used = true;
	Check(spkCreateTexture(_engine, &desc, &texture.id)) iferr_return;
	_textures.Insert(key, texture) iferr_return;
	return texture.id;
}

Bool MaterialSync::FindHeights(UInt64 key, Displacement& target)
{
	auto* known = _heights.Find(key);
	if (!known)
		return false;
	HeightMap& map = *known->GetValue();
	map.used = true;
	if (_keepFiles && map.picture.IsPopulated())
		target.picture = map.picture;
	spkDisplacement& d = target.values;
	d.pixels = map.pixels->GetFirst();
	target.owner = map.pixels;
	d.width = UInt32(map.width);
	d.height = UInt32(map.height);
	d.format = map.pixels->GetCount() == Int(map.width) * map.height ? SPK_TEXTURE_R32F : SPK_TEXTURE_RGBA32F;
	const float parameters[] = { d.scale[0], d.scale[1], d.offset[0], d.offset[1], d.rotation, float(d.invert), d.height3d, d.midLevel, float(d.levelOfDetail), float(d.wrap) };
	target.key = maxon::Max(HashBytes(parameters, SIZEOF(parameters), key), UInt64(1));
	return true;
}

// What a displacement makes of a colour. The rest would only take memory: a large map has a gigabyte of it.
static float AverageHeight(const float* rgb)
{
	float sum = 0.0f;
	for (Int32 k = 0; k < 3; ++k)
		sum += std::isfinite(rgb[k]) ? rgb[k] : 0.0f;
	return sum / 3.0f;
}

maxon::Result<void> MaterialSync::StoreHeights(UInt64 key, maxon::BaseArray<float>&& rgba, Int32 width, Int32 height, Displacement& target)
{
	iferr_scope;
	const Int count = Int(width) * height;
	if (!_keepFiles && rgba.GetCount() == count * 4)
	{
		maxon::BaseArray<float> heights;
		heights.Resize(count) iferr_return;
		for (Int i = 0; i < count; ++i)
			heights[i] = AverageHeight(&rgba[i * 4]);
		rgba = std::move(heights);
	}
	auto map = NewObj(HeightMap) iferr_return;
	map->pixels = std::make_shared<maxon::BaseArray<float>>(std::move(rgba));
	map->width = width;
	map->height = height;
	if (_keepFiles && !target.picture.IsPopulated())
	{
		map->picture = SaveBaked(*map->pixels, width, height) iferr_return;
	}
	_heights.Insert(key, std::move(map)) iferr_return;
	FindHeights(key, target);
	return maxon::OK;
}

// The weights that turn a picture into the map of Octane: the texels of a larger picture are averaged, then comes the filter.
static std::vector<float> HeightKernel(const Displacement& target, Int32 size)
{
	std::vector<float> kernel{ 1.0f };
	if (!target.reduces || target.values.levelOfDetail == 0)
		return kernel;
	const double texel = double(size) / target.values.levelOfDetail;        // in pixels of the picture
	// How much of pixel i lies within a box around the middle.
	auto box = [](double half) {
		std::vector<double> weights;
		for (int i = 0; i == 0 || i - 0.5 < half; ++i)
			weights.push_back(std::min(half, i + 0.5) - std::max(-half, i - 0.5));
		return weights;     // the right half
	};
	auto combine = [](const std::vector<double>& a, const std::vector<double>& b) {
		const int na = int(a.size()) - 1, nb = int(b.size()) - 1;
		std::vector<double> sum(size_t(na + nb + 1));
		for (int i = 0; i <= na + nb; ++i)
			for (int k = -nb; k <= nb; ++k)
				if (std::abs(i - k) <= na)
					sum[i] += a[size_t(std::abs(i - k))] * b[size_t(std::abs(k))];
		return sum;
	};
	std::vector<double> half{ 1.0 };
	if (texel > 1.0)
		half = box(0.5 * texel);
	const double radius = std::min(double(target.filterRadius), 20.0) * texel;
	if (target.filter == Displacement::Filter::BOX)
		half = combine(half, box(radius + 0.5 * texel));
	else if (target.filter == Displacement::Filter::GAUSSIAN)
	{
		std::vector<double> weights;
		for (int i = 0; i == 0 || i <= radius * 1.5; ++i)
			weights.push_back(std::exp(-2.0 * i * i / std::max(radius * radius, 1e-6)));
		half = combine(half, weights);
	}
	while (half.size() > 1 && half.back() < half[0] * 1e-3)
		half.pop_back();
	double sum = half[0];
	for (size_t i = 1; i < half.size(); ++i)
		sum += 2.0 * half[i];
	kernel.assign(half.size() * 2 - 1, 0.0f);
	for (size_t i = 0; i < half.size(); ++i)
		kernel[half.size() - 1 + i] = kernel[half.size() - 1 - i] = float(half[i] / sum);
	return kernel;
}

// Applies it along rows and columns. The picture repeats beyond its borders.
static maxon::Result<void> SmoothHeights(maxon::BaseArray<float>& pixels, Int32 width, Int32 height, const std::vector<float>& across, const std::vector<float>& down)
{
	iferr_scope;
	if (across.size() > 1)
	{
		const Int32 half = Int32(across.size() / 2);
		std::vector<float> row(size_t(width) + across.size());
		for (Int32 y = 0; y < height; ++y)
		{
			float* line = &pixels[Int(y) * width];
			for (Int32 x = 0; x < Int32(row.size()); ++x)
				row[size_t(x)] = line[((x - half) % width + width) % width];
			std::fill_n(line, width, 0.0f);
			for (size_t k = 0; k < across.size(); ++k)
				for (Int32 x = 0; x < width; ++x)
					line[x] += across[k] * row[size_t(x) + k];
		}
	}
	if (down.size() > 1)
	{
		const Int32 half = Int32(down.size() / 2);
		maxon::BaseArray<float> source;
		source.CopyFrom(pixels) iferr_return;
		for (Int32 y = 0; y < height; ++y)
		{
			float* line = &pixels[Int(y) * width];
			std::fill_n(line, width, 0.0f);
			for (Int32 k = 0; k < Int32(down.size()); ++k)
			{
				const float* from = &source[Int(((y + k - half) % height + height) % height) * width];
				for (Int32 x = 0; x < width; ++x)
					line[x] += down[size_t(k)] * from[x];
			}
		}
	}
	return maxon::OK;
}

maxon::Result<void> MaterialSync::LoadHeights(const Filename& name, Displacement& target)
{
	iferr_scope;
	if (!name.IsPopulated())
		return maxon::OK;
	target.picture = name;
	if (!_engine)
	{
		target.key = 1;
		return maxon::OK;
	}
	const Filename path = FindFile(_doc, name);
	const maxon::String text = path.GetString();
	const maxon::BaseArray<Char> bytes = text.GetCString() iferr_return;
	target.picture = path;
	UInt64 key = HashArray(bytes, target.linear ? 19 : 29);
	LocalFileTime time;
	if (GeGetFileTime(path, GE_FILETIME_MODIFIED, &time))
		key = HashBytes(&time, SIZEOF(time), key);
	if (target.reduces)
	{
		const float how[] = { float(target.filter), target.filterRadius, float(target.values.levelOfDetail) };
		key = HashBytes(how, SIZEOF(how), key);
	}
	if (FindHeights(key, target))
		return maxon::OK;
	AutoAlloc<BaseBitmap> bitmap;
	if (!bitmap || bitmap->Init(path) != IMAGERESULT::OK)
	{
		GePrint(FormatString("Octa: cannot read the height map @", text));
		return maxon::OK;
	}
	const Int32 width = bitmap->GetBw(), height = bitmap->GetBh();
	// Floating point pictures are linear whatever the node says, as for other textures.
	const Bool encoded = !target.linear && bitmap->GetBt() <= 64;
	auto decode = [encoded](float v) { return !encoded ? v : v <= 0.04045f ? v / 12.92f : Pow((v + 0.055f) / 1.055f, 2.4f); };
	maxon::BaseArray<Vector32> row;
	row.Resize(width) iferr_return;
	const Int channels = _keepFiles ? 4 : 1;
	maxon::BaseArray<float> pixels;
	pixels.Resize(Int(width) * height * channels) iferr_return;
	for (Int32 y = 0; y < height; ++y)
	{
		bitmap->GetPixelCnt(0, y, width, reinterpret_cast<UChar*>(row.GetFirst()), SIZEOF(Vector32), COLORMODE::RGBf, PIXELCNT::NONE);
		for (Int32 x = 0; x < width; ++x)
		{
			const float color[4] = { decode(row[x].x), decode(row[x].y), decode(row[x].z), 1.0f };
			float* out = &pixels[(Int(y) * width + x) * channels];
			if (channels == 1)
				*out = AverageHeight(color);
			else
				std::memcpy(out, color, sizeof(color));
		}
	}
	if (channels == 1)
	{
		SmoothHeights(pixels, width, height, HeightKernel(target, width), HeightKernel(target, height)) iferr_return;
	}
	return StoreHeights(key, std::move(pixels), width, height, target);
}

maxon::Result<void> MaterialSync::Record(const Filename& name, Bool data, spkWrapMode wrap)
{
	iferr_scope;
	_recorded.Append(Picture{ name, data, wrap }) iferr_return;
	return maxon::OK;
}

maxon::Result<void> MaterialSync::LoadTiles(MaterialBuild& build, UInt32 node, const Filename& file, const maxon::String& pattern,
	const maxon::String& files, Bool linear)
{
	iferr_scope;
	const auto bytes = (pattern.IsEmpty() ? file.GetString() : pattern).GetCString() iferr_return;
	const auto list = files.GetCString() iferr_return;
	std::string name = bytes.IsEmpty() ? "" : std::string(bytes.GetFirst(), size_t(bytes.GetCount()));
	std::string paths = list.IsEmpty() ? "" : std::string(list.GetFirst(), size_t(list.GetCount()));
	for (char& ch : paths)
		if (ch == '\n')
			ch = ';';
	const float* grid = build.nodes[node].inputs[5].value;
	const Int32 columns = maxon::ClampValue(Int32(grid[0]), 1, 4096), rows = maxon::ClampValue(Int32(grid[1]), 1, 4096);
	const Int32 first = Int32(grid[2]), digits = maxon::ClampValue(Int32(grid[3]), 1, 12);
	const Bool indexed = name.find("%i") != std::string::npos || name.find("%u") != std::string::npos || name.find("%v") != std::string::npos;
	const Filename directory = GeFExist(file, true) ? file : file.GetDirectory();
	auto padded = [digits](Int64 value) {
		std::string number = std::to_string(value);
		if (number.size() < size_t(digits))
			number.insert(0, size_t(digits) - number.size(), '0');
		return number;
	};
	size_t pos = name.find("<UDIM>"), width = 6;
	if (pos == std::string::npos)
	{
		pos = name.find('#');
		if (pos != std::string::npos)
			width = name.find_first_not_of('#', pos) - pos;
		else
		{
			const size_t end = name.find_last_of("0123456789");
			if (end != std::string::npos)
			{
				pos = name.find_last_not_of("0123456789", end) + 1;
				width = end + 1 - pos;
			}
		}
	}
	build.nodes[node].firstTile = UInt32(build.nodes.GetCount());
	size_t start = 0;
	for (Int32 i = 0; i < columns * rows; ++i)
	{
		std::string path;
		if (!paths.empty())
		{
			if (start > paths.size())
				break;
			const size_t end = paths.find(';', start);
			path = paths.substr(start, end - start);
			start = end == std::string::npos ? paths.size() + 1 : end + 1;
			if (!path.empty() && path.back() == '\r')
				path.pop_back();
		}
		else if (indexed)
		{
			path = name;
			for (const char* token : { "%i", "%u", "%v" })
			{
				const Int32 index = token[1] == 'u' ? i % columns : token[1] == 'v' ? i / columns : i;
				for (size_t j = path.find(token); j != std::string::npos; j = path.find(token, j + 1))
					path.replace(j, 2, padded(Int64(first) + index));
			}
		}
		else if (pos != std::string::npos)
			path = std::string(name).replace(pos, width, padded(Int64(first) + i));
		else if (i == 0)
			path = name;
		else
			break;
		if (path.empty())
			continue;
		Filename candidate(String(path.c_str(), STRINGENCODING::UTF8)), resolved;
		if (!candidate.GetDirectory().IsPopulated())
			candidate = directory + candidate;
		if (!GeFExist(candidate))
		{
			if (!GenerateTexturePath(_doc ? _doc->GetDocumentPath() : Filename(), candidate.GetFile(), Filename(), &resolved) || !GeFExist(resolved))
				continue;
			candidate = resolved;
		}
		const UInt32 picture = GetPicture(candidate, linear, SPK_WRAP_CLAMP) iferr_return;
		if (picture == SPK_NONE)
			continue;
		const UInt32 tile = build.Add(SPK_NODE_IMAGE) iferr_return;
		build.nodes[tile].variant = UInt32(i);
		build.nodes[tile].texture = picture;
		++build.nodes[node].tileCount;
	}
	return maxon::OK;
}

maxon::Result<UInt32> MaterialSync::GetPicture(const Filename& name, Bool data, spkWrapMode wrap)
{
	iferr_scope;
	if (!name.IsPopulated())
		return UInt32(SPK_NONE);
	if (!_engine)
	{
		Record(name, data, wrap) iferr_return;
		return UInt32(_recorded.GetCount() - 1);
	}
	const Filename path = FindFile(_doc, name);
	const maxon::String text = path.GetString();
	const maxon::BaseArray<Char> bytes = text.GetCString() iferr_return;
	UInt64 key = HashArray(bytes, data ? 3 : 5);
	key = Combine(key, UInt64(wrap));
	LocalFileTime time;
	if (GeGetFileTime(path, GE_FILETIME_MODIFIED, &time))
		key = HashBytes(&time, SIZEOF(time), key);
	if (auto* known = _textures.Find(key))
	{
		known->GetValue().used = true;
		return known->GetValue().id;
	}
	AutoAlloc<BaseBitmap> bitmap;
	if (!bitmap || bitmap->Init(path) != IMAGERESULT::OK)
	{
		GePrint(FormatString("Octa: cannot read the texture @", text));
		_textures.Insert(key, Texture()) iferr_return;
		return UInt32(SPK_NONE);
	}
	const Int32 width = bitmap->GetBw(), height = bitmap->GetBh();
	spkTextureDesc desc = {};
	desc.width = UInt32(width);
	desc.height = UInt32(height);
	desc.wrap = wrap;
	// More than 16 bits per channel means scene linear floating point data.
	if (bitmap->GetBt() > 64)
	{
		maxon::BaseArray<Vector32> row;
		row.Resize(width) iferr_return;
		maxon::BaseArray<float> pixels;
		pixels.Resize(Int(width) * height * 4) iferr_return;
		for (Int32 y = 0; y < height; ++y)
		{
			bitmap->GetPixelCnt(0, y, width, reinterpret_cast<UChar*>(row.GetFirst()), SIZEOF(Vector32), COLORMODE::RGBf, PIXELCNT::NONE);
			for (Int32 x = 0; x < width; ++x)
			{
				float* out = &pixels[(Int(y) * width + x) * 4];
				out[0] = row[x].x;
				out[1] = row[x].y;
				out[2] = row[x].z;
				out[3] = 1.0f;
			}
		}
		desc.pixels = pixels.GetFirst();
		desc.format = SPK_TEXTURE_RGBA32F;
		return Upload(key, desc, Picture{ path, data, wrap });
	}
	maxon::BaseArray<UChar> row, pixels;
	row.Resize(Int(width) * 3) iferr_return;
	pixels.Resize(Int(width) * height * 4) iferr_return;
	BaseBitmap* alpha = bitmap->GetInternalChannel();
	for (Int32 y = 0; y < height; ++y)
	{
		bitmap->GetPixelCnt(0, y, width, row.GetFirst(), 3, COLORMODE::RGB, PIXELCNT::NONE);
		for (Int32 x = 0; x < width; ++x)
		{
			UChar* out = &pixels[(Int(y) * width + x) * 4];
			out[0] = row[Int(x) * 3];
			out[1] = row[Int(x) * 3 + 1];
			out[2] = row[Int(x) * 3 + 2];
			UInt16 a = 255;
			if (alpha)
				bitmap->GetAlphaPixel(alpha, x, y, &a);
			out[3] = UChar(a);
		}
	}
	desc.pixels = pixels.GetFirst();
	desc.format = data ? SPK_TEXTURE_RGBA8_LINEAR : SPK_TEXTURE_RGBA8_SRGB;
	return Upload(key, desc, Picture{ path, data, wrap });
}

Bool MaterialBuild::HasLink(spkPin pin) const
{
	for (const spkPinLink& link : links)
		if (link.pin == pin)
			return true;
	return false;
}

maxon::Result<UInt32> MaterialSync::GetRamp(const maxon::BaseArray<float>& rgba)
{
	iferr_scope;
	if (!_engine)
		return UInt32(SPK_NONE);
	const UInt64 key = HashBytes(rgba.GetFirst(), rgba.GetCount() * SIZEOF(float), 0x72616d70);
	if (auto* known = _textures.Find(key))
	{
		known->GetValue().used = true;
		return known->GetValue().id;
	}
	spkTextureDesc desc = {};
	desc.pixels = rgba.GetFirst();
	desc.width = UInt32(rgba.GetCount() / 4);
	desc.height = 1;
	desc.format = SPK_TEXTURE_RGBA32F;
	desc.wrap = SPK_WRAP_CLAMP;
	desc.noMipmaps = 1;
	return Upload(key, desc, Picture());
}

maxon::Result<UInt32> MaterialSync::GetIes(const Filename& name, Float& candela)
{
	iferr_scope;
	candela = 1.0;
	if (!name.IsPopulated())
		return UInt32(SPK_NONE);
	const Filename path = FindFile(_doc, name);
	const maxon::String text = path.GetString();
	const maxon::BaseArray<Char> bytes = text.GetCString() iferr_return;
	const UInt64 key = HashArray(bytes, 7);
	if (auto* known = _textures.Find(key))
	{
		known->GetValue().used = true;
		candela = known->GetValue().scale;
		return known->GetValue().id;
	}
	Texture texture;
	texture.used = true;
	AutoAlloc<BaseFile> file;
	if (file && file->Open(path, FILEOPEN::READ, FILEDIALOG::NONE))
	{
		maxon::BaseArray<Char> content;
		content.Resize(Int(file->GetLength())) iferr_return;
		file->ReadBytes(content.GetFirst(), content.GetCount());
		float peak = 1.0f;
		if (spkCreateIesTexture(_engine, content.GetFirst(), size_t(content.GetCount()), &texture.id, &peak) == SPK_OK)
			texture.scale = peak;
		else
			GePrint(FormatString("Octa: @: @", text, String(spkGetLastError(), STRINGENCODING::UTF8)));
	}
	else
		GePrint(FormatString("Octa: cannot open @", text));
	candela = texture.scale;
	_textures.Insert(key, texture) iferr_return;
	return texture.id;
}

maxon::Result<Bool> MaterialSync::SampleShader(BaseShader* shader, Bool data, Int32 size, maxon::BaseArray<float>& pixels, Bool sharp)
{
	iferr_scope;
	pixels.Resize(Int(size) * size * 4) iferr_return;
	InitRenderStruct init(_doc);
	if (shader->InitRender(init) != INITRENDERRESULT::OK)
		return false;
	ChannelData channel;
	channel.off = 0.0;
	channel.scale = 0.0;
	channel.t = _doc->GetTime().Get();
	channel.texflag = 0;
	channel.n = Vector(0, 0, 1);
	// Noises leave out what is finer than this. Heights keep it, the grain of a ground is in there.
	channel.d = sharp ? Vector(0.0) : Vector(1.0 / size, 1.0 / size, 0);
	for (Int32 y = 0; y < size; ++y)
	{
		for (Int32 x = 0; x < size; ++x)
		{
			channel.p = Vector((x + 0.5) / size, (y + 0.5) / size, 0);
			Vector c = shader->Sample(&channel);
			if (_colors.ocio && !data)
				c = _colors.renderToLinear * c;
			float* out = &pixels[(Int(y) * size + x) * 4];
			out[0] = float(c.x);
			out[1] = float(c.y);
			out[2] = float(c.z);
			out[3] = 1.0f;
		}
	}
	shader->FreeRender();
	return true;
}

// Any other channel shader is evaluated over the unit square and becomes a picture.
maxon::Result<UInt32> MaterialSync::Bake(BaseShader* shader, Bool data)
{
	iferr_scope;
	UInt64 key = HashBytes(&shader, SIZEOF(shader), data ? 11 : 13);
	key = Combine(key, UInt64(shader->GetDirty(DIRTYFLAGS::ALL)));
	key = Combine(key, UInt64(shader->GetHDirty(HDIRTYFLAGS::ALL)));
	if (auto* known = _textures.Find(key))
	{
		known->GetValue().used = true;
		return known->GetValue().id;
	}
	maxon::BaseArray<float> pixels;
	const Bool sampled = SampleShader(shader, data, kBakeSize, pixels) iferr_return;
	if (!sampled)
		return UInt32(SPK_NONE);
	if (!_engine)
		return RecordBaked(pixels, data, kBakeSize);
	spkTextureDesc desc = {};
	desc.pixels = pixels.GetFirst();
	desc.width = desc.height = UInt32(kBakeSize);
	desc.format = SPK_TEXTURE_RGBA32F;
	Picture source;
	if (_keepFiles)
	{
		const UInt32 id = RecordBaked(pixels, data, kBakeSize) iferr_return;
		source = _recorded[id];
		source.data = true;         // the file holds linear values
	}
	return Upload(key, desc, source);
}

// Writes a baked shader next to the document, or into the user folder of an unsaved one.
maxon::Result<UInt32> MaterialSync::RecordBaked(const maxon::BaseArray<float>& pixels, Bool data, Int32 size)
{
	iferr_scope;
	const Filename name = SaveBaked(pixels, size, size) iferr_return;
	Record(name, data, SPK_WRAP_REPEAT) iferr_return;
	return UInt32(_recorded.GetCount() - 1);
}

maxon::Result<Filename> MaterialSync::SaveBaked(const maxon::BaseArray<float>& pixels, Int32 width, Int32 height)
{
	iferr_scope;
	// An export puts the picture into its package, so it does not belong next to the document.
	const Bool saved = !_keepFiles && _doc->GetDocumentPath().IsPopulated();
	Filename folder = saved ? _doc->GetDocumentPath() + Filename("tex"_s) : GetUserPath("textures", "spektra_textures");
	GeFCreateDir(folder);
	AutoAlloc<BaseBitmap> bitmap;
	if (!bitmap || bitmap->Init(width, height, 96) != IMAGERESULT::OK)
		return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
	maxon::BaseArray<Vector32> row;
	row.Resize(width) iferr_return;
	for (Int32 y = 0; y < height; ++y)
	{
		for (Int32 x = 0; x < width; ++x)
		{
			const float* p = &pixels[(Int(y) * width + x) * 4];
			row[x] = Vector32(p[0], p[1], p[2]);
		}
		bitmap->SetPixelCnt(0, y, width, reinterpret_cast<UChar*>(row.GetFirst()), SIZEOF(Vector32), COLORMODE::RGBf, PIXELCNT::NONE);
	}
	const Filename name = folder + Filename(FormatString("spektra_@{x}.hdr", HashArray(pixels)));
	if (bitmap->Save(name, FILTER_HDR, nullptr, SAVEBIT::NONE) != IMAGERESULT::OK)
		return maxon::IoError(MAXON_SOURCE_LOCATION, MaxonConvert(name, MAXONCONVERTMODE::WRITE), "The baked shader could not be saved."_s);
	return name;
}

maxon::Result<UInt32> MaterialSync::AddShader(BaseMaterial* material, Int32 shaderId, const TextureTag* tag, Bool data,
	const Vector& multiplier, MaterialBuild& build)
{
	iferr_scope;
	GeData link;
	if (!GetData(material, shaderId, link))
		return UInt32(SPK_NONE);
	BaseShader* shader = static_cast<BaseShader*>(link.GetLink(_doc, Xbase));
	if (!shader)
		return UInt32(SPK_NONE);
	UInt32 texture = SPK_NONE;
	if (shader->IsInstanceOf(Xbitmap))
	{
		texture = GetPicture(GetFilename(shader, BITMAPSHADER_FILENAME), data, SPK_WRAP_REPEAT) iferr_return;
	}
	else
	{
		texture = Bake(shader, data) iferr_return;
	}
	if (texture == SPK_NONE)
		return UInt32(SPK_NONE);

	if (tag && GetInt(tag, TEXTURETAG_PROJECTION, TEXTURETAG_PROJECTION_UVW) == TEXTURETAG_PROJECTION_CUBIC)
	{
		const UInt32 node = build.Add(SPK_NODE_TRIPLANAR) iferr_return;
		build.nodes[node].texture = texture;
		build.SetInput(node, 0, multiplier);
		// The projection box spans the tag's size in both directions from its centre.
		const Vector size = tag->GetScale() * 2.0;
		build.SetInput(node, 1, Vector(1.0 / maxon::Max(size.x, 1e-3), 1.0 / maxon::Max(size.y, 1e-3), 1.0 / maxon::Max(size.z, 1e-3)));
		return node;
	}
	const UInt32 node = build.Add(SPK_NODE_IMAGE) iferr_return;
	build.nodes[node].texture = texture;
	build.SetInput(node, 0, multiplier);
	if (tag)
	{
		// Cinema 4D: u' = (u - offset) / length. The node scales about the centre.
		auto inverse = [](Float v) { return Abs(v) > 1e-9 ? 1.0 / v : 1.0; };
		const Float sx = inverse(GetFloat(tag, TEXTURETAG_LENGTHX, 1.0)), sy = inverse(GetFloat(tag, TEXTURETAG_LENGTHY, 1.0));
		const Float ox = GetFloat(tag, TEXTURETAG_OFFSETX, 0.0), oy = GetFloat(tag, TEXTURETAG_OFFSETY, 0.0);
		build.Assign(node, 1, sx, sy, (0.5 - ox) * sx - 0.5, (0.5 - oy) * sy - 0.5);
	}
	return node;
}

maxon::Result<void> MaterialSync::TranslateStandard(BaseMaterial* material, const TextureTag* tag, MaterialBuild& build)
{
	iferr_scope;
	spkMaterial& m = build.values;
	auto color = [&](Int32 id, Int32 brightnessId, float (&target)[3]) {
		StorePositive(_colors.ToLinear(GetVector(material, id, Vector(1.0))), GetFloat(material, brightnessId, 1.0), target);
	};
	const Vector white(1.0);

	if (GetInt(material, MATERIAL_USE_COLOR, 1))
	{
		color(MATERIAL_COLOR_COLOR, MATERIAL_COLOR_BRIGHTNESS, m.baseColor);
		const UInt32 picture = AddShader(material, MATERIAL_COLOR_SHADER, tag, false, white, build) iferr_return;
		if (picture != SPK_NONE)
		{
			UInt32 result = picture;
			const Float strength = GetFloat(material, MATERIAL_COLOR_TEXTURESTRENGTH, 1.0);
			if (strength < 1.0)
			{
				result = build.Add(SPK_NODE_MIX) iferr_return;
				build.SetInput(result, 0, strength);
				build.Assign(result, 1, m.baseColor[0], m.baseColor[1], m.baseColor[2], 1.0);
				build.Connect(picture, result, 2);
			}
			build.Link(SPK_PIN_BASE_COLOR, result) iferr_return;
		}
	}
	else
		m.baseColor[0] = m.baseColor[1] = m.baseColor[2] = 0.0f;

	if (GetInt(material, MATERIAL_USE_LUMINANCE, 0))
	{
		color(MATERIAL_LUMINANCE_COLOR, MATERIAL_LUMINANCE_BRIGHTNESS, m.emission);
		const UInt32 picture = AddShader(material, MATERIAL_LUMINANCE_SHADER, tag, false, white, build) iferr_return;
		if (picture != SPK_NONE)
		{
			m.emission[0] = m.emission[1] = m.emission[2] = float(GetFloat(material, MATERIAL_LUMINANCE_BRIGHTNESS, 1.0));
			build.Link(SPK_PIN_EMISSION, picture) iferr_return;
		}
	}

	m.roughness = 0.5f;
	if (GetInt(material, MATERIAL_USE_REFLECTION, 0))
	{
		Material* standard = static_cast<Material*>(material);
		if (ReflectionLayer* layer = standard->GetReflectionLayerCount() > 0 ? standard->GetReflectionLayerIndex(0) : nullptr)
		{
			const Int32 base = layer->GetDataID();
			m.roughness = float(Clamp01(GetFloat(material, base + REFLECTION_LAYER_MAIN_VALUE_ROUGHNESS, 0.5)));
			const Int32 fresnel = GetInt(material, base + REFLECTION_LAYER_FRESNEL_MODE, REFLECTION_FRESNEL_NONE);
			const Vector tint = _colors.ToLinear(GetVector(material, base + REFLECTION_LAYER_COLOR_COLOR, Vector(1.0)));
			if (fresnel == REFLECTION_FRESNEL_CONDUCTOR)
			{
				m.metallic = 1.0f;
				StorePositive(tint, 1.0, m.baseColor);
			}
			else
			{
				StorePositive(tint, 1.0, m.specular);
				if (fresnel == REFLECTION_FRESNEL_DIELECTRIC)
					m.ior = float(maxon::Max(GetFloat(material, base + REFLECTION_LAYER_FRESNEL_VALUE_IOR, 1.5), 1.0001));
			}
			const UInt32 picture = AddShader(material, base + REFLECTION_LAYER_MAIN_SHADER_ROUGHNESS, tag, true, white * m.roughness, build) iferr_return;
			build.Link(SPK_PIN_ROUGHNESS, picture) iferr_return;
		}
	}

	else if (!GetInt(material, MATERIAL_USE_TRANSPARENCY, 0))
		m.specular[0] = m.specular[1] = m.specular[2] = 0.0f;

	if (GetInt(material, MATERIAL_USE_TRANSPARENCY, 0))
	{
		m.transmission = float(Clamp01(GetFloat(material, MATERIAL_TRANSPARENCY_BRIGHTNESS, 1.0)));
		m.ior = float(maxon::Max(GetFloat(material, MATERIAL_TRANSPARENCY_REFRACTION, 1.0), 1.0001));
		m.roughness = 0.0f;
		Vector tint = _colors.ToLinear(GetVector(material, MATERIAL_TRANSPARENCY_COLOR, Vector(1.0)));
		Float distance = GetFloat(material, MATERIAL_TRANSPARENCY_ABSORPTIONDISTANCE, 100.0);
		const Vector absorption = _colors.ToLinear(GetVector(material, MATERIAL_TRANSPARENCY_ABSORPTIONCOLOR, Vector(1.0)));
		if (absorption.GetMin() < 0.999)
			tint = absorption;
		StorePositive(tint, 1.0, m.transmissionColor);
		m.transmissionDepth = float(maxon::Max(distance, 1e-3));
		const UInt32 picture = AddShader(material, MATERIAL_TRANSPARENCY_SHADER, tag, true, white, build) iferr_return;
		build.Link(SPK_PIN_TRANSMISSION, picture) iferr_return;
	}

	if (GetInt(material, MATERIAL_USE_ALPHA, 0))
	{
		UInt32 picture = AddShader(material, MATERIAL_ALPHA_SHADER, tag, true, white, build) iferr_return;
		if (picture != SPK_NONE && GetInt(material, MATERIAL_ALPHA_INVERT, 0))
		{
			const UInt32 inverted = build.Add(SPK_NODE_INVERT) iferr_return;
			build.Connect(picture, inverted, 0);
			picture = inverted;
		}
		build.Link(SPK_PIN_OPACITY, picture) iferr_return;
	}

	if (GetInt(material, MATERIAL_USE_NORMAL, 0))
	{
		const UInt32 picture = AddShader(material, MATERIAL_NORMAL_SHADER, tag, true, white, build) iferr_return;
		m.normalScale = float(GetFloat(material, MATERIAL_NORMAL_STRENGTH, 1.0));
		build.Link(SPK_PIN_NORMAL, picture) iferr_return;
	}
	else if (GetInt(material, MATERIAL_USE_BUMP, 0))
	{
		const UInt32 picture = AddShader(material, MATERIAL_BUMP_SHADER, tag, true, white, build) iferr_return;
		// 100 percent corresponds to a height of one document unit.
		m.normalScale = float(GetFloat(material, MATERIAL_BUMP_STRENGTH, 0.2));
		build.Link(SPK_PIN_BUMP, picture) iferr_return;
	}
	return TranslateDisplacement(material, tag, build);
}

maxon::Result<void> MaterialSync::TranslateDisplacement(BaseMaterial* material, const TextureTag* tag, MaterialBuild& build)
{
	iferr_scope;
	GeData link;
	if (!GetInt(material, MATERIAL_USE_DISPLACEMENT, 0) || !GetData(material, MATERIAL_DISPLACEMENT_SHADER, link))
		return maxon::OK;
	BaseShader* shader = static_cast<BaseShader*>(link.GetLink(_doc, Xbase));
	if (!shader)
		return maxon::OK;
	Displacement& target = build.displacement;
	spkDisplacement& d = target.values;
	d.height3d = float(GetFloat(material, MATERIAL_DISPLACEMENT_HEIGHT, 5.0) * GetFloat(material, MATERIAL_DISPLACEMENT_STRENGTH, 1.0));
	if (GetInt(material, MATERIAL_DISPLACEMENT_TYPE, MATERIAL_DISPLACEMENT_TYPE_CENTEREDINTENSITY) == MATERIAL_DISPLACEMENT_TYPE_CENTEREDINTENSITY)
	{
		// Half grey stays, white and black move by the full height.
		d.height3d *= 2.0f;
		d.midLevel = 0.5f;
	}
	// Without sub-polygon displacement Cinema 4D moves only the points that are there.
	d.levelOfDetail = GetInt(material, MATERIAL_DISPLACEMENT_SUBPOLY, 0) ? 1024 : 0;
	d.scale[0] = d.scale[1] = 1.0f;
	if (tag)
	{
		auto inverse = [](Float v) { return Abs(v) > 1e-9 ? 1.0 / v : 1.0; };
		const Float sx = inverse(GetFloat(tag, TEXTURETAG_LENGTHX, 1.0)), sy = inverse(GetFloat(tag, TEXTURETAG_LENGTHY, 1.0));
		d.scale[0] = float(sx);
		d.scale[1] = float(sy);
		d.offset[0] = float((0.5 - GetFloat(tag, TEXTURETAG_OFFSETX, 0.0)) * sx - 0.5);
		d.offset[1] = float((0.5 - GetFloat(tag, TEXTURETAG_OFFSETY, 0.0)) * sy - 0.5);
	}
	return LoadShaderHeights(shader, target);
}

maxon::Result<void> MaterialSync::LoadShaderHeights(BaseShader* shader, Displacement& target)
{
	iferr_scope;
	if (shader->IsInstanceOf(Xbitmap))
		return LoadHeights(GetFilename(shader, BITMAPSHADER_FILENAME), target);
	// The height field must resolve the mesh even when an ordinary colour bake would be smaller.
	const Int32 size = Int32(maxon::ClampValue(target.values.levelOfDetail, UInt32(kBakeSize), UInt32(4096)));
	UInt64 key = Combine(HashBytes(&shader, SIZEOF(shader), 23), UInt64(size));
	key = Combine(key, UInt64(shader->GetDirty(DIRTYFLAGS::ALL)));
	key = Combine(key, UInt64(shader->GetHDirty(HDIRTYFLAGS::ALL)));
	if (FindHeights(key, target))
		return maxon::OK;
	maxon::BaseArray<float> pixels;
	const Bool sampled = SampleShader(shader, true, size, pixels, true) iferr_return;
	if (!sampled)
		return maxon::OK;
	if (!_engine)
	{
		const UInt32 id = RecordBaked(pixels, true, size) iferr_return;
		target.picture = _recorded[id].name;
		target.key = 1;
		return maxon::OK;
	}
	return StoreHeights(key, std::move(pixels), size, size, target);
}

UInt64 MaterialSync::GetStamp(BaseMaterial* material) const
{
	UInt64 stamp = Combine(UInt64(material->GetDirty(DIRTYFLAGS::ALL)), UInt64(material->GetHDirty(HDIRTYFLAGS::ALL)));
	stamp = Combine(stamp, GetNodeStamp(material));
	// Shaders may be animated.
	const Float time = _doc->GetTime().Get();
	stamp = HashBytes(&time, SIZEOF(time), stamp);
	stamp = HashBytes(&_colors.linearToRender, SIZEOF(_colors.linearToRender), stamp);
	return Combine(stamp, UInt64(_colors.ocio ? 1 : 0));
}

void MaterialSync::MarkUsed(const MaterialBuild& build)
{
	auto marks = [this](UInt32 id) {
		if (id == SPK_NONE)
			return;
		for (auto& entry : _textures)
			if (entry.GetValue().id == id)
				entry.GetValue().used = true;
	};
	const spkMaterial& m = build.values;
	for (UInt32 id : { m.baseColorTexture, m.roughnessTexture, m.normalTexture, m.opacityTexture, m.emissionTexture, m.coatNormalTexture, m.diffuseRamp, m.specularRamp })
		marks(id);
	for (const spkNode& node : build.nodes)
		if (node.type == SPK_NODE_IMAGE || node.type == SPK_NODE_TRIPLANAR || node.type == SPK_NODE_OSL)
			marks(node.texture);
	if (build.displacement.IsUsed())
		for (auto& entry : _heights)
			if (entry.GetValue()->pixels->GetFirst() == build.displacement.values.pixels)
				entry.GetValue()->used = true;
}

maxon::Result<UInt32> MaterialSync::Get(BaseMaterial* material, const TextureTag* tag)
{
	iferr_scope;
	if (!material)
		return UInt32(0);
	// Placement is part of the translation, so tags with equal placement share a material.
	const Float placement[] = { tag ? GetFloat(tag, TEXTURETAG_OFFSETX, 0.0) : 0.0, tag ? GetFloat(tag, TEXTURETAG_OFFSETY, 0.0) : 0.0,
		tag ? GetFloat(tag, TEXTURETAG_LENGTHX, 1.0) : 1.0, tag ? GetFloat(tag, TEXTURETAG_LENGTHY, 1.0) : 1.0,
		Float(tag ? GetInt(tag, TEXTURETAG_PROJECTION, TEXTURETAG_PROJECTION_UVW) : TEXTURETAG_PROJECTION_UVW) };
	UInt64 key = HashBytes(&material, SIZEOF(material));
	key = HashBytes(placement, SIZEOF(placement), key);
	const Float emitter = IsOctaneMaterial(material) ? GetOctaneEmitterArea(material, tag) : 0.0;
	if (emitter > 0.0)
		key = HashBytes(&emitter, SIZEOF(emitter), key);
	if (const auto* known = _known.Find(key))
		return known->GetValue();

	const Bool remembers = _engine && !_keepFiles;
	const UInt64 stamp = remembers ? GetStamp(material) : 0;
	if (remembers)
		if (auto* earlier = _translations.Find(key))
		{
			Translation& t = *earlier->GetValue();
			if (t.stamp == stamp || _held)
			{
				t.used = true;
				MarkUsed(t.build);
				MaterialBuild copy;
				copy.CopyFrom(t.build) iferr_return;
				const UInt32 index = AddBuild(std::move(copy)) iferr_return;
				_sources[index] = material;
				_known.Insert(key, index) iferr_return;
				return index;
			}
		}

	MaterialBuild build;
	const Bool fromNodes = TranslateNodeMaterial(material, *this, _colors, build) iferr_return;
	if (!fromNodes)
	{
		if (material->IsInstanceOf(Mmaterial))
		{
			TranslateStandard(material, tag, build) iferr_return;
		}
		else if (IsOctaneMaterial(material))
		{
			TranslateOctaneMaterial(material, tag, *this, _colors, build) iferr_return;
		}
		else
			StorePositive(_colors.ToLinear(material->GetAverageColor(CHANNEL_COLOR)), 1.0, build.values.baseColor);
	}
	_translations.Erase(key) iferr_return;
	// Mixes refer to other entries of this one list, so they cannot be kept.
	if (remembers && build.values.mixFirst == SPK_NONE && build.values.mixSecond == SPK_NONE)
	{
		auto translation = NewObj(Translation) iferr_return;
		translation->stamp = stamp;
		translation->build.CopyFrom(build) iferr_return;
		_translations.Insert(key, std::move(translation)) iferr_return;
	}
	const UInt32 index = AddBuild(std::move(build)) iferr_return;
	_sources[index] = material;
	_known.Insert(key, index) iferr_return;
	return index;
}

maxon::Result<UInt32> MaterialSync::GetHair(BaseMaterial* material)
{
	iferr_scope;
	if (!material || !material->IsInstanceOf(Mhair))
		return Get(material, nullptr);
	const UInt64 key = HashBytes(&material, SIZEOF(material), 17);
	if (const auto* known = _known.Find(key))
		return known->GetValue();
	MaterialBuild build;
	build.values.roughness = 0.35f;
	StorePositive(_colors.ToLinear(material->GetAverageColor(CHANNEL_COLOR)), 1.0, build.values.baseColor);
	// The colour ramp runs from the root to the tip.
	GeData data;
	if (GetData(material, HAIRMATERIAL_COLOR_GRADIENT, data) && data.GetType() == CUSTOMDATATYPE_GRADIENT)
	{
		if (const Gradient* gradient = data.GetCustomDataType<Gradient>())
		{
			InitRenderStruct init(_doc);
			const maxon::GradientRenderData ramps = gradient->PrepareRenderData(init) iferr_return;
			const UInt32 strand = build.Add(SPK_NODE_W_COORDINATE) iferr_return;
			const UInt32 ramp = build.Add(SPK_NODE_GRADIENT) iferr_return;
			for (Int32 i = 0; i < 16; ++i)
			{
				const Float x = Float(i) / 15.0;
				Vector c = ramps.CalcGradientPixel(x).GetVector();
				if (_colors.ocio)
					c = _colors.renderToLinear * c;
				const float stop[4] = { float(x), float(maxon::Max(c.x, 0.0)), float(maxon::Max(c.y, 0.0)), float(maxon::Max(c.z, 0.0)) };
				for (float v : stop)
				{
					build.stops[ramp].Append(v) iferr_return;
				}
			}
			build.nodes[ramp].stopCount = 16;
			build.Connect(strand, ramp, 0);
			build.Link(SPK_PIN_BASE_COLOR, ramp) iferr_return;
		}
	}
	const UInt32 index = AddBuild(std::move(build)) iferr_return;
	_sources[index] = material;
	_known.Insert(key, index) iferr_return;
	return index;
}

maxon::Result<Bool> MaterialSync::Commit()
{
	iferr_scope;
	UInt64 hash = UInt64(_builds.GetCount());
	for (const MaterialBuild& build : _builds)
		hash = Combine(hash, build.GetHash());
	if (hash == _sentHash)
		return false;
	maxon::BaseArray<spkMaterial> materials;
	for (MaterialBuild& build : _builds)
	{
		build.values.graph = build.GetGraph();
		materials.Append(build.values) iferr_return;
	}
	Check(spkSetMaterials(_engine, materials.GetFirst(), UInt32(materials.GetCount()))) iferr_return;
	_sentHash = hash;
	return true;
}

maxon::Result<void> MaterialSync::ReleaseUnused()
{
	iferr_scope;
	maxon::BaseArray<UInt64> unused;
	for (const auto& entry : _textures)
	{
		if (!entry.GetValue().used)
		{
			unused.Append(entry.GetKey()) iferr_return;
		}
	}
	for (const UInt64& key : unused)
	{
		// Lights and the camera may still hold on to a texture until their next update.
		const UInt32 id = _textures.Find(key)->GetValue().id;
		if (id == SPK_NONE || spkDestroyTexture(_engine, id) == SPK_OK)
		{
			_textures.Erase(key) iferr_return;
		}
	}
	unused.Flush();
	for (const auto& entry : _heights)
	{
		if (!entry.GetValue()->used)
		{
			unused.Append(entry.GetKey()) iferr_return;
		}
	}
	for (const UInt64& key : unused)
	{
		_heights.Erase(key) iferr_return;
	}
	unused.Flush();
	for (const auto& entry : _translations)
	{
		if (!entry.GetValue()->used)
		{
			unused.Append(entry.GetKey()) iferr_return;
		}
	}
	for (const UInt64& key : unused)
	{
		_translations.Erase(key) iferr_return;
	}
	return maxon::OK;
}

} // namespace spektra
