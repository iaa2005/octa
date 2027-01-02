// The Live Viewer: a dockable window that renders the active document while it is edited.
//
// The main thread owns the document. It reads the scene on a timer, whenever something changed.
// The render thread pauses in the middle of a sample then, which takes milliseconds.
//
// After a change the render thread starts with a picture just small enough to appear at once and
// goes up to the full size in steps as soon as the edits stop.
#include "live_viewer.h"

#include <filesystem>

#include "c4d_symbols.h"
#include "collect.h"
#include "gpu_monitor.h"
#include "ospektravectron.h"
#include "vpspektra.h"
#include "plugin_ids.h"
#include "library.h"
#include "node_editor.h"
#include "render_options.h"
#include "viewer_create.h"
#include "viewer_icons.h"
#include "viewer_settings.h"

namespace
{

// Commands accepted through SpecialEventAdd(ID_SPEKTRA_MESSAGES, command, value).
enum class Action : Int32
{
	START = 1,
	PAUSE = 2,              // value: 0 or 1
	STOP = 3,
	CLAY = 4,               // value: spkClayMode
	SUBSAMPLING = 5,        // value: 0 as needed, 1, 2, 4
	LOCK_RESOLUTION = 6,    // value: 0 or 1
	DENOISER = 7,           // value: spkDenoiser
	CHANNEL = 8,            // value: index into g_channels, 100 + spkKernel or 200 + spkInfoChannel
	PUBLISH = 9,            // writes the status into the world container of the viewer
	PICK_MATERIAL = 10,     // value: x | y << 16, in 1/65535 of the picture
	PICK_FOCUS = 11,        // same
	REGION = 12,            // value: x0 | y0 << 8 | x1 << 16 | y1 << 24, in 1/255; 0 removes it
	SAVE = 13,              // path: world container, STATUS_SAVE_PATH; .png or .exr
	CREATE_OBJECT = 14,     // value: NewObject
	CREATE_MATERIAL = 15,   // value: NewMaterial
	HOLD = 16,              // value: bits of Hold
	COLOR_SPACE = 17,       // value: View
	FILM_REGION = 18,       // value: 0 or 1
	STORE = 19,             // keeps the picture for comparison
	COMPARE = 20,           // value: 0 or 1
	NAVIGATE = 21,          // value: mouse button | (dx + 512) << 2 | (dy + 512) << 12
	SELECT_OBJECT = 22,     // like PICK_MATERIAL
	SCALE = 23,             // value: percent of the locked resolution
	MOTION_BLUR = 24,       // value: 0 or 1
	RESTART = 25,
	SETTINGS = 26,          // opens or closes the settings window
	NODE_EDITOR = 27,       // opens or closes the node editor; from 100 on its own commands follow
	VECTRON = 29,           // value: VECTRON_TYPE_...
	APPEARANCE = 30,        // value: bits of Appearance
	AUTO_EXPOSURE = 31,     // value: 0 or 1
	LIBRARY = 28            // opens or closes the material library; from 200 on its own commands follow
};

// Entries of the published status.
enum
{
	STATUS_RUNNING = 1,
	STATUS_SAMPLES,
	STATUS_WIDTH,
	STATUS_HEIGHT,
	STATUS_SYNCS,
	STATUS_GEOMETRY_READ,
	STATUS_GEOMETRY_SENT,
	STATUS_GEOMETRY_REFITTED,
	STATUS_SYNC_MS,
	STATUS_SPEED,
	STATUS_TRIANGLES,
	STATUS_MEMORY,
	STATUS_DENOISER,
	STATUS_PICKED,
	STATUS_FOCUS,
	STATUS_ERROR,
	STATUS_RESTARTS,
	STATUS_SERIAL,
	STATUS_SAVE_PATH,
	STATUS_SMALLEST_WIDTH,      // smallest picture since the last publication
	STATUS_KERNEL,              // spkKernel of the picture
	STATUS_CONVERGED,           // share of the picture that adaptive sampling has finished
	STATUS_GPU_LOAD,
	STATUS_GPU_TEMPERATURE,
	STATUS_APPEARANCE = 100     // kept between sessions
};

enum
{
	ID_PICTURE = 1000,
	ID_TOOLBAR,
	ID_TOOLS,
	ID_UPDATES,
	ID_COLOR_SPACE,
	ID_CHANNEL,
	ID_CHANNEL_LABEL,
	ID_SCALE,
	ID_ZOOM,
	ID_BUFFERS,

	ID_START,
	ID_RESTART,
	ID_PAUSE,
	ID_STOP,
	ID_SETTINGS,
	ID_LOCK,
	ID_CLAY,
	ID_REGION,
	ID_FILM_REGION,
	ID_PICK_FOCUS,
	ID_PICK_MATERIAL,
	ID_UPDATE_ALL,
	ID_UPDATE_CAMERA,
	ID_UPDATE_MATERIALS,
	ID_UPDATE_LIGHTS,
	ID_UPDATE_GEOMETRY,

	ID_MENU_COPY,
	ID_MENU_SAVE_PNG,
	ID_MENU_SAVE_JPG,
	ID_MENU_SAVE_TIF,
	ID_MENU_SAVE_EXR,
	ID_MENU_PICTURE_VIEWER,
	ID_MENU_IMPORT,
	ID_MENU_EXPORT,
	ID_MENU_COLLECT,
	ID_MENU_NODE_EDITOR,
	ID_MENU_C4D_NODE_EDITOR,
	ID_MENU_LIBRARY,
	ID_MENU_TEXTURE_MANAGER,
	ID_MENU_REMOVE_UNUSED,
	ID_MENU_REMOVE_DUPLICATES,
	ID_MENU_EMPTY_CACHE,
	ID_MENU_STORE,
	ID_MENU_COMPARE,
	ID_MENU_RENAME,
	ID_MENU_REMOVE,
	ID_MENU_REMOVE_ALL,
	ID_MENU_MOTION_BLUR,
	ID_MENU_AUTO_EXPOSURE,
	ID_MENU_SETTINGS,
	ID_MENU_FULL_SCREEN,
	ID_MENU_TOGGLE_INFO,
	ID_MENU_COLOR_PICKER,
	ID_MENU_HELP,
	ID_MENU_GPU_INFO,
	ID_MENU_LOG,
	ID_MENU_LICENSES,
	ID_MENU_SHOW_MENU,
	ID_MENU_SHOW_ICONS,
	ID_MENU_DARKER,
	ID_MENU_BRIGHTER,

	ID_SUBSAMPLING = 1100,      // + factor
	ID_DENOISER = 1110,         // + spkDenoiser
	ID_NEW_OBJECT = 1200,       // + NewObject
	ID_NEW_MATERIAL = 1300,     // + NewMaterial
	ID_NEW_VECTRON = 1400,      // + VECTRON_TYPE_...
	ID_ICON = 1500              // + bit of Appearance
};

// Commands of Cinema 4D itself.
constexpr Int32 kCommandNodeEditor = 465002211, kCommandTextureManager = 1029486;
constexpr Int32 kCommandRemoveUnused = 12168, kCommandRemoveDuplicates = 12211;

enum class Tool
{
	NONE,
	REGION,
	MATERIAL,
	FOCUS,
	OBJECT
};

// Colours of the shown picture. Same order as IDS_LV_VIEW_DOCUMENT and following.
enum class View : Int32
{
	DOCUMENT,                   // as set up in the project
	SRGB,
	LINEAR,
	ACES2065,
	ACESCG,
	COUNT
};

struct Channel
{
	Int32 name;
	Int32 image;                // spkImage; -1: depth
	Int32 aov;                  // spkAov that has to be recorded, or -1
	Bool light;
};

const Channel g_channels[] = {
	{ IDS_LV_BEAUTY, SPK_IMAGE_BEAUTY, -1, true },
	{ IDS_LV_DIFFUSE_DIRECT, SPK_IMAGE_AOV + SPK_AOV_DIFFUSE_DIRECT, SPK_AOV_DIFFUSE_DIRECT, true },
	{ IDS_LV_DIFFUSE_INDIRECT, SPK_IMAGE_AOV + SPK_AOV_DIFFUSE_INDIRECT, SPK_AOV_DIFFUSE_INDIRECT, true },
	{ IDS_LV_REFLECTION_DIRECT, SPK_IMAGE_AOV + SPK_AOV_REFLECTION_DIRECT, SPK_AOV_REFLECTION_DIRECT, true },
	{ IDS_LV_REFLECTION_INDIRECT, SPK_IMAGE_AOV + SPK_AOV_REFLECTION_INDIRECT, SPK_AOV_REFLECTION_INDIRECT, true },
	{ IDS_LV_REFRACTION, SPK_IMAGE_AOV + SPK_AOV_REFRACTION, SPK_AOV_REFRACTION, true },
	{ IDS_LV_SUBSURFACE, SPK_IMAGE_AOV + SPK_AOV_SUBSURFACE, SPK_AOV_SUBSURFACE, true },
	{ IDS_LV_EMISSION, SPK_IMAGE_AOV + SPK_AOV_EMISSION, SPK_AOV_EMISSION, true },
	{ IDS_LV_ALBEDO, SPK_IMAGE_ALBEDO, -1, true },
	{ IDS_LV_NORMAL, SPK_IMAGE_NORMAL_DEPTH, -1, false },
	{ IDS_LV_DEPTH, -1, -1, false },
	{ IDS_LV_UV, SPK_IMAGE_AOV + SPK_AOV_UV, SPK_AOV_UV, false },
};
constexpr Int32 kKernelBase = 100, kInfoBase = 200;       // entries of the channel list besides the passes

// What of the window is hidden. The first bits are the icons in the order of the menu GUI.
enum Appearance : Int32
{
	APPEARANCE_ICONS = 15,          // their number
	HIDE_COLOR = 1 << 11,
	HIDE_CHANNEL = 1 << 12,
	HIDE_SCALE = 1 << 13,
	HIDE_UPDATES = 1 << 14,
	HIDE_MENU = 1 << 20,
	HIDE_ALL_ICONS = 1 << 21,
	DARKER_ICONS = 1 << 22
};

constexpr Int32 kChannelCount = Int32(sizeof(g_channels) / sizeof(g_channels[0]));

struct Rectangle
{
	Int32 x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	Bool IsEmpty() const { return x1 <= x0 || y1 <= y0; }
};

// Region as fractions of the picture.
struct Region
{
	Float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	Bool IsEmpty() const { return x1 <= x0 || y1 <= y0; }
	Rectangle ToPixels(Int32 width, Int32 height) const
	{
		Rectangle r;
		r.x0 = maxon::ClampValue(Int32(Floor(x0 * width)), Int32(0), width - 1);
		r.y0 = maxon::ClampValue(Int32(Floor(y0 * height)), Int32(0), height - 1);
		r.x1 = maxon::ClampValue(Int32(Ceil(x1 * width)), r.x0 + 1, width);
		r.y1 = maxon::ClampValue(Int32(Ceil(y1 * height)), r.y0 + 1, height);
		return r;
	}
};

// ---- Rendering ---------------------------------------------------------------------------------

class RenderThread : public C4DThread
{
public:
	// Guards everything below up to imageLock.
	maxon::Spinlock engineLock;
	spkEngine engine = nullptr;
	spkPostSettings post;
	spkDenoiser denoiser = SPK_DENOISER_NONE;
	maxon::BaseArray<Char> oidn;
	maxon::BaseArray<float> lut;
	spektra::ColorSpace colors;
	OcioConverterRef converter;
	spkRenderSettings full = {};    // what the picture should become
	Bool restart = false;           // full or the scene changed
	Bool interactive = false;       // a smaller picture may come first
	Float64 lastChange = 0.0;
	Int32 reduction = 0;            // of the first picture: 0 as needed, or a fixed factor
	Int32 divisor = 1;              // of the current picture
	Int32 width = 0, height = 0;    // of the current picture
	Int32 smallestWidth = 0;        // since the last publication
	Int32 maxSamples = 1;
	Int32 channel = 0;
	Bool data = false;              // an information channel instead of light
	Rectangle region;
	Bool filmRegion = false;        // black outside the region
	Bool autoExposure = false;      // a neutral camera that adapts, for working on dark views
	Bool lost = false;              // the graphics card was reset, the engine is of no use any more
	View view = View::DOCUMENT;
	Int32 samples = 0;
	Float seconds = 0.0;
	spkStats stats = {};
	Bool develop = false;           // show the picture again even without a new sample
	maxon::String error;

	maxon::Spinlock imageLock;
	maxon::BaseArray<UChar> image;
	Int32 imageWidth = 0, imageHeight = 0;

	maxon::AtomicBool hold;         // the main thread wants the engine
	maxon::AtomicBool paused;
	maxon::AtomicInt32 serial;      // counts developed pictures

	virtual const Char* GetThreadName() override { return "SpektraLiveViewer"; }

	// Sends the settings for a picture reduced by a factor. Needs the lock.
	Bool Apply(Int32 factor)
	{
		spkRenderSettings s = full;
		if (factor > 1)
		{
			s.width = UInt32(maxon::Max(Int32(full.width) / factor, Int32(16)));
			s.height = UInt32(maxon::Max(Int32(full.height) / factor, Int32(16)));
		}
		divisor = factor;
		width = Int32(s.width);
		height = Int32(s.height);
		smallestWidth = smallestWidth > 0 ? maxon::Min(smallestWidth, width) : width;
		samples = 0;
		restart = false;
		_partial = false;
		if (spkSetRenderSettings(engine, &s) == SPK_OK)
			return true;
		error = String(spkGetLastError(), STRINGENCODING::UTF8);
		return false;
	}

	// The last developed picture as linear sRGB.
	Bool CopyLinear(maxon::BaseArray<Vector32>& pixels, Int32& w, Int32& h)
	{
		maxon::ScopedLock guard(engineLock);
		const Int count = Int(_developedWidth) * _developedHeight;
		if (count < 1 || _pixels.GetCount() < count * 4)
			return false;
		iferr (pixels.Resize(count))
			return false;
		for (Int i = 0; i < count; ++i)
			pixels[i] = Vector32(_pixels[i * 4], _pixels[i * 4 + 1], _pixels[i * 4 + 2]);
		w = _developedWidth;
		h = _developedHeight;
		return true;
	}

