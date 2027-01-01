#include "render_videopost.h"

#include "c4d_symbols.h"
#include "plugin_ids.h"
#include "octane_document.h"
#include "engine_loader.h"
#include "render_options.h"
#include "vpspektra.h"

namespace
{

struct Layer
{
	const Char* name;
	Int32 image;            // spkImage
	Bool light;             // converted like the picture, otherwise raw data
};

const Layer g_lightLayers[] = {
	{ "Octa Diffuse Direct", SPK_IMAGE_AOV + SPK_AOV_DIFFUSE_DIRECT, true },
	{ "Octa Diffuse Indirect", SPK_IMAGE_AOV + SPK_AOV_DIFFUSE_INDIRECT, true },
	{ "Octa Reflection Direct", SPK_IMAGE_AOV + SPK_AOV_REFLECTION_DIRECT, true },
	{ "Octa Reflection Indirect", SPK_IMAGE_AOV + SPK_AOV_REFLECTION_INDIRECT, true },
	{ "Octa Refraction", SPK_IMAGE_AOV + SPK_AOV_REFRACTION, true },
	{ "Octa Subsurface", SPK_IMAGE_AOV + SPK_AOV_SUBSURFACE, true },
	{ "Octa Volume", SPK_IMAGE_AOV + SPK_AOV_VOLUME, true },
	{ "Octa Emission", SPK_IMAGE_AOV + SPK_AOV_EMISSION, true },
	{ "Octa Environment", SPK_IMAGE_AOV + SPK_AOV_ENVIRONMENT, true },
};
const Layer g_geometryLayers[] = {
	{ "Octa Albedo", SPK_IMAGE_ALBEDO, true },
	{ "Octa Normal", SPK_IMAGE_NORMAL_DEPTH, false },
	{ "Octa Geometric Normal", SPK_IMAGE_AOV + SPK_AOV_GEOMETRIC_NORMAL, false },
	{ "Octa Position", SPK_IMAGE_AOV + SPK_AOV_POSITION, false },
	{ "Octa UV", SPK_IMAGE_AOV + SPK_AOV_UV, false },
	{ "Octa Depth", -1, false },
};
constexpr Int32 kCryptoLayers = 3;      // two ranks each

// MurmurHash3 x86 32, as the Cryptomatte specification asks for.
UInt32 MurmurHash(const Char* key, Int length)
{
	auto rotate = [](UInt32 x, Int32 r) { return (x << r) | (x >> (32 - r)); };
	const UChar* data = reinterpret_cast<const UChar*>(key);
	UInt32 h = 0;
	Int i = 0;
	for (; i + 4 <= length; i += 4)
	{
		UInt32 k = UInt32(data[i]) | UInt32(data[i + 1]) << 8 | UInt32(data[i + 2]) << 16 | UInt32(data[i + 3]) << 24;
		k = rotate(k * 0xcc9e2d51u, 15) * 0x1b873593u;
		h = rotate(h ^ k, 13) * 5u + 0xe6546b64u;
	}
	UInt32 k = 0;
	for (Int j = length - 1; j >= i; --j)
		k = (k << 8) | data[j];
	if (length > i)
		h ^= rotate(k * 0xcc9e2d51u, 15) * 0x1b873593u;
	h ^= UInt32(length);
	h = (h ^ (h >> 16)) * 0x85ebca6bu;
	h = (h ^ (h >> 13)) * 0xc2b2ae35u;
	return h ^ (h >> 16);
}

// Name hash as a float that is neither denormal, infinite nor NaN.
maxon::Result<Float32> CryptomatteId(const maxon::String& name)
{
	iferr_scope;
	const maxon::BaseArray<Char> text = name.GetCString() iferr_return;
	UInt32 h = MurmurHash(text.GetFirst(), text.GetCount());
	const UInt32 exponent = (h >> 23) & 255u;
	if (exponent == 0 || exponent == 255)
		h ^= 1u << 23;
	Float32 id;
	CopyMemType(reinterpret_cast<const UChar*>(&h), reinterpret_cast<UChar*>(&id), 4);
	return id;
}

} // namespace

