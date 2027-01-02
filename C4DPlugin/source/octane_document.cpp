#include "octane_document.h"

#include <cmath>

#include "customgui_gradient.h"
#include "ttexture.h"
#include "xbitmap.h"

#include "maxon/utilities/gfx_image_functions_color_conversions.h"

namespace spektra
{

Filename OctaneFrameName(Filename name, Int32 frame, Int32 padding)
{
	// The last number of the name counts.
	const String suffix = name.GetSuffix();
	Filename plain = name;
	plain.ClearSuffix();
	const String text = plain.GetFileString();
	Int32 end = Int32(text.GetLength());
	auto digit = [&](Int32 i) { return text[i] >= '0' && text[i] <= '9'; };
	while (end > 0 && !digit(end - 1))
		--end;
	Int32 begin = end;
	while (begin > 0 && digit(begin - 1))
		--begin;
	if (end > begin)
	{
		String number = String::IntToString(frame);
		while (number.GetLength() < maxon::Max(end - begin, padding))
			number = FormatString("0@", number);
		String renamed = text.SubStr(0, begin);
		renamed += number;
		renamed += text.SubStr(end, text.GetLength() - end);
		plain.SetFile(Filename(renamed));
		plain.SetSuffix(suffix);
		name = plain;
	}
	return name;
}

namespace
{

Int32 PictureFrame(const BaseContainer& data, const BaseDocument* doc)
{
	const Int32 first = data.GetInt32(2000), last = data.GetInt32(2001);
	const Int64 count = Int64(last) - first + 1;
	if (count <= 1)
		return first;
	const Int32 fps = doc->GetFps(), timing = data.GetInt32(2004);
	const Float rate = data.GetType(2002) == DA_REAL ? data.GetFloat(2002) : data.GetInt32(2002, fps);
	const BaseTime now = doc->GetTime();
	Int64 offset = now.GetFrame(fps);
	if (timing == 1)
		offset = Int64(std::floor(now.Get() * (rate > 0 ? rate : fps)));
	else if (timing == 2)
	{
		auto frame = [&](Int32 id) { return data.GetType(id) == DA_TIME ? data.GetTime(id).GetFrame(fps) : data.GetInt32(id); };
		const Int32 start = frame(2006), end = frame(2007);
		if (end > start)
			offset = Int64(std::floor((offset - start) * Float(count - 1) / (Int64(end) - start)));
	}
	if (offset <= 0)
		return first;
	const Int32 mode = data.GetInt32(2005), loops = data.GetInt32(2003);
	const Int64 period = mode == 2 ? 2 * (count - 1) : count;
	if (!mode)
		return offset < count ? Int32(first + offset) : last;
	if (loops > 0 && offset / period >= loops)
		return mode == 2 ? first : last;
	offset %= period;
	return Int32(first + (offset >= count ? period - offset : offset));
}


// Plugin ids of the parts of Octane, as they appear in documents.
enum : Int32
{
	OCT_MATERIAL = 1029501, OCT_MIX_MATERIAL = 1029622, OCT_PORTAL = 1029623, OCT_COMPOSITE = 1040075, OCT_LAYERED = 1052933, OCT_LAYER = 1052932, OCT_CLIPPING = 1056989, OCT_SHADOW_CATCHER = 1057003,
	OCT_STANDARD_SURFACE = 1058763, OCT_HAIR = 1054119,
	OCT_MIX = 1029505, OCT_CLAMP = 1029511, OCT_INVERT = 1029514, OCT_ADD = 1038877, OCT_SUBTRACT = 1038878, OCT_TRIPLANAR = 1038882,
	OCT_INSTANCE_HIGHLIGHT = 1060155,
	OCT_CUSTOM_PATTERN = 1057007,
	OCT_C4D_NOISE = 1058853,
	OCT_COSINE_MIX = 1029515,
	OCT_RAY_SWITCH = 1056193,
	OCT_CHANNEL_PICK = 1056190,
	OCT_CHANNEL_MERGE = 1056189,
	OCT_CHANNEL_INVERT = 1056191,
	OCT_CURVATURE = 1057004,
	OCT_SINE_WAVE = 1029520,
	OCT_IMAGE_ADJUSTMENT = 1059770,
	OCT_RIDGED_FRACTAL = 1029518,
	OCT_CHECKS = 1029517,
	OCT_SIDE = 1034143,
	OCT_W_COORDINATE = 1038090,
	OCT_INSTANCE_RANGE = 1039376, OCT_INSTANCE_COLOR = 1039377, OCT_RANDOM_COLOR = 1032069, OCT_TURBULENCE = 1029522,
	OCT_FALLOFF = 1029503, OCT_RGB = 1029504, OCT_FLOAT = 1029506, OCT_IMAGE = 1029508, OCT_IMAGE_TILES = 1051204, OCT_SCATTERING = 1029509, OCT_COLOR_CORRECTION = 1029512, OCT_GRADIENT = 1029513,
	OCT_MULTIPLY = 1029516, OCT_MARBLE = 1029523, OCT_BLACK_BODY = 1029641, OCT_TEXTURE_EMISSION = 1029642, OCT_DIRT = 1029975, OCT_TRANSFORM = 1030961,
	OCT_PROJECTION = 1031460, OCT_DISPLACEMENT = 1031901, OCT_NOISE = 1033698,
	OCT_ABSORPTION = 1029510, OCT_RANDOM_WALK = 1054109, OCT_VOLUME_MEDIUM = 1036940, OCT_STANDARD_VOLUME = 1058798, OCT_VOLUME = 1035792,
	OCT_OBJECT_TAG = 1029603, OCT_RENDERER = 1029525, OCT_CAMERA_TAG = 1029524, OCT_LIGHT_TAG = 1029526, OCT_SKY_TAG = 1029643, OCT_DAYLIGHT_TAG = 1029754
};

// Parameters of materials come as a colour, a number, a texture and the share of the texture, and can be switched off.
struct Channel
{
	Int32 color, number, texture, use;
};
constexpr Int32 kType = 2509, kDiffuse = 2510, kGlossy = 2511, kSpecular = 2513, kMetallic = 2514, kToon = 2515, kUniversal = 2516,
	kFilmIndex = 2538, kIndex = 2551, kDispersion = 2552, kEmission = 2557, kDisplacement = 2580, kMedium = 2560,
	kUseEmission = 2575, kUseMedium = 2576, kUseDisplacement = 2578;
// A share without a colour of its own, given by a number or a texture.
struct Share
{
	Int32 number, texture;
};
constexpr Channel kDiffuseChannel = { 2515, 2518, 2517, 2563 }, kSpecularChannel = { 2522, 2523, 2524, 2564 }, kRoughnessChannel = { 2531, 2532, 2533, 2565 },
	kFilmChannel = { 2536, 2537, 2535, 2567 }, kBumpChannel = { 2540, 2541, 2539, 2569 }, kNormalChannel = { 2543, 2544, 2542, 2570 },
	kOpacityChannel = { 2546, 2547, 2545, 2571 }, kTransmissionChannel = { 2554, 2556, 2555, 2574 };

// Films by their numbers in Octane, from 99, 201 and 301 on. The documents hold 5000 more. The engine has only one of
// the digital cameras of the last group; the others use the film that came closest in pictures.
constexpr UChar kFilms99[] = { 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 5, 4, 6, 7, 8 };
constexpr UChar kFilms201[] = { 1, 2, 3, 39, 40, 44, 45, 46, 47, 50, 49, 48, 28, 30, 31, 32, 33, 34, 29, 41, 42, 43 };
// The measured curves of the DSC-S315 come in the opposite order: what finished pictures show of the first and the third
// resembles the last and the fourth of the database.
constexpr UChar kFilms301[] = { 35, 36, 37, 38, 51, 52, 34, 53, 54, 55, 56 };

UInt32 GetFilm(Int32 number)
{
	number -= 5000;
	auto find = [number](const auto& films, Int32 first) -> UInt32 {
		return number >= first && number < first + Int32(SIZEOF(films)) ? films[number - first] : 0;
	};
	return maxon::Max(find(kFilms99, 99), maxon::Max(find(kFilms201, 201), find(kFilms301, 301)));
}

// A black body without a texture turns this share of its power into light; measured. Lamps with a light tag do not lose any.
constexpr Float kEfficiency = 0.045;

// The white of a picture raises a surface by a centimetre, that of a pattern by less; found on finished pictures of
// rock and water.
constexpr Float kBumpHeight = 0.1;

// Perlin, turbulence, circular, chips.
constexpr UInt32 kNoiseTypes[] = { 1, 2, 3, 4 };

Vector Temperature(Float kelvin)
{
	const maxon::Color c = maxon::ColorTemperatureToRGB(maxon::ClampValue(kelvin, 1000.0, 12000.0));
	const Vector v(maxon::Max(c.r, 0.0), maxon::Max(c.g, 0.0), maxon::Max(c.b, 0.0));
	return v / maxon::Max(0.2126 * v.x + 0.7152 * v.y + 0.0722 * v.z, 1e-3);
}

// The colour of the glow around lamps of 2400 to 10200 kelvin on finished pictures is that of a black body.
// Documents from before the choice of a white light take a flat spectrum for white, which makes daylight look blue.
constexpr Int32 kSettings = 1029499;    // what the dialog of Octane holds for the document

Vector BlackBody(Float kelvin, const BaseDocument* doc)
{
	const BaseContainer* settings = doc ? doc->GetDataInstanceRef().GetContainerInstance(kSettings) : nullptr;
	const Int32 kernel = settings ? settings->GetInt32(3001) : 0;
	const Bool daylight = !settings || settings->GetInt32(kernel == 1 ? 3556 : kernel == 3 ? 3368 : kernel == 4 ? 3359 : 3212) == 1;
	const Vector white = daylight ? Vector(1.0) : Vector(0.80, 1.05, 1.10);
	return Temperature(kelvin) * white * 1.2;
}

// The value of a texture where only one fits, such as in a medium. Patterns count as a medium grey.
Vector Average(const BaseShader* shader, const Vector& fallback)
{
	if (!shader)
		return fallback;
	const BaseContainer& data = shader->GetDataInstanceRef();
	return shader->GetType() == OCT_RGB ? data.GetVector(1200) : shader->GetType() == OCT_FLOAT ? Vector(data.GetFloat(1080)) : Vector(0.5);
}

struct LinkedNode
{
	Int32 id;
	BaseList2D* node;
};

class Reader
{
public:
	Reader(MaterialSync& sync, const ColorSpace& colors, const TextureTag* tag, MaterialBuild& build, Int32 depth = 0, Float emitterArea = 0.0)
		: _sync(sync), _colors(colors), _tag(tag), _build(build), _depth(depth), _emitterArea(emitterArea) { }

	maxon::Result<void> Read(BaseMaterial* material)
	{
		iferr_scope;
		const BaseContainer& data = material->GetDataInstanceRef();
		const Int32 type = material->GetType();
		if (_depth > 7)
			return maxon::OK;
		if (type != OCT_LAYERED && type != OCT_MATERIAL && type != OCT_STANDARD_SURFACE)
			return ReadBase(material);

		maxon::BaseArray<BaseShader*> layers;
		BaseMaterial* base = material;
		if (type == OCT_LAYERED)
		{
			base = nullptr;
			maxon::BaseArray<LinkedNode> parts;
			CollectLinks(data, true, parts) iferr_return;
			if (!parts.IsEmpty())
				base = static_cast<BaseMaterial*>(parts[0].node);
			for (Int32 i = 0; i < 12; ++i)
			{
				if (data.GetBool(1280 + i, true))
				{
					CollectLayers(Link(data, 1300 + i), layers, 0) iferr_return;
				}
			}
		}
		else
		{
			CollectLayers(Link(data, type == OCT_MATERIAL ? 2630 : 2593), layers, 0) iferr_return;
		}
		if (layers.IsEmpty())
		{
			if (base == material)
				return ReadBase(material);
			if (base)
				return Reader(_sync, _colors, _tag, _build, _depth + 1, _emitterArea).Read(base);
			return maxon::OK;
		}

		MaterialBuild backing;
		Reader reader(_sync, _colors, _tag, backing, _depth + 1, _emitterArea);
		if (base == material)
		{
			reader.ReadBase(base) iferr_return;
		}
		else if (base)
		{
			reader.Read(base) iferr_return;
		}
		UInt32 below = _sync.AddBuild(std::move(backing)) iferr_return;
		for (Int i = 0; i < layers.GetCount(); ++i)
		{
			const BaseContainer& layer = layers[i]->GetDataInstanceRef();
			const Int32 kind = layer.GetInt32(1191, layer.GetInt32(1190, 1));
			const Bool glass = kind == 16 || kind == 32;
			MaterialBuild top, step;
			Reader surface(_sync, _colors, _tag, top, _depth + 1);
			const Value tint = surface.Read(layer, NOTOK, 2000, 1.0, true) iferr_return;
			surface.Set(SPK_PIN_BASE_COLOR, tint) iferr_return;
			if (glass)
			{
				surface.Set(SPK_PIN_SPECULAR, tint) iferr_return;
				top.values.ior = 1.5f;
			}
			top.values.metallic = kind == 4 ? 1.0f : 0.0f;
			const Value rough = surface.Read(layer, NOTOK, 2003, 0.2, false) iferr_return;
			surface.Set(kind == 8 ? SPK_PIN_SHEEN_ROUGHNESS : SPK_PIN_ROUGHNESS, rough) iferr_return;
			surface.Relief(layer, 2004, 2005, SPK_PIN_BUMP, SPK_PIN_NORMAL) iferr_return;

			MaterialBuild& target = i + 1 == layers.GetCount() ? _build : step;
			target.values.mixFirst = _sync.AddBuild(std::move(top)) iferr_return;
			target.values.mixSecond = below;
			target.values.mixLayer = glass ? SPK_LAYER_SPECULAR : kind == 8 ? SPK_LAYER_SHEEN : SPK_LAYER_OPAQUE;
			Reader blend(_sync, _colors, _tag, target, _depth);
			const Value mask = blend.Read(layer, NOTOK, 2006, 1.0, false) iferr_return;
			blend.Set(SPK_PIN_MIX_AMOUNT, mask) iferr_return;
			if (i + 1 < layers.GetCount())
			{
				below = _sync.AddBuild(std::move(step)) iferr_return;
			}
		}
		return maxon::OK;
	}