	virtual void Main() override
	{
		Float shown = 0.0, interval = 0.0;
		while (!TestBreak())
		{
			if (hold.LoadAcquire())
			{
				GeSleep(1);
				continue;
			}
			Bool worked = false;
			{
				maxon::ScopedLock guard(engineLock);
				const Bool active = engine && error.IsEmpty() && !paused.LoadAcquire() && full.width > 0;
				if (active)
					ChooseSize();
				// An interrupted sample is finished even when paused; the picture needs it.
				const Bool resumes = _partial && engine && error.IsEmpty();
				const Bool render = resumes || (active && error.IsEmpty() && samples < maxSamples);
				Bool complete = false;
				if (render)
				{
					const Float64 start = GeGetMilliSeconds();
					const spkResult result = spkRender(engine, 1);
					const Float64 elapsed = GeGetMilliSeconds() - start;
					if (result != SPK_OK && result != SPK_CANCELLED)
					{
						error = String(spkGetLastError(), STRINGENCODING::UTF8);
						lost = spektra::DeviceLost();
					}
					seconds += elapsed * 0.001;
					spkGetStats(engine, &stats);
					samples = Int32(stats.samples);
					complete = result == SPK_OK;
					_partial = result == SPK_CANCELLED;
					if (complete && !resumes)
						MeasureSpeed(elapsed);
				}
				else if (active && stats.graphsPending)
					spkGetStats(engine, &stats);
				const Bool last = complete && samples >= maxSamples;
				if (engine && error.IsEmpty() && samples > 0 && (complete || (!render && develop)) && !_partial
					&& (develop || last || samples == 1 || GeGetMilliSeconds() - shown > interval))
				{
					const Float64 start = GeGetMilliSeconds();
					iferr (Develop(samples >= maxSamples || paused.LoadAcquire()))
					{
						error = err.ToString();
						lost = spektra::DeviceLost();
					}
					spkGetStats(engine, &stats);
					develop = false;
					shown = GeGetMilliSeconds();
					// Developing takes at most a fifth of the time, once the first samples are visible.
					interval = maxon::ClampValue((shown - start) * 4.0, 60.0, 3000.0);
				}
				worked = render;
			}
			// Gives the main thread a chance to take the lock.
			GeSleep(worked ? 0 : 10);
		}
	}

private:
	// Decides on the size of the picture after changes and once they are over.
	void ChooseSize()
	{
		constexpr Float kFirstPicture = 30.0;       // milliseconds
		constexpr Float kQuiet = 140.0, kQuietFixed = 300.0;
		const Float64 now = GeGetMilliSeconds();
		const Bool mayReduce = reduction != 1 && region.IsEmpty();
		if (stats.graphsPending == 2)
		{
			// Newly compiled materials appear like any other change.
			stats.graphsPending = 0;
			restart = interactive = true;
			lastChange = now;
		}
		if (restart)
		{
			Int32 factor = 1;
			if (interactive && mayReduce)
			{
				factor = reduction;
				if (reduction == 0)
				{
					const Float pixels = Float(full.width) * Float(full.height);
					factor = _speed > 0.0 ? maxon::ClampValue(Int32(Ceil(Sqrt(pixels / (_speed * kFirstPicture)))), Int32(1), Int32(8)) : 4;
				}
			}
			seconds = 0.0;
			Apply(factor);
			return;
		}
		if (divisor > 1 && samples > 0 && now - lastChange > (reduction == 0 ? kQuiet : kQuietFixed))
		{
			// The last picture stays until the next is there. One step between only where the full size takes long.
			constexpr Float kLong = 800.0;      // milliseconds
			const Float whole = _speed > 0.0 ? Float(full.width) * Float(full.height) / _speed : 0.0;
			Apply(reduction == 0 && divisor > 3 && whole > kLong ? 2 : 1);
			lastChange = now;
		}
	}

	void MeasureSpeed(Float elapsed)
	{
		// The first sample also carries the preparations, which small pictures cannot save either.
		const Float speed = Float(width) * Float(height) / maxon::Max(elapsed, 0.1);
		_speed = _speed > 0.0 ? _speed * 0.6 + speed * 0.4 : speed;
	}

	Float _speed = 0.0;             // pixels per millisecond
	Bool _partial = false;          // the last sample was interrupted

	// The film, the gamma and the glow of a camera are made for one view. Seen from elsewhere the scene can be all black with them.
	maxon::Result<void> ChooseExposure(spkPostSettings& settings)
	{
		iferr_scope;
		spektra::Check(spkReadImage(engine, SPK_IMAGE_BEAUTY, _pixels.GetFirst(), size_t(_pixels.GetCount()))) iferr_return;
		const Rectangle r = region.IsEmpty() ? Rectangle{ 0, 0, width, height } : region;
		Float64 sum = 0.0;
		Int count = 0;
		for (Int32 y = r.y0; y < r.y1; ++y)
			for (Int32 x = r.x0; x < r.x1; ++x)
			{
				const float* p = &_pixels[(Int(y) * width + x) * 4];
				const Float64 light = 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2];
				if (!(light > 1e-7))
					continue;
				sum += Ln(light);
				++count;
			}
		spkInitPostSettings(&settings);
		if (count > 0)
			settings.exposure = float(ClampValue(0.16 / Exp(sum / Float64(count)), 1e-4, 1e5));
		settings.highlightCompression = 0.6f;
		return maxon::OK;
	}

	maxon::Result<void> Develop(Bool final)
	{
		iferr_scope;
		const Int count = Int(width) * height;
		_pixels.Resize(count * 4) iferr_return;
		_line.Resize(count) iferr_return;
		Channel source = g_channels[channel];
		source.light &= !data;
		if (channel == 0 && !data)
		{
			spkPostSettings settings = post;
			if (autoExposure)
			{
				ChooseExposure(settings) iferr_return;
			}
			settings.denoiser = denoiser;
			// The slow denoiser runs at 8, 16, 32 .. samples and on the final picture.
			if (denoiser == SPK_DENOISER_OIDN && !final && (samples < 8 || (samples & (samples - 1)) != 0))
				settings.denoiser = SPK_DENOISER_SVGF;
			settings.temporal = 1;
			settings.oidnLibrary = oidn.GetFirst();
			if (!lut.IsEmpty())
				settings.lut = lut.GetFirst();
			spektra::Check(spkProcessImage(engine, &settings, _pixels.GetFirst(), size_t(_pixels.GetCount()))) iferr_return;
		}
		else
		{
			spektra::Check(spkReadImage(engine, spkImage(source.image < 0 ? Int32(SPK_IMAGE_NORMAL_DEPTH) : source.image), _pixels.GetFirst(),
				size_t(_pixels.GetCount()))) iferr_return;
		}
		Float32 farthest = 0.0f;
		if (source.image < 0)
			for (Int i = 0; i < count; ++i)
				farthest = maxon::Max(farthest, _pixels[i * 4 + 3]);
		for (Int i = 0; i < count; ++i)
		{
			const float* p = &_pixels[i * 4];
			Vector32 c(p[0], p[1], p[2]);
			if (source.image < 0)
				c = Vector32(p[3] > 0.0f && farthest > 0.0f ? 1.0f - p[3] / farthest : 0.0f);
			else if (source.image == SPK_IMAGE_NORMAL_DEPTH)
				c = c * 0.5f + Vector32(0.5f);
			if (source.light && view == View::DOCUMENT && colors.ocio)
				c = Vector32(colors.linearToRender * Vector64(c));
			else if (source.light && view == View::ACES2065)
				c = Vector32(0.439633f * c.x + 0.382989f * c.y + 0.177378f * c.z, 0.089776f * c.x + 0.813439f * c.y + 0.096784f * c.z,
					0.017541f * c.x + 0.111547f * c.y + 0.870912f * c.z);
			else if (source.light && view == View::ACESCG)
				c = Vector32(0.613097f * c.x + 0.339523f * c.y + 0.047379f * c.z, 0.070194f * c.x + 0.916354f * c.y + 0.013452f * c.z,
					0.020616f * c.x + 0.109570f * c.y + 0.869815f * c.z);
			_line[i] = c;
		}
		_developedWidth = width;
		_developedHeight = height;
		if (source.light && (view == View::DOCUMENT || view == View::SRGB))
		{
			if (colors.ocio && view == View::DOCUMENT)
				converter->TransformColors(_line.GetFirst(), count, COLORSPACETRANSFORMATION::OCIO_RENDERING_TO_VIEW);
			else
				BasicTransformColors(_line.GetFirst(), count, COLORSPACETRANSFORMATION::LINEAR_TO_SRGB);
		}

		maxon::ScopedLock guard(imageLock);
		const Bool fresh = imageWidth != width || imageHeight != height;
		if (fresh)
		{
			image.Resize(count * 3) iferr_return;
			ClearMemType(image.GetFirst(), image.GetCount());
			imageWidth = width;
			imageHeight = height;
		}
		// Outside the region the previous picture stays, or nothing in a film region.
		if (filmRegion && !region.IsEmpty())
			ClearMemType(image.GetFirst(), image.GetCount());
		const Rectangle r = region.IsEmpty() ? Rectangle{ 0, 0, width, height } : region;
		for (Int32 y = r.y0; y < r.y1; ++y)
			for (Int32 x = r.x0; x < r.x1; ++x)
			{
				const Vector32& c = _line[Int(y) * width + x];
				UChar* out = &image[(Int(y) * width + x) * 3];
				for (Int32 k = 0; k < 3; ++k)
				{
					const Float32 v = c[k];
					out[k] = UChar(v > 0.0f ? maxon::Min(v, 1.0f) * 255.0f + 0.5f : 0.0f);      // NaN becomes black
				}
			}
		serial.SwapAdd(1);
		return maxon::OK;
	}

	maxon::BaseArray<float> _pixels;
	maxon::BaseArray<Vector32> _line;
	Int32 _developedWidth = 0, _developedHeight = 0;
};

// ---- Pictures ----------------------------------------------------------------------------------

// A picture kept for comparison.
struct StoredPicture
{
	AutoAlloc<BaseBitmap> bitmap;
	maxon::String name;
};

// Text drawn as "label: value" pairs; values have their own colour.
struct Piece
{
	maxon::String text;
	Bool value = false;
};
using Line = maxon::BaseArray<Piece>;

const Vector kLabelColor(0.8), kValueColor(0.42, 0.88, 0.68), kInfoColor(0.95, 0.65, 0.2), kPanelColor(0.2), kBarColor(0.13);

enum Block
{
	BLOCK_DEVICE = 0,
	BLOCK_SPILLED,
	BLOCK_TEXTURES,
	BLOCK_MEMORY,
	BLOCK_COUNT
};

class LiveViewerDialog;

class PictureArea : public GeUserArea
{
public:
	explicit PictureArea(LiveViewerDialog& dialog) : _dialog(dialog) { }

	virtual Bool GetMinSize(Int32& w, Int32& h) override
	{
		w = 320;
		h = 180;
		return true;
	}
	virtual void Sized(Int32 w, Int32 h) override;
	virtual void DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg) override;
	virtual Bool InputEvent(const BaseContainer& msg) override;
	virtual Int32 Message(const BaseContainer& msg, BaseContainer& result) override;

	// Copies the developed picture; returns false without one.
	Bool Update(RenderThread& thread);
	Bool HasPicture() const { return _hasPicture; }
	BaseBitmap* GetBitmap() { return _hasPicture ? static_cast<BaseBitmap*>(_bitmap) : nullptr; }
	Bool Save(const Filename& name, Int32 format = FILTER_PNG) const
	{
		return _hasPicture && _bitmap->Save(name, format, nullptr, SAVEBIT::NONE) == IMAGERESULT::OK;
	}

	// Size available to the picture, without the lines above and below.
	Int32 GetPictureWidth() const { return maxon::Max(GetWidth(), Int32(16)); }
	Int32 GetPictureHeight() const { return maxon::Max(GetHeight() - kTop - GetBottom(), Int32(16)); }

	Bool ToggleInfo() { _hidden = _hidden ? 0 : ~0u; Redraw(); return true; }
	void ToggleColorPicker() { _picker = !_picker; Redraw(); }
	void SetZoom(Float zoom) { _zoom = maxon::ClampValue(zoom, 0.1, 32.0); if (_zoom == 1.0) _panX = _panY = 0.0; Redraw(); }
	Float GetZoom() const { return _zoom; }
	void SetCompare(StoredPicture* stored) { _stored = stored; Redraw(); }
	Bool IsComparing() const { return _stored != nullptr; }

	Line info, progress, blocks[BLOCK_COUNT];
	Float done = 0.0;

private:
	static constexpr Int32 kTop = 18, kLine = 18, kProgress = 3;
	Int32 GetBottom() const { return kLine + kProgress; }

	Rectangle GetFrame() const;
	void Place(Float x, Float y, Float& u, Float& v) const
	{
		const Rectangle frame = GetFrame();
		u = maxon::Clamp01((x - frame.x0) / (frame.x1 - frame.x0));
		v = maxon::Clamp01((y - frame.y0) / (frame.y1 - frame.y0));
	}
	Int32 GetLineWidth(const Line& line) const
	{
		Int32 width = 0;
		for (const Piece& piece : line)
			width += DrawGetTextWidth(piece.text);
		return width;
	}
	void DrawLineOfText(const Line& line, Int32 x, Int32 y, const Vector& label);
	void DragRegion(Float mx, Float my);
	template <typename MOVE> void Drag(Int32 button, Float mx, Float my, const MOVE& move);

	LiveViewerDialog& _dialog;
	AutoAlloc<BaseBitmap> _bitmap;
	Bool _hasPicture = false;
	Bool _dragging = false;
	Region _drag;
	Float _zoom = 1.0, _panX = 0.0, _panY = 0.0;
	UInt32 _hidden = 0;             // bits of the blocks clicked away
	Rectangle _blockPlaces[BLOCK_COUNT], _mainTab, _denoisedTab;
	StoredPicture* _stored = nullptr;
	Float _split = 0.5;             // of the frame, left: the stored picture
	Bool _picker = false;
	Int32 _mouseX = -1, _mouseY = -1;
};

// ---- Icons -------------------------------------------------------------------------------------

struct Button
{
	Int32 id;
	spektra::Icon icon;
	Int32 help;
};

const Button g_tools[] = {
	{ ID_START, spektra::Icon::SEND, IDS_LV_TIP_SEND }, { ID_RESTART, spektra::Icon::RESTART, IDS_LV_TIP_RESTART },
	{ ID_PAUSE, spektra::Icon::PAUSE, IDS_LV_TIP_PAUSE }, { ID_STOP, spektra::Icon::RESET, IDS_LV_TIP_RESET },
	{ ID_SETTINGS, spektra::Icon::SETTINGS, IDS_LV_TIP_SETTINGS }, { ID_LOCK, spektra::Icon::LOCK, IDS_LV_TIP_LOCK },
	{ ID_CLAY, spektra::Icon::CLAY, IDS_LV_TIP_CLAY }, { ID_REGION, spektra::Icon::REGION, IDS_LV_TIP_REGION },
	{ ID_FILM_REGION, spektra::Icon::FILM_REGION, IDS_LV_TIP_FILM_REGION }, { ID_PICK_FOCUS, spektra::Icon::FOCUS, IDS_LV_TIP_FOCUS },
	{ ID_PICK_MATERIAL, spektra::Icon::MATERIAL, IDS_LV_TIP_MATERIAL },
};
const Button g_updates[] = {
	{ ID_UPDATE_GEOMETRY, spektra::Icon::GEOMETRY, IDS_LV_TIP_GEOMETRY }, { ID_UPDATE_LIGHTS, spektra::Icon::LIGHT, IDS_LV_TIP_LIGHTS },
	{ ID_UPDATE_CAMERA, spektra::Icon::CAMERA, IDS_LV_TIP_CAMERA }, { ID_UPDATE_MATERIALS, spektra::Icon::SHADER, IDS_LV_TIP_MATERIALS },
};

class ToolbarArea : public GeUserArea
{
public:
	ToolbarArea(LiveViewerDialog& dialog, const Button* buttons, Int32 count) : _dialog(dialog), _buttons(buttons), _count(count) { }

	~ToolbarArea()
	{
		if (s_hovered == this)
			s_hovered = nullptr;
	}
	virtual Bool GetMinSize(Int32& w, Int32& h) override
	{
		w = maxon::Max(CountVisible(), Int32(1)) * kCell;
		h = kCell;
		return true;
	}
	virtual void DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg) override;
	virtual Bool InputEvent(const BaseContainer& msg) override;
	virtual Int32 Message(const BaseContainer& msg, BaseContainer& result) override;

private:
	static constexpr Int32 kCell = 30, kIcon = 22;
	// Index of the button at a place, not counting hidden ones; also its slot from the left.
	Int32 Find(Int32 x, Int32 y) const { return x >= 0 && y >= 0 && y < GetHeight() ? AtSlot(x / kCell) : NOTOK; }
	Bool IsVisible(Int32 index) const;
	Int32 CountVisible() const
	{
		Int32 visible = 0;
		for (Int32 i = 0; i < _count; ++i)
			visible += IsVisible(i);
		return visible;
	}
	Int32 AtSlot(Int32 slot) const
	{
		for (Int32 i = 0; i < _count; ++i)
			if (IsVisible(i) && slot-- == 0)
				return i;
		return NOTOK;
	}

	LiveViewerDialog& _dialog;
	const Button* _buttons;
	Int32 _count;
	// Called when the mouse went somewhere else.
	static void Leave()
	{
		if (!s_hovered)
			return;
		s_hovered->_hovered = NOTOK;
		s_hovered->Redraw();
		s_hovered = nullptr;
	}
	static ToolbarArea* s_hovered;
	Int32 _hovered = NOTOK;
	AutoAlloc<BaseBitmap> _icon;
};
ToolbarArea* ToolbarArea::s_hovered = nullptr;

// ---- Dialog ------------------------------------------------------------------------------------

