#include "octane_document.h"

#include "customgui_gradient.h"
#include "ttexture.h"
#include "xbitmap.h"

#include "maxon/utilities/gfx_image_functions_color_conversions.h"

namespace spektra
{

namespace
{

// Plugin ids of the parts of Octane, as they appear in documents.
enum : Int32
{
	OCT_MATERIAL = 1029501,
	OCT_FALLOFF = 1029503, OCT_RGB = 1029504, OCT_FLOAT = 1029506, OCT_IMAGE = 1029508, OCT_COLOR_CORRECTION = 1029512, OCT_GRADIENT = 1029513,
	OCT_MULTIPLY = 1029516, OCT_MARBLE = 1029523, OCT_BLACK_BODY = 1029641, OCT_TEXTURE_EMISSION = 1029642, OCT_DIRT = 1029975, OCT_TRANSFORM = 1030961,
	OCT_PROJECTION = 1031460, OCT_DISPLACEMENT = 1031901, OCT_NOISE = 1033698,
	OCT_CAMERA_TAG = 1029524, OCT_LIGHT_TAG = 1029526, OCT_SKY_TAG = 1029643, OCT_DAYLIGHT_TAG = 1029754
};

// Parameters of materials come as a colour, a number, a texture and the share of the texture.
struct Channel
{
	Int32 color, number, texture;
};
constexpr Int32 kType = 2509, kDiffuse = 2510, kSpecular = 2513, kFilmIndex = 2538, kIndex = 2551, kDispersion = 2552, kEmission = 2557, kDisplacement = 2580;
constexpr Channel kDiffuseChannel = { 2515, 2518, 2517 }, kSpecularChannel = { 2522, 2523, 2524 }, kRoughnessChannel = { 2531, 2532, 2533 }, kFilmChannel = { 2536, 2537, 2535 },
	kBumpChannel = { 2540, 2541, 2539 }, kNormalChannel = { 2543, 2544, 2542 }, kOpacityChannel = { 2546, 2547, 2545 }, kTransmissionChannel = { 2554, 2556, 2555 };

// Without a texture emitters of Octane turn this share of their power into light.
constexpr Float kEfficiency = 0.025;

Vector Temperature(Float kelvin)
{
	const maxon::Color c = maxon::ColorTemperatureToRGB(maxon::ClampValue(kelvin, 1000.0, 12000.0));
	const Vector v(maxon::Max(c.r, 0.0), maxon::Max(c.g, 0.0), maxon::Max(c.b, 0.0));
	return v / maxon::Max(0.2126 * v.x + 0.7152 * v.y + 0.0722 * v.z, 1e-3);
}

class Reader
{
public:
	Reader(MaterialSync& sync, const ColorSpace& colors, const TextureTag* tag, MaterialBuild& build) : _sync(sync), _colors(colors), _tag(tag), _build(build) { }