	maxon::Result<void> CollectLayers(BaseShader* shader, maxon::BaseArray<BaseShader*>& layers, Int32 depth)
	{
		iferr_scope;
		if (!shader || shader->GetType() != OCT_LAYER || depth >= 8 || layers.GetCount() >= 12)
			return maxon::OK;
		const BaseContainer& data = shader->GetDataInstanceRef();
		const Int32 kind = data.GetInt32(1191, data.GetInt32(1190, 1));
		if (!kind || !data.GetBool(1194, true))
			return maxon::OK;
		if (kind != 2)
		{
			layers.Append(shader) iferr_return;
			return maxon::OK;
		}
		for (Int32 i = 0; i < 8; ++i)
		{
			CollectLayers(Link(data, 2050 + i), layers, depth + 1) iferr_return;
		}
		return maxon::OK;
	}

	maxon::Result<void> ReadBase(BaseMaterial* material)
	{
		iferr_scope;
		const BaseContainer& data = material->GetDataInstanceRef();
		spkMaterial& m = _build.values;
		switch (material->GetType())
		{
			case OCT_MATERIAL: break;
			case OCT_STANDARD_SURFACE: return ReadStandardSurface(data);
			case OCT_HAIR: return ReadHair(data);
			case OCT_MIX_MATERIAL:
			case OCT_COMPOSITE: return ReadStack(data, material->GetType() == OCT_MIX_MATERIAL);
			case OCT_PORTAL: m.kind = SPK_KIND_PORTAL; return maxon::OK;
			case OCT_SHADOW_CATCHER: m.kind = SPK_KIND_SHADOW_CATCHER; return maxon::OK;
			case OCT_CLIPPING:
			{
				m.kind = SPK_KIND_CLIPPING;
				maxon::BaseArray<LinkedNode> parts;
				CollectLinks(data, true, parts) iferr_return;
				if (!parts.IsEmpty())
				{
					m.mixFirst = AddChild(static_cast<BaseMaterial*>(parts[0].node)) iferr_return;
				}
				return maxon::OK;
			}
			default: return maxon::OK;
		}
		const Int32 type = data.GetInt32(kType, kDiffuse);
		const Bool glass = type == kSpecular, matte = type == kDiffuse, universal = type == kUniversal;
		// An index of one switches Fresnel off: a mirror in the specular colour, the usual way to chrome.
		const Bool mirror = type == kGlossy && data.GetFloat(kIndex, 1.3) < 1.001, metal = type == kMetallic || mirror;
		m.ior = float(maxon::Max(data.GetFloat(kIndex, 1.5), 1.0));
		if (glass)
		{
			Pin(data, kTransmissionChannel, SPK_PIN_BASE_COLOR, true, 1.0) iferr_return;
			m.transmission = 1.0f;
			m.flags |= SPK_MATERIAL_TINT;
			if (data.GetBool(2562) && data.GetBool(2577, true))
				m.flags |= SPK_MATERIAL_FAKE_SHADOWS;
			m.dispersion = float(maxon::Max(data.GetFloat(kDispersion), 0.0));
		}
		else if (metal)
		{
			// All light is reflected in the specular colour.
			Pin(data, kSpecularChannel, SPK_PIN_BASE_COLOR, true, 1.0) iferr_return;
			m.metallic = 1.0f;
		}
		else
		{
			Pin(data, kDiffuseChannel, SPK_PIN_BASE_COLOR, true, 0.0) iferr_return;
		}
		m.flags |= SPK_MATERIAL_CLEAR_GRAZING;
		if (type == kToon)
		{
			m.kind = SPK_KIND_TOON;
			m.toonLights = 1;
		}
		if (matte)
		{
			m.specular[0] = m.specular[1] = m.specular[2] = 0.0f;
			m.roughness = 1.0f;
		}
		else
		{
			if (universal)
			{
				// Here the number and the picture of the specular channel mean how metallic it is.
				if (!data.GetBool(kSpecularChannel.use, true))
					m.metallic = 0.0f;
				else if (BaseShader* shader = Link(data, kSpecularChannel.texture))
				{
					const UInt32 node = Texture(shader, true, 0) iferr_return;
					_build.Link(SPK_PIN_METALLIC, node) iferr_return;
				}
				else
					m.metallic = float(maxon::Clamp01(data.GetFloat(kSpecularChannel.number, 1.0)));
				// Specular, diffuse, thin wall, thin wall with a diffuse interior.
				const Int32 through = data.GetInt32(2632);
				if (through % 2 == 1)
				{
					Transmit(data) iferr_return;
				}
				else
				{
					Pin(data, kTransmissionChannel, SPK_PIN_TRANSMISSION, false, 0.0) iferr_return;
				}
				if (through >= 2)
					m.flags |= SPK_MATERIAL_THIN_WALL;
				if (data.GetBool(2614, true))
				{
					Mix(data, { 2620, 2615 }, SPK_PIN_COAT, 0.0) iferr_return;
					Mix(data, { 2616, 2621 }, SPK_PIN_COAT_ROUGHNESS, 0.0) iferr_return;
					Mix(data, { 2617, 2650 }, SPK_PIN_COAT_IOR, 1.5) iferr_return;
					Relief(data, 2622, 2623, SPK_PIN_COAT_BUMP, SPK_PIN_COAT_NORMAL) iferr_return;
				}
			}
			else if (!metal)
			{
				Pin(data, kSpecularChannel, SPK_PIN_SPECULAR, true, 1.0) iferr_return;
			}
			Pin(data, kRoughnessChannel, SPK_PIN_ROUGHNESS, false, 0.0) iferr_return;
			Pin(data, kFilmChannel, SPK_PIN_FILM_THICKNESS, false, 0.0) iferr_return;
			m.filmIor = float(maxon::Max(data.GetFloat(kFilmIndex, 1.45), 1.0));
			if (data.GetBool(2597, true))
			{
				Mix(data, { 2590, 2647 }, SPK_PIN_ANISOTROPY, 0.0) iferr_return;
				Mix(data, { NOTOK, 2591 }, SPK_PIN_ROTATION, 0.0) iferr_return;
				RoundLobe();
			}
			if (!glass && data.GetBool(2604, true))
			{
				Mix(data, { 2624, 2605 }, SPK_PIN_SHEEN, 0.0) iferr_return;
				Mix(data, { 2611, 2625 }, SPK_PIN_SHEEN_ROUGHNESS, 0.2) iferr_return;
			}
			// One index for every colour instead of a colour.
			if (!mirror && (metal || m.metallic > 0.0f) && data.GetInt32(2606) == 2)
			{
				auto reflectance = [&](Int32 index) {
					const Float n = data.GetFloat(index), k = data.GetFloat(index + 1);
					return ((n - 1.0) * (n - 1.0) + k * k) / maxon::Max((n + 1.0) * (n + 1.0) + k * k, 1e-9);
				};
				Unlink(SPK_PIN_BASE_COLOR);
				StorePositive(Vector(reflectance(2588), reflectance(2607), reflectance(2609)), 1.0, m.baseColor);
			}
		}
		if (glass && data.GetBool(2628))
			m.flags |= SPK_MATERIAL_THIN_WALL;
		Pin(data, kOpacityChannel, SPK_PIN_OPACITY, false, 1.0) iferr_return;
		Relief(data, data.GetBool(kBumpChannel.use, true) ? kBumpChannel.texture : NOTOK, data.GetBool(kNormalChannel.use, true) ? kNormalChannel.texture : NOTOK,
			SPK_PIN_BUMP, SPK_PIN_NORMAL) iferr_return;
		if (matte)
		{
			Transmit(data) iferr_return;
		}
		Medium(data) iferr_return;
		if (BaseShader* emission = data.GetBool(kUseEmission, true) ? Link(data, kEmission) : nullptr)
		{
			Emission(emission) iferr_return;
		}
		if (BaseShader* displacement = data.GetBool(kUseDisplacement, true) ? Link(data, kDisplacement) : nullptr)
		{
			Displace(displacement) iferr_return;
		}
		return maxon::OK;
	}

private:
	// Relief needs a texture to mean anything.
	maxon::Result<void> Relief(const BaseContainer& data, Int32 bump, Int32 direction, spkPin bumpPin, spkPin normalPin)
	{
		iferr_scope;
		for (const auto& relief : { maxon::Pair<Int32, spkPin>(bump, bumpPin), maxon::Pair<Int32, spkPin>(direction, normalPin) })
			if (BaseShader* shader = relief.first != NOTOK ? Link(data, relief.first) : nullptr)
			{
				const Bool normal = relief.second == normalPin;
				_plain = normal;
				_relief = !normal;
				UInt32 node = Texture(shader, true, 0) iferr_return;
				_plain = _relief = false;
				const Float strength = normal && shader->GetType() == OCT_IMAGE ? maxon::ClampValue(shader->GetDataInstanceRef().GetFloat(1109, 1.0), 0.0, 1.0) : 1.0;
				if (strength < 1.0)
				{
					// Not in the scale of the material, which a bump map would share.
					const UInt32 weak = _build.Add(SPK_NODE_MIX) iferr_return;
					_build.SetInput(weak, 0, strength);
					_build.SetInput(weak, 1, Vector(0.5, 0.5, 1.0));
					_build.Connect(node, weak, 2);
					node = weak;
				}
				if (!normal && shader->GetType() != OCT_IMAGE && shader->GetType() != Xbitmap)
				{
					const UInt32 flat = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
					_build.Connect(node, flat, 0);
					_build.SetInput(flat, 1, kBumpHeight);
					node = flat;
				}
				_build.Link(relief.second, node) iferr_return;
			}
		return maxon::OK;
	}

	// The lobe that matches Octane's reflections is round and cannot be stretched.
	void RoundLobe()
	{
		if (_build.values.anisotropy != 0.0f || _build.HasLink(SPK_PIN_ANISOTROPY))
			_build.values.flags &= ~SPK_MATERIAL_CLEAR_GRAZING;
	}

	void Unlink(spkPin pin)
	{
		for (Int i = _build.links.GetCount() - 1; i >= 0; --i)
			if (_build.links[i].pin == pin)
				_build.links.Erase(i) iferr_ignore("removing never fails"_s);
	}

	// What a parameter is: a number of the material, a constant node, or a texture.
	struct Value
	{
		Vector constant;
		UInt32 node = SPK_NONE;
	};
	maxon::Result<Value> Read(const BaseContainer& data, Int32 number, Int32 texture, Float fallback, Bool color)
	{
		iferr_scope;
		Value value;
		if (BaseShader* shader = texture != NOTOK ? Link(data, texture) : nullptr)
		{
			const BaseContainer& d = shader->GetDataInstanceRef();
			if (shader->GetType() == OCT_RGB)
				value.constant = Linear(d.GetVector(1200));
			else if (shader->GetType() == OCT_FLOAT)
				value.constant = Vector(d.GetFloat(1080));
			else
			{
				value.node = Texture(shader, !color, 0) iferr_return;
			}
			return value;
		}
		// Some shares are numbers although their textures are colours.
		value.constant = number == NOTOK ? Vector(fallback) : data.GetType(number) == DA_VECTOR ? Linear(data.GetVector(number)) : Vector(data.GetFloat(number, fallback));
		return value;
	}

	maxon::Result<Value> Times(const Value& a, const Value& b)
	{
		iferr_scope;
		Value value;
		if (a.node == SPK_NONE && b.node == SPK_NONE)
		{
			value.constant = Vector(a.constant.x * b.constant.x, a.constant.y * b.constant.y, a.constant.z * b.constant.z);
			return value;
		}
		const Bool first = a.node != SPK_NONE;
		if (!(first && b.node != SPK_NONE) && (first ? b : a).constant == Vector(1.0))
			return first ? a : b;
		value.node = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
		Int32 input = 0;
		for (const Value* v : { &a, &b })
		{
			if (v->node != SPK_NONE)
				_build.Connect(v->node, value.node, input);
			else
				_build.SetInput(value.node, input, v->constant);
			++input;
		}
		return value;
	}

	maxon::Result<void> Set(spkPin pin, const Value& value)
	{
		if (value.node != SPK_NONE)
			return _build.Link(pin, value.node);
		spkMaterial& m = _build.values;
		const Float number = value.constant.GetAverage();
		switch (pin)
		{
			case SPK_PIN_BASE_COLOR: StorePositive(value.constant, 1.0, m.baseColor); break;
			case SPK_PIN_SPECULAR: StorePositive(value.constant, 1.0, m.specular); break;
			case SPK_PIN_SHEEN: StorePositive(value.constant, 1.0, m.sheen); break;
			case SPK_PIN_COAT_COLOR: StorePositive(value.constant, 1.0, m.coatColor); break;
			case SPK_PIN_TRANSMISSION_COLOR: StorePositive(value.constant, 1.0, m.transmissionColor); break;
			case SPK_PIN_EMISSION: StorePositive(value.constant, 1.0, m.emission); break;
			case SPK_PIN_MIX_AMOUNT: m.mixAmount = float(maxon::Clamp01(number)); break;
			case SPK_PIN_METALLIC: m.metallic = float(maxon::Clamp01(number)); break;
			case SPK_PIN_ROUGHNESS: m.roughness = float(maxon::Clamp01(number)); break;
			case SPK_PIN_ANISOTROPY: m.anisotropy = float(maxon::ClampValue(number, -1.0, 1.0)); break;
			case SPK_PIN_ROTATION: m.rotation = float(number * PI2); break;
			case SPK_PIN_IOR: m.ior = float(maxon::Max(number, 1.0001)); break;
			case SPK_PIN_TRANSMISSION: m.transmission = float(maxon::Clamp01(number)); break;
			case SPK_PIN_COAT: m.coat = float(maxon::Clamp01(number)); break;
			case SPK_PIN_COAT_ROUGHNESS: m.coatRoughness = float(maxon::Clamp01(number)); break;
			case SPK_PIN_COAT_IOR: m.coatIor = float(maxon::Max(number, 1.0001)); break;
			case SPK_PIN_SHEEN_ROUGHNESS: m.sheenRoughness = float(maxon::Clamp01(number)); break;
			case SPK_PIN_FILM_THICKNESS: m.filmThickness = float(maxon::Max(number, 0.0)); break;
			case SPK_PIN_OPACITY: m.opacity = float(maxon::Clamp01(number)); break;
			case SPK_PIN_MELANIN: m.melanin = float(maxon::Clamp01(number)); break;
			case SPK_PIN_PHEOMELANIN: m.pheomelanin = float(maxon::Clamp01(number)); break;
			case SPK_PIN_AZIMUTHAL_ROUGHNESS: m.azimuthalRoughness = float(maxon::Clamp01(number)); break;
			case SPK_PIN_CUTICLE_TILT: m.cuticleTilt = float(number); break;
			default: break;
		}
		return maxon::OK;
	}