// What the viewer does not take over from the document for now.
enum Hold : Int32
{
	HOLD_ALL = 1,
	HOLD_CAMERA = 2,
	HOLD_MATERIALS = 4,
	HOLD_LIGHTS = 8,
	HOLD_GEOMETRY = 16
};

class LiveViewerDialog : public GeDialog
{
public:
	LiveViewerDialog() : _area(*this), _tools(*this, g_tools, Int32(sizeof(g_tools) / sizeof(g_tools[0]))), _updates(*this, g_updates, Int32(sizeof(g_updates) / sizeof(g_updates[0]))) { }

	virtual Bool CreateLayout() override;
	virtual Bool InitValues() override;
	virtual Bool Command(Int32 id, const BaseContainer& msg) override;
	virtual Bool CoreMessage(Int32 id, const BaseContainer& msg) override;
	virtual void Timer(const BaseContainer& msg) override;
	void FollowSaving();
	virtual void DestroyWindow() override { Stop(); }

	void Start();
	void Stop();
	void SetDirty() { _dirty = true; }
	Bool IsRunning() const { return _sync != nullptr; }
	Tool GetTool() const { return _tool; }
	const Region& GetRegion() const { return _region; }
	const maxon::String& GetError() const { return _error; }
	void SetRegion(const Region& region);
	// Position as fractions of the picture.
	void UseTool(Tool tool, Float x, Float y);

	Bool IsLocked() const { return _lockResolution; }
	Int32 GetFullWidth() const { return Int32(_settings.width); }
	// State of an icon: 0 is off.
	Int32 GetState(Int32 id, Bool& active) const;
	// An icon was clicked or a menu entry chosen.
	void Press(Int32 id);
	void ShowContextMenu(Float x, Float y);
	void ShowDenoised(Bool denoised) { Execute(Action::DENOISER, denoised ? _wantedDenoiser : SPK_DENOISER_NONE); }
	Bool IsDenoised() const { return _denoiser != SPK_DENOISER_NONE; }
	void UpdateZoom() { SetFloat(ID_ZOOM, _area.GetZoom(), 0.1, 32.0, 0.1); }
	Bool GetStoredName(maxon::String& name) const;
	Int32 GetAppearance() const { return _appearance; }

	// Moves the camera like the viewport does: around the point under the mouse, sideways or closer.
	Bool BeginNavigation(Float x, Float y);
	void Navigate(Int32 button, Float dx, Float dy);
	void EndNavigation();

private:
	void SetTool(Tool tool);
	void Execute(Action action, Int32 value);
	void Publish();
	void ShowStatus();
	void UpdateMenu();
	void UpdateBuffers();
	void BuildMenu();
	void SetAppearance(Int32 appearance);
	void ShowGpuInfo();
	void OpenHelp(const maxon::String& page);
	Int32 GetChannelEntry() const { return _info != NOTOK ? kInfoBase + _info : _channel > 0 ? _channel : kKernelBase + Int32(_options.kernel); }
	void SaveAs(Int32 format);
	Bool SaveLinear(const Filename& name);
	void StorePicture();
	BaseObject* FindCamera() const;
	Bool Pick(Float x, Float y, spkPick& pick);
	// Both need the engine lock.
	maxon::Result<void> Create(BaseDocument* doc);
	maxon::Result<void> Synchronize(BaseDocument* doc);
	void GetPictureSize(BaseDocument* doc, Int32& width, Int32& height);

	PictureArea _area;
	ToolbarArea _tools, _updates;
	RenderThread _thread;
	maxon::UniqueRef<spektra::SceneSync> _sync;
	BaseDocument* _doc = nullptr;
	spkRenderSettings _settings = {};
	spektra::RenderOptions _options;

	Bool _dirty = false;
	Bool _restart = false;
	Float64 _lastStatus = 0.0;
	Float64 _waitingSince = 0.0;    // for the viewport to finish
	Int32 _shown = 0;

	Bool _lockResolution = false;
	Float _scale = 1.0;             // of the locked resolution
	spkClayMode _clay = SPK_CLAY_OFF;
	Int32 _subsampling = 0;
	spkDenoiser _denoiser = SPK_DENOISER_SVGF;
	spkDenoiser _wantedDenoiser = SPK_DENOISER_SVGF;    // what the denoised tab shows
	Int32 _channel = 0;
	View _view = View::DOCUMENT;
	Int32 _hold = 0;
	Bool _motionBlur = true;
	Bool _autoExposure = false;
	UInt64 _watchedFile = 0, _watchedStamp = 0;     // the scene on disk
	Bool _hideTools = false;
	Int32 _info = NOTOK;            // information channel instead of the kernel of the document
	Int32 _appearance = 0;          // bits of Appearance
	maxon::BaseArray<Char> _deviceId;   // the name as the driver writes it
	spektra::GpuReading _gpu;
	Region _region;
	Bool _filmRegion = false;
	Tool _tool = Tool::NONE;
	maxon::String _error;
	Int32 _losses = 0;              // resets of the graphics card within a short time
	Float64 _lastLoss = 0.0;
	maxon::String _deviceName;

	maxon::BaseArray<maxon::UniqueRef<StoredPicture>> _stored;
	Int32 _selected = 0, _storedCount = 0;
	Bool _compare = false;

	Vector _pivot, _pivotInCamera;
	Float _viewDistance = 1000.0;
	Bool _navigating = false;
	Float64 _drawTime = 0.0;

	Int32 _syncs = 0, _restarts = 0;
	Float64 _reliefSince = 0.0;     // since when finished relief waits for the rest
	Bool _takeRelief = false;       // all of it is there
	Int32 _geometryRead = 0, _geometrySent = 0, _geometryRefitted = 0;
	Float _syncTime = 0.0;
	spektra::SyncStats _lastSync;
	maxon::String _picked;
	Float _focus = 0.0;
};

// ---- Picture area ------------------------------------------------------------------------------

void PictureArea::Sized(Int32 w, Int32 h)
{
	_dialog.SetDirty();
}

Rectangle PictureArea::GetFrame() const
{
	const Int32 w = GetPictureWidth(), h = GetPictureHeight();
	const Int32 bw = _hasPicture ? _bitmap->GetBw() : 16, bh = _hasPicture ? _bitmap->GetBh() : 9;
	Float scale = maxon::Min(Float(w) / bw, Float(h) / bh);
	// A locked picture is shown pixel by pixel. While it is rendered smaller it keeps its place.
	if (_dialog.IsLocked() && _hasPicture && _dialog.GetFullWidth() > 0)
		scale = Float(_dialog.GetFullWidth()) / bw;
	scale *= _zoom;
	Rectangle r;
	const Int32 fw = maxon::Max(Int32(bw * scale + 0.5), Int32(1)), fh = maxon::Max(Int32(bh * scale + 0.5), Int32(1));
	r.x0 = (w - fw) / 2 + Int32(_panX);
	r.y0 = kTop + (h - fh) / 2 + Int32(_panY);
	r.x1 = r.x0 + fw;
	r.y1 = r.y0 + fh;
	return r;
}

Bool PictureArea::Update(RenderThread& thread)
{
	maxon::ScopedLock guard(thread.imageLock);
	const Int32 w = thread.imageWidth, h = thread.imageHeight;
	if (w < 1 || h < 1 || !_bitmap)
		return false;
	if (!_hasPicture || _bitmap->GetBw() != w || _bitmap->GetBh() != h)
		if (_bitmap->Init(w, h, 24) != IMAGERESULT::OK)
			return false;
	for (Int32 y = 0; y < h; ++y)
		_bitmap->SetPixelCnt(0, y, w, &thread.image[Int(y) * w * 3], 3, COLORMODE::RGB, PIXELCNT::NONE);
	_hasPicture = true;
	return true;
}

void PictureArea::DrawLineOfText(const Line& line, Int32 x, Int32 y, const Vector& label)
{
	for (const Piece& piece : line)
	{
		DrawSetTextCol(piece.value ? kValueColor : label, COLOR_TRANS);
		DrawText(piece.text, x, y, DRAWTEXT_HALIGN_LEFT | DRAWTEXT_VALIGN_CENTER);
		x += DrawGetTextWidth(piece.text);
	}
}

void PictureArea::DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg)
{
	OffScreenOn();
	const Int32 w = GetWidth(), h = GetHeight(), bottom = h - GetBottom();
	SetClippingRegion(0, 0, w, h);
	DrawSetPen(Vector(0.1));
	DrawRectangle(0, 0, w, h);
	DrawSetFont(FONT_STANDARD);

	SetClippingRegion(0, kTop, w, maxon::Max(bottom - kTop, Int32(1)));
	const Rectangle frame = GetFrame();
	const Int32 fw = frame.x1 - frame.x0, fh = frame.y1 - frame.y0;
	if (_hasPicture)
		DrawBitmap(_bitmap, frame.x0, frame.y0, fw, fh, 0, 0, _bitmap->GetBw(), _bitmap->GetBh(), fw > 2 * _bitmap->GetBw() && _zoom > 2.0 ? BMP_NORMAL : BMP_NORMALSCALED);
	if (_stored && _hasPicture)
	{
		const Int32 line = frame.x0 + Int32(_split * fw);
		const Int32 left = maxon::Max(frame.x0, Int32(0));
		if (line > left)
		{
			SetClippingRegion(left, kTop, line - left, maxon::Max(bottom - kTop, Int32(1)));
			DrawBitmap(_stored->bitmap, frame.x0, frame.y0, fw, fh, 0, 0, _stored->bitmap->GetBw(), _stored->bitmap->GetBh(), BMP_NORMALSCALED);
			SetClippingRegion(0, kTop, w, maxon::Max(bottom - kTop, Int32(1)));
		}
		const Int32 top = maxon::Max(frame.y0, kTop + 0);
		DrawSetPen(kInfoColor);
		DrawRectangle(line - 1, top, line, maxon::Min(frame.y1, bottom));
		// The names stand on both sides of the line.
		const maxon::String names[] = { FormatString("A: @", _stored->name), "B"_s };
		for (Int32 i = 0; i < 2; ++i)
		{
			const Int32 width = DrawGetTextWidth(names[i]) + 10, x = i ? line + 3 : line - width - 4;
			DrawSetPen(kPanelColor);
			DrawRectangle(x, top + 4, x + width, top + 4 + kLine);
			DrawSetTextCol(Vector(1.0), COLOR_TRANS);
			DrawText(names[i], x + 5, top + 4 + kLine / 2, DRAWTEXT_HALIGN_LEFT | DRAWTEXT_VALIGN_CENTER);
		}
	}
	const Region& region = _dragging ? _drag : _dialog.GetRegion();
	if (!region.IsEmpty())
	{
		DrawSetPen(Vector(1.0, 0.6, 0.1));
		DrawFrame(frame.x0 + Int32(region.x0 * fw), frame.y0 + Int32(region.y0 * fh), frame.x0 + Int32(region.x1 * fw) - 1, frame.y0 + Int32(region.y1 * fh) - 1);
	}
	const maxon::String text = !_dialog.GetError().IsEmpty() ? _dialog.GetError() : _dialog.IsRunning() || _hasPicture ? maxon::String() : GeLoadString(IDS_LV_HINT);
	if (!text.IsEmpty())
	{
		DrawSetTextCol(Vector(0.85), Vector(0.1));
		DrawText(text, w / 2, h / 2, DRAWTEXT_HALIGN_CENTER | DRAWTEXT_VALIGN_CENTER);
	}

	// Statistics in the lower left corner, one box per line.
	Int32 y = bottom - 2;
	for (Int32 i = BLOCK_COUNT - 1; i >= 0; --i)
	{
		_blockPlaces[i] = Rectangle();
		if (blocks[i].IsEmpty() || (_hidden & (1u << i)))
			continue;
		Rectangle& r = _blockPlaces[i];
		r.x0 = 2;
		r.x1 = r.x0 + GetLineWidth(blocks[i]) + 10;
		r.y1 = y;
		r.y0 = y - kLine;
		DrawSetPen(kPanelColor);
		DrawRectangle(r.x0, r.y0, r.x1, r.y1 - 1);
		DrawLineOfText(blocks[i], r.x0 + 5, (r.y0 + r.y1) / 2, kLabelColor);
		y = r.y0 - 1;
	}

	// The plain and the denoised picture in the lower right corner.
	_mainTab = _denoisedTab = Rectangle();
	if (_dialog.IsRunning())
	{
		const maxon::String names[] = { GeLoadString(IDS_LV_TAB_MAIN), GeLoadString(IDS_LV_TAB_DENOISED) };
		Int32 right = w - 2;
		for (Int32 i = 1; i >= 0; --i)
		{
			Rectangle& r = i ? _denoisedTab : _mainTab;
			r.x1 = right;
			r.x0 = right - DrawGetTextWidth(names[i]) - 14;
			r.y1 = bottom - 2;
			r.y0 = r.y1 - kLine;
			const Bool active = _dialog.IsDenoised() == (i == 1);
			const Vector back = active ? Vector(0.36, 0.42, 0.5) : kPanelColor;
			DrawSetPen(back);
			DrawRectangle(r.x0, r.y0, r.x1, r.y1 - 1);
			DrawSetTextCol(active ? Vector(1.0) : kLabelColor, COLOR_TRANS);
			DrawText(names[i], (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, DRAWTEXT_HALIGN_CENTER | DRAWTEXT_VALIGN_CENTER);
			right = r.x0 - 2;
		}
	}

	if (_picker && _hasPicture && _mouseX >= frame.x0 && _mouseX < frame.x1 && _mouseY >= frame.y0 && _mouseY < frame.y1)
	{
		Float u, v;
		Place(_mouseX, _mouseY, u, v);
		const Int32 px = maxon::Min(Int32(u * _bitmap->GetBw()), _bitmap->GetBw() - 1), py = maxon::Min(Int32(v * _bitmap->GetBh()), _bitmap->GetBh() - 1);
		UInt16 r, g, b;
		_bitmap->GetPixel(px, py, &r, &g, &b);
		const maxon::String value = FormatString("@, @   RGB @ @ @", px, py, Int32(r), Int32(g), Int32(b));
		const Int32 width = DrawGetTextWidth(value) + 34, bx = maxon::ClampValue(_mouseX + 16, Int32(0), maxon::Max(w - width, Int32(0)));
		const Int32 by = maxon::Min(_mouseY + 18, bottom - 24);
		DrawSetPen(kPanelColor);
		DrawRectangle(bx, by, bx + width, by + 20);
		DrawSetPen(Vector(r, g, b) * (1.0 / 255.0));
		DrawRectangle(bx + 4, by + 4, bx + 18, by + 16);
		DrawSetTextCol(Vector(1.0), COLOR_TRANS);
		DrawText(value, bx + 26, by + 10, DRAWTEXT_HALIGN_LEFT | DRAWTEXT_VALIGN_CENTER);
	}

	SetClippingRegion(0, 0, w, h);
	DrawSetPen(kBarColor);
	DrawRectangle(0, 0, w, kTop - 1);
	DrawLineOfText(info, 5, kTop / 2, kInfoColor);
	DrawSetPen(kBarColor);
	DrawRectangle(0, bottom, w, h);
	DrawLineOfText(progress, 5, bottom + kLine / 2, kLabelColor);
	DrawSetPen(Vector(0.25));
	DrawRectangle(0, h - kProgress, w, h);
	if (done > 0.0)
	{
		DrawSetPen(Vector(0.3, 0.75, 0.35));
		DrawRectangle(0, h - kProgress, Int32(done * w), h);
	}
}

Int32 PictureArea::Message(const BaseContainer& msg, BaseContainer& result)
{
	if (msg.GetId() == BFM_GETCURSORINFO)
	{
		Int32 x = msg.GetInt32(BFM_DRAG_SCREENX), y = msg.GetInt32(BFM_DRAG_SCREENY);
		Screen2Local(&x, &y);
		if (_picker && (x != _mouseX || y != _mouseY))
			Redraw();
		_mouseX = x;
		_mouseY = y;
		result.SetId(BFM_GETCURSORINFO);
		result.SetInt32(RESULT_CURSOR, _picker || _dialog.GetTool() != Tool::NONE ? MOUSE_CROSS : MOUSE_NORMAL);
		return true;
	}
	return GeUserArea::Message(msg, result);
}

template <typename MOVE> void PictureArea::Drag(Int32 button, Float mx, Float my, const MOVE& move)
{
	MouseDragStart(button, mx, my, MOUSEDRAGFLAGS::NOMOVE | MOUSEDRAGFLAGS::DONTHIDEMOUSE);
	Float dx, dy;
	BaseContainer channels;
	while (MouseDrag(&dx, &dy, &channels) == MOUSEDRAGRESULT::CONTINUE)
	{
		mx -= dx;
		my -= dy;
		move(mx, my, -dx, -dy);
	}
	MouseDragEnd();
}

void PictureArea::DragRegion(Float mx, Float my)
{
	const Rectangle frame = GetFrame();
	Float u, v;
	Place(mx, my, u, v);
	_dragging = true;
	_drag = Region();
	Drag(BFM_INPUT_MOUSELEFT, mx, my, [&](Float x, Float y, Float dx, Float dy) {
		if (dx == 0.0 && dy == 0.0)
			return;
		Float u1, v1;
		Place(x, y, u1, v1);
		_drag.x0 = maxon::Min(u, u1);
		_drag.x1 = maxon::Max(u, u1);
		_drag.y0 = maxon::Min(v, v1);
		_drag.y1 = maxon::Max(v, v1);
		Redraw();
	});
	_dragging = false;
	// A click without a drag removes the region.
	_dialog.SetRegion((_drag.x1 - _drag.x0) * (frame.x1 - frame.x0) < 4 || (_drag.y1 - _drag.y0) * (frame.y1 - frame.y0) < 4 ? Region() : _drag);
}

Bool PictureArea::InputEvent(const BaseContainer& msg)
{
	const Int32 channel = msg.GetInt32(BFM_INPUT_CHANNEL), qualifier = msg.GetInt32(BFM_INPUT_QUALIFIER);
	if (msg.GetInt32(BFM_INPUT_DEVICE) == BFM_INPUT_KEYBOARD)
	{
		const maxon::String key = msg.GetString(BFM_INPUT_ASC).ToUpper();
		if (qualifier & (QCTRL | QALT))
			return GeUserArea::InputEvent(msg);
		if (key == "P"_s)
			ToggleColorPicker();
		else if (key == "J"_s)
			_dialog.Press(ID_UPDATE_ALL);
		else if (key == "C"_s)
			_dialog.Press(ID_UPDATE_CAMERA);
		else if (key == "M"_s)
			_dialog.Press(ID_UPDATE_MATERIALS);
		else if (key == "L"_s)
			_dialog.Press(ID_UPDATE_LIGHTS);
		else if (key == "G"_s)
			_dialog.Press(ID_UPDATE_GEOMETRY);
		else
			return GeUserArea::InputEvent(msg);
		return true;
	}
	if (msg.GetInt32(BFM_INPUT_DEVICE) != BFM_INPUT_MOUSE)
		return GeUserArea::InputEvent(msg);

	Float mx = msg.GetFloat(BFM_INPUT_X), my = msg.GetFloat(BFM_INPUT_Y);
	Global2Local(mx, my);
	Float u, v;
	Place(mx, my, u, v);
	const Bool button = channel == BFM_INPUT_MOUSELEFT || channel == BFM_INPUT_MOUSERIGHT || channel == BFM_INPUT_MOUSEMIDDLE;
	if (channel == BFM_INPUT_MOUSEWHEEL)
	{
		// The point under the mouse stays where it is.
		const Rectangle before = GetFrame();
		const Float fu = (mx - before.x0) / (before.x1 - before.x0), fv = (my - before.y0) / (before.y1 - before.y0);
		SetZoom(_zoom * (msg.GetInt32(BFM_INPUT_VALUE) > 0 ? 1.15 : 1.0 / 1.15));
		const Rectangle after = GetFrame();
		_panX += mx - (after.x0 + fu * (after.x1 - after.x0));
		_panY += my - (after.y0 + fv * (after.y1 - after.y0));
		_dialog.UpdateZoom();
		Redraw();
		return true;
	}
	if (!button)
		return GeUserArea::InputEvent(msg);
	if (qualifier & QALT)
	{
		if (_dialog.BeginNavigation(u, v))
		{
			Drag(channel, mx, my, [&](Float, Float, Float dx, Float dy) { _dialog.Navigate(channel, dx, dy); });
			_dialog.EndNavigation();
		}
		return true;
	}
	if (channel == BFM_INPUT_MOUSERIGHT)
	{
		_dialog.ShowContextMenu(u, v);
		return true;
	}
	if (channel == BFM_INPUT_MOUSEMIDDLE)
	{
		if (qualifier & QCTRL)
			_dialog.UseTool(Tool::FOCUS, u, v);
		else
			Drag(channel, mx, my, [&](Float, Float, Float dx, Float dy) {
				_panX += dx;
				_panY += dy;
				Redraw();
			});
		return true;
	}

	const Int32 x = Int32(mx), y = Int32(my);
	auto inside = [x, y](const Rectangle& r) { return !r.IsEmpty() && x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1; };
	if (inside(_mainTab) || inside(_denoisedTab))
	{
		_dialog.ShowDenoised(inside(_denoisedTab));
		return true;
	}
	for (Int32 i = 0; i < BLOCK_COUNT; ++i)
		if (inside(_blockPlaces[i]))
		{
			_hidden |= 1u << i;
			Redraw();
			return true;
		}
	const Rectangle frame = GetFrame();
	if (_stored && Abs(mx - (frame.x0 + _split * (frame.x1 - frame.x0))) < 8.0)
	{
		Drag(channel, mx, my, [&](Float px, Float, Float, Float) {
			_split = maxon::Clamp01((px - frame.x0) / (frame.x1 - frame.x0));
			Redraw();
		});
		return true;
	}
	if (qualifier & QSHIFT)
	{
		_dialog.UseTool(Tool::OBJECT, u, v);
		return true;
	}
	const Tool tool = _dialog.GetTool();
	if (tool == Tool::REGION)
		DragRegion(mx, my);
	else if (tool != Tool::NONE)
		_dialog.UseTool(tool, u, v);
	return true;
}

// ---- Icon area ---------------------------------------------------------------------------------

void ToolbarArea::DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg)
{
	OffScreenOn();
	const Vector back = GetGuiWorldColor(COLOR_BG);
	DrawSetPen(back);
	DrawRectangle(0, 0, GetWidth(), GetHeight());
	Int32 slot = 0;
	const Float brightness = (_dialog.GetAppearance() & DARKER_ICONS) ? 0.72 : 1.0;
	for (Int32 i = 0; i < _count; ++i)
	{
		if (!IsVisible(i))
			continue;
		const Int32 left = slot++ * kCell;
		Bool active = false;
		const Int32 state = _dialog.GetState(_buttons[i].id, active);
		const Vector cell = i == _hovered ? back * 1.0 + Vector(0.09) : back;
		if (i == _hovered)
		{
			DrawSetPen(cell);
			DrawRectangle(left + 1, 1, left + kCell - 2, kCell - 2);
		}
		if (spektra::DrawIcon(_icon, _buttons[i].icon, state, active, kIcon, cell, brightness))
			DrawBitmap(_icon, left + (kCell - kIcon) / 2, (kCell - kIcon) / 2, kIcon, kIcon, 0, 0, kIcon, kIcon, BMP_NORMAL);
	}
}