class SpektraRenderer : public VideoPostData
{
	INSTANCEOF(SpektraRenderer, VideoPostData)

public:
	static NodeData* Alloc() { return NewObjClear(SpektraRenderer); }

	virtual Bool Init(GeListNode* node, Bool isCloneInit) override
	{
		if (!isCloneInit)
			spektra::InitRenderSettings(static_cast<BaseVideoPost*>(node)->GetDataInstanceRef());
		return SUPER::Init(node, isCloneInit);
	}

	// Settings that the chosen kernel does not use are greyed out.
	virtual Bool GetDEnabling(const GeListNode* node, const DescID& id, const GeData& data, DESCFLAGS_ENABLE flags, const BaseContainer* itemdesc) const override
	{
		const BaseDocument* doc = node->GetDocument();
		const spektra::RenderOptions o = spektra::ReadRenderOptions(static_cast<const BaseVideoPost*>(node)->GetDataInstanceRef(), doc);
		spektra::OctaneKernel octane;
		const Bool available = spektra::ReadOctaneKernel(doc, octane), taken = available && o.octaneKernel && o.kernel != SPK_KERNEL_INFO;
		const Bool info = o.kernel == SPK_KERNEL_INFO, direct = o.kernel == SPK_KERNEL_DIRECT_LIGHTING;
		if (taken)
			switch (id[0].id)
			{
				// These come from the settings of Octane.
				case VP_SPEKTRA_GI_MODE:
				case VP_SPEKTRA_AO_DISTANCE:
				case VP_SPEKTRA_DIFFUSE_DEPTH:
				case VP_SPEKTRA_SPECULAR_DEPTH:
				case VP_SPEKTRA_DEPTH:
				case VP_SPEKTRA_FILTER_SIZE:
				case VP_SPEKTRA_CAUSTIC_BLUR:
				case VP_SPEKTRA_CLAMP:
				case VP_SPEKTRA_ALPHA_CHANNEL:
				case VP_SPEKTRA_KEEP_ENVIRONMENT: return false;
				default: break;
			}
		switch (id[0].id)
		{
			case VP_SPEKTRA_OCTANE_KERNEL: return available;
			case VP_SPEKTRA_INFO_CHANNEL:
			case VP_SPEKTRA_INFO_BUMP: return info;
			case VP_SPEKTRA_INFO_SCALE: return info && (o.info == SPK_INFO_Z_DEPTH || o.info == SPK_INFO_POSITION);
			case VP_SPEKTRA_GI_MODE: return direct;
			case VP_SPEKTRA_AO_DISTANCE: return (direct && o.giMode == SPK_GI_AMBIENT_OCCLUSION) || (info && o.info == SPK_INFO_AMBIENT_OCCLUSION);
			case VP_SPEKTRA_DIFFUSE_DEPTH: return !info && !(direct && o.giMode != SPK_GI_DIFFUSE);
			case VP_SPEKTRA_SPECULAR_DEPTH:
			case VP_SPEKTRA_SCATTER_DEPTH:
			case VP_SPEKTRA_DEPTH:
			case VP_SPEKTRA_CLAMP:
			case VP_SPEKTRA_CAUSTIC_BLUR:
			case VP_SPEKTRA_IRRADIANCE:
			case VP_SPEKTRA_DENOISER: return !info;
			case VP_SPEKTRA_KEEP_ENVIRONMENT: return o.alphaChannel;
			case VP_SPEKTRA_AI_LIGHT: return !info && o.kernel != SPK_KERNEL_PHOTON_TRACING;
			case VP_SPEKTRA_AI_LIGHT_STRENGTH: return !info && o.kernel != SPK_KERNEL_PHOTON_TRACING && o.aiLight;
			case VP_SPEKTRA_DEEP: return o.kernel != SPK_KERNEL_PMC;
			case VP_SPEKTRA_DEEP_SAMPLES:
			case VP_SPEKTRA_DEEP_TOLERANCE:
			case VP_SPEKTRA_DEEP_FILE: return o.kernel != SPK_KERNEL_PMC && o.deep;
			case VP_SPEKTRA_PHOTON_DEPTH:
			case VP_SPEKTRA_PHOTON_RADIUS:
			case VP_SPEKTRA_PHOTON_COUNT: return o.kernel == SPK_KERNEL_PHOTON_TRACING;
			case VP_SPEKTRA_EXPLORATION: return o.kernel == SPK_KERNEL_PMC;
			case VP_SPEKTRA_ADAPTIVE: return !info && o.kernel != SPK_KERNEL_PMC;
			case VP_SPEKTRA_NOISE_THRESHOLD:
			case VP_SPEKTRA_MIN_SAMPLES:
			case VP_SPEKTRA_EXPECTED_EXPOSURE:
			case VP_SPEKTRA_GROUP_PIXELS: return !info && o.kernel != SPK_KERNEL_PMC && o.adaptive;
			default: return SUPER::GetDEnabling(node, id, data, flags, itemdesc);
		}
	}