	maxon::Result<void> Mix(const BaseContainer& data, const Share& share, spkPin pin, Float fallback, Bool color = false)
	{
		iferr_scope;
		const Value value = Read(data, share.number, share.texture, fallback, color || pin == SPK_PIN_SHEEN) iferr_return;
		return Set(pin, value);
	}

	// Octane's Standard Surface follows that of Autodesk, and so does the universal surface of the engine.
	maxon::Result<void> ReadStandardSurface(const BaseContainer& data)
	{
		iferr_scope;
		spkMaterial& m = _build.values;
		m.flags |= SPK_MATERIAL_CLEAR_GRAZING;
		auto weighted = [&](spkPin pin, Int32 use, const Share& color, const Share& weight, Float fallback) -> maxon::Result<void> {
			iferr_scope;
			if (!data.GetBool(use, true))
				return Set(pin, Value());
			const Value tint = ReadColor(data, color) iferr_return;
			const Value amount = Read(data, weight.number, weight.texture, fallback, false) iferr_return;
			const Value both = Times(tint, amount) iferr_return;
			return Set(pin, both);
		};
		weighted(SPK_PIN_BASE_COLOR, 2615, { 2517, 2518 }, { 2515, 2516 }, 1.0) iferr_return;
		weighted(SPK_PIN_SPECULAR, 2616, { 2525, 2526 }, { 2523, 2524 }, 1.0) iferr_return;
		weighted(SPK_PIN_SHEEN, 2618, { 2573, 2574 }, { 2571, 2572 }, 0.0) iferr_return;
		Mix(data, { 2521, 2522 }, SPK_PIN_METALLIC, 0.0) iferr_return;
		Mix(data, { 2527, 2528 }, SPK_PIN_ROUGHNESS, 0.2) iferr_return;
		Mix(data, { 2529, 2530 }, SPK_PIN_IOR, 1.5) iferr_return;
		Mix(data, { 2531, 2532 }, SPK_PIN_ANISOTROPY, 0.0) iferr_return;
		Mix(data, { 2533, 2534 }, SPK_PIN_ROTATION, 0.0) iferr_return;
		RoundLobe();
		Mix(data, { 2575, 2576 }, SPK_PIN_SHEEN_ROUGHNESS, 0.3) iferr_return;
		if (data.GetBool(2622, true))
		{
			Mix(data, { 2535, 2536 }, SPK_PIN_TRANSMISSION, 0.0) iferr_return;
			// Without a depth the colour belongs to the surface.
			const Float depth = maxon::Max(data.GetFloat(2539), 0.0) * 100.0;
			if (depth > 0.0)
			{
				m.transmissionDepth = float(depth);
				Mix(data, { 2537, 2538 }, SPK_PIN_TRANSMISSION_COLOR, 1.0, true) iferr_return;
			}
			else if (!_build.HasLink(SPK_PIN_TRANSMISSION) && m.transmission > 0.999f)
			{
				Unlink(SPK_PIN_BASE_COLOR);
				Mix(data, { 2537, 2538 }, SPK_PIN_BASE_COLOR, 1.0, true) iferr_return;
				m.flags |= SPK_MATERIAL_TINT;
			}
			const Float abbe = data.GetFloat(2544);
			if (abbe > 0.0)
				m.dispersion = spkDispersionFromAbbe(m.ior, float(abbe));
		}
		if (data.GetBool(2619, true))
		{
			const Value share = Read(data, 2549, 2550, 0.0, false) iferr_return;
			const Float weight = share.node != SPK_NONE ? 1.0 : share.constant.GetAverage();
			if (weight > 0.0 && m.transmission <= 0.0f && !_build.HasLink(SPK_PIN_TRANSMISSION))
			{
				// Light enters and wanders about inside. The radii are metres times the scale.
				const Value color = ReadColor(data, { 2551, 2552 }) iferr_return;
				const Value radius = ReadColor(data, { 2553, 2554 }) iferr_return;
				const Float scale = maxon::Max(data.GetFloat(2555, 1.0), 0.0) * 100.0;
				Set(SPK_PIN_TRANSMISSION, share) iferr_return;
				m.flags |= SPK_MATERIAL_SCATTER;
				// The colour is what comes back after many turns. What one turn leaves follows from the fit of Kulla and Conty (2017).
				if (color.node != SPK_NONE)
				{
					// Roughly the same as a power of the complement.
					const UInt32 rest = _build.Add(SPK_NODE_INVERT) iferr_return;
					_build.Connect(color.node, rest, 0);
					const UInt32 power = Correct(rest, 1.0, 5.0, 1.0, false) iferr_return;
					const UInt32 albedo = _build.Add(SPK_NODE_INVERT) iferr_return;
					_build.Connect(power, albedo, 0);
					_build.Link(SPK_PIN_MEDIUM_ALBEDO, albedo) iferr_return;
				}
				else
					for (Int32 k = 0; k < 3; ++k)
					{
						// The surface throws part of the light back inside, which the fit does not know.
						const Float n = maxon::ClampValue(Float(m.ior), 1.0, 3.0), inside = n > 1.001 ? 0.6681 + 0.0636 * n + 0.7099 / n - 1.4399 / (n * n) : 0.0;
						const Float through = n * n * (1.0 - inside) * (1.0 - inside), c = maxon::Clamp01(color.constant[k]);
						const Float a = maxon::Clamp01(c / maxon::Max(through + inside * c, 1e-3));
						m.mediumAlbedo[k] = float(1.0 - Exp(-5.09406 * a + 2.61188 * a * a - 4.31805 * a * a * a));
					}
				const Vector r = (radius.node != SPK_NONE ? Vector(1.0) : radius.constant) * scale;
				for (Int32 k = 0; k < 3; ++k)
					m.mediumRadius[k] = float(maxon::Max(r[k], 1e-4));
				if (radius.node != SPK_NONE)
				{
					_build.Link(SPK_PIN_MEDIUM_RADIUS, radius.node) iferr_return;
				}
				m.mediumAnisotropy = float(maxon::ClampValue(data.GetFloat(2556), -0.95, 0.95));
			}
		}
		if (data.GetBool(2617, true))
		{
			Mix(data, { 2557, 2558 }, SPK_PIN_COAT, 0.0) iferr_return;
			Mix(data, { 2559, 2560 }, SPK_PIN_COAT_COLOR, 1.0, true) iferr_return;
			Mix(data, { 2561, 2562 }, SPK_PIN_COAT_ROUGHNESS, 0.1) iferr_return;
			Mix(data, { 2563, 2564 }, SPK_PIN_COAT_IOR, 1.5) iferr_return;
			Relief(data, 2569, 2570, SPK_PIN_COAT_BUMP, SPK_PIN_COAT_NORMAL) iferr_return;
		}
		if (data.GetBool(2620, true))
		{
			Mix(data, { 2581, 2582 }, SPK_PIN_FILM_THICKNESS, 0.0) iferr_return;     // nanometres here
			m.filmIor = float(maxon::Max(data.GetFloat(2583, 1.5), 1.0));
		}
		if (data.GetBool(2623, true))
		{
			weighted(SPK_PIN_EMISSION, 2623, { 2579, 2580 }, { 2577, 2578 }, 0.0) iferr_return;
			if (_build.HasLink(SPK_PIN_EMISSION))
				StorePositive(Vector(1.0), 1.0, m.emission);
			if (BaseShader* emission = Link(data, 2661))
			{
				Emission(emission) iferr_return;
			}
		}
		if (data.GetBool(2584))
			m.flags |= SPK_MATERIAL_THIN_WALL;
		if (data.GetBool(2614))
			m.flags |= SPK_MATERIAL_FAKE_SHADOWS;
		Mix(data, { 2591, 2592 }, SPK_PIN_OPACITY, 1.0) iferr_return;
		Relief(data, 2585, 2586, SPK_PIN_BUMP, SPK_PIN_NORMAL) iferr_return;
		if (BaseShader* displacement = Link(data, 2587))
		{
			Displace(displacement) iferr_return;
		}
		return maxon::OK;
	}

	maxon::Result<Value> ReadColor(const BaseContainer& data, const Share& color) { return Read(data, color.number, color.texture, 1.0, true); }

	// A colour for the whole hair, or the pigments that make it.
	maxon::Result<void> ReadHair(const BaseContainer& data)
	{
		iferr_scope;
		spkMaterial& m = _build.values;
		m.kind = SPK_KIND_HAIR;
		m.melanin = m.pheomelanin = -1.0f;
		if (data.GetInt32(2606) == 1)
		{
			Mix(data, { 2603, 2602 }, SPK_PIN_MELANIN, 0.3) iferr_return;
			Mix(data, { 2605, 2604 }, SPK_PIN_PHEOMELANIN, 0.3) iferr_return;
		}
		else
		{
			Mix(data, { 2601, 2600 }, SPK_PIN_BASE_COLOR, 0.7, true) iferr_return;
		}
		Mix(data, { 2618, 2617 }, SPK_PIN_SPECULAR, 1.0, true) iferr_return;
		Mix(data, { 2608, 2607 }, SPK_PIN_ROUGHNESS, 0.3) iferr_return;
		Mix(data, { 2610, 2609 }, SPK_PIN_AZIMUTHAL_ROUGHNESS, 0.3) iferr_return;
		m.cuticleTilt = float(DegToRad(data.GetFloat(2612, 2.0)));
		if (data.GetBool(2632, true))
			m.ior = float(maxon::Max(data.GetFloat(2619, 1.55), 1.0001));
		if (data.GetBool(2634, true))
		{
			Mix(data, { 2627, 2626 }, SPK_PIN_OPACITY, 1.0) iferr_return;
		}
		if (BaseShader* emission = data.GetBool(2635, true) ? Link(data, 2628) : nullptr)
		{
			Emission(emission) iferr_return;
		}
		return maxon::OK;
	}

	BaseShader* Link(const BaseContainer& data, Int32 id) const
	{
		return static_cast<BaseShader*>(const_cast<BaseList2D*>(data.GetLink(id, _sync.GetDocument(), Xbase)));
	}

	// What a node refers to, in the order of its parameters: materials, or else textures.
	maxon::Result<void> CollectLinks(const BaseContainer& data, Bool materials, maxon::BaseArray<LinkedNode>& result) const
	{
		iferr_scope;
		for (Int32 i = 0; data.GetIndexId(i) != NOTOK; ++i)
		{
			const Int32 id = data.GetIndexId(i);
			if (data.GetType(id) != DA_ALIASLINK)
				continue;
			BaseList2D* node = const_cast<BaseList2D*>(data.GetLink(id, _sync.GetDocument()));
			if (!node || !node->IsInstanceOf(materials ? Mbase : Xbase))
				continue;
			// Placements are links as well.
			if (!materials && (node->GetType() == OCT_TRANSFORM || node->GetType() == OCT_PROJECTION))
				continue;
			Int position = result.GetCount();
			while (position > 0 && result[position - 1].id > id)
				--position;
			result.Insert(position, LinkedNode{ id, node }) iferr_return;
		}
		return maxon::OK;
	}

	maxon::Result<UInt32> AddChild(BaseMaterial* material)
	{
		iferr_scope;
		MaterialBuild child;
		if (IsOctaneMaterial(material) && _depth < 7)
		{
			Reader(_sync, _colors, _tag, child, _depth + 1).Read(material) iferr_return;
		}
		else
			StorePositive(Vector(0.0), 1.0, child.values.baseColor);
		return _sync.AddBuild(std::move(child));
	}

	// A mix of two materials, or a composite with every material on top of the one before.
	maxon::Result<void> ReadStack(const BaseContainer& data, Bool mix)
	{
		iferr_scope;
		maxon::BaseArray<LinkedNode> parts, textures;
		CollectLinks(data, true, parts) iferr_return;
		CollectLinks(data, false, textures) iferr_return;
		spkMaterial& m = _build.values;
		if (parts.IsEmpty())
			return maxon::OK;
		if (parts.GetCount() == 1)
			return Reader(_sync, _colors, _tag, _build, _depth + 1).Read(static_cast<BaseMaterial*>(parts[0].node));
		if (mix)
		{
			m.mixFirst = AddChild(static_cast<BaseMaterial*>(parts[0].node)) iferr_return;
			m.mixSecond = AddChild(static_cast<BaseMaterial*>(parts[1].node)) iferr_return;
			if (!textures.IsEmpty())
			{
				const UInt32 node = Texture(static_cast<BaseShader*>(textures[0].node), true, 0) iferr_return;
				return _build.Link(SPK_PIN_MIX_AMOUNT, node);
			}
			m.mixAmount = float(FirstNumber(data, 0.5));
			return maxon::OK;
		}
		// The textures after the materials are their masks.
		UInt32 below = AddChild(static_cast<BaseMaterial*>(parts[0].node)) iferr_return;
		const Int count = maxon::Min(parts.GetCount(), Int(8)), firstMask = textures.GetCount() >= parts.GetCount() ? 0 : -1;
		for (Int i = 1; i < count; ++i)
		{
			const UInt32 top = AddChild(static_cast<BaseMaterial*>(parts[i].node)) iferr_return;
			MaterialBuild step;
			MaterialBuild& target = i + 1 == count ? _build : step;
			target.values.mixFirst = top;
			target.values.mixSecond = below;
			target.values.mixAmount = 1.0f;
			if (firstMask + i < textures.GetCount())
			{
				const UInt32 node = Reader(_sync, _colors, _tag, target, _depth).Texture(static_cast<BaseShader*>(textures[firstMask + i].node), true, 0) iferr_return;
				target.Link(SPK_PIN_MIX_AMOUNT, node) iferr_return;
			}
			if (i + 1 < count)
			{
				below = _sync.AddBuild(std::move(step)) iferr_return;
			}
		}
		return maxon::OK;
	}