Bool ToolbarArea::IsVisible(Int32 index) const
{
	// Only the icons on the left can be hidden one by one.
	return _buttons != g_tools || !(_dialog.GetAppearance() & (1 << index));
}

Bool ToolbarArea::InputEvent(const BaseContainer& msg)
{
	if (msg.GetInt32(BFM_INPUT_DEVICE) != BFM_INPUT_MOUSE || msg.GetInt32(BFM_INPUT_CHANNEL) != BFM_INPUT_MOUSELEFT)
		return GeUserArea::InputEvent(msg);
	Int32 x = msg.GetInt32(BFM_INPUT_X), y = msg.GetInt32(BFM_INPUT_Y);
	Global2Local(&x, &y);
	const Int32 index = Find(x, y);
	if (index != NOTOK)
		_dialog.Press(_buttons[index].id);
	return true;
}

Int32 ToolbarArea::Message(const BaseContainer& msg, BaseContainer& result)
{
	if (msg.GetId() == BFM_GETCURSORINFO)
	{
		Int32 x = msg.GetInt32(BFM_DRAG_SCREENX), y = msg.GetInt32(BFM_DRAG_SCREENY);
		Screen2Local(&x, &y);
		const Int32 index = Find(x, y);
		if (index != _hovered)
		{
			_hovered = index;
			Redraw();
		}
		s_hovered = this;
		RemoveLastCursorInfo(Leave);
		result.SetId(BFM_GETCURSORINFO);
		result.SetInt32(RESULT_CURSOR, MOUSE_NORMAL);
		if (index != NOTOK)
			result.SetString(RESULT_BUBBLEHELP, GeLoadString(_buttons[index].help));
		return true;
	}
	return GeUserArea::Message(msg, result);
}

// ---- Layout ------------------------------------------------------------------------------------

struct Entry
{
	Int32 id;                       // 0: separator with a title
	Int32 name;
};

const Entry g_objects[] = {
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::CAMERA), IDS_LV_NEW_CAMERA },
	{ 0, IDS_LV_GROUP_ENVIRONMENTS },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::TEXTURE_ENVIRONMENT), IDS_LV_NEW_TEXTURE_ENVIRONMENT },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::HDRI_ENVIRONMENT), IDS_LV_NEW_HDRI },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::DAYLIGHT), IDS_LV_NEW_DAYLIGHT },
	{ 0, IDS_LV_GROUP_LIGHTS },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::AREA_LIGHT), IDS_LV_NEW_AREA },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::TARGETED_AREA_LIGHT), IDS_LV_NEW_TARGETED_AREA },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::IES_LIGHT), IDS_LV_NEW_IES },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::SPOT_LIGHT), IDS_LV_NEW_SPOT },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::POINT_LIGHT), IDS_LV_NEW_POINT },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::DIRECTIONAL_LIGHT), IDS_LV_NEW_DIRECTIONAL },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::TOON_POINT_LIGHT), IDS_LV_NEW_TOON_POINT },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::TOON_DIRECTIONAL_LIGHT), IDS_LV_NEW_TOON_DIRECTIONAL },
	{ 0, IDS_LV_GROUP_OTHER },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::SCATTER), IDS_LV_NEW_SCATTER },
	{ ID_NEW_OBJECT + Int32(spektra::NewObject::VDB_VOLUME), IDS_LV_NEW_VDB },
};
const Entry g_materials[] = {
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::DIFFUSE), IDS_LV_NEW_DIFFUSE },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::GLOSSY), IDS_LV_NEW_GLOSSY },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::SPECULAR), IDS_LV_NEW_SPECULAR },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::METALLIC), IDS_LV_NEW_METALLIC },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::UNIVERSAL), IDS_LV_NEW_UNIVERSAL },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::STANDARD_SURFACE), IDS_LV_NEW_STANDARD },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::HAIR), IDS_LV_NEW_HAIR },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::TOON), IDS_LV_NEW_TOON },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::COMPOSITE), IDS_LV_NEW_COMPOSITE },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::LAYERED), IDS_LV_NEW_LAYERED },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::CLIPPING), IDS_LV_NEW_CLIPPING },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::NULL_MATERIAL), IDS_LV_NEW_NULL },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::PORTAL), IDS_LV_NEW_PORTAL },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::SHADOW_CATCHER), IDS_LV_NEW_CATCHER },
	{ ID_NEW_MATERIAL + Int32(spektra::NewMaterial::MIX), IDS_LV_NEW_MIX },
};

struct VectronEntry
{
	Int32 type;
	const Char* name;
};
const VectronEntry g_vectron[] = {
	{ VECTRON_TYPE_GROUP, "Vectron" }, { VECTRON_TYPE_UNION, "Vectron Union" }, { VECTRON_TYPE_INTERSECT, "Vectron Intersect" }, { VECTRON_TYPE_SUBTRACT, "Vectron Subtract" },
	{ VECTRON_TYPE_INK, "Vectron Ink" }, { VECTRON_TYPE_INSET, "Vectron Inset" }, { VECTRON_TYPE_OFFSET, "Vectron Offset" }, { VECTRON_TYPE_CLIP, "Vectron Clip" },
	{ VECTRON_TYPE_DOMAIN, "Vectron Domain Transform" }, { VECTRON_TYPE_DISPLACEMENT, "Vectron Displacement" }, { VECTRON_TYPE_BOX, "Vectron Box" },
	{ VECTRON_TYPE_CAPSULE, "Vectron Capsule" }, { VECTRON_TYPE_CYLINDER, "Vectron Cylinder" }, { VECTRON_TYPE_PRISM, "Vectron Prism" }, { VECTRON_TYPE_SPHERE, "Vectron Sphere" },
	{ VECTRON_TYPE_TORUS, "Vectron Torus" }, { VECTRON_TYPE_TUBE, "Vectron Tube" }, { VECTRON_TYPE_SCRIPT, "Vectron Script (OSL)" },
};