	virtual Bool RenderEngineCheck(const BaseVideoPost* node, Int32 id) const override
	{
		switch (id)
		{
			case RENDERSETTING_STATICTAB_ANTIALIASING:
			case RENDERSETTING_STATICTAB_OPTIONS:
			case RENDERSETTING_STATICTAB_STEREO:
			case RENDERSETTING_STATICTAB_OVERRIDEMAT:
				return false;
			default:
				return true;
		}
	}

	virtual void AllocateBuffers(BaseVideoPost* node, Render* render, BaseDocument* doc) override
	{
		const spektra::RenderOptions options = spektra::ReadRenderOptions(node->GetDataInstanceRef(), doc);
		_layers.Flush();
		_crypto.Flush();
		auto add = [&](const Char* name, Int32 image, Bool light) {
			const Int32 id = render->AllocateBufferFX(VPBUFFER_POSTEFFECT, String(name), 32, true);
			if (id != NOTOK)
				_layers.Append(Pass{ id, image, light }) iferr_ignore("the layer is just missing"_s);
		};
		if (options.lightPasses)
			for (const Layer& layer : g_lightLayers)
				add(layer.name, layer.image, layer.light);
		if (options.geometryPasses)
			for (const Layer& layer : g_geometryLayers)
				add(layer.name, layer.image, layer.light);
		if (options.cryptomatte)
			for (Int32 which = 0; which < 2; ++which)
				for (Int32 i = 0; i < kCryptoLayers; ++i)
				{
					const Int32 id = render->AllocateBufferFX(VPBUFFER_POSTEFFECT,
						FormatString(which ? "CryptoMaterial0@"_s : "CryptoObject0@"_s, i), 32, true);
					_crypto.Append(id) iferr_ignore("the layer is just missing"_s);
				}
	}

	virtual RENDERRESULT Execute(BaseVideoPost* node, VideoPostStruct* vps) override
	{
		if (vps->vp != VIDEOPOSTCALL::RENDER || !vps->open)
			return RENDERRESULT::OK;
		if (*vps->error != RENDERRESULT::OK || (vps->thread && vps->thread->TestBreak()))
			return RENDERRESULT::OK;
		// Being registered as a renderer is not enough: without this call Cinema 4D still renders
		// its own tiles afterwards and overwrites the picture.
		if (vps->vd)
			vps->vd->SkipRenderProcess();
		// A card that was reset renders again with smaller pieces of work, once.
		iferr (Render(node, vps, 0.0))
		{
			if (spektra::IsEngineLoaded() && spektra::DeviceLost())
			{
				GePrint(FormatString("Octa: @. Rendering starts again.", err));
				iferr (Render(node, vps, 0.015))
				{
					GePrint(FormatString("Octa: @", err));
					return RENDERRESULT::FAILED;
				}
				return RENDERRESULT::OK;
			}
			GePrint(FormatString("Octa: @", err));
			return err.IsInstanceOf<maxon::OutOfMemoryError>() ? RENDERRESULT::OUTOFMEMORY : RENDERRESULT::FAILED;
		}
		return RENDERRESULT::OK;
	}

private:
	struct Pass
	{
		Int32 buffer;
		Int32 image;
		Bool light;
	};