	maxon::Result<void> Read(BaseMaterial* material)
	{
		iferr_scope;
		const BaseContainer& data = material->GetDataInstanceRef();
		spkMaterial& m = _build.values;
		const Int32 type = data.GetInt32(kType, kDiffuse);
		const Bool glass = type == kSpecular, matte = type == kDiffuse;
		m.ior = float(maxon::Max(data.GetFloat(kIndex, 1.5), 1.0));
		if (glass)
		{
			Pin(data, kTransmissionChannel, SPK_PIN_BASE_COLOR, true, 1.0) iferr_return;
			m.transmission = 1.0f;
			m.dispersion = float(maxon::Max(data.GetFloat(kDispersion), 0.0));
		}
		else
		{
			Pin(data, kDiffuseChannel, SPK_PIN_BASE_COLOR, true, 0.0) iferr_return;
		}
		if (matte)
		{
			m.specular[0] = m.specular[1] = m.specular[2] = 0.0f;
			m.roughness = 1.0f;
		}
		else
		{
			Pin(data, kSpecularChannel, SPK_PIN_SPECULAR, true, 1.0) iferr_return;
			Pin(data, kRoughnessChannel, SPK_PIN_ROUGHNESS, false, 0.0) iferr_return;
			Pin(data, kFilmChannel, SPK_PIN_FILM_THICKNESS, false, 0.0) iferr_return;
			m.filmIor = float(maxon::Max(data.GetFloat(kFilmIndex, 1.45), 1.0));
		}
		Pin(data, kOpacityChannel, SPK_PIN_OPACITY, false, 1.0) iferr_return;
		// Relief needs a texture to mean anything.
		for (const auto& relief : { maxon::Pair<Int32, spkPin>(kBumpChannel.texture, SPK_PIN_BUMP), maxon::Pair<Int32, spkPin>(kNormalChannel.texture, SPK_PIN_NORMAL) })
			if (BaseShader* shader = Link(data, relief.first))
			{
				const UInt32 node = Texture(shader, true, 0) iferr_return;
				_build.Link(relief.second, node) iferr_return;
			}
		if (BaseShader* emission = Link(data, kEmission))
		{
			Emission(emission) iferr_return;
		}
		if (BaseShader* displacement = Link(data, kDisplacement))
		{
			Displace(displacement) iferr_return;
		}
		return maxon::OK;
	}

private:
	BaseShader* Link(const BaseContainer& data, Int32 id) const
	{
		return static_cast<BaseShader*>(const_cast<BaseList2D*>(data.GetLink(id, _sync.GetDocument(), Xbase)));
	}

	Vector Linear(const Vector& color) const { return _colors.ToLinear(color); }

	maxon::Result<void> Pin(const BaseContainer& data, const Channel& channel, spkPin pin, Bool color, Float fallback)
	{
		iferr_scope;
		if (BaseShader* shader = Link(data, channel.texture))
		{
			const UInt32 node = Texture(shader, !color, 0) iferr_return;
			return _build.Link(pin, node);
		}
		// A black colour leaves it to the number, except for the diffuse colour, which has none.
		const Vector c = data.GetVector(channel.color);
		const Float number = data.GetFloat(channel.number, fallback);
		const Bool useColor = color ? !c.IsZero() || pin == SPK_PIN_BASE_COLOR && fallback == 0.0 : !c.IsZero();
		const Vector value = useColor ? Linear(c) : Vector(number);
		spkMaterial& m = _build.values;
		switch (pin)
		{
			case SPK_PIN_BASE_COLOR: StorePositive(value, 1.0, m.baseColor); break;
			case SPK_PIN_SPECULAR: StorePositive(value, 1.0, m.specular); break;
			case SPK_PIN_ROUGHNESS: m.roughness = float(maxon::Clamp01(value.GetAverage())); break;
			case SPK_PIN_FILM_THICKNESS: m.filmThickness = float(maxon::Max(value.GetAverage(), 0.0)); break;
			case SPK_PIN_OPACITY: m.opacity = float(maxon::Clamp01(value.GetAverage())); break;
			default: break;
		}
		return maxon::OK;
	}

	struct Placement
	{
		Float scaleU = 1.0, scaleV = 1.0, moveU = 0.0, moveV = 0.0, turn = 0.0;
	};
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