void LiveViewerDialog::BuildMenu()
{
	auto add = [this](Int32 id, Int32 name) { MenuAddString(id, GeLoadString(name)); };
	MenuFlushAll();
	MenuSubBegin(GeLoadString(IDS_LV_FILE));
	add(ID_MENU_COPY, IDS_LV_COPY);
	MenuSubBegin(GeLoadString(IDS_LV_SAVE));
	add(ID_MENU_SAVE_PNG, IDS_LV_SAVE_PNG);
	add(ID_MENU_SAVE_JPG, IDS_LV_SAVE_JPG);
	add(ID_MENU_SAVE_TIF, IDS_LV_SAVE_TIF);
	add(ID_MENU_SAVE_EXR, IDS_LV_SAVE_EXR);
	MenuSubEnd();
	add(ID_MENU_IMPORT, IDS_LV_IMPORT);
	add(ID_MENU_EXPORT, IDS_LV_EXPORT);
	add(ID_MENU_COLLECT, IDS_LV_COLLECT);
	MenuSubEnd();

	MenuSubBegin(GeLoadString(IDS_LV_OBJECTS));
	for (const Entry& e : g_objects)
	{
		if (e.id)
			add(e.id, e.name);
		else
			MenuAddSeparator(GeLoadString(e.name));
	}
	MenuSubEnd();

	MenuSubBegin(GeLoadString(IDS_LV_VECTRON));
	for (const VectronEntry& e : g_vectron)
	{
		if (e.type == VECTRON_TYPE_UNION || e.type == VECTRON_TYPE_BOX)
			MenuAddSeparator(GeLoadString(e.type == VECTRON_TYPE_UNION ? IDS_LV_OPERATORS : IDS_LV_PRIMITIVES));
		MenuAddString(ID_NEW_VECTRON + e.type, maxon::String(e.name));
	}
	MenuSubEnd();

	MenuSubBegin(GeLoadString(IDS_LV_MATERIALS));
	add(ID_MENU_LIBRARY, IDS_LB_OPEN);
	add(ID_MENU_NODE_EDITOR, IDS_LV_NODE_EDITOR);
	add(ID_MENU_C4D_NODE_EDITOR, IDS_LV_C4D_NODE_EDITOR);
	add(ID_MENU_TEXTURE_MANAGER, IDS_LV_TEXTURE_MANAGER);
	MenuAddSeparator();
	for (const Entry& e : g_materials)
		add(e.id, e.name);
	MenuAddSeparator();
	add(ID_MENU_REMOVE_UNUSED, IDS_LV_REMOVE_UNUSED);
	add(ID_MENU_REMOVE_DUPLICATES, IDS_LV_REMOVE_DUPLICATES);
	add(ID_MENU_EMPTY_CACHE, IDS_LV_EMPTY_CACHE);
	MenuSubEnd();

	MenuSubBegin(GeLoadString(IDS_LV_COMPARE));
	add(ID_MENU_STORE, IDS_LV_STORE);
	add(ID_MENU_COMPARE, IDS_LV_ENABLE_COMPARE);
	add(ID_MENU_RENAME, IDS_LV_RENAME);
	add(ID_MENU_REMOVE, IDS_LV_REMOVE);
	add(ID_MENU_REMOVE_ALL, IDS_LV_REMOVE_ALL);
	MenuSubEnd();

	MenuSubBegin(GeLoadString(IDS_LV_OPTIONS));
	MenuSubBegin(GeLoadString(IDS_LV_UPDATE_CHECK));
	add(ID_UPDATE_ALL, IDS_LV_HOLD);
	MenuAddSeparator();
	add(ID_UPDATE_CAMERA, IDS_LV_UPDATE_CAMERA);
	add(ID_UPDATE_MATERIALS, IDS_LV_UPDATE_MATERIALS);
	add(ID_UPDATE_LIGHTS, IDS_LV_UPDATE_LIGHTS);
	MenuAddSeparator();
	add(ID_UPDATE_GEOMETRY, IDS_LV_UPDATE_GEOMETRY);
	MenuSubEnd();
	add(ID_MENU_MOTION_BLUR, IDS_LV_MOTION_BLUR);
	add(ID_MENU_AUTO_EXPOSURE, IDS_LV_AUTO_EXPOSURE);
	MenuSubBegin(GeLoadString(IDS_LV_SUBSAMPLING));
	add(ID_SUBSAMPLING + 0, IDS_LV_SUB_AUTO);
	add(ID_SUBSAMPLING + 1, IDS_LV_SUB_OFF);
	add(ID_SUBSAMPLING + 2, IDS_LV_SUB_2);
	add(ID_SUBSAMPLING + 4, IDS_LV_SUB_4);
	MenuSubEnd();
	MenuSubBegin(GeLoadString(IDS_LV_DENOISER));
	add(ID_DENOISER + SPK_DENOISER_NONE, IDS_LV_DENOISE_OFF);
	add(ID_DENOISER + SPK_DENOISER_SVGF, IDS_LV_DENOISE_FAST);
	add(ID_DENOISER + SPK_DENOISER_OIDN, IDS_LV_DENOISE_AI);
	MenuSubEnd();
	add(ID_MENU_SETTINGS, IDS_LV_SETTINGS);
	MenuAddSeparator();
	add(ID_MENU_FULL_SCREEN, IDS_LV_FULL_SCREEN);
	MenuSubEnd();

	MenuSubBegin(GeLoadString(IDS_LV_HELP_MENU));
	add(ID_MENU_HELP, IDS_LV_SHOW_HELP);
	add(ID_MENU_GPU_INFO, IDS_LV_GPU_INFO);
	add(ID_MENU_LOG, IDS_LV_SHOW_LOG);
	add(ID_MENU_LICENSES, IDS_LV_LICENSES);
	MenuSubEnd();

	MenuSubBegin(GeLoadString(IDS_LV_GUI));
	add(ID_MENU_SHOW_MENU, IDS_LV_GUI_MENU);
	add(ID_MENU_SHOW_ICONS, IDS_LV_GUI_ICONS);
	MenuSubBegin(GeLoadString(IDS_LV_GUI_STYLES));
	add(ID_MENU_DARKER, IDS_LV_GUI_DARKER);
	add(ID_MENU_BRIGHTER, IDS_LV_GUI_BRIGHTER);
	MenuSubEnd();
	MenuSubBegin(GeLoadString(IDS_LV_GUI_ICON_LIST));
	for (Int32 i = 0; i < APPEARANCE_ICONS; ++i)
		add(ID_ICON + i, IDS_LV_ICON_SEND + i);
	MenuSubEnd();
	MenuSubEnd();
	MenuFinished();
}

Bool LiveViewerDialog::CreateLayout()
{
	SetTitle(GeLoadString(IDS_SPEKTRA_LIVE_VIEWER));
	if (const BaseContainer* world = GetWorldPluginData(ID_SPEKTRA_LIVE_VIEWER))
		_appearance = world->GetInt32(STATUS_APPEARANCE, 0);
	BuildMenu();

	GroupBegin(ID_TOOLBAR, BFH_SCALEFIT | BFV_TOP, 0, 1, ""_s, 0);
	GroupBorderSpace(4, 1, 4, 1);
	GroupSpace(4, 0);
	AddUserArea(ID_TOOLS, BFH_LEFT | BFV_CENTER, 0, 0);
	AttachUserArea(_tools, ID_TOOLS);
	AddComboBox(ID_COLOR_SPACE, BFH_LEFT | BFV_CENTER, 116);
	for (Int32 i = 0; i < Int32(View::COUNT); ++i)
		AddChild(ID_COLOR_SPACE, i, GeLoadString(IDS_LV_VIEW_DOCUMENT + i));
	AddStaticText(ID_CHANNEL_LABEL, BFH_LEFT | BFV_CENTER, 0, 0, GeLoadString(IDS_LV_KERNEL), BORDER_NONE);
	AddComboBox(ID_CHANNEL, BFH_LEFT | BFV_CENTER, 120);
	const Int32 kernels[] = { SPK_KERNEL_PATH_TRACING, SPK_KERNEL_DIRECT_LIGHTING, SPK_KERNEL_PHOTON_TRACING, SPK_KERNEL_PMC };
	for (Int32 i = 0; i < 4; ++i)
		AddChild(ID_CHANNEL, kKernelBase + kernels[i], GeLoadString(IDS_LV_KERNEL_PT + i));
	AddChild(ID_CHANNEL, -1, ""_s);
	for (Int32 i = 0; i < Int32(SPK_INFO_COUNT); ++i)
		AddChild(ID_CHANNEL, kInfoBase + i, GeLoadString(IDS_LV_INFO + i));
	AddChild(ID_CHANNEL, -1, ""_s);
	for (Int32 i = 1; i < kChannelCount; ++i)
		AddChild(ID_CHANNEL, i, GeLoadString(g_channels[i].name));
	AddEditNumberArrows(ID_SCALE, BFH_LEFT | BFV_CENTER, 58);
	AddEditNumberArrows(ID_ZOOM, BFH_LEFT | BFV_CENTER, 58);
	AddUserArea(ID_UPDATES, BFH_LEFT | BFV_CENTER, 0, 0);
	AttachUserArea(_updates, ID_UPDATES);
	AddComboBox(ID_BUFFERS, BFH_LEFT | BFV_CENTER, 110);
	GroupEnd();

	AddUserArea(ID_PICTURE, BFH_SCALEFIT | BFV_SCALEFIT, 0, 0);
	AttachUserArea(_area, ID_PICTURE, USERAREAFLAGS::TABSTOP | USERAREAFLAGS::HANDLEFOCUS | USERAREAFLAGS::COREMESSAGE);
	HideElement(ID_BUFFERS, _stored.IsEmpty());
	SetAppearance(_appearance);
	return true;
}

Bool LiveViewerDialog::InitValues()
{
	SetInt32(ID_COLOR_SPACE, Int32(_view));
	SetInt32(ID_CHANNEL, GetChannelEntry());
	SetFloat(ID_SCALE, _scale, 0.1, 4.0, 0.1);
	Enable(ID_SCALE, _lockResolution);
	UpdateZoom();
	UpdateMenu();
	_tools.Redraw();
	_updates.Redraw();
	SetTimer(15);
	return true;
}

void LiveViewerDialog::UpdateMenu()
{
	auto check = [this](Int32 id, Bool checked) { MenuInitString(id, true, checked); };
	check(ID_UPDATE_ALL, (_hold & HOLD_ALL) != 0);
	check(ID_UPDATE_CAMERA, !(_hold & HOLD_CAMERA));
	check(ID_UPDATE_MATERIALS, !(_hold & HOLD_MATERIALS));
	check(ID_UPDATE_LIGHTS, !(_hold & HOLD_LIGHTS));
	check(ID_UPDATE_GEOMETRY, !(_hold & HOLD_GEOMETRY));
	check(ID_MENU_MOTION_BLUR, _motionBlur);
	check(ID_MENU_AUTO_EXPOSURE, _autoExposure);
	for (Int32 i : { 0, 1, 2, 4 })
		check(ID_SUBSAMPLING + i, _subsampling == i);
	for (Int32 i = 0; i < 3; ++i)
		check(ID_DENOISER + i, Int32(_denoiser) == i);
	check(ID_MENU_FULL_SCREEN, _hideTools);
	check(ID_MENU_SHOW_MENU, !(_appearance & HIDE_MENU));
	check(ID_MENU_SHOW_ICONS, !(_appearance & HIDE_ALL_ICONS));
	check(ID_MENU_DARKER, (_appearance & DARKER_ICONS) != 0);
	check(ID_MENU_BRIGHTER, !(_appearance & DARKER_ICONS));
	for (Int32 i = 0; i < APPEARANCE_ICONS; ++i)
		check(ID_ICON + i, !(_appearance & (1 << i)));
	const Bool any = !_stored.IsEmpty();
	MenuInitString(ID_MENU_COMPARE, any, _compare);
	for (Int32 id : { ID_MENU_RENAME, ID_MENU_REMOVE, ID_MENU_REMOVE_ALL })
		MenuInitString(id, any, false);
}

Int32 LiveViewerDialog::GetState(Int32 id, Bool& active) const
{
	switch (id)
	{
		case ID_START: return IsRunning();
		case ID_PAUSE: active = _thread.paused.LoadAcquire(); return active;
		case ID_LOCK: return _lockResolution;
		case ID_CLAY: return Int32(_clay);
		case ID_REGION: active = _tool == Tool::REGION && !_filmRegion; return active;
		case ID_FILM_REGION: active = _tool == Tool::REGION && _filmRegion; return active;
		case ID_PICK_FOCUS: active = _tool == Tool::FOCUS; return active;
		case ID_PICK_MATERIAL: active = _tool == Tool::MATERIAL; return active;
		case ID_UPDATE_CAMERA: return !(_hold & (HOLD_CAMERA | HOLD_ALL));
		case ID_UPDATE_MATERIALS: return !(_hold & (HOLD_MATERIALS | HOLD_ALL));
		case ID_UPDATE_LIGHTS: return !(_hold & (HOLD_LIGHTS | HOLD_ALL));
		case ID_UPDATE_GEOMETRY: return !(_hold & (HOLD_GEOMETRY | HOLD_ALL));
		default: return 0;
	}
}

void LiveViewerDialog::SetTool(Tool tool)
{
	_tool = tool;
	_tools.Redraw();
}

void LiveViewerDialog::SetRegion(const Region& region)
{
	_region = region;
	_dirty = true;
	_area.Redraw();
}

Bool LiveViewerDialog::GetStoredName(maxon::String& name) const
{
	if (_selected < 0 || _selected >= _stored.GetCount())
		return false;
	name = _stored[_selected]->name;
	return true;
}

void LiveViewerDialog::StorePicture()
{
	iferr_scope_handler
	{
		return;
	};
	const BaseBitmap* current = _area.GetBitmap();
	if (!current)
		return;
	auto stored = NewObj(StoredPicture) iferr_return;
	if (!stored->bitmap || !current->CopyTo(stored->bitmap))
		return;
	stored->name = FormatString("@", ++_storedCount);
	_stored.Append(std::move(stored)) iferr_return;
	_selected = Int32(_stored.GetCount()) - 1;
	UpdateBuffers();
}

void LiveViewerDialog::UpdateBuffers()
{
	_selected = maxon::ClampValue(_selected, Int32(0), maxon::Max(Int32(_stored.GetCount()) - 1, Int32(0)));
	if (_stored.IsEmpty())
		_compare = false;
	FreeChildren(ID_BUFFERS);
	for (Int32 i = 0; i < Int32(_stored.GetCount()); ++i)
		AddChild(ID_BUFFERS, i, _stored[i]->name);
	SetInt32(ID_BUFFERS, _selected);
	HideElement(ID_BUFFERS, _stored.IsEmpty());
	LayoutChanged(ID_TOOLBAR);
	_area.SetCompare(_compare ? _stored[_selected].GetPointer() : nullptr);
	UpdateMenu();
}

// The picture as linear values, before the conversion for the screen.
Bool LiveViewerDialog::SaveLinear(const Filename& name)
{
	maxon::BaseArray<Vector32> pixels;
	Int32 width = 0, height = 0;
	if (!_thread.CopyLinear(pixels, width, height))
		return false;
	AutoAlloc<BaseBitmap> bitmap;
	if (!bitmap || bitmap->Init(width, height, 96) != IMAGERESULT::OK)
		return false;
	bitmap->SetColorProfile(ColorProfile::GetDefaultLinearRGB());
	for (Int32 y = 0; y < height; ++y)
		bitmap->SetPixelCnt(0, y, width, reinterpret_cast<UChar*>(&pixels[Int(y) * width]), SIZEOF(Vector32), COLORMODE::RGBf, PIXELCNT::NONE);
	return bitmap->Save(name, FILTER_EXR, nullptr, SAVEBIT::USE32BITCHANNELS) == IMAGERESULT::OK;
}

void LiveViewerDialog::SaveAs(Int32 format)
{
	const maxon::String suffix = format == FILTER_JPG ? "jpg"_s : format == FILTER_TIF ? "tif"_s : format == FILTER_EXR ? "exr"_s : "png"_s;
	Filename name;
	if (!_area.HasPicture() || !name.FileSelect(FILESELECTTYPE::IMAGES, FILESELECT::SAVE, GeLoadString(IDS_LV_SAVE), suffix))
		return;
	name.SetSuffix(suffix);
	if (!(format == FILTER_EXR ? SaveLinear(name) : _area.Save(name, format)))
		MessageDialog(IDS_LV_SAVE_FAILED);
}

Bool LiveViewerDialog::Command(Int32 id, const BaseContainer& msg)
{
	Int32 value = 0;
	Float number = 0.0;
	switch (id)
	{
		case ID_CHANNEL:
			GetInt32(id, value);
			Execute(Action::CHANNEL, value);
			break;
		case ID_COLOR_SPACE:
			GetInt32(id, value);
			Execute(Action::COLOR_SPACE, value);
			break;
		case ID_SCALE:
			GetFloat(id, number);
			Execute(Action::SCALE, Int32(number * 100.0 + 0.5));
			break;
		case ID_ZOOM:
			GetFloat(id, number);
			_area.SetZoom(number);
			break;
		case ID_BUFFERS:
			GetInt32(id, _selected);
			UpdateBuffers();
			break;
		default:
			Press(id);
			break;
	}
	return true;
}