	// The first number of a node of Octane that lies between 0 and 1.
	static Float FirstNumber(const BaseContainer& data, Float fallback)
	{
		Int32 best = LIMIT<Int32>::MAX;
		Float value = fallback;
		for (Int32 i = 0; data.GetIndexId(i) != NOTOK; ++i)
		{
			const Int32 id = data.GetIndexId(i);
			if (id < 1000 || id >= best || data.GetType(id) != DA_REAL)
				continue;
			const Float number = data.GetFloat(id);
			if (number < 0.0 || number > 1.0)
				continue;
			best = id;
			value = number;
		}
		return value;
	}

	// Octane keeps its colours linear, whatever the document does with others.
	static Vector Linear(const Vector& color) { return color; }

	maxon::Result<void> Pin(const BaseContainer& data, const Channel& channel, spkPin pin, Bool color, Float fallback)
	{
		iferr_scope;
		const Bool used = data.GetBool(channel.use, true);
		BaseShader* const shader = used ? Link(data, channel.texture) : nullptr;
		const Int32 kind = shader ? shader->GetType() : 0;
		const Bool plain = kind == OCT_RGB || kind == OCT_FLOAT;    // numbers need no node
		if (shader && !plain)
		{
			const UInt32 node = Texture(shader, !color, 0) iferr_return;
			if (pin == SPK_PIN_FILM_THICKNESS)
			{
				const UInt32 nm = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
				_build.Connect(node, nm, 0);
				_build.SetInput(nm, 1, 1000.0); // micrometres to nanometres
				return _build.Link(pin, nm);
			}
			return _build.Link(pin, node);
		}
		// A black colour leaves it to the number. A channel that is switched off takes nothing away from glass and hides nothing.
		const Vector c = used ? data.GetVector(channel.color) : Vector(0.0);
		const Float number = used ? data.GetFloat(channel.number, fallback) : pin == SPK_PIN_OPACITY || channel.use == kTransmissionChannel.use && pin == SPK_PIN_BASE_COLOR ? 1.0 : 0.0;
		const Vector value = kind == OCT_RGB ? Linear(shader->GetDataInstanceRef().GetVector(1200)) : kind == OCT_FLOAT ? Vector(shader->GetDataInstanceRef().GetFloat(1080))
			: !c.IsZero() ? Linear(c) : Vector(number);
		spkMaterial& m = _build.values;
		switch (pin)
		{
			case SPK_PIN_BASE_COLOR: StorePositive(value, 1.0, m.baseColor); break;
			case SPK_PIN_SPECULAR: StorePositive(value, 1.0, m.specular); break;
			case SPK_PIN_ROUGHNESS: m.roughness = float(maxon::Clamp01(value.GetAverage())); break;
			case SPK_PIN_TRANSMISSION: m.transmission = float(maxon::Clamp01(value.GetAverage())); break;
			case SPK_PIN_FILM_THICKNESS: m.filmThickness = float(1000.0 * maxon::Max(value.GetAverage(), 0.0)); break;
			case SPK_PIN_OPACITY: m.opacity = float(maxon::Clamp01(value.GetAverage())); break;
			default: break;
		}
		return maxon::OK;
	}

	// Light that a diffuse surface sends to its other side, such as through a leaf.
	maxon::Result<void> Transmit(const BaseContainer& data)
	{
		iferr_scope;
		spkMaterial& m = _build.values;
		if (!data.GetBool(kTransmissionChannel.use, true))
			return maxon::OK;
		if (BaseShader* shader = Link(data, kTransmissionChannel.texture))
		{
			const UInt32 node = Texture(shader, false, 0) iferr_return;
			m.diffuseTransmission = 0.5f;
			return _build.Link(SPK_PIN_DIFFUSE_TRANSMISSION_COLOR, node);
		}
		const Vector c = data.GetVector(kTransmissionChannel.color), through = c.IsZero() ? Vector(data.GetFloat(kTransmissionChannel.number)) : Linear(c);
		if (through.GetAverage() <= 0.0)
			return maxon::OK;
		// Both colours together return no more than what arrives.
		const Vector front(m.baseColor[0], m.baseColor[1], m.baseColor[2]);
		const Float share = through.GetAverage() / maxon::Max(through.GetAverage() + (_build.HasLink(SPK_PIN_BASE_COLOR) ? 0.5 : front.GetAverage()), 1e-4);
		const Float scale = maxon::Min(1.0, 1.0 / maxon::Max((front + through).GetMax(), 1e-4));
		m.diffuseTransmission = float(share);
		if (!_build.HasLink(SPK_PIN_BASE_COLOR) && share < 1.0)
			StorePositive(front * (scale / (1.0 - share)), 1.0, m.baseColor);
		StorePositive(through * (scale / share), 1.0, m.diffuseTransmissionColor);
		return maxon::OK;
	}

	// The interior: what it absorbs and scatters along a metre.
	maxon::Result<void> Medium(const BaseContainer& data)
	{
		const BaseShader* medium = data.GetBool(kUseMedium, true) ? Link(data, kMedium) : nullptr;
		const Int32 type = medium ? medium->GetType() : 0;
		if (type != OCT_SCATTERING && type != OCT_ABSORPTION && type != OCT_RANDOM_WALK)
			return maxon::OK;
		const BaseContainer& d = medium->GetDataInstanceRef();
		const Float density = maxon::Max(d.GetFloat(type == OCT_ABSORPTION ? 2001 : type == OCT_RANDOM_WALK ? 2350 : 2024, 1.0), 0.0) * 0.01;
		if (density <= 0.0)
			return maxon::OK;
		auto constant = [&](Int32 id, Int32 value = NOTOK) { return Average(Link(d, id), value == NOTOK ? Vector(0.0) : d.GetVector(value)); };
		spkMaterial& m = _build.values;
		if (type == OCT_RANDOM_WALK)
		{
			// Radius and density give the way between two turns in metres.
			const Vector albedo = constant(2351, 2352), radius = constant(2353, 2354);
			StorePositive(albedo, 1.0, m.mediumAlbedo);
			for (Int32 k = 0; k < 3; ++k)
				m.mediumRadius[k] = float(maxon::Max(radius[k], 1e-6) / density);
			m.flags |= SPK_MATERIAL_SCATTER;
			if (m.transmission <= 0.0f)
				m.transmission = 1.0f;
			return maxon::OK;
		}
		const Bool scatters = type == OCT_SCATTERING;
		Vector absorption = constant(scatters ? 2020 : 2000);
		const Vector scattering = scatters ? constant(2021) * density : Vector(0.0);
		if (Link(d, scatters ? 2020 : 2000) && d.GetBool(scatters ? 2026 : 2003))
			absorption = Vector(1.0) - absorption;
		absorption = Vector(maxon::Max(absorption.x, 0.0), maxon::Max(absorption.y, 0.0), maxon::Max(absorption.z, 0.0)) * density;
		if (scattering.GetMax() > 1e-9)
		{
			const Vector sum = absorption + scattering;
			m.flags |= SPK_MATERIAL_SCATTER;
			for (Int32 k = 0; k < 3; ++k)
			{
				m.mediumAlbedo[k] = float(sum[k] > 0.0 ? scattering[k] / sum[k] : 0.0);
				m.mediumRadius[k] = float(1.0 / maxon::Max(sum[k], 1e-9));
			}
			m.mediumAnisotropy = float(maxon::ClampValue(d.GetFloat(2022), -0.95, 0.95));
			if (m.transmission <= 0.0f)
				m.transmission = 1.0f;
		}
		else if (absorption.GetMax() > 1e-9)
		{
			// The colour that is left after a metre.
			m.transmissionDepth = 100.0f;
			for (Int32 k = 0; k < 3; ++k)
				m.transmissionColor[k] = float(Exp(-absorption[k] * 100.0));
		}
		return maxon::OK;
	}

	struct Placement
	{
		Float scaleU = 1.0, scaleV = 1.0, moveU = 0.0, moveV = 0.0, turn = 0.0;
	};
	// What lies beyond the picture: again, black, white, its edge or mirrored. White is not known here.
	static spkWrapMode BorderOf(Int32 mode)
	{
		return mode == 1 ? SPK_WRAP_BLACK : mode == 2 || mode == 3 ? SPK_WRAP_CLAMP : mode == 4 ? SPK_WRAP_MIRROR : SPK_WRAP_REPEAT;
	}

	Placement GetPlacement(const BaseContainer& data, Int32 id) const
	{
		Placement p;
		const BaseShader* shader = Link(data, id);
		if (!shader || shader->GetType() != OCT_TRANSFORM)
			return p;
		const BaseContainer& t = shader->GetDataInstanceRef();
		const Bool locked = t.GetBool(1275);
		p.scaleU = maxon::Max(Abs(t.GetFloat(1269, 1.0)), 1e-4);
		p.scaleV = locked ? p.scaleU : maxon::Max(Abs(t.GetFloat(1270, 1.0)), 1e-4);
		p.moveU = t.GetFloat(1272);
		p.moveV = t.GetFloat(1273);
		p.turn = DegToRad(t.GetFloat(1268));
		return p;
	}

	// The texture tag places the coordinates, then the transform of the picture does.
	void Place(const Placement& p, float (&scaleOffset)[4]) const
	{
		Float su = 1.0, sv = 1.0, ou = 0.0, ov = 0.0;
		if (_tag)
		{
			auto inverse = [](Float v) { return Abs(v) > 1e-9 ? 1.0 / v : 1.0; };
			su = inverse(GetFloat(_tag, TEXTURETAG_LENGTHX, 1.0));
			sv = inverse(GetFloat(_tag, TEXTURETAG_LENGTHY, 1.0));
			ou = (0.5 - GetFloat(_tag, TEXTURETAG_OFFSETX, 0.0)) * su - 0.5;
			ov = (0.5 - GetFloat(_tag, TEXTURETAG_OFFSETY, 0.0)) * sv - 0.5;
		}
		scaleOffset[0] = float(su / p.scaleU);
		scaleOffset[1] = float(sv / p.scaleV);
		scaleOffset[2] = float((ou - p.moveU) / p.scaleU);
		scaleOffset[3] = float((ov + p.moveV) / p.scaleV);
	}

	// TextureProjection.h: 2 is mesh UV, 0 box, 1 cylinder, 3 perspective, 4 sphere, 5 XYZ.
	void Project(const BaseShader* projection, UInt32 node, Int32 slot)
	{
		if (!projection || projection->GetType() != OCT_PROJECTION)
			return;
		const BaseContainer& q = projection->GetDataInstanceRef();
		const Int32 type = q.GetInt32(1360);
		if (type == 2 || type < 0 || type > 6)
			return;
		const Bool locked = q.GetBool(1389);
		const Float x = Abs(q.GetFloat(1372, 1.0));
		_build.Assign(node, slot, x, locked ? x : Abs(q.GetFloat(1373, 1.0)), locked ? x : Abs(q.GetFloat(1374, 1.0)), Float(type + 1));
		_build.Assign(node, slot + 1, q.GetFloat(1375), q.GetFloat(1376), q.GetFloat(1377), Float(q.GetInt32(1361, 1)));
	}

	Filename GetPictureName(const BaseContainer& data) const
	{
		// The path of the author's computer is of no use, the name next to the document usually is.
		Filename name = data.GetFilename(1100);
		if (!name.IsPopulated())
			name = Filename(data.GetString(1100));
		if (data.GetInt32(2001) > data.GetInt32(2000) && !name.GetString().Find("<UDIM>"_s, nullptr))
			name = OctaneFrameName(name, PictureFrame(data, _sync.GetDocument()), 0);
		Filename path;
		if (name.IsPopulated() && GenerateTexturePath(_sync.GetDocument()->GetDocumentPath(), name.GetFile(), Filename(), &path))
			return path;
		return name;
	}

	// Raises a texture to a power, then scales it.
	maxon::Result<UInt32> Correct(UInt32 source, Float power, Float gamma, Float contrast, Bool invert)
	{
		iferr_scope;
		UInt32 result = source;
		if (gamma != 1.0 || invert || (power != 1.0 && contrast == 1.0))
		{
			result = _build.Add(SPK_NODE_COLOR_CORRECTION) iferr_return;
			_build.Connect(source, result, 0);
			_build.SetInput(result, 1, 1.0);
			_build.SetInput(result, 2, 1.0 / maxon::Max(gamma, 1e-3));
			_build.SetInput(result, 3, 1.0);
			_build.SetInput(result, 5, 1.0);
			_build.SetInput(result, 6, contrast == 1.0 ? power : 1.0);
			if (invert)
				_build.nodes[result].flags |= SPK_NODE_INVERT_FLAG;
		}
		if (contrast == 1.0)
			return result;
		result = Contrast(result, contrast) iferr_return;
		if (power == 1.0)
			return result;
		const UInt32 scaled = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
		_build.Connect(result, scaled, 0);
		_build.SetInput(scaled, 1, power);
		return scaled;
	}

	// Stretches values away from one half; what leaves 0..1 is cut off.
	maxon::Result<UInt32> Contrast(UInt32 source, Float contrast)
	{
		iferr_scope;
		const UInt32 steep = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
		_build.Connect(source, steep, 0);
		_build.SetInput(steep, 1, contrast);
		const UInt32 moved = _build.Add(SPK_NODE_SUBTRACT) iferr_return;
		_build.Connect(steep, moved, 0);
		_build.SetInput(moved, 1, 0.5 * (contrast - 1.0));
		const UInt32 limited = _build.Add(SPK_NODE_CLAMP) iferr_return;
		_build.Connect(moved, limited, 0);
		_build.SetInput(limited, 1, 0.0);
		_build.SetInput(limited, 2, 1.0);
		return limited;
	}

	maxon::Result<UInt32> Constant(const Vector& value)
	{
		iferr_scope;
		const UInt32 node = _build.Add(SPK_NODE_CONSTANT) iferr_return;
		_build.SetInput(node, 0, value);
		return node;
	}

	maxon::Result<void> Input(const BaseContainer& data, Int32 id, UInt32 node, Int32 input, Bool isData, Int32 depth)
	{
		iferr_scope;
		if (BaseShader* shader = Link(data, id))
		{
			const UInt32 source = Texture(shader, isData, depth + 1) iferr_return;
			_build.Connect(source, node, input);
		}
		return maxon::OK;
	}