	Filename GetPictureName(const BaseContainer& data) const
	{
		// The path of the author's computer is of no use, the name next to the document usually is.
		Filename name = data.GetFilename(1100);
		if (!name.IsPopulated())
			name = Filename(data.GetString(1100));
		Filename path;
		if (name.IsPopulated() && GenerateTexturePath(_sync.GetDocument()->GetDocumentPath(), name.GetFile(), Filename(), &path))
			return path;
		return name;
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
			case OCT_IMAGE:
			case Xbitmap:
			{
				const Bool own = shader->GetType() == Xbitmap;
				const Bool linear = !own && data.GetFloat(1102, 2.2) < 1.3;
				const UInt32 picture = _sync.GetPicture(own ? GetFilename(shader, BITMAPSHADER_FILENAME) : GetPictureName(data), isData && (own || linear) ? true : linear, SPK_WRAP_REPEAT) iferr_return;
				if (picture == SPK_NONE)
					return Constant(Vector(0.5));
				const Float power = own ? 1.0 : data.GetFloat(1109, 1.0);
				const BaseShader* projection = own ? nullptr : Link(data, 1111);
				const Placement place = GetPlacement(data, 1110);
				UInt32 node = SPK_NONE;
				if (projection && projection->GetType() == OCT_PROJECTION && projection->GetDataInstanceRef().GetInt32(1360) == 2)
				{
					node = _build.Add(SPK_NODE_TRIPLANAR) iferr_return;
					// One tile is a metre.
					_build.SetInput(node, 1, 0.01 / place.scaleU);
				}
				else
				{
					node = _build.Add(SPK_NODE_IMAGE) iferr_return;
					Place(place, _build.nodes[node].inputs[1].value);
					_build.SetInput(node, 2, place.turn);
				}
				_build.nodes[node].texture = picture;
				_build.SetInput(node, 0, power);
				if (!own && data.GetBool(1104))
					_build.nodes[node].flags |= SPK_NODE_INVERT_FLAG;
				return node;
			}
			case OCT_MULTIPLY:
			{
				const UInt32 node = _build.Add(SPK_NODE_MULTIPLY) iferr_return;
				Input(data, 1140, node, 0, isData, depth) iferr_return;
				Input(data, 1141, node, 1, isData, depth) iferr_return;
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
				_build.SetInput(node, 0, maxon::Max(data.GetFloat(1242, 10.0), 1e-3));
				_build.SetInput(node, 1, data.GetFloat(1240, 1.0));
				if (data.GetBool(1243))
					_build.nodes[node].flags |= SPK_NODE_INVERT_FLAG;
				return node;
			}
			case OCT_COLOR_CORRECTION:
			{
				const UInt32 node = _build.Add(SPK_NODE_COLOR_CORRECTION) iferr_return;
				Input(data, 1050, node, 0, isData, depth) iferr_return;
				_build.SetInput(node, 1, data.GetFloat(1053, 1.0));
				_build.SetInput(node, 2, maxon::Max(data.GetFloat(1058, 1.0), 0.01));
				_build.SetInput(node, 5, data.GetFloat(1057, 1.0));
				if (data.GetBool(1051))
					_build.nodes[node].flags |= SPK_NODE_INVERT_FLAG;
				return node;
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
			{
				// Marble has no counterpart; a turbulence looks closest.
				const Bool marble = shader->GetType() == OCT_MARBLE;
				const Placement place = GetPlacement(data, marble ? 1130 : 1224);
				const UInt32 node = _build.Add(SPK_NODE_NOISE) iferr_return;
				_build.nodes[node].variant = marble ? 2u : 1u;
				_build.SetInput(node, 0, 0.01 / place.scaleU);
				_build.SetInput(node, 1, Float(maxon::ClampValue(data.GetInt32(marble ? 1123 : 1225, 5), Int32(1), Int32(10))));
				_build.SetInput(node, 3, maxon::ClampValue(data.GetFloat(marble ? 1133 : 1230, 0.5), 0.0, 1.0));
				return node;
			}
			default:
				GePrint(FormatString("Octa: the Octane texture \"@\" has no counterpart and became grey", shader->GetName()));
				return Constant(Vector(0.5));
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
		const Float power = data.GetFloat(body ? 2021 : 2171, 100.0) / PI;
		Vector color = body ? Temperature(data.GetFloat(2020, 6500.0)) : Vector(1.0);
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
		StorePositive(color, power, m.emission);
		return maxon::OK;
	}

	maxon::Result<void> Displace(BaseShader* shader)
	{
		iferr_scope;
		const BaseContainer& data = shader->GetDataInstanceRef();
		BaseShader* picture = shader->GetType() == OCT_DISPLACEMENT ? Link(data, 2050) : nullptr;
		if (!picture || picture->GetType() != OCT_IMAGE)
			return maxon::OK;
		Displacement& target = _build.displacement;
		spkDisplacement& d = target.values;
		d.height3d = float(data.GetFloat(2052));
		// Half of the height goes inwards. The scenes this was compared with are only right that way.
		d.midLevel = float(maxon::Clamp01(0.5 + data.GetFloat(2053)));
		d.levelOfDetail = 1u << UInt32(maxon::ClampValue(data.GetInt32(2051, 10), Int32(8), Int32(11)));
		const Placement place = GetPlacement(picture->GetDataInstanceRef(), 1110);
		float placed[4];
		Place(place, placed);
		d.scale[0] = placed[0];
		d.scale[1] = placed[1];
		d.offset[0] = placed[2];
		d.offset[1] = placed[3];
		d.rotation = float(place.turn);
		return _sync.LoadHeights(GetPictureName(picture->GetDataInstanceRef()), target);
	}

	MaterialSync& _sync;
	const ColorSpace& _colors;
	const TextureTag* _tag;
	MaterialBuild& _build;
};

const BaseContainer* FindTag(BaseObject* op, Int32 type)
{
	const BaseTag* tag = op ? op->GetTag(type) : nullptr;
	return tag ? &tag->GetDataInstanceRef() : nullptr;
}

} // namespace

Bool IsOctaneMaterial(const BaseMaterial* material) { return material && material->GetType() == OCT_MATERIAL; }

maxon::Result<void> TranslateOctaneMaterial(BaseMaterial* material, const TextureTag* tag, MaterialSync& sync, const ColorSpace& colors, MaterialBuild& build)
{
	return Reader(sync, colors, tag, build).Read(material);
}

Bool ReadOctaneLight(BaseObject* op, Float area, OctaneLight& light)
{
	const BaseContainer* data = FindTag(op, OCT_LIGHT_TAG);
	if (!data)
		return false;
	// The power is a flux unless it is given for every square metre.
	const Float exitance = data->GetFloat(1151, 100.0) / (data->GetBool(1161) ? 1.0 : maxon::Max(area, 1e-6));
	light.radiance = Temperature(data->GetFloat(1152, 6500.0)) * (exitance * kEfficiency / PI);
	light.visible = data->GetBool(1163, true);
	return true;
}

Bool ReadOctaneDaylight(BaseObject* op, OctaneDaylight& daylight)
{
	const BaseContainer* data = FindTag(op, OCT_DAYLIGHT_TAG);
	if (!data)
		return false;
	daylight.turbidity = maxon::Max(data->GetFloat(1230, 2.2), 0.1) / 2.2;
	daylight.power = maxon::Max(data->GetFloat(1231, 1.0), 0.0);
	daylight.sunSize = maxon::Max(data->GetFloat(1236, 1.0), 0.1);
	return true;
}

Bool ReadOctaneSky(BaseObject* op, OctaneSky& sky)
{
	const BaseContainer* data = FindTag(op, OCT_SKY_TAG);
	if (!data)
		return false;
	sky.power = maxon::Max(data->GetFloat(1151, 1.0), 0.0);
	sky.rotation = data->GetFloat(1154) * PI2;
	if (BaseShader* shader = static_cast<BaseShader*>(const_cast<BaseList2D*>(data->GetLink(1150, op->GetDocument(), Xbase))))
		sky.picture = shader->GetType() == Xbitmap ? GetFilename(shader, BITMAPSHADER_FILENAME) : shader->GetDataInstanceRef().GetFilename(1100);
	return true;
}

void ReadOctaneCamera(BaseObject* camera, CameraOptions& options)
{
	const BaseContainer* data = FindTag(camera, OCT_CAMERA_TAG);
	if (!data)
		return;
	if (data->GetBool(1423, true))
		options.post.exposure = float(maxon::Max(data->GetFloat(1424, 1.0), 0.0));
	if (data->GetBool(1461))
		options.post.bloom = float(maxon::Clamp01(data->GetFloat(1474) * 0.01));
}

} // namespace spektra