void LiveViewerDialog::Press(Int32 id)
{
	BaseDocument* doc = GetActiveDocument();
	if (id >= ID_NEW_OBJECT && id < ID_NEW_OBJECT + Int32(spektra::NewObject::COUNT))
	{
		Execute(Action::CREATE_OBJECT, id - ID_NEW_OBJECT);
		return;
	}
	if (id >= ID_NEW_MATERIAL && id < ID_NEW_MATERIAL + Int32(spektra::NewMaterial::COUNT))
	{
		Execute(Action::CREATE_MATERIAL, id - ID_NEW_MATERIAL);
		return;
	}
	if (id >= ID_NEW_VECTRON && id < ID_NEW_VECTRON + 100)
	{
		Execute(Action::VECTRON, id - ID_NEW_VECTRON);
		return;
	}
	if (id >= ID_ICON && id < ID_ICON + APPEARANCE_ICONS)
	{
		Execute(Action::APPEARANCE, _appearance ^ (1 << (id - ID_ICON)));
		return;
	}
	if (id >= ID_SUBSAMPLING && id <= ID_SUBSAMPLING + 4)
	{
		Execute(Action::SUBSAMPLING, id - ID_SUBSAMPLING);
		return;
	}
	if (id >= ID_DENOISER && id < ID_DENOISER + 3)
	{
		if (id > ID_DENOISER)
			_wantedDenoiser = spkDenoiser(id - ID_DENOISER);
		Execute(Action::DENOISER, id - ID_DENOISER);
		return;
	}
	auto tool = [this](Tool wanted) { SetTool(_tool == wanted ? Tool::NONE : wanted); };
	switch (id)
	{
		case ID_START: Execute(Action::START, 0); break;
		case ID_RESTART: Execute(Action::RESTART, 0); break;
		case ID_PAUSE: Execute(Action::PAUSE, !_thread.paused.LoadAcquire()); break;
		case ID_STOP: Execute(Action::STOP, 0); break;
		case ID_SETTINGS: spektra::ToggleSettingsWindow(); break;
		case ID_LOCK: Execute(Action::LOCK_RESOLUTION, !_lockResolution); break;
		case ID_CLAY: Execute(Action::CLAY, (Int32(_clay) + 1) % 3); break;
		case ID_REGION:
		case ID_FILM_REGION:
		{
			// Pressing the active one again ends region rendering.
			const Bool film = id == ID_FILM_REGION, off = _tool == Tool::REGION && _filmRegion == film;
			_filmRegion = film;
			SetTool(off ? Tool::NONE : Tool::REGION);
			SetRegion(off ? Region() : _region);
			break;
		}
		case ID_PICK_FOCUS: tool(Tool::FOCUS); break;
		case ID_PICK_MATERIAL: tool(Tool::MATERIAL); break;
		case ID_UPDATE_ALL: Execute(Action::HOLD, _hold ^ HOLD_ALL); break;
		case ID_UPDATE_CAMERA: Execute(Action::HOLD, _hold ^ HOLD_CAMERA); break;
		case ID_UPDATE_MATERIALS: Execute(Action::HOLD, _hold ^ HOLD_MATERIALS); break;
		case ID_UPDATE_LIGHTS: Execute(Action::HOLD, _hold ^ HOLD_LIGHTS); break;
		case ID_UPDATE_GEOMETRY: Execute(Action::HOLD, _hold ^ HOLD_GEOMETRY); break;
		case ID_MENU_MOTION_BLUR: Execute(Action::MOTION_BLUR, !_motionBlur); break;
		case ID_MENU_AUTO_EXPOSURE: Execute(Action::AUTO_EXPOSURE, !_autoExposure); break;

		case ID_MENU_COPY:
			if (_area.HasPicture())
				CopyToClipboard(_area.GetBitmap(), 0);
			break;
		case ID_MENU_SAVE_PNG: SaveAs(FILTER_PNG); break;
		case ID_MENU_SAVE_JPG: SaveAs(FILTER_JPG); break;
		case ID_MENU_SAVE_TIF: SaveAs(FILTER_TIF); break;
		case ID_MENU_SAVE_EXR: SaveAs(FILTER_EXR); break;
		case ID_MENU_PICTURE_VIEWER:
			if (_area.HasPicture())
				ShowBitmap(_area.GetBitmap());
			break;
		case ID_MENU_IMPORT:
		{
			Filename name;
			if (!name.FileSelect(FILESELECTTYPE::ANYTHING, FILESELECT::LOAD, GeLoadString(IDS_LV_IMPORT), "orbx"_s))
				break;
			StopAllThreads();
			MergeDocument(doc, name, SCENEFILTER::OBJECTS | SCENEFILTER::MATERIALS | SCENEFILTER::DIALOGSALLOWED, nullptr);
			EventAdd();
			break;
		}
		case ID_MENU_COLLECT:
			if (!doc->GetDocumentPath().IsPopulated())
				MessageDialog(GeLoadString(IDS_LV_COLLECT_UNSAVED));
			else
			{
				iferr (const Int32 copied = spektra::CollectFiles(doc))
					MessageDialog(FormatString("@", err));
				else
					MessageDialog(FormatString(GeLoadString(IDS_LV_COLLECT_DONE), copied));
			}
			break;
		case ID_MENU_EXPORT:
		{
			Filename name = doc->GetDocumentName();
			name.SetSuffix("orbx"_s);
			if (!name.FileSelect(FILESELECTTYPE::ANYTHING, FILESELECT::SAVE, GeLoadString(IDS_LV_EXPORT), "orbx"_s))
				break;
			StopAllThreads();
			if (!SaveDocument(doc, name, SAVEDOCUMENTFLAGS::DIALOGSALLOWED | SAVEDOCUMENTFLAGS::DONTADDTORECENTLIST, ID_SPEKTRA_OCTANE_SAVER))
				MessageDialog(IDS_LV_SAVE_FAILED);
			break;
		}

		case ID_MENU_LIBRARY: spektra::ToggleLibrary(); break;
		case ID_MENU_NODE_EDITOR: spektra::ToggleNodeEditor(); break;
		case ID_MENU_C4D_NODE_EDITOR: CallCommand(kCommandNodeEditor); break;
		case ID_MENU_TEXTURE_MANAGER: CallCommand(kCommandTextureManager); break;
		case ID_MENU_REMOVE_UNUSED: CallCommand(kCommandRemoveUnused); break;
		case ID_MENU_REMOVE_DUPLICATES: CallCommand(kCommandRemoveDuplicates); break;
		case ID_MENU_EMPTY_CACHE:
			if (_sync)
				Execute(Action::START, 0);
			break;

		case ID_MENU_STORE: Execute(Action::STORE, 0); break;
		case ID_MENU_COMPARE: Execute(Action::COMPARE, !_compare); break;
		case ID_MENU_RENAME:
		{
			if (_selected >= _stored.GetCount())
				break;
			String name(_stored[_selected]->name);
			if (!RenameDialog(&name))
				break;
			_stored[_selected]->name = name;
			UpdateBuffers();
			break;
		}
		case ID_MENU_REMOVE:
			_area.SetCompare(nullptr);
			if (_selected < _stored.GetCount())
			{
				iferr (_stored.Erase(_selected))
					break;
			}
			UpdateBuffers();
			break;
		case ID_MENU_REMOVE_ALL:
			_area.SetCompare(nullptr);
			_stored.Reset();
			UpdateBuffers();
			break;

		case ID_MENU_SETTINGS: CallCommand(12161); break;       // Edit Render Settings...
		case ID_MENU_FULL_SCREEN:
			_hideTools = !_hideTools;
			HideElement(ID_TOOLBAR, _hideTools || (_appearance & HIDE_ALL_ICONS));
			LayoutChanged(0);
			UpdateMenu();
			break;
		case ID_MENU_TOGGLE_INFO: _area.ToggleInfo(); break;
		case ID_MENU_COLOR_PICKER: _area.ToggleColorPicker(); break;
		case ID_MENU_HELP: OpenHelp("index.html"_s); break;
		case ID_MENU_LICENSES: OpenHelp("licenses.html"_s); break;
		case ID_MENU_GPU_INFO: ShowGpuInfo(); break;
		case ID_MENU_LOG:
			if (GeFExist(spektra::GetLogName()))
				GeExecuteFile(spektra::GetLogName());
			else
				MessageDialog(IDS_LV_NO_LOG);
			break;
		case ID_MENU_SHOW_MENU: Execute(Action::APPEARANCE, _appearance ^ HIDE_MENU); break;
		case ID_MENU_SHOW_ICONS: Execute(Action::APPEARANCE, _appearance ^ HIDE_ALL_ICONS); break;
		case ID_MENU_DARKER: Execute(Action::APPEARANCE, _appearance | DARKER_ICONS); break;
		case ID_MENU_BRIGHTER: Execute(Action::APPEARANCE, _appearance & ~DARKER_ICONS); break;
		default: break;
	}
}

void LiveViewerDialog::ShowContextMenu(Float x, Float y)
{
	spkPick pick = {};
	const Bool hit = _sync && Pick(x, y, pick);
	BaseObject* object = hit ? _sync->GetObject(pick.objectId) : nullptr;
	BaseMaterial* material = hit && Int(pick.material) < _sync->GetMaterialCount() ? _sync->GetMaterials().GetSource(pick.material) : nullptr;
	BaseTag* tag = object ? object->GetTag(ID_SPEKTRA_OBJECT_TAG) : nullptr;

	constexpr Int32 kFirst = FIRST_POPUP_ID;
	enum { MATERIAL = 5000, OBJECT, FOCUS, REMOVE_TAG, NEW_MATERIAL };
	const maxon::String disabled = "&d&"_s, none;
	auto flagged = [](Int32 name, const maxon::String& flag) { maxon::String text = GeLoadString(name); text += flag; return text; };
	BaseContainer menu, materials;
	menu.SetString(kFirst + ID_MENU_NODE_EDITOR, GeLoadString(IDS_LV_NODE_EDITOR));
	menu.SetString(kFirst + MATERIAL, material ? FormatString("@: @", GeLoadString(IDS_LV_MATERIAL), material->GetName()) : flagged(IDS_LV_MATERIAL, disabled));
	materials.SetString(1, GeLoadString(IDS_LV_CREATE_MATERIALS));
	for (const Entry& e : g_materials)
		materials.SetString(kFirst + e.id, GeLoadString(e.name));
	menu.SetContainer(kFirst + NEW_MATERIAL, materials);
	menu.SetString(kFirst + OBJECT, flagged(IDS_LV_SELECT_OBJECT, object ? none : disabled));
	menu.SetString(kFirst + FOCUS, flagged(IDS_LV_PICK_DOF, hit ? none : disabled));
	menu.SetString(kFirst + REMOVE_TAG, flagged(IDS_LV_REMOVE_TAG, tag ? none : disabled));
	menu.SetString(kFirst + ID_MENU_COLOR_PICKER, GeLoadString(IDS_LV_COLOR_PICKER));
	menu.SetString(kFirst + ID_MENU_TOGGLE_INFO, GeLoadString(IDS_LV_TOGGLE_INFO));
	menu.SetString(kFirst + ID_REGION, flagged(IDS_LV_ENABLE_REGION, _tool == Tool::REGION && !_filmRegion ? "&c&"_s : none));
	menu.SetString(kFirst + ID_MENU_PICTURE_VIEWER, GeLoadString(IDS_LV_PICTURE_VIEWER));
	menu.SetString(kFirst + ID_MENU_STORE, GeLoadString(IDS_LV_STORE));
	if (_hideTools)
		menu.SetString(kFirst + ID_MENU_FULL_SCREEN, flagged(IDS_LV_FULL_SCREEN, "&c&"_s));
	// The way back once they are hidden.
	if (_appearance & HIDE_MENU)
		menu.SetString(kFirst + ID_MENU_SHOW_MENU, GeLoadString(IDS_LV_GUI_MENU));
	if (_appearance & HIDE_ALL_ICONS)
		menu.SetString(kFirst + ID_MENU_SHOW_ICONS, GeLoadString(IDS_LV_GUI_ICONS));
	const Int32 choice = ShowPopupMenu(nullptr, MOUSEPOS, MOUSEPOS, menu) - kFirst;
	if (choice <= 0)
		return;
	if (choice == MATERIAL || choice == OBJECT || choice == FOCUS)
		UseTool(choice == MATERIAL ? Tool::MATERIAL : choice == OBJECT ? Tool::OBJECT : Tool::FOCUS, x, y);
	else if (choice == REMOVE_TAG)
	{
		// The menu may have been open for long, so the object is looked up again.
		if (!Pick(x, y, pick))
			return;
		object = _sync->GetObject(pick.objectId);
		tag = object ? object->GetTag(ID_SPEKTRA_OBJECT_TAG) : nullptr;
		if (!tag)
			return;
		_doc->StartUndo();
		_doc->AddUndo(UNDOTYPE::DELETEOBJ, tag);
		BaseTag::Free(tag);
		_doc->EndUndo();
		EventAdd();
	}
	else
		Press(choice);
}

void LiveViewerDialog::Execute(Action action, Int32 value)
{
	if (Int32(action) >= 100)
		return;
	auto fraction = [](Int32 packed, Int32 shift, Int32 mask) { return Float((UInt32(packed) >> shift) & UInt32(mask)) / Float(mask); };
	switch (action)
	{
		case Action::START:
			_thread.paused.StoreRelease(false);
			Start();
			break;
		case Action::RESTART:
			_thread.paused.StoreRelease(false);
			if (_sync)
				_restart = true;
			else
				Start();
			break;
		case Action::PAUSE:
			_thread.paused.StoreRelease(value != 0);
			break;
		case Action::STOP: Stop(); break;
		case Action::CLAY: _clay = spkClayMode(maxon::ClampValue(value, Int32(0), Int32(2))); break;
		case Action::SUBSAMPLING: _subsampling = value >= 4 ? 4 : maxon::ClampValue(value, Int32(0), Int32(2)); break;
		case Action::LOCK_RESOLUTION: _lockResolution = value != 0; break;
		case Action::DENOISER: _denoiser = spkDenoiser(maxon::ClampValue(value, Int32(0), Int32(2))); break;
		case Action::CHANNEL:
			_info = value >= kInfoBase && value < kInfoBase + Int32(SPK_INFO_COUNT) ? value - kInfoBase : NOTOK;
			_channel = value < kKernelBase ? maxon::ClampValue(value, Int32(0), kChannelCount - 1) : 0;
			if (value >= kKernelBase && value < kKernelBase + 10)
			{
				// The kernel is a setting of the document.
				BaseDocument* doc = GetActiveDocument();
				StopAllThreads();
				doc->StartUndo();
				if (BaseVideoPost* post = spektra::GetRenderSettings(doc, true))
				{
					doc->AddUndo(UNDOTYPE::CHANGE_SMALL, post);
					post->SetParameter(CreateDescID(DescLevel(VP_SPEKTRA_KERNEL)), GeData(value - kKernelBase), DESCFLAGS_SET::NONE);
				}
				doc->EndUndo();
				_options = spektra::ReadDocumentOptions(doc);
				EventAdd();
			}
			break;
		case Action::VECTRON: spektra::CreateVectron(GetActiveDocument(), value); return;
		case Action::APPEARANCE:
			SetAppearance(value);
			return;
		case Action::COLOR_SPACE: _view = View(maxon::ClampValue(value, Int32(0), Int32(View::COUNT) - 1)); break;
		case Action::SCALE: _scale = maxon::ClampValue(value * 0.01, 0.1, 4.0); break;
		case Action::FILM_REGION: _filmRegion = value != 0; break;
		case Action::MOTION_BLUR: _motionBlur = value != 0; break;
		case Action::AUTO_EXPOSURE:
			_autoExposure = value != 0;
			_dirty = true;
			break;
		case Action::HOLD: _hold = value; break;
		case Action::STORE: StorePicture(); return;
		case Action::COMPARE:
			_compare = value != 0;
			UpdateBuffers();
			return;
		case Action::CREATE_OBJECT: spektra::CreateObject(GetActiveDocument(), spektra::NewObject(value)); return;
		case Action::CREATE_MATERIAL: spektra::CreateMaterial(GetActiveDocument(), spektra::NewMaterial(value)); return;
		case Action::NAVIGATE:
			// Button, then the movement in pixels with an offset of 512.
			if (BeginNavigation(0.5, 0.5))
			{
				Navigate(value & 3, Float((value >> 2) & 1023) - 512.0, Float((value >> 12) & 1023) - 512.0);
				EndNavigation();
			}
			return;
		case Action::PUBLISH: Publish(); return;
		case Action::PICK_MATERIAL: UseTool(Tool::MATERIAL, fraction(value, 0, 0xFFFF), fraction(value, 16, 0xFFFF)); return;
		case Action::PICK_FOCUS: UseTool(Tool::FOCUS, fraction(value, 0, 0xFFFF), fraction(value, 16, 0xFFFF)); return;
		case Action::SELECT_OBJECT: UseTool(Tool::OBJECT, fraction(value, 0, 0xFFFF), fraction(value, 16, 0xFFFF)); return;
		case Action::REGION:
		{
			Region r;
			r.x0 = fraction(value, 0, 255);
			r.y0 = fraction(value, 8, 255);
			r.x1 = fraction(value, 16, 255);
			r.y1 = fraction(value, 24, 255);
			SetRegion(r);
			break;
		}
		case Action::SETTINGS: spektra::ToggleSettingsWindow(); return;
		case Action::NODE_EDITOR: spektra::ToggleNodeEditor(); return;
		case Action::LIBRARY: spektra::ToggleLibrary(); return;
		case Action::SAVE:
			if (BaseContainer* world = GetWorldPluginData(ID_SPEKTRA_LIVE_VIEWER))
			{
				const Filename name(world->GetString(STATUS_SAVE_PATH));
				if (name.CheckSuffix("exr"_s))
					SaveLinear(name);
				else
					_area.Save(name);
			}
			return;
	}
	_dirty = true;
	InitValues();
}