	maxon::Result<UInt32> Texture(BaseShader* shader, Bool isData, Int32 depth)
	{
		iferr_scope;
		if (depth > 50)
			return Constant(Vector(0.5));
		const BaseContainer& data = shader->GetDataInstanceRef();
		switch (shader->GetType())
		{
			case OCT_RGB: return Constant(Linear(data.GetVector(1200)));
			case OCT_FLOAT: return Constant(Vector(data.GetFloat(1080)));
			case OCT_IMAGE_TILES:
			case OCT_IMAGE:
			case Xbitmap:
			{
				const Bool own = shader->GetType() == Xbitmap;
				// Any gamma but the usual one is applied to the values as they are in the file.
				// Directions are not colours: their gamma does not matter and their power is a strength.
				const Float gamma = _plain ? 1.0 : own ? 2.2 : maxon::Max(data.GetFloat(1102, 2.2), 0.01);
				const Bool usual = Abs(gamma - 2.2) < 0.05, linear = !usual;
				const Filename file = own ? GetFilename(shader, BITMAPSHADER_FILENAME) : GetPictureName(data);
				const Bool grid = shader->GetType() == OCT_IMAGE_TILES, tiled = grid || file.GetString().Find("<UDIM>"_s, nullptr);
				UInt32 picture = SPK_NONE;
				if (!tiled)
				{
					picture = _sync.GetPicture(file, isData && (own || linear) ? true : linear, own ? SPK_WRAP_REPEAT : BorderOf(data.GetInt32(1112))) iferr_return;
				}
				if (!tiled && picture == SPK_NONE)
					return Constant(Vector(0.5));
				const Float power = own || _plain ? 1.0 : data.GetFloat(1109, 1.0);
				const BaseShader* projection = own ? nullptr : Link(data, 1111);
				const Placement place = GetPlacement(data, 1110);
				UInt32 node = SPK_NONE;
				{
					node = _build.Add(tiled ? SPK_NODE_IMAGE_TILES : SPK_NODE_IMAGE) iferr_return;
					if (tiled)
					{
						if (grid)
						{
							_build.Assign(node, 5, data.GetInt32(1114, 10), data.GetInt32(1115, 100), data.GetInt32(1117, 1001), data.GetInt32(1118, 4));
							_build.SetInput(node, 6, Linear(data.GetVector(1122)));
						}
						_sync.LoadTiles(_build, node, file, grid ? data.GetString(1116) : String(), grid ? data.GetString(1119) : String(), linear) iferr_return;
					}
					Place(place, _build.nodes[node].inputs[1].value);
					// Average the shaded samples, not the directions or gamma-encoded values.
					const Bool perRay = _plain || (!usual && Abs(gamma - 1.0) >= 1e-3);
					_build.Assign(node, 2, place.turn, perRay ? 1.0 : 0.0, 0.0, 0.0);
				}
				Project(projection, node, 3);
				_build.nodes[node].texture = picture;
				if (usual || Abs(gamma - 1.0) < 1e-3)
				{
					_build.SetInput(node, 0, power);
					if (grid && !_plain)
					{
						Input(data, 1101, node, 0, true, depth) iferr_return;
					}
					if (!own && data.GetBool(1104))
						_build.nodes[node].flags |= SPK_NODE_INVERT_FLAG;
					return node;
				}
				_build.SetInput(node, 0, 1.0);
				return Correct(node, power, gamma, 1.0, data.GetBool(1104));
			}
			case OCT_MULTIPLY:
			{
				const UInt32 node = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
				Input(data, 1140, node, 0, isData, depth) iferr_return;
				Input(data, 1141, node, 1, isData, depth) iferr_return;
				return node;
			}
			case OCT_ADD:
			case OCT_SUBTRACT:
			case OCT_INVERT:
			case OCT_CLAMP:
			case OCT_MIX:
			case OCT_TRIPLANAR:
			{
				const Int32 type = shader->GetType();
				maxon::BaseArray<LinkedNode> parts;
				CollectLinks(data, false, parts) iferr_return;
				if (parts.IsEmpty())
					return Constant(Vector(0.5));
				// The projection of its first picture stands for all sides.
				if (type == OCT_TRIPLANAR)
					return Texture(static_cast<BaseShader*>(parts[0].node), isData, depth + 1);
				const UInt32 node = _build.Add(type == OCT_ADD ? SPK_NODE_ADD : type == OCT_SUBTRACT ? SPK_NODE_SUBTRACT : type == OCT_INVERT ? SPK_NODE_INVERT
					: type == OCT_CLAMP ? SPK_NODE_CLAMP : SPK_NODE_MIX) iferr_return;
				Int32 input = 0;
				if (type == OCT_MIX && parts.GetCount() < 3)
				{
					_build.SetInput(node, 0, FirstNumber(data, 0.5));
					input = 1;
				}
				for (Int32 i = 0; i < parts.GetCount() && input < (type == OCT_MIX ? 3 : type == OCT_INVERT || type == OCT_CLAMP ? 1 : 2); ++i, ++input)
				{
					const UInt32 source = Texture(static_cast<BaseShader*>(parts[i].node), isData || (type == OCT_MIX && input == 0), depth + 1) iferr_return;
					_build.Connect(source, node, input);
				}
				if (type == OCT_CLAMP)
				{
					_build.SetInput(node, 1, 0.0);
					_build.SetInput(node, 2, 1.0);
				}
				return node;
			}
			case OCT_INSTANCE_HIGHLIGHT:
			{
				const UInt32 node = _build.Add(SPK_NODE_INSTANCE_HIGHLIGHT) iferr_return;
				_build.nodes[node].variant = UInt32(data.GetInt32(1204));
				_build.SetInput(node, 0, Linear(data.GetVector(1200, Vector(1.0))));
				_build.SetInput(node, 1, Linear(data.GetVector(1202)));
				Input(data, 1201, node, 0, isData, depth) iferr_return;
				Input(data, 1203, node, 1, isData, depth) iferr_return;
				if (data.GetBool(1205))
					_build.nodes[node].flags |= SPK_NODE_INVERT_FLAG;
				return node;
			}
			case OCT_CUSTOM_PATTERN:
			{
				if (data.GetInt32(1200) != 11)
					goto bakeTexture;
				const UInt32 node = _build.Add(SPK_NODE_VORONOI) iferr_return;
				_build.nodes[node].variant = 2;
				_build.nodes[node].space = 2;
				float uv[4];
				Place(GetPlacement(data, 1202), uv);
				const Float frequency = data.GetFloat(1227, 12);
				_build.SetInput(node, 0, Vector(uv[0], uv[1], 1) * frequency);
				_build.SetInput(node, 1, data.GetFloat(1228));
				_build.SetInput(node, 2, data.GetBool(1229) ? 1.0 : 0.0);
				_build.SetInput(node, 3, Vector(uv[2], uv[3], 0) * frequency);
				Project(Link(data, 1203), node, 4);
				return node;
			}
			case OCT_C4D_NOISE:
			{
				const UInt32 node = _build.Add(SPK_NODE_C4D_NOISE) iferr_return;
				const Int32 type = data.GetInt32(2002), seed = data.GetInt32(2014);
				_build.nodes[node].variant = type == 1111 ? UInt32(seed) % 31u : UInt32(type);
				_build.nodes[node].space = 2;
				const Placement place = GetPlacement(data, 2008);
				float uv[4];
				Place(place, uv);
				const Vector size = data.GetVector(2007, Vector(1)) * data.GetFloat(2006, 1);
				_build.SetInput(node, 0, Vector(uv[0] / maxon::Max(size.x, 1e-6), uv[1] / maxon::Max(size.y, 1e-6), 1.0 / maxon::Max(size.z, 1e-6)));
				_build.Assign(node, 1, data.GetFloat(2003, 5), data.GetFloat(2004, 2.1), data.GetFloat(2005, 0.25), data.GetFloat(2010));
				_build.Assign(node, 2, seed, data.GetBool(2011), data.GetBool(2012), data.GetFloat(2013));
				_build.Assign(node, 3, uv[2], uv[3], 0, place.turn);
				_build.SetInput(node, 4, data.GetFloat(2000, 1));
				Input(data, 2001, node, 4, isData, depth) iferr_return;
				Project(Link(data, 2009), node, 5);
				return node;
			}
			case OCT_COSINE_MIX:
			{
				const UInt32 node = _build.Add(SPK_NODE_COSINE_MIX) iferr_return;
				_build.SetInput(node, 0, data.GetFloat(1063, 0.5));
				Input(data, 1060, node, 0, isData, depth) iferr_return;
				Input(data, 1061, node, 1, isData, depth) iferr_return;
				Input(data, 1062, node, 2, isData, depth) iferr_return;
				return node;
			}
			case OCT_RAY_SWITCH:
			{
				const UInt32 node = _build.Add(SPK_NODE_RAY_SWITCH) iferr_return;
				_build.SetInput(node, 0, data.GetFloat(2001, 1));
				Input(data, 2000, node, 0, isData, depth) iferr_return;
				_build.SetInput(node, 1, data.GetFloat(2003, 1));
				Input(data, 2002, node, 1, isData, depth) iferr_return;
				_build.SetInput(node, 2, data.GetFloat(2005, 1));
				Input(data, 2004, node, 2, isData, depth) iferr_return;
				_build.SetInput(node, 3, data.GetFloat(2007, 1));
				Input(data, 2006, node, 3, isData, depth) iferr_return;
				_build.SetInput(node, 4, data.GetFloat(2009, 1));
				Input(data, 2008, node, 4, isData, depth) iferr_return;
				_build.SetInput(node, 5, data.GetFloat(2011, 1));
				Input(data, 2010, node, 5, isData, depth) iferr_return;
				_build.SetInput(node, 6, data.GetFloat(2013, 1));
				Input(data, 2012, node, 6, isData, depth) iferr_return;
				return node;
			}
			case OCT_CHANNEL_PICK:
			{
				const UInt32 node = _build.Add(SPK_NODE_CHANNEL_PICK) iferr_return;
				Input(data, 1200, node, 0, isData, depth) iferr_return;
				_build.nodes[node].inputs[1].value[0] = float(data.GetInt32(1201, 0));
				_build.nodes[node].inputs[1].value[1] = float(data.GetInt32(1202, 0));
				return node;
			}
			case OCT_CHANNEL_MERGE:
			{
				const UInt32 node = _build.Add(SPK_NODE_CHANNEL_MERGE) iferr_return;
				Input(data, 1230, node, 0, isData, depth) iferr_return;
				Input(data, 1231, node, 1, isData, depth) iferr_return;
				Input(data, 1232, node, 2, isData, depth) iferr_return;
				_build.nodes[node].inputs[3].value[0] = float(data.GetInt32(1233, 0));
				return node;
			}
			case OCT_CHANNEL_INVERT:
			{
				const UInt32 node = _build.Add(SPK_NODE_CHANNEL_INVERT) iferr_return;
				Input(data, 1220, node, 0, isData, depth) iferr_return;
				_build.nodes[node].inputs[1].value[0] = float(data.GetBool(1221, 0));
				_build.nodes[node].inputs[1].value[1] = float(data.GetBool(1222, 0));
				_build.nodes[node].inputs[1].value[2] = float(data.GetBool(1223, 0));
				return node;
			}
			case OCT_CURVATURE:
			{
				const UInt32 node = _build.Add(SPK_NODE_CURVATURE) iferr_return;
				_build.SetInput(node, 0, data.GetFloat(1245, 1));
				Input(data, 1244, node, 0, isData, depth) iferr_return;
				_build.nodes[node].inputs[1].value[0] = float(data.GetFloat(1242, 1) * 100.0);
				_build.nodes[node].inputs[1].value[1] = float(data.GetFloat(1240, 1));
				_build.nodes[node].inputs[1].value[2] = float(data.GetFloat(1246, 1));
				_build.nodes[node].inputs[1].value[3] = float(data.GetInt32(1241, 2));
				_build.nodes[node].inputs[2].value[0] = float(data.GetFloat(1243, 0.5));
				_build.nodes[node].inputs[2].value[1] = float(data.GetFloat(1247, 0.005));
				_build.nodes[node].inputs[2].value[2] = float(data.GetBool(1248, 0));
				return node;
			}
			case OCT_SINE_WAVE:
			{
				const UInt32 node = _build.Add(SPK_NODE_SINE_WAVE) iferr_return;
				Input(data, 1250, node, 0, isData, depth) iferr_return;
				_build.nodes[node].inputs[2].value[0] = float(data.GetBool(1251, 0));
				_build.nodes[node].inputs[2].value[1] = float(data.GetInt32(1261, 0));
				const Placement place = GetPlacement(data, 1262);
				Place(place, _build.nodes[node].inputs[1].value);
				_build.nodes[node].inputs[2].value[2] = float(place.turn);
				Project(Link(data, 1263), node, 3);
				return node;
			}
			case OCT_IMAGE_ADJUSTMENT:
			{
				const UInt32 node = _build.Add(SPK_NODE_IMAGE_ADJUSTMENT) iferr_return;
				_build.nodes[node].flags = 0;
				Input(data, 1500, node, 0, isData, depth) iferr_return;
				_build.SetInput(node, 1, Linear(data.GetVector(1523, Vector(1))));
				_build.SetInput(node, 2, Linear(data.GetVector(1504, Vector(1, 0.4, 0.3))));
				Input(data, 1524, node, 1, isData, depth) iferr_return;
				Input(data, 1505, node, 2, isData, depth) iferr_return;
				_build.nodes[node].inputs[3].value[0] = float(data.GetFloat(1502, 1));
				_build.nodes[node].inputs[3].value[1] = float(data.GetBool(1501, 0));
				_build.nodes[node].inputs[3].value[2] = float(data.GetBool(1503, 0));
				_build.nodes[node].inputs[3].value[3] = float(data.GetFloat(1506, 10));
				_build.nodes[node].inputs[4].value[0] = float(data.GetFloat(1514, 1));
				_build.nodes[node].inputs[4].value[1] = float(data.GetFloat(1515, 1));
				_build.nodes[node].inputs[4].value[2] = float(data.GetFloat(1516, 0));
				_build.nodes[node].inputs[4].value[3] = float(data.GetFloat(1517, 0.5));
				_build.nodes[node].inputs[5].value[0] = float(data.GetFloat(1519, 1));
				_build.nodes[node].inputs[5].value[1] = float(data.GetFloat(1521, 0));
				_build.nodes[node].inputs[5].value[2] = float(data.GetFloat(1522, 100));
				_build.nodes[node].inputs[5].value[3] = float(data.GetFloat(1525, 0));
				_build.nodes[node].inputs[6].value[0] = float(data.GetInt32(1509, 0));
				_build.nodes[node].inputs[6].value[1] = float(data.GetInt32(1510, 1));
				_build.nodes[node].inputs[6].value[2] = float(data.GetInt32(1511, 2));
				_build.nodes[node].inputs[6].value[3] = float(data.GetFloat(1507, 10));
				_build.nodes[node].inputs[7].value[0] = float(data.GetFloat(1535, 0));
				_build.nodes[node].inputs[7].value[1] = float(data.GetFloat(1536, 1));
				_build.nodes[node].inputs[7].value[2] = float(data.GetBool(1518, 0));
				if (data.GetBool(1508, 0)) _build.nodes[node].flags |= 1u;
				if (data.GetBool(1512, 1)) _build.nodes[node].flags |= 2u;
				if (data.GetBool(1520, 0)) _build.nodes[node].flags |= 4u;
				if (data.GetBool(1534, 1)) _build.nodes[node].flags |= 8u;
				_build.nodes[node].inputs[7].value[3] = float(data.GetBool(1513, 0));
				if (!data.GetBool(1526) || data.GetBool(1501))
					return node;
				const UInt32 tint = _build.Add(SPK_NODE_OUTPUT_TINT) iferr_return;
				_build.Connect(node, tint, 0);
				_build.SetInput(tint, 1, Linear(data.GetVector(1527)));
				_build.SetInput(tint, 2, Linear(data.GetVector(1529, Vector(0.2))));
				_build.SetInput(tint, 3, Linear(data.GetVector(1531, Vector(1))));
				Input(data, 1528, tint, 1, isData, depth) iferr_return;
				Input(data, 1530, tint, 2, isData, depth) iferr_return;
				Input(data, 1532, tint, 3, isData, depth) iferr_return;
				_build.SetInput(tint, 4, data.GetFloat(1533, 0.2));
				_build.SetInput(tint, 5, data.GetFloat(1502, 1));
				return tint;
			}
			case OCT_RIDGED_FRACTAL:
			{
				const UInt32 node = _build.Add(SPK_NODE_RIDGED_FRACTAL) iferr_return;
				_build.SetInput(node, 0, data.GetFloat(1219, 1));
				Input(data, 1210, node, 0, isData, depth) iferr_return;
				_build.SetInput(node, 1, data.GetFloat(1220, 0.8));
				Input(data, 1211, node, 1, isData, depth) iferr_return;
				_build.SetInput(node, 2, data.GetFloat(1221, 0.5));
				Input(data, 1214, node, 2, isData, depth) iferr_return;
				_build.nodes[node].inputs[4].value[0] = float(data.GetFloat(1212, 5));
				const Placement place = GetPlacement(data, 1218);
				Place(place, _build.nodes[node].inputs[3].value);
				_build.nodes[node].inputs[4].value[2] = float(place.turn);
				Project(Link(data, 1222), node, 5);
				return node;
			}
			case OCT_CHECKS:
			{
				const UInt32 node = _build.Add(SPK_NODE_CHECKS) iferr_return;
				const Placement place = GetPlacement(data, 1033);
				Place(place, _build.nodes[node].inputs[2].value);
				_build.SetInput(node, 3, place.turn);
				Project(Link(data, 1034), node, 4);
				return node;
			}
			case OCT_SIDE:
			{
				const UInt32 node = _build.Add(SPK_NODE_POLYGON_SIDE) iferr_return;
				if (data.GetBool(3020))
				{
					_build.SetInput(node, 0, 0.0);
					_build.SetInput(node, 1, 1.0);
				}
				return node;
			}
			case OCT_W_COORDINATE:
			{
				return _build.Add(SPK_NODE_W_COORDINATE);
			}
			case OCT_INSTANCE_RANGE:
			{
				const UInt32 node = _build.Add(SPK_NODE_INSTANCE_RANGE) iferr_return;
				_build.SetInput(node, 0, 1.0);
				return node;
			}
			case OCT_FALLOFF:
			{
				const UInt32 node = _build.Add(SPK_NODE_FALLOFF) iferr_return;
				_build.SetInput(node, 0, data.GetFloat(1160));
				_build.SetInput(node, 1, data.GetFloat(1161, 1.0));
				_build.SetInput(node, 2, data.GetFloat(1162, 6.0));
				const Int32 mode = data.GetInt32(1163);
				_build.nodes[node].variant = mode == 1 ? 2u : mode == 2 ? 1u : 0u;
				_build.SetInput(node, 3, data.GetVector(1164, Vector(0.0, 1.0, 0.0)));
				return node;
			}
			case OCT_DIRT:
			{
				const UInt32 node = _build.Add(SPK_NODE_DIRT) iferr_return;
				_build.SetInput(node, 0, maxon::Max(data.GetFloat(1242, 10.0) * 100.0, 1e-3));
				_build.SetInput(node, 1, data.GetFloat(1240, 1.0));
				if (data.GetBool(1243))
					_build.nodes[node].flags |= SPK_NODE_INVERT_FLAG;
				return node;
			}
			case OCT_COLOR_CORRECTION:
			{
				const UInt32 node = _build.Add(SPK_NODE_COLOR_CORRECTION) iferr_return;
				Input(data, 1050, node, 0, isData, depth) iferr_return;
				_build.SetInput(node, 1, data.GetFloat(1053, 1.0) * data.GetFloat(1057, 1.0));
				_build.SetInput(node, 2, 1.0 / maxon::Max(data.GetFloat(1055, 1.0), 0.01));
				_build.SetInput(node, 3, 1.0);
				_build.SetInput(node, 4, data.GetFloat(1058) * 0.5);
				_build.SetInput(node, 5, data.GetFloat(1059, 1.0));
				_build.SetInput(node, 6, 1.0);
				if (data.GetBool(1051))
					_build.nodes[node].flags |= SPK_NODE_INVERT_FLAG;
				return data.GetFloat(1060) > 0.01 ? Contrast(node, 1.0 + data.GetFloat(1060)) : maxon::Result<UInt32>(node);
			}
			case OCT_GRADIENT:
			{
				const GeData& value = data.GetData(1131);
				const Gradient* gradient = value.GetType() == CUSTOMDATATYPE_GRADIENT ? value.GetCustomDataType<Gradient>() : nullptr;
				if (!gradient)
					return Constant(Vector(0.5));
				InitRenderStruct init(_sync.GetDocument());
				const maxon::GradientRenderData ramps = gradient->PrepareRenderData(init) iferr_return;
				const UInt32 node = _build.Add(SPK_NODE_GRADIENT) iferr_return;
				constexpr Int32 kStops = 17;
				for (Int32 i = 0; i < kStops; ++i)
				{
					const Float x = Float(i) / (kStops - 1);
					Vector c = ramps.CalcGradientPixel(x).GetVector();
					if (_colors.ocio)
						c = _colors.renderToLinear * c;
					for (Float v : { x, maxon::Max(c.x, 0.0), maxon::Max(c.y, 0.0), maxon::Max(c.z, 0.0) })
					{
						_build.stops[node].Append(float(v)) iferr_return;
					}
				}
				_build.nodes[node].stopCount = kStops;
				Input(data, 1130, node, 0, true, depth) iferr_return;
				return node;
			}
			case OCT_MARBLE:
			case OCT_NOISE:
			case OCT_TURBULENCE:
			{
				const Bool marble = shader->GetType() == OCT_MARBLE, turbulence = shader->GetType() == OCT_TURBULENCE;
				const Placement place = GetPlacement(data, marble ? 1130 : turbulence ? 1228 : 1223);
				const BaseShader* projection = Link(data, marble ? 1135 : turbulence ? 1231 : 1224);
				// The coordinates of the mesh, or else those of space.
				const Bool placed = projection && projection->GetType() == OCT_PROJECTION, solid = placed && projection->GetDataInstanceRef().GetInt32(1360) != 2;
				float uv[4];
				Place(place, uv);
				Vector size(1.0 / uv[0], 1.0 / uv[1], place.scaleU);
				// Measured on finished water: on the coordinates of a mesh the waves of this node are short and steep.
				const Bool waves = turbulence && !placed;
				if (waves)
					size /= 16.0;
				const Bool voronoi = !marble && !turbulence && data.GetInt32(1226) == 4;
				const UInt32 node = _build.Add(voronoi ? SPK_NODE_VORONOI : SPK_NODE_NOISE) iferr_return;
				if (voronoi)
				{
					_build.nodes[node].space = solid ? 0u : 2u;
					_build.SetInput(node, 0, Vector(uv[0], uv[1], 1.0 / place.scaleU));
					_build.SetInput(node, 3, Vector(uv[2], uv[3], 0));
					Project(projection, node, 4);
					return Correct(node, data.GetFloat(1228, 1), data.GetFloat(1231, 1), 1.0 + data.GetFloat(1232), data.GetBool(1227));
				}
				_build.nodes[node].variant = marble ? 5u : turbulence ? 2u : kNoiseTypes[maxon::ClampValue(data.GetInt32(1226), Int32(0), Int32(3))];
				_build.nodes[node].space = solid ? 0u : 2u;
				_build.SetInput(node, 0, Vector(1.0 / size.x, 1.0 / size.y, 1.0 / size.z));
				const Int32 octaves = maxon::ClampValue(data.GetInt32(marble ? 1123 : turbulence ? 1222 : 1225, 5), Int32(1), Int32(16));
				const Float gain = maxon::ClampValue(data.GetFloat(marble ? 1133 : turbulence ? 1234 : 1230, 0.5), 0.0, 1.0);
				_build.SetInput(node, 1, Float(octaves));
				_build.SetInput(node, 2, marble ? 1.99 : 2.0);
				_build.SetInput(node, 3, gain);
				_build.Assign(node, 4, uv[2], uv[3] + (marble ? data.GetFloat(1132) : 0.0), 0.0, 0.0);
				if (!solid)
					_build.Assign(node, 7, place.turn, 0.0, 0.0, 0.0);
				Project(projection, node, 6);
				if (marble)
					_build.SetInput(node, 5, data.GetFloat(1134, 0.2));
				const Bool plain = marble || turbulence;
				UInt32 source = node;
				if (_build.nodes[node].variant == 1u && octaves > 1 && gain > 0.0)
				{
					// The engine divides the signed sum by the total weight. For
					// independent octaves the variance scales with the sum of squares.
					// Keep the contrast of a single octave before applying gamma.
					Float weight = 1.0, squares = 1.0;
					for (Int32 i = 1; i < octaves; ++i)
					{
						weight = 1.0 + gain * weight;
						squares = 1.0 + gain * gain * squares;
					}
					source = Contrast(node, weight / Sqrt(squares)) iferr_return;
				}
				// The contrast comes before the gamma.
				const Float contrast = plain ? 1.0 : 1.0 + maxon::Max(data.GetFloat(1232), 0.0);
				if (contrast != 1.0 && !_relief)
				{
					// Approximation: a symmetric sigmoid with unit endpoints and
					// growing midtone slope. A hard clamp makes roughness binary.
					const UInt32 curve = _build.Add(SPK_NODE_GRADIENT) iferr_return;
					constexpr Int32 intervals = 64;
					for (Int32 i = 0; i <= intervals; ++i)
					{
						const Float x = Float(i) / intervals, t = 2.0 * x - 1.0;
						const Float y = 0.5 + 0.5 * t * Sqrt(contrast / (1.0 + (contrast - 1.0) * t * t));
						for (Float v : { x, y, y, y })
						{
							_build.stops[curve].Append(float(v)) iferr_return;
						}
					}
					_build.nodes[curve].stopCount = intervals + 1;
					_build.Connect(source, curve, 0);
					source = curve;
				}
				const UInt32 corrected = Correct(source, data.GetFloat(marble ? 1131 : turbulence ? 1232 : 1228, 1.0), marble ? 1.0 : data.GetFloat(turbulence ? 1239 : 1231, 1.0), 1.0,
					!marble && data.GetBool(turbulence ? 1238 : 1227)) iferr_return;
				const Float steepness = contrast * (waves ? 80.0 : 1.0);
				if (steepness == 1.0 || !_relief)
					return corrected;
				// A surface only knows slopes: limits would leave flat places between the waves.
				const UInt32 steep = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
				_build.Connect(corrected, steep, 0);
				_build.SetInput(steep, 1, steepness);
				return steep;
			}
			case OCT_RANDOM_COLOR:
			case OCT_INSTANCE_COLOR:
			{
				const Bool random = shader->GetType() == OCT_RANDOM_COLOR;
				const UInt32 node = _build.Add(random ? SPK_NODE_RANDOM_COLOR : SPK_NODE_INSTANCE_COLOR) iferr_return;
				if (random)
					_build.SetInput(node, 0, Float(data.GetInt32(1500)));
				return node;
			}
			default:
			{
			bakeTexture:
				// Shaders of Cinema 4D become pictures.
				const UInt32 baked = _sync.Bake(shader, isData) iferr_return;
				if (baked != SPK_NONE)
				{
					const UInt32 node = _build.Add(SPK_NODE_IMAGE) iferr_return;
					Place(Placement(), _build.nodes[node].inputs[1].value);
					_build.nodes[node].texture = baked;
					_build.SetInput(node, 0, 1.0);
					return node;
				}
				GePrint(FormatString("Octa: the Octane texture \"@\" has no counterpart and became grey", shader->GetName()));
				return Constant(Vector(0.5));
			}
		}
	}