	maxon::Result<void> Render(BaseVideoPost* node, VideoPostStruct* vps, Float64 pieceSeconds)
	{
		iferr_scope;
		VPBuffer* target = vps->render->GetBuffer(VPBUFFER_RGBA, NOTOK);
		if (!target)
			return maxon::IllegalStateError(MAXON_SOURCE_LOCATION, "Cinema 4D provided no image buffer."_s);
		const Int32 width = target->GetBw();
		const Int32 height = target->GetBh();
		const spektra::RenderOptions options = spektra::ReadRenderOptions(node->GetDataInstanceRef(), vps->doc);

		// One engine per render: material previews and Picture Viewer jobs may overlap.
		spkEngine engine = spektra::CreateEngine(options.memoryLimit) iferr_return;
		finally { spkDestroyEngine(engine); };
		// Small previews are done before anybody could help.
		if (vps->renderflags & RENDERFLAGS::EXTERNAL && options.samples > 8)
			spektra::ShareEngine(engine, vps->doc->GetDocumentName().GetString());
		if (pieceSeconds > 0.0)
		{
			spektra::Check(spkSetInteractive(engine, 0, pieceSeconds)) iferr_return;
		}

		spkRenderSettings image = {};
		image.width = UInt32(width);
		image.height = UInt32(height);
		options.Apply(image);
		image.seed = UInt32(vps->time.GetFrame(vps->fps));
		image.aovMask = options.GetAovMask();
		image.cryptomatte = options.cryptomatte;
		// Small previews of the material manager have no file to go with.
		const Bool deep = options.deep && options.kernel != SPK_KERNEL_PMC && Bool(vps->renderflags & RENDERFLAGS::EXTERNAL);
		image.deepSamples = deep ? UInt32(maxon::ClampValue(options.deepSamples, Int32(1), Int32(64))) : 0u;
		image.deepTolerance = float(options.deepTolerance);
		spektra::Check(spkSetRenderSettings(engine, &image)) iferr_return;

		spektra::SceneSync sync(engine);
		spektra::SyncOptions wanted = options.sync;
		wanted.pictureWidth = width;
		wanted.pictureHeight = height;
		wanted.finalPicture = true;
		sync.Sync(vps->doc, vps->render->GetBaseDraw(), wanted, vps->thread) iferr_return;

		spkPostSettings post = sync.GetCameraOptions().post;
		post.denoiser = options.denoiser;
		const maxon::BaseArray<Char> oidn = spektra::GetOidnPath() iferr_return;
		post.oidnLibrary = oidn.GetFirst();
		if (sync.GetLutSize() > 0)
		{
			post.lut = sync.GetLut().GetFirst();
			post.lutSize = sync.GetLutSize();
		}

		maxon::BaseArray<float> pixels;
		pixels.Resize(Int(width) * height * 4) iferr_return;
		Int32 nextUpdate = 1;
		for (Int32 done = 0; done < options.samples;)
		{
			// Whole samples only, so a user break keeps the picture rendered so far.
			spektra::Check(spkRender(engine, 1)) iferr_return;
			spkStats stats = {};
			spektra::Check(spkGetStats(engine, &stats)) iferr_return;
			done = Int32(stats.samples);        // those of other computers count as well
			const Bool stop = vps->thread && vps->thread->TestBreak();
			const Bool last = done >= options.samples || stop;
			if (done >= nextUpdate || last)
			{
				nextUpdate = done * 2;
				// The slow denoiser only runs on the final picture.
				spkPostSettings settings = post;
				if (!last && settings.denoiser == SPK_DENOISER_OIDN)
					settings.denoiser = SPK_DENOISER_SVGF;
				// Information channels are data, not light.
				const Bool light = options.kernel != SPK_KERNEL_INFO;
				spektra::Check(light ? spkProcessImage(engine, &settings, pixels.GetFirst(), size_t(pixels.GetCount()))
					: spkReadImage(engine, SPK_IMAGE_BEAUTY, pixels.GetFirst(), size_t(pixels.GetCount()))) iferr_return;
				WriteImage(target, pixels, width, height, vps, sync.GetColors(), light) iferr_return;
			}
			if (stop)
				break;
		}

		for (const Pass& pass : _layers)
		{
			VPBuffer* buffer = vps->render->GetBuffer(VPBUFFER_POSTEFFECT, pass.buffer);
			if (!buffer)
				continue;
			spektra::Check(spkReadImage(engine, spkImage(pass.image < 0 ? Int32(SPK_IMAGE_NORMAL_DEPTH) : pass.image),
				pixels.GetFirst(), size_t(pixels.GetCount()))) iferr_return;
			if (pass.image < 0)
				for (Int i = 0; i < pixels.GetCount(); i += 4)
					pixels[i] = pixels[i + 1] = pixels[i + 2] = pixels[i + 3];
			WriteImage(buffer, pixels, width, height, vps, sync.GetColors(), pass.light) iferr_return;
		}
		if (options.cryptomatte)
		{
			WriteCryptomatte(engine, vps, sync, width, height) iferr_return;
		}
		if (deep)
		{
			WriteDeep(engine, vps, options.deepFile) iferr_return;
		}
		return maxon::OK;
	}