void LiveViewerDialog::SetAppearance(Int32 appearance)
{
	_appearance = appearance;
	BaseContainer keep;
	keep.SetInt32(STATUS_APPEARANCE, appearance);
	SetWorldPluginData(ID_SPEKTRA_LIVE_VIEWER, keep, true);
	const Bool icons = !(appearance & HIDE_ALL_ICONS);
	HideElement(ID_TOOLBAR, !icons || _hideTools);
	HideElement(ID_COLOR_SPACE, (appearance & HIDE_COLOR) != 0);
	HideElement(ID_CHANNEL, (appearance & HIDE_CHANNEL) != 0);
	HideElement(ID_CHANNEL_LABEL, (appearance & HIDE_CHANNEL) != 0);
	HideElement(ID_SCALE, (appearance & HIDE_SCALE) != 0);
	HideElement(ID_ZOOM, (appearance & HIDE_SCALE) != 0);
	HideElement(ID_UPDATES, (appearance & HIDE_UPDATES) != 0);
	if (appearance & HIDE_MENU)
	{
		MenuFlushAll();
		MenuFinished();
	}
	else
		BuildMenu();
	LayoutChanged(ID_TOOLBAR);
	UpdateMenu();
	_tools.LayoutChanged();
	_tools.Redraw();
	_updates.Redraw();
}

void LiveViewerDialog::OpenHelp(const maxon::String& page)
{
	GeExecuteFile(GeGetPluginPath() + Filename("help"_s) + Filename(page));
}

void LiveViewerDialog::ShowGpuInfo()
{
	maxon::String text;
	spkDeviceInfo devices[8] = {};
	const UInt32 count = maxon::Min(spkEnumerateDevices(devices, 8), UInt32(8));
	for (UInt32 i = 0; i < count; ++i)
	{
		const spkDeviceInfo& d = devices[i];
		text += maxon::String(String(d.name, STRINGENCODING::UTF8)) + "\n"_s;
		text += maxon::String(String(d.driver, STRINGENCODING::UTF8)) + "\n"_s;
		text += FormatString("@{.1} GB, @\n", Float(d.memoryBytes) / Float(1 << 30), d.integrated ? "integrated"_s : "dedicated"_s);
		if (d.supported)
		{
			const spektra::GpuReading reading = spektra::ReadGpu(d.name);
			if (reading.temperature >= 0)
				text += FormatString("@ C, load @%\n", reading.temperature, maxon::Max(reading.load, 0));
		}
		else
			text += FormatString("Not usable: @\n", String(d.unsupportedReason, STRINGENCODING::UTF8));
		text += "\n"_s;
	}
	MessageDialog(count ? text : "No Vulkan device was found."_s);
}

Bool LiveViewerDialog::CoreMessage(Int32 id, const BaseContainer& msg)
{
	if (id == EVMSG_CHANGE || id == EVMSG_DOCUMENTRECALCULATED)
		_dirty = true;
	else if (id == ID_SPEKTRA_MESSAGES)
		Execute(Action(Int32(UInt(msg.GetVoid(BFM_CORE_PAR1)))), Int32(UInt32(UInt(msg.GetVoid(BFM_CORE_PAR2)))));
	return GeDialog::CoreMessage(id, msg);
}

void LiveViewerDialog::GetPictureSize(BaseDocument* doc, Int32& width, Int32& height)
{
	width = _area.GetPictureWidth();
	height = _area.GetPictureHeight();
	if (!_lockResolution)
		return;
	if (RenderData* data = doc->GetActiveRenderData())
	{
		const BaseContainer& bc = data->GetDataInstanceRef();
		width = maxon::ClampValue(Int32(bc.GetFloat(RDATA_XRES) * _scale + 0.5), Int32(16), Int32(16384));
		height = maxon::ClampValue(Int32(bc.GetFloat(RDATA_YRES) * _scale + 0.5), Int32(16), Int32(16384));
	}
}

void LiveViewerDialog::Start()
{
	_error = maxon::String();
	if (_sync)
	{
		// Also reads picture files again that changed on disk.
		_sync->GetMaterials().ForgetTranslations();
		_restart = _dirty = true;
		return;
	}
	BaseDocument* doc = GetActiveDocument();
	iferr (Create(doc))
	{
		_error = err.GetMessage();
		GePrint(FormatString("Octa: @", err));
		Stop();
		_area.Redraw();
		return;
	}
	_dirty = true;
	_thread.hold.StoreRelease(false);
	_thread.Start(THREADMODE::ASYNC, THREADPRIORITYEX::BELOW);
}

maxon::Result<void> LiveViewerDialog::Create(BaseDocument* doc)
{
	iferr_scope;
	_options = spektra::ReadDocumentOptions(doc);
	_thread.engine = spektra::CreateEngine(_options.memoryLimit, false, true) iferr_return;
	// Short pieces of work: the engine lets go quickly, and the desktop stays smooth.
	spektra::Check(spkSetInteractive(_thread.engine, 1, 0.012 / (1 + _losses))) iferr_return;
	spektra::ShareEngine(_thread.engine, doc->GetDocumentName().GetString());
	_thread.oidn = spektra::GetOidnPath() iferr_return;
	_thread.error = maxon::String();
	_thread.lost = false;
	_thread.samples = 0;
	_sync = NewObj(spektra::SceneSync, _thread.engine) iferr_return;
	_settings = {};
	_thread.full = {};
	_thread.stats = {};
	_thread.divisor = 1;
	_doc = doc;
	_lastSync = spektra::SyncStats();
	_deviceName = maxon::String();
	spkDeviceInfo devices[8] = {};
	const UInt32 count = maxon::Min(spkEnumerateDevices(devices, 8), UInt32(8));
	const spkDeviceInfo* best = nullptr;
	for (UInt32 i = 0; i < count; ++i)
		if (devices[i].supported && (!best || (best->integrated && !devices[i].integrated)))
			best = &devices[i];
	if (best)
	{
		_deviceName = String(best->name, STRINGENCODING::UTF8);
		_deviceId.CopyFrom(maxon::CharToBlock(best->name)) iferr_return;
		_deviceId.Append(0) iferr_return;
	}
	return maxon::OK;
}

void LiveViewerDialog::Stop()
{
	// A sample of a heavy scene takes a while, so it is interrupted.
	_thread.End(false);
	while (_thread.engine && _thread.IsRunning())
	{
		spkCancel(_thread.engine);
		GeSleep(1);
	}
	_thread.End(true);
	_sync = nullptr;
	spkDestroyEngine(_thread.engine);
	_thread.engine = nullptr;
	_thread.converter = nullptr;
	_doc = nullptr;
	ShowStatus();
}

maxon::Result<void> LiveViewerDialog::Synchronize(BaseDocument* doc)
{
	iferr_scope;
	const Float64 now = GeGetMilliSeconds();
	// The first look at a scene is never held back.
	const Bool onlyRelief = _takeRelief && !_dirty && !_restart;
	const Bool moved = (_dirty || _takeRelief) && (!(_hold & HOLD_ALL) || _settings.width == 0);
	_dirty = _takeRelief = false;
	_options = spektra::ReadDocumentOptions(doc);
	if (!_motionBlur)
		_options.sync.shutter = 0.0;
	// The size is known before the first look at the scene: relief would otherwise be built twice.
	Int32 width, height;
	GetPictureSize(doc, width, height);
	_options.sync.pictureWidth = width;
	_options.sync.pictureHeight = height;
	_options.sync.background = true;
	_options.sync.holdCamera = (_hold & HOLD_CAMERA) != 0;
	_options.sync.holdMaterials = (_hold & HOLD_MATERIALS) != 0;
	_options.sync.holdLights = (_hold & HOLD_LIGHTS) != 0;
	_options.sync.holdGeometry = (_hold & HOLD_GEOMETRY) != 0;
	if (moved)
	{
		doc->ExecutePasses(nullptr, true, true, true, BUILDFLAGS::NONE);
		const spektra::SyncStats stats = _sync->Sync(doc, doc->GetRenderBaseDraw(), _options.sync, nullptr) iferr_return;
		++_syncs;
		_geometryRead += stats.geometryRead;
		_geometrySent += stats.geometrySent;
		_geometryRefitted += stats.geometryRefitted;
		_syncTime = stats.milliseconds;
		if (stats.changed)
		{
			_lastSync = stats;
			_restart = true;
			// Nobody waits for new relief: the last picture stays until the next one is there in its full size.
			_thread.interactive = !onlyRelief;
			_thread.lastChange = now;
		}
	}

	spkRenderSettings s = {};
	s.width = UInt32(width);
	s.height = UInt32(height);
	if (_info != NOTOK)
	{
		_options.kernel = SPK_KERNEL_INFO;
		_options.info = spkInfoChannel(_info);
	}
	_options.Apply(s);
	s.clay = _clay;
	if (g_channels[_channel].aov >= 0)
		s.aovMask = 1u << g_channels[_channel].aov;
	_thread.region = Rectangle();
	if (!_region.IsEmpty())
	{
		_thread.region = _region.ToPixels(width, height);
		s.regionX = UInt32(_thread.region.x0);
		s.regionY = UInt32(_thread.region.y0);
		s.regionWidth = UInt32(_thread.region.x1 - _thread.region.x0);
		s.regionHeight = UInt32(_thread.region.y1 - _thread.region.y0);
	}
	const Bool changed = spektra::HashBytes(&s, SIZEOF(s)) != spektra::HashBytes(&_settings, SIZEOF(s));
	if (changed || _restart)
	{
		if (changed && !_restart)
			_thread.interactive = _settings.width != 0;
		_settings = s;
		_thread.full = s;
		_thread.restart = true;
		_thread.lastChange = now;
		_thread.error = maxon::String();
		_restart = false;
		++_restarts;
	}
	_thread.reduction = _subsampling;
	_thread.maxSamples = _options.samples;
	_thread.post = _sync->GetCameraOptions().post;
	_thread.post.lutSize = _sync->GetLutSize();
	_thread.lut.CopyFrom(_sync->GetLut()) iferr_return;
	_thread.denoiser = _denoiser;
	_thread.channel = _channel;
	_thread.data = _options.kernel == SPK_KERNEL_INFO;
	_thread.view = _view;
	_thread.filmRegion = _filmRegion;
	_thread.autoExposure = _autoExposure;
	_thread.colors = _sync->GetColors();
	_thread.converter = doc->GetColorConverter();
	_thread.develop = true;
	return maxon::OK;
}

// Once a scene was saved its files get copied next to it, so that the folder can be handed on.
void LiveViewerDialog::FollowSaving()
{
	BaseDocument* doc = GetActiveDocument();
	const Filename name = doc->GetDocumentPath() + doc->GetDocumentName();
	if (!doc->GetDocumentPath().IsPopulated())
		return;
	const maxon::String path = name.GetString();
	iferr (const maxon::BaseArray<Char> bytes = path.GetCString())
		return;
	// Cinema 4D itself only tells the second.
	std::error_code missing;
	const std::filesystem::file_time_type time = std::filesystem::last_write_time(std::filesystem::u8path(bytes.GetFirst(), bytes.GetFirst() + bytes.GetCount()), missing);
	if (missing)
		return;
	const Int64 ticks = Int64(time.time_since_epoch().count());
	const UInt64 file = UInt64(path.GetHashCode()), stamp = spektra::HashBytes(&ticks, SIZEOF(ticks), file);
	// Opening a scene copies nothing.
	const Bool saved = file == _watchedFile && stamp != _watchedStamp;
	_watchedFile = file;
	_watchedStamp = stamp;
	if (!saved)
		return;
	iferr (const Int32 copied = spektra::CollectFiles(doc))
		GePrint(FormatString("Octa: @", err));
	else if (copied > 0)
		GePrint(FormatString("Octa: @ files were copied to the folder \"tex\" next to the scene", copied));
}

void LiveViewerDialog::Timer(const BaseContainer& msg)
{
	const Float64 now = GeGetMilliSeconds();
	if (_sync)
	{
		BaseDocument* doc = GetActiveDocument();
		if (doc != _doc)
		{
			Stop();
			Start();
			return;
		}
		if (_thread.lost)
		{
			// Everything on the card is gone. A new engine gets the scene again, with smaller pieces of work.
			if (now - _lastLoss > 120000.0)
				_losses = 0;
			_lastLoss = now;
			if (_losses < 3)
			{
				++_losses;
				GePrint("Octa: the graphics card stopped responding and was restarted. The Live Viewer starts again."_s);
				Stop();
				Start();
				return;
			}
			_error = _thread.error;
		}
		// Relief is taken over all at once: every object on its own would start the picture again.
		constexpr Float64 kReliefPatience = 5000.0;
		const Bool relief = !(_hold & (HOLD_ALL | HOLD_GEOMETRY)) && _sync->HasRelief();
		if (!relief)
			_reliefSince = 0.0;
		else if (_reliefSince == 0.0)
			_reliefSince = now;
		_takeRelief = relief && (_sync->GetPendingRelief() == 0 || now - _reliefSince > kReliefPatience);
		// The viewport evaluates and draws the document in threads of its own. Reading the scene
		// has to wait for them, or stop them when they take long; anything else corrupts memory.
		Bool free = true;
		if ((_dirty || _takeRelief) && CheckIsRunning(CHECKISRUNNING::VIEWDRAWING))
		{
			if (_waitingSince == 0.0)
				_waitingSince = now;
			free = now - _waitingSince > 150.0;
		}
		if (free && (_dirty || _takeRelief || _restart))
		{
			_thread.hold.StoreRelease(true);
			Bool locked = _thread.engineLock.AttemptLock();
			if (!locked)
			{
				// Interrupts the sample; what is there already stays and is continued later.
				spkCancel(_thread.engine);
				for (Int32 i = 0; i < 12 && !locked; ++i)
				{
					GeSleep(1);
					locked = _thread.engineLock.AttemptLock();
				}
			}
			if (locked)
			{
				const Bool interrupted = (_dirty || _takeRelief) && CheckIsRunning(CHECKISRUNNING::VIEWDRAWING);
				if (_dirty || _takeRelief)
					StopAllThreads();
				_waitingSince = 0.0;
				iferr (Synchronize(doc))
				{
					_error = err.GetMessage();
					_thread.lost = _thread.lost || spektra::DeviceLost();
					_thread.maxSamples = 0;
				}
				else
					_error = maxon::String();
				if (!_thread.error.IsEmpty())
					_error = _thread.error;
				_thread.engineLock.Unlock();
				_thread.hold.StoreRelease(false);
				if (interrupted)
					DrawViews(DRAWFLAGS::ONLY_ACTIVE_VIEW);     // finishes the drawing that was stopped
			}
		}
	}
	const Int32 serial = _thread.serial.LoadAcquire();
	if (serial != _shown && _area.Update(_thread))
	{
		_shown = serial;
		_area.Redraw();
	}
	if (now - _lastStatus > 200.0)
	{
		_lastStatus = now;
		ShowStatus();
		FollowSaving();
	}
}

static maxon::String Shorten(UInt64 count)
{
	if (count >= 1000000)
		return maxon::String::FloatToString(Float(count) * 1e-6, -1, 2) + "m"_s;
	if (count >= 1000)
		return maxon::String::FloatToString(Float(count) * 1e-3, -1, 1) + "k"_s;
	return maxon::String::UIntToString(count);
}

static maxon::String Size(UInt64 bytes)
{
	if (bytes >= (UInt64(1) << 30))
		return maxon::String::FloatToString(Float(bytes) / (1 << 30), -1, 2) + "Gb"_s;
	if (bytes >= (UInt64(1) << 20))
		return maxon::String::UIntToString(bytes >> 20) + "Mb"_s;
	return maxon::String::UIntToString(bytes >> 10) + "Kb"_s;
}