	maxon::Result<void> Emission(BaseShader* shader)
	{
		iferr_scope;
		const BaseContainer& data = shader->GetDataInstanceRef();
		spkMaterial& m = _build.values;
		const Bool body = shader->GetType() == OCT_BLACK_BODY;
		if (!body && shader->GetType() != OCT_TEXTURE_EMISSION)
			return maxon::OK;
		// The power is a flux unless it is given for every square metre.
		const Float power = data.GetFloat(body ? 2021 : 2171, 100.0) / PI / (_emitterArea > 0.0 ? _emitterArea : 1.0);
		Vector color = body ? BlackBody(data.GetFloat(2020, 6500.0), _sync.GetDocument()) : Vector(1.0);
		if (BaseShader* texture = Link(data, body ? 2024 : 2170))
		{
			if (texture->GetType() == OCT_RGB)
				color *= Linear(texture->GetDataInstanceRef().GetVector(1200));
			else if (texture->GetType() == OCT_FLOAT)
				color *= texture->GetDataInstanceRef().GetFloat(1080);
			else
			{
				const UInt32 node = Texture(texture, false, 0) iferr_return;
				_build.Link(SPK_PIN_EMISSION, node) iferr_return;
			}
		}
		else
			color *= kEfficiency;
		// The distribution multiplies the light; pictures and photometric files are not read.
		if (const BaseShader* distribution = Link(data, body ? 2023 : 2172))
		{
			const BaseContainer& d = distribution->GetDataInstanceRef();
			if (distribution->GetType() == OCT_RGB)
				color *= Linear(d.GetVector(1200));
			else if (distribution->GetType() == OCT_FLOAT)
				color *= d.GetFloat(1080);
		}
		StorePositive(color, power, m.emission);
		// Light that is not visible on diffuse surfaces.
		if (!data.GetBool(body ? 2028 : 2177, true))
			m.flags |= SPK_MATERIAL_EMIT_SEEN_ONLY;
		return maxon::OK;
	}