	// Cinema 4D has no deep pictures, so the file is written here, one for every frame.
	static maxon::Result<void> WriteDeep(spkEngine engine, const VideoPostStruct* vps, const Filename& chosen)
	{
		iferr_scope;
		Filename name = chosen;
		if (!name.IsPopulated())
		{
			name = vps->render->GetRenderData().GetFilename(RDATA_PATH);
			if (!name.IsPopulated())
			{
				GePrint("Octa: the deep image was not saved, neither it nor the picture has a file name"_s);
				return maxon::OK;
			}
			name.ClearSuffix();
			name.SetFile(Filename(FormatString("@_deep", name.GetFileString())));
		}
		name.ClearSuffix();
		if (name.GetDirectory().GetString().IsEmpty())
			name = vps->doc->GetDocumentPath() + name;
		String frame = String::IntToString(vps->time.GetFrame(vps->fps));
		while (frame.GetLength() < 4)
			frame = FormatString("0@", frame);
		name.SetFile(Filename(FormatString("@_@.exr", name.GetFileString(), frame)));
		maxon::BaseArray<Char> path = maxon::String(name.GetString()).GetCString() iferr_return;
		path.Append(0) iferr_return;
		spektra::Check(spkWriteDeepImage(engine, path.GetFirst())) iferr_return;
		return maxon::OK;
	}