void LiveViewerDialog::ShowStatus()
{
	iferr_scope_handler
	{
		return;
	};
	_area.info.Flush();
	_area.progress.Flush();
	for (Line& block : _area.blocks)
		block.Flush();
	_area.done = 0.0;
	auto put = [](Line& line, const maxon::String& label, const maxon::String& value) -> maxon::Result<void> {
		iferr_scope;
		line.Append(Piece{ label, false }) iferr_return;
		line.Append(Piece{ value, true }) iferr_return;
		return maxon::OK;
	};
	if (!_sync)
	{
		_area.info.Append(Piece{ GeLoadString(IDS_LV_IDLE), false }) iferr_return;
		_area.Redraw();
		return;
	}
	// Plain numbers for display; a torn read would only flicker once.
	const Int32 samples = _thread.samples, total = maxon::Max(_thread.maxSamples, Int32(1));
	const spkStats stats = _thread.stats;
	const Int32 seconds = Int32(_thread.seconds), remaining = samples > 0 ? Int32(_thread.seconds / samples * maxon::Max(total - samples, Int32(0))) : 0;
	auto clock = [](Int32 s) {
		auto two = [](Int32 v) { return (v < 10 ? "0"_s : maxon::String()) + maxon::String::IntToString(v); };
		return two(s / 3600) + " : "_s + two(s / 60 % 60) + " : "_s + two(s % 60);
	};
	auto milliseconds = [](Float v) { return maxon::String::IntToString(Int32(v + 0.5)) + "ms."_s; };

	maxon::String changes;
	if (_lastSync.camera)
		changes += "C"_s;
	if (_lastSync.materials)
		changes += "M"_s;
	if (_lastSync.lights)
		changes += "L"_s;
	if (_lastSync.scene)
		changes += "G"_s;
	_area.info.Append(Piece{ FormatString("Check:@  MeshGen:@  Update[@]:@  Nodes:@  Meshes:@  @", milliseconds(_syncTime), milliseconds(_lastSync.meshMilliseconds),
		changes, milliseconds(_lastSync.milliseconds), _sync->GetObjectNames().GetCount(), _lastSync.instances,
		_thread.paused.LoadAcquire() ? "[PAUSED]"_s : (_hold & HOLD_ALL) ? "[UPDATES ON HOLD]"_s : _autoExposure && !(_sync && _sync->GetPendingRelief() > 0) ? "[AUTO EXPOSURE]"_s : _sync && _sync->GetPendingRelief() > 0 ? FormatString("[BUILDING RELIEF: @]", _sync->GetPendingRelief()) : samples >= total ? "[FINISHED]"_s : maxon::String()), false }) iferr_return;

	const Float share = Float(samples) / total;
	_area.done = maxon::Clamp01(share);
	Line& p = _area.progress;
	put(p, FormatString("@: ", GeLoadString(IDS_LV_RENDERING)), maxon::String::IntToString(Int32(share * 100.0)) + "%"_s) iferr_return;
	put(p, "   Ms/sec: "_s, FormatString("@{.2}", stats.megaSamplesPerSecond)) iferr_return;
	put(p, "   Time: "_s, clock(seconds) + "/"_s + clock(seconds + remaining)) iferr_return;
	put(p, "   Spp/maxspp: "_s, FormatString("@/@", samples, total)) iferr_return;
	if (stats.remoteSamples > 0)
	{
		put(p, "   Network: "_s, FormatString("+@", stats.remoteSamples)) iferr_return;
	}
	if (_settings.noiseThreshold > 0.0f)
	{
		put(p, "   Converged: "_s, maxon::String::IntToString(Int32(stats.convergedShare * 100.0)) + "%"_s) iferr_return;
	}
	put(p, "   Tri: "_s, Shorten(stats.uniquePrimitives) + "/"_s + Shorten(stats.triangles)) iferr_return;
	put(p, "   Mesh: "_s, FormatString("@", stats.instances)) iferr_return;
	put(p, "   "_s, FormatString("@x@", _thread.width, _thread.height)) iferr_return;

	Line& device = _area.blocks[BLOCK_DEVICE];
	device.Append(Piece{ _deviceName + " "_s, false }) iferr_return;
	static const Char* const kernels[] = { "[PT]", "[DL]", "[INFO]", "[PHOTON]", "[PMC]" };
	device.Append(Piece{ stats.graphsPending ? "[compiling]"_s : maxon::String(kernels[maxon::ClampValue(Int32(_settings.kernel), Int32(0), Int32(4))]), true }) iferr_return;
	if (!_deviceId.IsEmpty())
		_gpu = spektra::ReadGpu(_deviceId.GetFirst());
	if (_gpu.load >= 0)
	{
		put(device, "   "_s, FormatString("%@", _gpu.load)) iferr_return;
	}
	if (_gpu.temperature >= 0)
	{
		put(device, "  "_s, FormatString("@\u00B0C", _gpu.temperature)) iferr_return;
	}
	put(_area.blocks[BLOCK_SPILLED], "Out-of-core used: "_s, Size(stats.hostBytesUsed)) iferr_return;
	put(_area.blocks[BLOCK_TEXTURES], "Materials: "_s, FormatString("@", _sync->GetMaterialCount())) iferr_return;
	put(_area.blocks[BLOCK_TEXTURES], "   Textures: "_s, FormatString("@", _sync->GetMaterials().GetTextureCount())) iferr_return;
	const UInt64 limit = maxon::Max(stats.deviceBytesLimit, stats.deviceBytesUsed);
	put(_area.blocks[BLOCK_MEMORY], "Used/free/total vram: "_s, Size(stats.deviceBytesUsed) + "/"_s + Size(limit - stats.deviceBytesUsed) + "/"_s + Size(limit)) iferr_return;
	_area.Redraw();
}

void LiveViewerDialog::Publish()
{
	BaseContainer bc;
	if (const BaseContainer* world = GetWorldPluginData(ID_SPEKTRA_LIVE_VIEWER))
		bc = *world;
	bc.SetBool(STATUS_RUNNING, IsRunning());
	bc.SetInt32(STATUS_SAMPLES, _thread.samples);
	bc.SetInt32(STATUS_WIDTH, _thread.width);
	bc.SetInt32(STATUS_HEIGHT, _thread.height);
	bc.SetInt32(STATUS_SYNCS, _syncs);
	bc.SetInt32(STATUS_GEOMETRY_READ, _geometryRead);
	bc.SetInt32(STATUS_GEOMETRY_SENT, _geometrySent);
	bc.SetInt32(STATUS_GEOMETRY_REFITTED, _geometryRefitted);
	bc.SetFloat(STATUS_SYNC_MS, _syncTime);
	bc.SetFloat(STATUS_SPEED, _thread.stats.megaSamplesPerSecond);
	bc.SetInt64(STATUS_TRIANGLES, Int64(_thread.stats.triangles));
	bc.SetInt64(STATUS_MEMORY, Int64(_thread.stats.deviceBytesUsed));
	bc.SetInt32(STATUS_DENOISER, Int32(_thread.stats.denoiserUsed));
	bc.SetString(STATUS_PICKED, _picked);
	bc.SetFloat(STATUS_FOCUS, _focus);
	bc.SetString(STATUS_ERROR, _error);
	bc.SetInt32(STATUS_RESTARTS, _restarts);
	bc.SetInt32(STATUS_SERIAL, _thread.serial.LoadAcquire());
	bc.SetInt32(STATUS_SMALLEST_WIDTH, _thread.smallestWidth);
	bc.SetInt32(STATUS_KERNEL, Int32(_settings.kernel));
	bc.SetFloat(STATUS_CONVERGED, _thread.stats.convergedShare);
	bc.SetInt32(STATUS_GPU_LOAD, _gpu.load);
	bc.SetInt32(STATUS_GPU_TEMPERATURE, _gpu.temperature);
	bc.SetInt32(STATUS_APPEARANCE, _appearance);
	_thread.smallestWidth = 0;
	SetWorldPluginData(ID_SPEKTRA_LIVE_VIEWER, bc, false);
}

BaseObject* LiveViewerDialog::FindCamera() const
{
	BaseDraw* view = _doc ? _doc->GetRenderBaseDraw() : nullptr;
	BaseObject* camera = view ? view->GetSceneCamera(_doc) : nullptr;
	return camera || !view ? camera : view->GetEditorCamera();
}

// Finds what is visible at a place of the picture. The document is read for this, so objects of the
// synchronisation are valid afterwards.
Bool LiveViewerDialog::Pick(Float x, Float y, spkPick& pick)
{
	pick = {};
	if (!_sync || _doc != GetActiveDocument())
		return false;
	StopAllThreads();
	_thread.hold.StoreRelease(true);
	spkCancel(_thread.engine);
	{
		maxon::ScopedLock guard(_thread.engineLock);
		// The picture may be older than the document.
		_dirty = true;
		iferr (Synchronize(_doc))
			_error = err.GetMessage();
		else if ((_thread.restart && !_thread.Apply(1)) || spkPickPixel(_thread.engine, UInt32(maxon::Min(x * _thread.width, _thread.width - 1.0)),
			UInt32(maxon::Min(y * _thread.height, _thread.height - 1.0)), &pick) != SPK_OK)
			pick.hit = 0;
	}
	_thread.hold.StoreRelease(false);
	return pick.hit != 0;
}

void LiveViewerDialog::UseTool(Tool tool, Float x, Float y)
{
	spkPick pick = {};
	_picked = maxon::String();
	if (!Pick(x, y, pick))
		return;
	if (tool == Tool::OBJECT)
	{
		if (BaseObject* object = _sync->GetObject(pick.objectId))
		{
			_picked = object->GetName();
			_doc->SetActiveObject(object);
			EventAdd();
		}
		return;
	}
	if (tool == Tool::MATERIAL)
	{
		if (Int(pick.material) >= _sync->GetMaterialCount())
			return;
		if (BaseMaterial* material = _sync->GetMaterials().GetSource(pick.material))
		{
			_picked = material->GetName();
			_doc->SetActiveMaterial(material);
			EventAdd();
		}
		return;
	}
	_focus = pick.focusDistance;
	BaseObject* camera = FindCamera();
	if (!camera)
		return;
	_doc->StartUndo();
	_doc->AddUndo(UNDOTYPE::CHANGE_SMALL, camera);
	camera->SetParameter(CreateDescID(DescLevel(CAMERAOBJECT_TARGETDISTANCE)), GeData(_focus), DESCFLAGS_SET::NONE);
	_doc->EndUndo();
	EventAdd();
}

Bool LiveViewerDialog::BeginNavigation(Float x, Float y)
{
	spkPick pick = {};
	const Bool hit = Pick(x, y, pick);
	BaseObject* camera = _sync && _doc == GetActiveDocument() ? FindCamera() : nullptr;
	if (!camera)
		return false;
	const Matrix m = camera->GetMg();
	if (hit)
	{
		_pivot = Vector(pick.position[0], pick.position[1], pick.position[2]);
		_viewDistance = maxon::Max(Float(pick.focusDistance), 0.01);
	}
	else
	{
		GeData distance;
		_viewDistance = camera->GetParameter(CreateDescID(DescLevel(CAMERAOBJECT_TARGETDISTANCE)), distance, DESCFLAGS_GET::NONE)
			? maxon::Max(distance.GetFloat(), 0.01) : 1000.0;
		_pivot = m.off + !m.sqmat.v3 * _viewDistance;
	}
	_navigating = true;
	_drawTime = 0.0;
	// The camera of the editor has no place in the undo history.
	BaseDraw* view = _doc->GetRenderBaseDraw();
	_doc->StartUndo();
	if (view->GetSceneCamera(_doc))
		_doc->AddUndo(UNDOTYPE::CHANGE_SMALL, camera);
	return true;
}

void LiveViewerDialog::Navigate(Int32 button, Float dx, Float dy)
{
	BaseObject* camera = _navigating ? FindCamera() : nullptr;
	if (!camera)
		return;
	if (dx != 0.0 || dy != 0.0)
	{
		StopAllThreads();
		Matrix m = camera->GetMg();
		const Vector right = !m.sqmat.v1, up = !m.sqmat.v2, forward = !m.sqmat.v3;
		if (button == BFM_INPUT_MOUSELEFT)
		{
			// Turns the axes and keeps the pivot at its place in the picture.
			const Float yaw = dx * 0.006, pitch = dy * 0.006;
			const Float cy = Cos(yaw), sy = Sin(yaw), cp = Cos(pitch), sp = Sin(pitch);
			auto turn = [cy, sy](const Vector& v) { return Vector(v.x * cy + v.z * sy, v.y, v.z * cy - v.x * sy); };
			const Vector r = turn(right), u0 = turn(up), f0 = turn(forward);
			const Vector f = f0 * cp - u0 * sp, u = u0 * cp + f0 * sp;
			const Vector offset = m.off - _pivot;
			const Vector local(Dot(offset, right), Dot(offset, up), Dot(offset, forward));
			m.off = _pivot + r * local.x + u * local.y + f * local.z;
			m.sqmat.v1 = r;
			m.sqmat.v2 = u;
			m.sqmat.v3 = f;
		}
		else if (button == BFM_INPUT_MOUSERIGHT)
		{
			const Float distance = _viewDistance * Exp(-(dx - dy) * 0.005);
			m.off += forward * (_viewDistance - distance);
			_viewDistance = distance;
		}
		else
		{
			const Float width = maxon::Max(Float(_area.GetPictureWidth()), 1.0) * _area.GetZoom();
			const Float unit = 2.0 * _viewDistance * Tan(0.5 * maxon::Max(Float(_sync->GetCamera().horizontalFov), 0.01)) / width;
			m.off += (up * dy - right * dx) * unit;
		}
		camera->SetMg(m);
		camera->Message(MSG_UPDATE);
		_dirty = true;
		// The viewport follows as long as it is quick enough.
		if (_drawTime < 25.0)
		{
			const Float64 start = GeGetMilliSeconds();
			DrawViews(DRAWFLAGS::ONLY_ACTIVE_VIEW | DRAWFLAGS::NO_THREAD | DRAWFLAGS::NO_ANIMATION | DRAWFLAGS::INMOVE);
			_drawTime = GeGetMilliSeconds() - start;
		}
	}
	// No timer arrives while the mouse button is down.
	Timer(BaseContainer());
}

void LiveViewerDialog::EndNavigation()
{
	if (!_navigating)
		return;
	_navigating = false;
	_doc->EndUndo();
	EventAdd();
}

// ---- Command -----------------------------------------------------------------------------------

class LiveViewerCommand : public CommandData
{
	INSTANCEOF(LiveViewerCommand, CommandData)

public:
	virtual Bool Execute(BaseDocument* doc, GeDialog* parentManager) override
	{
		if (dialog.IsOpen())
			return dialog.Close();
		if (!dialog.Open(DLG_TYPE::ASYNC, ID_SPEKTRA_LIVE_VIEWER, -1, -1, 1100, 700))
			return false;
		dialog.Start();
		return true;
	}
	virtual Int32 GetState(BaseDocument* doc, GeDialog* parentManager) override
	{
		return CMD_ENABLED | (dialog.IsOpen() ? CMD_VALUE : 0);
	}
	virtual Bool RestoreLayout(void* secret) override { return dialog.RestoreLayout(ID_SPEKTRA_LIVE_VIEWER, 0, secret); }

	LiveViewerDialog dialog;
};

LiveViewerCommand* g_command = nullptr;

} // namespace

Bool RegisterSpektraLiveViewer()
{
	g_command = NewObjClear(LiveViewerCommand);
	return g_command && spektra::RegisterCommand(ID_SPEKTRA_LIVE_VIEWER, GeLoadString(IDS_SPEKTRA_LIVE_VIEWER),
		GeLoadString(IDS_LV_HELP), g_command);
}

void FreeSpektraLiveViewer()
{
	if (g_command)
		g_command->dialog.Stop();
	spektra::FreeSettingsWindow();
	spektra::FreeNodeEditor();
	spektra::FreeLibrary();
}