	maxon::Result<void> Displace(BaseShader* shader)
	{
		iferr_scope;
		const BaseContainer& data = shader->GetDataInstanceRef();
		BaseShader* picture = shader->GetType() == OCT_DISPLACEMENT ? Link(data, 2050) : nullptr;
		if (!picture)
			return maxon::OK;
		const Bool image = picture->GetType() == OCT_IMAGE;
		Displacement& target = _build.displacement;
		spkDisplacement& d = target.values;
		d.height3d = float(data.GetFloat(2052));
		d.invert = image && picture->GetDataInstanceRef().GetBool(1104) ? 1u : 0u;
		// Black stays in place. An inverted picture pushes inwards what it would have raised.
		d.midLevel = float(maxon::Clamp01((d.invert ? 1.0 : 0.0) + data.GetFloat(2054)));
		d.levelOfDetail = 1u << UInt32(maxon::ClampValue(data.GetInt32(2051, 10), Int32(8), Int32(13)));
		// The shift moves everything by a distance, which is another level that stays in place.
		if (d.height3d > 1e-6f)
			d.midLevel -= float(data.GetFloat(2053)) / d.height3d;
		// Older versions of Octane had no direction, so the numbers of the filter are one less there.
		const Int32 first = data.GetType(2057) == DA_REAL ? 2056 : 2057;
		const Int32 filter = data.GetInt32(first);
		target.filter = filter == 1 ? Displacement::Filter::BOX : filter == 2 ? Displacement::Filter::GAUSSIAN : Displacement::Filter::NONE;
		target.filterRadius = float(data.GetFloat(first + 1, 1.0));
		target.reduces = true;
		const Placement place = image ? GetPlacement(picture->GetDataInstanceRef(), 1110) : Placement();
		float placed[4];
		Place(place, placed);
		d.scale[0] = placed[0];
		d.scale[1] = placed[1];
		d.offset[0] = placed[2];
		d.offset[1] = placed[3];
		d.rotation = float(place.turn);
		return image ? _sync.LoadHeights(GetPictureName(picture->GetDataInstanceRef()), target) : _sync.LoadShaderHeights(picture, target);
	}