	maxon::Result<void> WriteCryptomatte(spkEngine engine, VideoPostStruct* vps, const spektra::SceneSync& sync, Int32 width, Int32 height)
	{
		iferr_scope;
		const Int entries = Int(width) * height * SPK_CRYPTOMATTE_RANKS;
		maxon::BaseArray<UInt32> ids;
		maxon::BaseArray<float> coverage;
		ids.Resize(entries) iferr_return;
		coverage.Resize(entries) iferr_return;
		maxon::BaseArray<Float32> line;
		for (Int32 which = 0; which < 2; ++which)
		{
			spektra::Check(spkReadCryptomatte(engine, UInt32(which), ids.GetFirst(), coverage.GetFirst(), size_t(entries))) iferr_return;
			maxon::BaseArray<Float32> hashes;
			const Int count = which == 0 ? sync.GetInstanceNames().GetCount() : sync.GetMaterialCount();
			for (Int i = 0; i < count; ++i)
			{
				maxon::String name = "default"_s;
				if (which == 0)
					name = sync.GetObjectNames()[sync.GetInstanceNames()[i]];
				else if (BaseMaterial* material = sync.GetMaterials().GetSource(UInt32(i)))
					name = material->GetName();
				const Float32 hash = CryptomatteId(name) iferr_return;
				hashes.Append(hash) iferr_return;
			}
			for (Int32 layer = 0; layer < kCryptoLayers; ++layer)
			{
				const Int slot = Int(which) * kCryptoLayers + layer;
				VPBuffer* buffer = slot < _crypto.GetCount() ? vps->render->GetBuffer(VPBUFFER_POSTEFFECT, _crypto[slot]) : nullptr;
				if (!buffer)
					continue;
				const Int32 components = buffer->GetCpp();
				line.Resize(Int(width) * components) iferr_return;
				for (Int32 y = 0; y < height; ++y)
				{
					for (Int32 x = 0; x < width; ++x)
					{
						const Int base = (Int(y) * width + x) * SPK_CRYPTOMATTE_RANKS + layer * 2;
						Float32 values[4] = {};
						for (Int32 k = 0; k < 2; ++k)
							if (ids[base + k] != SPK_NONE && Int(ids[base + k]) < hashes.GetCount())
							{
								values[k * 2] = hashes[ids[base + k]];
								values[k * 2 + 1] = coverage[base + k];
							}
						for (Int32 c = 0; c < components; ++c)
							line[Int(x) * components + c] = c < 4 ? values[c] : 0.0f;
					}
					buffer->SetLine(0, y, width, line.GetFirst(), 32, false);
				}
			}
		}
		return maxon::OK;
	}

	static maxon::Result<void> WriteImage(VPBuffer* target, const maxon::BaseArray<float>& pixels, Int32 width, Int32 height,
		const VideoPostStruct* vps, const spektra::ColorSpace& colors, Bool light)
	{
		iferr_scope;
		// The buffer holds output values. OCIO documents bake the view transform unless told not
		// to; with basic colour management IccConvert goes from linear to the output profile,
		// which is sRGB for integer and linear for floating point images. Its "inverse" argument
		// has to be false for that direction, contrary to the SDK documentation.
		const Bool bakeView = colors.ocio && vps->render->GetRenderData().GetBool(RDATA_BAKE_OCIO_VIEW_TRANSFORM_RENDER, true);
		const OcioConverterRef& converter = vps->doc->GetColorConverter();
		const Int32 components = target->GetCpp();
		maxon::BaseArray<Float32> line;
		line.Resize(Int(width) * components) iferr_return;
		for (Int32 y = 0; y < height; ++y)
		{
			for (Int32 x = 0; x < width; ++x)
			{
				const float* source = &pixels[(Int(y) * width + x) * 4];
				Vector32 color(source[0], source[1], source[2]);
				if (light && colors.ocio)
					color = Vector32(colors.linearToRender * Vector64(color));
				if (light && bakeView)
					color = converter->TransformColor(color, COLORSPACETRANSFORMATION::OCIO_RENDERING_TO_VIEW);
				Float32* out = &line[Int(x) * components];
				out[0] = color.x;
				out[1] = color.y;
				out[2] = color.z;
				for (Int32 c = 3; c < components; ++c)
					out[c] = source[3];
			}
			if (light && !colors.ocio)
				vps->render->IccConvert(line.GetFirst(), width, components, false);
			target->SetLine(0, y, width, line.GetFirst(), 32, false);
		}
		return maxon::OK;
	}

	maxon::BaseArray<Pass> _layers;
	maxon::BaseArray<Int32> _crypto;
};

Bool RegisterSpektraRenderer()
{
	return RegisterVideoPostPlugin(ID_SPEKTRA_RENDERER, GeLoadString(IDS_SPEKTRA_RENDERER),
		PLUGINFLAG_VIDEOPOST_ISRENDERER | PLUGINFLAG_VIDEOPOST_MULTIPASS, SpektraRenderer::Alloc, "VPspektra"_s, 0, 0);
}