	MaterialSync& _sync;
	const ColorSpace& _colors;
	const TextureTag* _tag;
	MaterialBuild& _build;
	Int32 _depth;
	Float _emitterArea;             // square metres; 0: power per square metre
	Bool _plain = false;            // the picture holds directions
	Bool _relief = false;          // heights: only slopes matter, so nothing is cut off
};

const BaseContainer* FindTag(BaseObject* op, Int32 type)
{
	const BaseTag* tag = op ? op->GetTag(type) : nullptr;
	return tag ? &tag->GetDataInstanceRef() : nullptr;
}

} // namespace

Bool IsOctaneMaterial(const BaseMaterial* material)
{
	if (!material)
		return false;
	switch (material->GetType())
	{
		case OCT_MATERIAL:
		case OCT_MIX_MATERIAL:
		case OCT_PORTAL:
		case OCT_COMPOSITE:
		case OCT_LAYERED:
		case OCT_CLIPPING:
		case OCT_SHADOW_CATCHER:
		case OCT_STANDARD_SURFACE:
		case OCT_HAIR: return true;
		default: return false;
	}
}

// Area of the polygons below an object, of a selection when it has a name.
static Float MeasureArea(BaseObject* op, const Matrix& parent, const maxon::String& selection, Int32 depth)
{
	if (!op || depth > 20)
		return 0.0;
	const Matrix m = parent * op->GetMl();
	if (BaseObject* deformed = op->GetDeformCache())
		return MeasureArea(deformed, parent, selection, depth + 1);
	if (BaseObject* cache = op->GetCache())
	{
		Float sum = 0.0;
		for (BaseObject* part = cache; part; part = part->GetNext())
			sum += MeasureArea(part, m, selection, depth + 1);
		return sum;
	}
	Float sum = 0.0;
	if (op->IsInstanceOf(Opolygon) && !op->GetBit(BIT_CONTROLOBJECT))
	{
		const PolygonObject* mesh = static_cast<const PolygonObject*>(op);
		const BaseSelect* chosen = nullptr;
		if (selection.IsPopulated())
			for (BaseTag* tag = op->GetFirstTag(); tag; tag = tag->GetNext())
				if (tag->IsInstanceOf(Tpolygonselection) && tag->GetName() == selection)
					chosen = static_cast<SelectionTag*>(tag)->GetBaseSelect();
		const Vector* points = mesh->GetPointR();
		const CPolygon* polygons = mesh->GetPolygonR();
		for (Int32 i = 0; points && polygons && i < mesh->GetPolygonCount(); ++i)
		{
			if (selection.IsPopulated() && !(chosen && chosen->IsSelected(i)))
				continue;
			const CPolygon& p = polygons[i];
			sum += 0.5 * Cross(m.sqmat * (points[p.c] - points[p.a]), m.sqmat * (points[p.d] - points[p.b])).GetLength();
		}
	}
	for (BaseObject* child = op->GetDown(); child; child = child->GetNext())
		sum += MeasureArea(child, m, selection, depth + 1);
	return sum;
}

Float GetOctaneEmitterArea(BaseMaterial* material, const TextureTag* tag)
{
	if (!tag || material->GetType() != OCT_MATERIAL)
		return 0.0;
	const BaseShader* shader = static_cast<const BaseShader*>(material->GetDataInstanceRef().GetLink(kEmission, material->GetDocument(), Xbase));
	if (!shader || !material->GetDataInstanceRef().GetBool(kUseEmission, true))
		return 0.0;
	const Bool body = shader->GetType() == OCT_BLACK_BODY;
	if ((!body && shader->GetType() != OCT_TEXTURE_EMISSION) || shader->GetDataInstanceRef().GetBool(body ? 2027 : 2175, true))
		return 0.0;
	BaseObject* op = const_cast<TextureTag*>(tag)->GetObject();
	GeData restriction;
	GetData(tag, TEXTURETAG_RESTRICTION, restriction);
	const Matrix up = op && op->GetUp() ? op->GetUp()->GetMg() : Matrix();
	return maxon::Max(MeasureArea(op, up, restriction.GetString(), 0) * 1e-4, 1e-4);
}

maxon::Result<void> TranslateOctaneMaterial(BaseMaterial* material, const TextureTag* tag, MaterialSync& sync, const ColorSpace& colors, MaterialBuild& build)
{
	return Reader(sync, colors, tag, build, 0, GetOctaneEmitterArea(material, tag)).Read(material);
}

void ReadOctaneObjectTag(BaseObject* op, ObjectOptions& options)
{
	// Octane counts to 20, here the last one stands for all from 8 on.
	if (const BaseContainer* light = FindTag(op, OCT_LIGHT_TAG))
		options.lightId = maxon::ClampValue(light->GetInt32(1165, 1), Int32(1), Int32(8));
	const BaseContainer* data = FindTag(op, OCT_OBJECT_TAG);
	if (!data)
		return;
	options.visibility = data->GetFloat(1282, 1.0) <= 0.0 ? 0u : (data->GetBool(1283, true) ? SPK_VISIBLE_CAMERA : 0u) | SPK_VISIBLE_INDIRECT
		| (data->GetBool(1284, true) ? SPK_VISIBLE_SHADOW : 0u);
	constexpr Int32 kMaskEnabled = 1327;
	if (data->GetInt32(1326) == kMaskEnabled)
	{
		// Whatever is ticked lights the object.
		options.lightMask = (data->GetBool(1329, true) ? 0u : 1u << SPK_LIGHT_ID_SUN) | (data->GetBool(1330, true) ? 0u : 1u << SPK_LIGHT_ID_ENVIRONMENT);
		for (Int32 i = 0; i < 8; ++i)
			options.lightMask |= data->GetBool(1331 + i, true) ? 0u : 1u << i;
	}
	if (data->GetBool(1303))
	{
		// Thickness is measured across.
		options.curves = options.hair = true;
		options.curveRoot = 0.5 * maxon::Max(data->GetFloat(1305, 0.1), 1e-4);
		options.curveTip = 0.5 * maxon::Max(data->GetFloat(1306, 0.1), 0.0);
	}
}

Bool ReadOctaneParticles(BaseObject* op, OctaneParticles& particles)
{
	const BaseContainer* data = FindTag(op, OCT_OBJECT_TAG);
	constexpr Int32 kGeometry = 1;      // the others build volumes
	if (!data || data->GetInt32(1295) != kGeometry)
		return false;
	particles.size = maxon::Max(data->GetFloat(1301, 1.0), 0.0);
	const GeData& list = data->GetData(1302);
	particles.models = list.GetType() == CUSTOMDATATYPE_INEXCLUDE_LIST ? list.GetCustomDataType<InExcludeData>() : nullptr;
	return particles.size > 0.0;
}

Bool IsOctaneVolume(const BaseObject* op) { return op->GetType() == OCT_VOLUME; }

// The file of a sequence for the time of the document.
static Filename GetFrameFile(const BaseContainer& data, const BaseDocument* doc)
{
	Filename name = data.GetFilename(10003);
	if (!name.IsPopulated())
		name = Filename(data.GetString(10003));
	const Int32 first = data.GetInt32(10013), last = data.GetInt32(10014);
	if (last > first)
	{
		Int32 frame = doc->GetTime().GetFrame(doc->GetFps()) + data.GetInt32(10012);
		const Int32 count = last - first + 1;
		frame = data.GetBool(10032) ? first + ((frame - first) % count + count) % count : maxon::ClampValue(frame, first, last);
		name = OctaneFrameName(name, frame, data.GetInt32(10015));
	}
	Filename path;
	if (name.IsPopulated() && (GenerateTexturePath(doc->GetDocumentPath(), name, Filename(), &path) || GenerateTexturePath(doc->GetDocumentPath(), name.GetFile(), Filename(), &path)))
		return path;
	return name;
}

Bool ReadOctaneVolume(BaseObject* op, OctaneVolume& volume)
{
	const BaseDocument* doc = op->GetDocument();
	const BaseContainer& data = op->GetDataInstanceRef();
	constexpr Int32 kFile = 2;
	const Bool generated = data.GetInt32(10031, kFile) == 1;
	if (!doc || (!generated && data.GetInt32(10031, kFile) != kFile))
		return false;
	if (!generated)
		volume.file = GetFrameFile(data, doc);
	// Millimetre, centimetre, decimetre, metre, .. , inch, foot, yard, furlong, mile.
	constexpr Float kUnits[] = { 0.1, 1.0, 10.0, 100.0, 1e3, 1e4, 1e5, 2.54, 30.48, 91.44, 20116.8, 160934.4 };
	volume.unit = kUnits[maxon::ClampValue(data.GetInt32(10011, 4), Int32(1), Int32(SIZEOF(kUnits) / SIZEOF(Float))) - 1];
	auto link = [doc](const BaseContainer& c, Int32 id) { return static_cast<const BaseShader*>(c.GetLink(id, doc, Xbase)); };
	const Float scales[3] = { data.GetFloat(10020, 1.0), data.GetFloat(10021, 1.0), data.GetFloat(10022, 1.0) };
	Vector absorption(1.0), scattering(1.0);
	Float density = 1.0;
	const BaseShader* emission = nullptr;
	const BaseShader* medium = link(data, 10024);
	const Int32 type = medium ? medium->GetType() : 0;
	if (type == OCT_STANDARD_VOLUME)
	{
		const BaseContainer& d = medium->GetDataInstanceRef();
		// Weight and colour of the scattering; the rest of the density absorbs.
		density = Average(link(d, 2021), Vector(d.GetFloat(2020, 1.0))).x;
		const Float weight = Average(link(d, 2029), Vector(d.GetFloat(2028, 1.0))).x;
		scattering = Average(link(d, 2031), d.GetVector(2030, Vector(0.5))) * weight;
		scattering = Vector(maxon::Clamp01(scattering.x), maxon::Clamp01(scattering.y), maxon::Clamp01(scattering.z));
		absorption = Vector(1.0) - scattering;
		volume.anisotropy = d.GetFloat(2033);
		const Int32 mode = d.GetInt32(2040);
		if (mode == 3)
		{
			volume.kelvin = d.GetFloat(2047, 1.0) * d.GetFloat(2050, 5000.0);
			volume.flame = d.GetFloat(2041, 1.0) * d.GetFloat(2051, 1.0);
		}
		else if (mode > 0)
		{
			volume.kelvin = 6500.0;
			volume.flame = d.GetFloat(2041, 1.0) * Average(link(d, 2044), d.GetVector(2043, Vector(1.0))).GetAverage();
		}
	}
	else if (type == OCT_VOLUME_MEDIUM || type == OCT_SCATTERING || type == OCT_ABSORPTION)
	{
		const BaseContainer& d = medium->GetDataInstanceRef();
		const Bool full = type == OCT_VOLUME_MEDIUM, clear = type == OCT_ABSORPTION;
		density = d.GetFloat(full ? 2322 : clear ? 2001 : 2024, 1.0);
		absorption = Average(link(d, full ? 2320 : clear ? 2000 : 2020), Vector(0.0));
		if (d.GetBool(full ? 2323 : clear ? 2003 : 2026))
			absorption = Vector(1.0) - absorption;
		scattering = clear ? Vector(0.0) : Average(link(d, full ? 2324 : 2021), Vector(0.0));
		volume.anisotropy = clear ? 0.0 : d.GetFloat(full ? 2326 : 2022);
		emission = clear ? nullptr : link(d, full ? 2327 : 2023);
	}
	else
	{
		// Objects from before the medium had a node of its own.
		absorption = Average(link(data, 10004), absorption);
		scattering = Average(link(data, 10005), scattering);
		emission = link(data, 10006);
		volume.anisotropy = data.GetFloat(10016);
	}
	absorption *= scales[0];
	scattering *= scales[1];
	const Vector sum = absorption + scattering;
	// One density for all colours: the strongest decides, and the others lose in the colour of the smoke.
	volume.extinction = maxon::Max(sum.GetMax(), 0.0) * maxon::Max(density, 0.0) * 0.01;
	for (Int32 k = 0; k < 3; ++k)
		volume.albedo[k] = sum[k] > 0.0 ? maxon::Clamp01(scattering[k] / sum[k]) : 0.0;
	volume.anisotropy = maxon::ClampValue(volume.anisotropy, -0.95, 0.95);
	volume.densityGrid = data.GetInt32(scattering.GetMax() > 0.0 ? 10018 : 10017, 1);
	volume.flameGrid = data.GetInt32(10019, 5);
	if (emission && (emission->GetType() == OCT_BLACK_BODY || emission->GetType() == OCT_TEXTURE_EMISSION))
	{
		const BaseContainer& d = emission->GetDataInstanceRef();
		const Bool body = emission->GetType() == OCT_BLACK_BODY;
		volume.kelvin = body ? d.GetFloat(2020, 6500.0) : 6500.0;
		// The same rule as for surfaces; how Octane weighs the light of a flame has not been measured.
		volume.flame = d.GetFloat(body ? 2021 : 2171, 100.0) / PI * Average(link(d, body ? 2024 : 2170), Vector(kEfficiency)).GetAverage();
	}
	volume.flame *= scales[2];
	return (generated || volume.file.IsPopulated()) && volume.extinction > 0.0;
}

Bool ReadOctaneLight(BaseObject* op, Float area, OctaneLight& light)
{
	const BaseContainer* data = FindTag(op, OCT_LIGHT_TAG);
	if (!data)
		return false;
	// The power is a flux unless it is given for every square metre.
	const Float exitance = data->GetBool(1161, true) ? data->GetFloat(1151, 100.0) / (data->GetBool(1166, true) ? 1.0 : maxon::Max(area, 1e-6)) : 0.0;
	Vector color(1.0);
	if (data->GetInt32(1159) == 0)
		color = BlackBody(data->GetFloat(1152, 6500.0), op->GetDocument());
	else if (const BaseList2D* texture = data->GetLink(1155, op->GetDocument(), Xbase))
	{
		const BaseContainer& t = static_cast<const BaseShader*>(texture)->GetDataInstanceRef();
		color = texture->GetType() == OCT_RGB ? t.GetVector(1200) : texture->GetType() == OCT_FLOAT ? Vector(t.GetFloat(1080)) : Vector(1.0);
	}
	light.radiance = color * (exitance / PI);
	light.twoSided = data->GetBool(1172);
	light.visible = data->GetBool(1163, true) && data->GetFloat(1162, 1.0) > 0.0 && data->GetFloat(1158, 1.0) > 0.0;
	return true;
}

Bool ReadOctaneDaylight(BaseObject* op, OctaneDaylight& daylight)
{
	const BaseContainer* data = FindTag(op, OCT_DAYLIGHT_TAG);
	if (!data)
		return false;
	daylight.turbidity = maxon::Max(data->GetFloat(1230, 2.2), 0.1) / 2.2;
	daylight.power = maxon::Max(data->GetFloat(1231, 1.0), 0.0);
	daylight.northOffset = data->GetFloat(1232) * PI;
	daylight.sunSize = maxon::Max(data->GetFloat(1236, 1.0), 0.1);
	daylight.mix = data->GetBool(1237);
	daylight.physical = data->GetInt32(1233, 1) != 1;
	// The sky itself comes out paler than the colour that is set.
	auto pale = [](const Vector& c) { return Vector(Sqrt(maxon::Max(c.x, 0.0)), Sqrt(maxon::Max(c.y, 0.0)), Sqrt(maxon::Max(c.z, 0.0))); };
	daylight.skyColor = pale(data->GetVector(1234, Vector(0.05, 0.3, 1.0)));
	daylight.sunsetColor = data->GetVector(1235, Vector(0.6, 0.12, 0.02));
	daylight.groundColor = data->GetVector(1246);
	daylight.fogRadius = 0.0;
	BaseDocument* doc = op->GetDocument();
	const BaseList2D* medium = data->GetBool(1260, true) ? data->GetLink(1240, doc, Xbase) : nullptr;
	if (medium && medium->GetType() == OCT_SCATTERING)
	{
		const BaseContainer& m = medium->GetDataInstanceRef();
		// Constant textures only: fog has no coordinates.
		auto value = [&](Int32 id) {
			const BaseList2D* shader = m.GetLink(id, doc, Xbase);
			if (!shader)
				return Vector(0.0);
			const BaseContainer& s = shader->GetDataInstanceRef();
			return shader->GetType() == OCT_RGB ? s.GetVector(1200) : shader->GetType() == OCT_FLOAT ? Vector(s.GetFloat(1080)) : Vector(0.5);
		};
		Vector absorption = value(2020);
		const Vector scattering = value(2021);
		if (m.GetBool(2026))
			absorption = Vector(1.0) - absorption;
		absorption = Vector(maxon::Max(absorption.x, 0.0), maxon::Max(absorption.y, 0.0), maxon::Max(absorption.z, 0.0));
		const Vector sum = absorption + scattering;
		for (Int32 k = 0; k < 3; ++k)
			daylight.fogAlbedo[k] = sum[k] > 0.0 ? scattering[k] / sum[k] : 0.0;
		// Octane counts in metres.
		daylight.fogDensity = maxon::Max(m.GetFloat(2024, 1.0), 0.0) * sum.GetAverage() * 0.01;
		daylight.fogRadius = daylight.fogDensity > 0.0 ? maxon::Max(data->GetFloat(1241, 1.0), 0.0) * 100.0 : 0.0;
	}
	return true;
}

Bool ReadOctaneSky(BaseObject* op, OctaneSky& sky)
{
	const BaseContainer* data = FindTag(op, OCT_SKY_TAG);
	if (!data)
		return false;
	sky.power = maxon::Max(data->GetFloat(1151, 1.0), 0.0);
	sky.rotation = data->GetFloat(1154) * PI2;
	sky.offset = data->GetFloat(1155);
	sky.background = data->GetInt32(1162) == 1;
	sky.reflected = data->GetBool(1160);
	sky.refracted = data->GetBool(1161);
	if (BaseShader* shader = static_cast<BaseShader*>(const_cast<BaseList2D*>(data->GetLink(1150, op->GetDocument(), Xbase))))
	{
		const BaseContainer& s = shader->GetDataInstanceRef();
		if (shader->GetType() == OCT_RGB)
			sky.color = s.GetVector(1200);
		else if (shader->GetType() == OCT_FLOAT)
			sky.color = Vector(s.GetFloat(1080));
		else
		{
			sky.picture = shader->GetType() == Xbitmap ? GetFilename(shader, BITMAPSHADER_FILENAME) : s.GetFilename(1100);
			if (shader->GetType() == OCT_IMAGE && s.GetInt32(2001) > s.GetInt32(2000))
				sky.picture = OctaneFrameName(sky.picture, PictureFrame(s, op->GetDocument()), 0);
		}
	}
	return true;
}

namespace
{

// The same settings have other numbers on a camera and in the settings of the document.
struct ImagerIds
{
	Int32 exposure, gamma, film, vignetting, saturation, saturateToWhite, whiteBalance, compression, gammaFirst;
	Int32 post, bloom, glare, rays, angle, cutoff;
};
constexpr ImagerIds kCameraImager = { 1424, 1427, 1428, 1429, 1430, 1435, 1436, 1454, 1471, 1520, 1521, 1522, 1523, 1524, 1539 };
constexpr ImagerIds kDocumentImager = { 3041, 3044, 3045, 3046, 3047, 3052, 3053, 3054, 3056, 3101, 3100, 3104, 3105, 3102 };

void ReadImager(const BaseContainer& data, const ImagerIds& id, spkPostSettings& post)
{
	post.exposure = float(maxon::Max(data.GetFloat(id.exposure, 1.0), 0.0));
	post.highlightCompression = float(maxon::Clamp01(data.GetFloat(id.compression)));
	post.vignetting = float(maxon::Clamp01(data.GetFloat(id.vignetting)));
	post.saturation = float(maxon::Max(data.GetFloat(id.saturation, 1.0), 0.0));
	post.saturateToWhite = float(maxon::Clamp01(data.GetFloat(id.saturateToWhite)));
	const Vector white = data.GetVector(id.whiteBalance, Vector(1.0));
	StorePositive(white.IsZero() ? Vector(1.0) : white, 1.0, post.whiteBalance);
	const Float gamma = maxon::Max(data.GetFloat(id.gamma, 1.0), 0.05);
	post.filmGamma = float(gamma);
	post.filmGammaFirst = data.GetBool(id.gammaFirst, true) ? 1u : 0u;
	Int32 film = data.GetInt32(id.film);
	if (film < 5000)
		film += 5000;
	// Linear specifies the display power law itself. sRGB has a linear toe and cannot be undone by dividing gamma by 2.2.
	post.linearResponse = film == 5400 ? 1u : 0u;
	if (film > 5400)
		post.gamma = float(gamma);
	post.film = GetFilm(film);
}

void ReadPost(const BaseContainer& data, const ImagerIds& id, spkPostSettings& post)
{
	if (!data.GetBool(id.post))
		return;
	// Measured on finished pictures: bloom shares out all light, glare adds a glow around emitters and an even
	// veil over the picture, in proportion to both. Bloom and glow give every doubling of the distance the same part.
	const Float power = maxon::Max(data.GetFloat(id.bloom), 0.0), glare = maxon::Max(data.GetFloat(id.glare), 0.0);
	post.bloom = float(1.0 - Exp(-power / 80.0));
	post.glow = float(maxon::Clamp01(power * glare * 0.0004));
	post.veil = float(maxon::Clamp01(power * glare * 0.0055));
	post.bloomCutoff = float(maxon::Max(id.cutoff ? data.GetFloat(id.cutoff) : 0.0, 0.0));
}

constexpr Int32 kOwnSettings = 1005;    // the render settings hold a kernel of their own

} // namespace

void ReadOctaneCamera(BaseObject* camera, CameraOptions& options)
{
	const BaseContainer* data = FindTag(camera, OCT_CAMERA_TAG);
	const BaseDocument* doc = camera->GetDocument();
	const BaseContainer* settings = doc ? doc->GetDataInstanceRef().GetContainerInstance(kSettings) : nullptr;
	if (data && data->GetBool(1423, true))
		ReadImager(*data, kCameraImager, options.post);
	else if (settings && settings->GetType(kDocumentImager.exposure) == DA_REAL)
		ReadImager(*settings, kDocumentImager, options.post);
	if (data)
		ReadPost(*data, kCameraImager, options.post);
	if (settings && !(data && data->GetBool(kCameraImager.post)))
		ReadPost(*settings, kDocumentImager, options.post);
	if (!data)
		return;
	options.lensRadius = maxon::Max(data->GetFloat(1412), 0.0);
	options.depthOfField = options.lensRadius > 0.0;
	options.autoFocus = data->GetBool(1419);
	options.apertureAspect = maxon::Max(data->GetFloat(1459, 1.0), 0.01);
	if (!options.autoFocus)
		options.focusDistance = maxon::Max(data->GetFloat(1418), 0.0);
	// A rounded opening has no corners whatever their number.
	if (data->GetFloat(1476, 1.0) < 0.5)
	{
		options.blades = maxon::ClampValue(data->GetInt32(1474, 6), Int32(3), Int32(64));
		options.bladeRotation = data->GetFloat(1475);
	}
	options.distortion = data->GetFloat(1443);
}

Bool ReadOctaneKernel(const BaseDocument* doc, OctaneKernel& kernel)
{
	const BaseContainer* data = doc ? doc->GetDataInstanceRef().GetContainerInstance(kSettings) : nullptr;
	if (!data || data->GetType(3001) != DA_LONG)
		return false;
	// The render settings can replace what the dialog says.
	if (const RenderData* render = const_cast<BaseDocument*>(doc)->GetActiveRenderData())
		for (const BaseVideoPost* p = const_cast<RenderData*>(render)->GetFirstVideoPost(); p; p = p->GetNext())
			if (p->GetType() == OCT_RENDERER && p->GetDataInstanceRef().GetBool(kOwnSettings))
				data = p->GetDataInstance();
	const Int32 type = data->GetInt32(3001);
	const Bool direct = type == 1, metropolis = type == 3;
	// A document left on the info channels renders like path tracing.
	kernel.type = direct ? SPK_KERNEL_DIRECT_LIGHTING : metropolis ? SPK_KERNEL_PMC : type == 4 ? SPK_KERNEL_PHOTON_TRACING : SPK_KERNEL_PATH_TRACING;
	kernel.giMode = spkGiMode(maxon::ClampValue(data->GetInt32(3012, 1), Int32(0), Int32(2)));
	kernel.aoDistance = data->GetFloat(3002, 3.0) * 100.0;      // Octane counts in metres
	kernel.diffuseDepth = data->GetInt32(direct ? 3005 : metropolis ? 3080 : 3060, 16);
	kernel.specularDepth = direct ? maxon::Max(data->GetInt32(3006, 2), data->GetInt32(3007, 5)) : data->GetInt32(metropolis ? 3093 : 3069, 16);
	kernel.causticBlur = direct ? 0.0 : maxon::Clamp01(data->GetFloat(metropolis ? 3091 : 3068, 0.02));
	kernel.clamp = direct ? 0.0 : maxon::Max(data->GetFloat(metropolis ? 3094 : 3070, 1e6), 0.0);
	if (kernel.clamp > 1e5)
		kernel.clamp = 0.0;
	kernel.filterSize = maxon::ClampValue(data->GetFloat(direct ? 3008 : metropolis ? 3087 : 3064, 1.2), 0.1, 16.0);
	kernel.nestedGlass = data->GetBool(direct ? 3292 : metropolis ? 3114 : type == 4 ? 3929 : 3112) || (direct && data->GetBool(3191));
	kernel.alphaChannel = data->GetBool(direct ? 3004 : metropolis ? 3089 : 3066);
	kernel.keepEnvironment = data->GetBool(direct ? 3010 : metropolis ? 3090 : 3067, true);
	return true;
}

} // namespace spektra
