#include "window.h"

#include "guard.h"

#include "kompas_api.h"
#include "renderer.h"

#include <commdlg.h>
#include <d2d1.h>
#include <dwrite_3.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

namespace octa
{

namespace
{

_COM_SMARTPTR_TYPEDEF(ID2D1Factory, __uuidof(ID2D1Factory));
_COM_SMARTPTR_TYPEDEF(ID2D1HwndRenderTarget, __uuidof(ID2D1HwndRenderTarget));
_COM_SMARTPTR_TYPEDEF(ID2D1SolidColorBrush, __uuidof(ID2D1SolidColorBrush));
_COM_SMARTPTR_TYPEDEF(ID2D1Bitmap, __uuidof(ID2D1Bitmap));
_COM_SMARTPTR_TYPEDEF(IDWriteFactory, __uuidof(IDWriteFactory));
_COM_SMARTPTR_TYPEDEF(IDWriteFactory5, __uuidof(IDWriteFactory5));
_COM_SMARTPTR_TYPEDEF(IDWriteInMemoryFontFileLoader, __uuidof(IDWriteInMemoryFontFileLoader));
_COM_SMARTPTR_TYPEDEF(IDWriteFontFile, __uuidof(IDWriteFontFile));
_COM_SMARTPTR_TYPEDEF(IDWriteFontSet, __uuidof(IDWriteFontSet));
_COM_SMARTPTR_TYPEDEF(IDWriteFontSetBuilder1, __uuidof(IDWriteFontSetBuilder1));
_COM_SMARTPTR_TYPEDEF(IDWriteFontCollection1, __uuidof(IDWriteFontCollection1));
_COM_SMARTPTR_TYPEDEF(IDWriteTextFormat, __uuidof(IDWriteTextFormat));
_COM_SMARTPTR_TYPEDEF(IDWriteInlineObject, __uuidof(IDWriteInlineObject));
_COM_SMARTPTR_TYPEDEF(IWICImagingFactory, __uuidof(IWICImagingFactory));
_COM_SMARTPTR_TYPEDEF(IWICStream, __uuidof(IWICStream));
_COM_SMARTPTR_TYPEDEF(IWICBitmapEncoder, __uuidof(IWICBitmapEncoder));
_COM_SMARTPTR_TYPEDEF(IWICBitmapFrameEncode, __uuidof(IWICBitmapFrameEncode));
_COM_SMARTPTR_TYPEDEF(IFileSaveDialog, __uuidof(IFileSaveDialog));
_COM_SMARTPTR_TYPEDEF(IShellItem, __uuidof(IShellItem));

constexpr UINT kPictureReady = WM_APP + 1;
enum Command { UPDATE = 1, SAVE, LOOK, COLOUR, PAGE, FILE_, FIT };
constexpr UINT_PTR kTimer = 1;
constexpr float kPanel = 340.0f;

const D2D1_COLOR_F kInk = D2D1::ColorF(0x0b0b0b), kPaper = D2D1::ColorF(0xffffff), kHot = D2D1::ColorF(0xff4d00), kQuiet = D2D1::ColorF(0x9a9a96), kEdge = D2D1::ColorF(0x2a2a29),
	kRaised = D2D1::ColorF(0x1a1a1a);

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::wstring wide(const std::string& text)
{
	std::wstring out(size_t(MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0)), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), int(out.size()));
	out.pop_back();
	return out;
}

void writePng(const std::filesystem::path& path, const Picture& p)
{
	IWICImagingFactoryPtr factory;
	_com_util::CheckError(factory.CreateInstance(CLSID_WICImagingFactory));
	IWICStreamPtr stream;
	_com_util::CheckError(factory->CreateStream(&stream));
	_com_util::CheckError(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));
	IWICBitmapEncoderPtr encoder;
	_com_util::CheckError(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder));
	_com_util::CheckError(encoder->Initialize(stream, WICBitmapEncoderNoCache));
	IWICBitmapFrameEncodePtr frame;
	_com_util::CheckError(encoder->CreateNewFrame(&frame, nullptr));
	_com_util::CheckError(frame->Initialize(nullptr));
	_com_util::CheckError(frame->SetSize(p.width, p.height));
	WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
	_com_util::CheckError(frame->SetPixelFormat(&format));
	_com_util::CheckError(frame->WritePixels(p.height, p.width * 4, UINT(p.bgra.size()), const_cast<BYTE*>(p.bgra.data())));
	_com_util::CheckError(frame->Commit());
	_com_util::CheckError(encoder->Commit());
}

enum class Tab { PARTS, LIGHT, CAMERA, PICTURE, COUNT };
const char* const kTabNames[] = { "Parts", "Light", "Camera", "Picture" };
struct Size { const wchar_t* name; uint32_t width, height; };
constexpr Size kSizes[] = { { L"Window", 0, 0 }, { L"Full HD", 1920, 1080 }, { L"4K", 3840, 2160 }, { L"Square", 2048, 2048 } };
struct Quality { const wchar_t* name; uint32_t samples; };
constexpr Quality kQualities[] = { { L"Draft", 64 }, { L"Good", 512 }, { L"Best", 4096 } };
struct Direction { const wchar_t* name; float azimuth, elevation; };
constexpr Direction kDirections[] = { { L"Front", -90, 0 }, { L"Back", 90, 0 }, { L"Left", 180, 0 }, { L"Right", 0, 0 }, { L"Top", -90, 89.9f }, { L"Corner", -45, 28 } };

class Window
{
public:
	explicit Window(HINSTANCE module);
	~Window();

	HWND handle = nullptr;
	void finish() { store(); }
	HINSTANCE module() const { return module_; }
	Options options;
	std::unique_ptr<Renderer> renderer;
	Picture picture;
	bool follow = true;
	View view;
	Tab tab = Tab::PARTS;
	int size = 0, quality = 1;

	void post();
	void update();
	void orbit(float dx, float dy);
	// How much of the plane through the middle of the model the picture shows, in centimetres.
	float shownHeight() const;
	void showHeight(float height);
	// Shows all of the model from where the view looks.
	void fit();
	// Looks from a direction in degrees at the middle of the model.
	void look(float azimuth, float elevation);
	void resize();
	void select(const std::string& name, int paint);
	void sidebar(bool shown) { hidden_ = !shown; resize(); InvalidateRect(handle, nullptr, FALSE); }
	LRESULT message(UINT id, WPARAM w, LPARAM l);

private:
	IDWriteFontCollection1Ptr loadFace();
	void tick();
	void paint();
	void panel(float left, float height);
	void partsTab(float x, float y, float width, float bottom);
	void lightTab(float x, float y, float width);
	void cameraTab(float x, float y, float width);
	void pictureTab(float x, float y, float width);
	void save();
	void chooseLook();
	void chooseColour(bool page);
	void bringPicture();
	void choosePicture();
	void load();
	void store();
	std::filesystem::path beside() const;
	std::filesystem::path onThisComputer() const;

	// What the selection stands for: a part or one of its colours, or every part of a subassembly.
	std::vector<Target> targets() const;
	// Changes the finishes behind the selection, made when there are none yet.
	void edit(const std::function<void(Finish&)>& change);
	// Selects a line of the tree, opens everything above it and brings it into view.
	void mark(uint32_t line, int paint = -1);
	void reveal(uint32_t line);
	std::string path(uint32_t line) const;
	std::vector<uint32_t> visible() const;  // lines of the tree that are not in a closed branch
	float panelWidth() const { return hidden_ ? 0.0f : kPanel; }
	D2D1_RECT_F arrowArea() const;
	D2D1_RECT_F pictureArea() const;        // of the window, in pixels of the panel

	// Parts of the panel; they answer whether they were clicked or changed.
	bool hit(const D2D1_RECT_F& r) const { return mouse_.x >= r.left && mouse_.x < r.right && mouse_.y >= r.top && mouse_.y < r.bottom; }
	void fill(const D2D1_RECT_F& r, const D2D1_COLOR_F& c) { brush_->SetColor(c); target_->FillRectangle(r, brush_); }
	void swatch(const D2D1_RECT_F& r, const std::array<float, 3>& c) { fill(r, D2D1::ColorF(c[0], c[1], c[2])); }
	void text(const std::wstring& t, const D2D1_RECT_F& r, IDWriteTextFormat* f, const D2D1_COLOR_F& c, DWRITE_TEXT_ALIGNMENT a = DWRITE_TEXT_ALIGNMENT_LEADING);
	void label(const wchar_t* t, float x, float& y, float width) { text(t, { x, y, x + width, y + 18 }, small11_, kQuiet); y += 20; }
	bool button(const std::wstring& t, const D2D1_RECT_F& r, bool active, bool loud = false);
	template <class E> bool choice(const wchar_t* title, const char* const* names, E& value, float x, float& y, float width);
	bool slider(const wchar_t* title, int id, float& value, float low, float high, const std::wstring& shown, float x, float& y, float width);
	bool percent(const wchar_t* title, int id, float& value, float x, float& y, float width, float high = 1.0f);

	HINSTANCE module_;
	ModelReader reader_;
	std::shared_ptr<const Model> model_;
	std::set<std::string> open_;            // branches of the tree, by their paths
	bool reading_ = false;
	uintptr_t document_ = 0;
	double checked_ = 0.0, pause_ = 0.7;    // for changes of the model
	std::string title_, file_;
	Options stored_;                        // as they are in the file
	uintptr_t loaded_ = 0;                  // the document the choices belong to
	int line_ = -1;                         // selected in the tree
	int design_ = -1;                       // the part there, or the first one of the subassembly
	int paint_ = -1;                        // one of its colours, or all
	bool everywhere_ = false;               // that colour on all parts
	float scroll_ = 0.0f;
	uint64_t serial_ = 0;
	bool paused_ = false, fresh_ = false, focusing_ = false;
	float scale_ = 1.0f;
	std::array<float, 3> centre_{}, low_{}, high_{}, upright_{ 0, 1, 0 };

	D2D1_POINT_2F mouse_{}, last_{};
	bool preparing_ = false, hidden_ = false;
	bool pressed_ = false, moved_ = false;
	int dragging_ = 0;                      // a slider, or -1: turning the view, -2: moving it, -3: a click on a part

	ID2D1FactoryPtr factory_;
	IDWriteFactoryPtr write_;
	ID2D1HwndRenderTargetPtr target_;
	ID2D1SolidColorBrushPtr brush_;
	ID2D1BitmapPtr bitmap_;
	IDWriteInMemoryFontFileLoaderPtr face_;
	IDWriteTextFormatPtr text13_, button12_, small11_;
};

std::unique_ptr<Window> g_window;

LRESULT CALLBACK procedure(HWND window, UINT id, WPARAM w, LPARAM l)
{
	// The first messages come before the creation returns.
	if (g_window && !g_window->handle)
		g_window->handle = window;
	if (g_window && g_window->handle == window)
		return g_window->message(id, w, l);
	return DefWindowProcW(window, id, w, l);
}

// The face comes with the library and is not installed. Nothing on Windows before 10, 1703: then that of the system does.
IDWriteFontCollection1Ptr Window::loadFace()
{
	IDWriteFontCollection1Ptr collection;
	const IDWriteFactory5Ptr factory = write_;
	IDWriteFontSetBuilder1Ptr builder;
	if (!factory || FAILED(factory->CreateInMemoryFontFileLoader(&face_)) || FAILED(factory->RegisterFontFileLoader(face_)) || FAILED(factory->CreateFontSetBuilder(&builder)))
		return collection;
	const HRSRC place = FindResourceW(module_, MAKEINTRESOURCEW(201), RT_RCDATA);
	const HGLOBAL data = place ? LoadResource(module_, place) : nullptr;
	IDWriteFontFilePtr file;
	if (!data || FAILED(face_->CreateInMemoryFontFileReference(factory, LockResource(data), SizeofResource(module_, place), nullptr, &file)) || FAILED(builder->AddFontFile(file)))
		return collection;
	IDWriteFontSetPtr set;
	if (SUCCEEDED(builder->CreateFontSet(&set)))
		factory->CreateFontCollectionFromFontSet(set, &collection);
	return collection;
}

Window::Window(HINSTANCE module) : module_(module)
{
	_com_util::CheckError(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(&factory_)));
	_com_util::CheckError(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&write_)));
	const IDWriteFontCollection1Ptr own = loadFace();
	const auto format = [&](float size) {
		IDWriteTextFormatPtr f;
		_com_util::CheckError(write_->CreateTextFormat(own ? L"Golos Text" : L"Segoe UI", own, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f));
		f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
		f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
		IDWriteInlineObjectPtr dots;
		const DWRITE_TRIMMING trimming{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
		if (SUCCEEDED(write_->CreateEllipsisTrimmingSign(f, &dots)))
			f->SetTrimming(&trimming, dots);
		return f;
	};
	text13_ = format(13.0f);
	button12_ = format(12.0f);
	small11_ = format(11.0f);
}

Window::~Window()
{
	renderer.reset();
	if (handle)
		DestroyWindow(handle);
	// The face lies in the library, which may go next.
	text13_ = button12_ = small11_ = nullptr;
	if (const IDWriteFactory5Ptr factory = write_; factory && face_)
		factory->UnregisterFontFileLoader(face_);
}

// The choices for a document lie next to it, "Model.a3d.octa", and go where it goes. The files of KOMPAS are never written.
std::filesystem::path Window::beside() const
{
	const std::filesystem::path model(wide(file_));
	return file_.empty() || !model.has_parent_path() ? std::filesystem::path() : std::filesystem::path(model.wstring() + L".octa");
}

// For documents that were never saved, and where nothing may be written next to them. Versions before 0.4 kept all of them here.
std::filesystem::path Window::onThisComputer() const
{
	wchar_t folder[MAX_PATH];
	GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH);
	return std::filesystem::path(folder) / L"Octa" / L"KOMPAS" / (wide(title_) + L".txt");
}

void Window::load()
{
	options = {};
	size = 0;
	quality = 1;
	std::ifstream in;
	if (const std::filesystem::path own = beside(); !own.empty())
		in.open(own);
	if (!in.is_open())
		in.open(onThisComputer());
	std::string line;
	while (std::getline(in, line))
	{
		std::istringstream words(line);
		std::string name;
		words >> name;
		int number = 0;
		const auto choice = [&](auto& value) {
			using E = std::decay_t<decltype(value)>;
			if (words >> number && number >= 0 && number < int(E::COUNT))
				value = E(number);
		};
		if (name == "surroundings") choice(options.surroundings);
		else if (name == "ground") choice(options.ground);
		else if (name == "backdrop") choice(options.backdrop);
		else if (name == "page") words >> options.page[0] >> options.page[1] >> options.page[2];
		else if (name == "light") words >> options.lightAngle >> options.lightHeight >> options.lightPower >> options.sunSize;
		else if (name == "camera") words >> options.focal >> options.blur;
		else if (name == "picture") words >> options.exposure >> options.contrast >> options.saturation >> options.highlights >> options.bloom >> options.vignette;
		else if (name == "map")
		{
			std::getline(words >> std::ws, options.picture);
			// A picture that went along with the model.
			std::error_code missing;
			const std::filesystem::path given(wide(options.picture)), moved = std::filesystem::path(wide(file_)).parent_path() / given.filename();
			if (!std::filesystem::exists(given, missing) && std::filesystem::exists(moved, missing))
				options.picture = reinterpret_cast<const char*>(moved.u8string().c_str());
		}
		else if (name == "finish")
		{
			Target t;
			Finish f;
			int painted = 0, p[6]{}, own = 0, look = 0;
			words >> painted;
			for (int& v : p)
				words >> v;
			words >> look >> own;
			std::array<float, 3> c{};
			for (float& v : c)
				words >> v;
			words >> f.roughness >> f.metallic >> f.coat >> f.relief >> f.clear >> f.glow;
			if (!words || look < 0 || look >= int(Look::COUNT))
				continue;
			std::getline(words >> std::ws, t.part);
			if (painted)
				t.paint = Paint{ uint8_t(p[0]), uint8_t(p[1]), uint8_t(p[2]), uint8_t(p[3]), uint8_t(p[4]), uint8_t(p[5]) };
			if (own)
				f.colour = c;
			f.look = Look(look);
			if (!t.part.empty() || painted)
				options.finishes[t] = f;
		}
	}
	stored_ = options;
	// Choices of before 0.5 name a picture somewhere else.
	bringPicture();
}

void Window::store()
{
	if (title_.empty() || options == stored_)
		return;
	stored_ = options;
	std::ostringstream out;
	out << "octa 1\n";
	const Options& o = options;
	out << "surroundings " << int(o.surroundings) << "\nground " << int(o.ground) << "\nbackdrop " << int(o.backdrop) << "\npage " << o.page[0] << ' ' << o.page[1] << ' ' << o.page[2] << "\nlight " << o.lightAngle << ' '
		<< o.lightHeight << ' ' << o.lightPower << ' ' << o.sunSize << "\ncamera " << o.focal << ' ' << o.blur << "\npicture " << o.exposure << ' ' << o.contrast << ' ' << o.saturation << ' ' << o.highlights << ' ' << o.bloom << ' '
		<< o.vignette << '\n';
	if (!o.picture.empty())
	{
		// Only the name of what lies next to the model: the folder may end up anywhere.
		const std::filesystem::path map(wide(o.picture));
		const bool together = !file_.empty() && map.parent_path() == std::filesystem::path(wide(file_)).parent_path();
		out << "map " << (together ? reinterpret_cast<const char*>(map.filename().u8string().c_str()) : o.picture.c_str()) << '\n';
	}
	for (const auto& [t, f] : o.finishes)
	{
		const Paint p = t.paint.value_or(Paint{});
		const std::array<float, 3> c = f.colour.value_or(std::array<float, 3>{});
		out << "finish " << int(t.paint.has_value()) << ' ' << int(p.r) << ' ' << int(p.g) << ' ' << int(p.b) << ' ' << int(p.specularity) << ' ' << int(p.shininess) << ' ' << int(p.opacity) << ' ' << int(f.look) << ' '
			<< int(f.colour.has_value()) << ' ' << c[0] << ' ' << c[1] << ' ' << c[2] << ' ' << f.roughness << ' ' << f.metallic << ' ' << f.coat << ' ' << f.relief << ' ' << f.clear << ' ' << f.glow << ' ' << t.part << '\n';
	}
	// Written beside and then put in place, so that a full disk or a lost connection leaves the old file.
	const auto write = [&](const std::filesystem::path& path) {
		const std::filesystem::path fresh(path.wstring() + L".new");
		std::ofstream to(fresh, std::ios::binary);
		to << out.str();
		to.close();
		if (to && MoveFileExW(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
			return true;
		DeleteFileW(fresh.c_str());
		return false;
	};
	if (const std::filesystem::path own = beside(); !own.empty() && write(own))
		return;
	std::error_code ignored;
	std::filesystem::create_directories(onThisComputer().parent_path(), ignored);
	write(onThisComputer());
}

void Window::post()
{
	renderer->setOptions(options);
	InvalidateRect(handle, nullptr, FALSE);
}

void Window::update()
{
	document_ = reader_.document();
	reading_ = reader_.begin(1.0);
	InvalidateRect(handle, nullptr, FALSE);
}

void Window::tick()
{
	if (dragging_ == 0)
		store();
	if (renderer && std::exchange(preparing_, renderer->preparing()) != preparing_)
		InvalidateRect(handle, nullptr, FALSE);
	if (reading_)
	{
		reading_ = reader_.step(0.05);
		if (!reading_)
			if (std::shared_ptr<const Model> model = reader_.take(); model && !model->parts.empty())
			{
				const std::string selected = line_ >= 0 && title_ == model->title && file_ == model->file ? path(uint32_t(line_)) : std::string();
				const int paint = paint_;
				if (title_ != model->title || file_ != model->file)
				{
					title_ = model->title;
					file_ = model->file;
					// Saved under another name it keeps its choices, unless there are some next to it already.
					std::error_code missing;
					if (std::exchange(loaded_, document_) != document_ || std::filesystem::exists(beside(), missing))
						load();
					renderer->setOptions(options);
					resize();
					open_.clear();
					scroll_ = 0.0f;
				}
				SetWindowTextW(handle, (wide(title_) + L" \u2013 Octa").c_str());
				model_ = model;
				// A short tree is shown as a whole.
				if (open_.empty() && model->tree.size() <= 24)
					for (uint32_t i = 0; i < model->tree.size(); ++i)
						if (model->tree[i].design == Branch::kNone)
							open_.insert(path(i));
				line_ = design_ = paint_ = -1;
				for (uint32_t i = 0; i < model->tree.size() && !selected.empty() && line_ < 0; ++i)
					if (path(i) == selected)
						mark(i, paint);
				for (int i = 0; i < 3; ++i)
					centre_[i] = 0.5f * (model->low[i] + model->high[i]);
				low_ = model->low;
				high_ = model->high;
				renderer->setModel(std::move(model));
			}
		InvalidateRect(handle, nullptr, FALSE);
		return;
	}
	if (const uintptr_t document = reader_.document(); document && document != document_)
	{
		update();
		return;
	}
	if (IsIconic(handle))
		return;
	// Looks for changes now and then, and less often when that takes long.
	if (const double start = now(); start - checked_ > pause_)
	{
		const bool different = reader_.changed();
		checked_ = now();
		pause_ = std::clamp((checked_ - start) * 25.0, 0.7, 20.0);
		if (different)
		{
			update();
			return;
		}
	}
	View current;
	if (follow && reader_.readView(current))
	{
		// Rounding of the pick rays is not a movement.
		float change = std::abs(current.height - view.height) / view.height + (current.perspective != view.perspective ? 1.0f : 0.0f);
		for (int i = 0; i < 3; ++i)
			change += std::abs(current.forward[i] - view.forward[i]) + std::abs(current.up[i] - view.up[i]) + std::abs(current.position[i] - view.position[i]) / shownHeight();
		if (change > 2e-4f)
		{
			view = current;
			renderer->setView(view);
			if (tab == Tab::CAMERA)
				InvalidateRect(handle, nullptr, FALSE);
		}
	}
}

// The axis of the model next to the upward direction of the picture.
static std::array<float, 3> uprightAxis(const View& view)
{
	int best = 1;
	for (int i = 0; i < 3; ++i)
		if (std::abs(view.up[i]) > std::abs(view.up[best]) + 0.01f)
			best = i;
	std::array<float, 3> axis{};
	axis[size_t(best)] = view.up[best] < 0.0f ? -1.0f : 1.0f;
	return axis;
}

// From the eye to the middle of the model, along the view.
static float distanceTo(const std::array<float, 3>& point, const View& view)
{
	float along = 0.0f;
	for (int i = 0; i < 3; ++i)
		along += (point[i] - view.position[i]) * view.forward[i];
	return std::max(along, 0.1f);
}

float Window::shownHeight() const { return view.perspective ? view.height * distanceTo(centre_, view) : view.height; }

void Window::showHeight(float height)
{
	if (!view.perspective)
	{
		view.height = height;
		return;
	}
	// With perspective the eye comes closer, the angle stays.
	const float way = distanceTo(centre_, view) - height / view.height;
	for (int i = 0; i < 3; ++i)
		view.position[i] += way * view.forward[i];
}

void Window::orbit(float dx, float dy)
{
	// About the middle of the model, and about the axis of it that points up in the picture. It stays the same while the button is held.
	const auto turn = [](std::array<float, 3>& v, const std::array<float, 3>& axis, float angle) {
		const float c = std::cos(angle), s = std::sin(angle), d = (v[0] * axis[0] + v[1] * axis[1] + v[2] * axis[2]) * (1.0f - c);
		v = { v[0] * c + (axis[1] * v[2] - axis[2] * v[1]) * s + axis[0] * d, v[1] * c + (axis[2] * v[0] - axis[0] * v[2]) * s + axis[1] * d, v[2] * c + (axis[0] * v[1] - axis[1] * v[0]) * s + axis[2] * d };
	};
	const auto both = [&](const std::array<float, 3>& axis, float angle) {
		std::array<float, 3> arm = { view.position[0] - centre_[0], view.position[1] - centre_[1], view.position[2] - centre_[2] };
		for (auto* v : { &arm, &view.right, &view.up, &view.forward })
			turn(*v, axis, angle);
		for (int i = 0; i < 3; ++i)
			view.position[i] = centre_[i] + arm[i];
	};
	both(upright_, -dx * 0.008f);
	both(view.right, -dy * 0.008f);
	renderer->setView(view);
}

void Window::fit()
{
	RECT r;
	GetClientRect(handle, &r);
	const float aspect = std::max(float(r.right) - panelWidth() * scale_, 16.0f) / float(std::max(r.bottom, 16L));
	float wide = 0.0f, tall = 0.0f;
	for (int corner = 0; corner < 8; ++corner)
	{
		float x = 0.0f, y = 0.0f;
		for (int i = 0; i < 3; ++i)
		{
			const float d = (corner >> i & 1 ? high_[i] : low_[i]) - centre_[i];
			x += d * view.right[i];
			y += d * view.up[i];
		}
		wide = std::max(wide, std::abs(x));
		tall = std::max(tall, std::abs(y));
	}
	follow = false;
	view.perspective = false;
	view.position = centre_;
	view.height = 2.1f * std::max(tall, wide / aspect);
	renderer->setView(view);
}

void Window::look(float azimuth, float elevation)
{
	const float a = azimuth / 57.29578f, e = elevation / 57.29578f;
	// The middle of the picture stays where it is.
	float along = 0.0f;
	for (int i = 0; i < 3; ++i)
		along += (centre_[i] - view.position[i]) * view.forward[i];
	float side = 0.0f, rise = 0.0f;
	for (int i = 0; i < 3; ++i)
	{
		side += (view.position[i] - centre_[i]) * view.right[i];
		rise += (view.position[i] - centre_[i]) * view.up[i];
	}
	view.forward = { -std::cos(e) * std::cos(a), -std::sin(e), std::cos(e) * std::sin(a) };
	view.right = { -std::sin(a), 0.0f, -std::cos(a) };
	view.up = { -std::sin(e) * std::cos(a), std::cos(e), std::sin(e) * std::sin(a) };
	for (int i = 0; i < 3; ++i)
		view.position[i] = centre_[i] + side * view.right[i] + rise * view.up[i] - along * view.forward[i];
	follow = false;
	renderer->setView(view);
}

// In the units of the panel: the picture, with bars when it has a shape of its own.
D2D1_RECT_F Window::arrowArea() const
{
	RECT r;
	GetClientRect(handle, &r);
	const float edge = float(r.right) / scale_ - panelWidth(), middle = 0.5f * float(r.bottom) / scale_;
	return { edge - 20, middle - 26, edge, middle + 26 };
}

D2D1_RECT_F Window::pictureArea() const
{
	RECT r;
	GetClientRect(handle, &r);
	const float width = std::max(float(r.right) / scale_ - panelWidth(), 16.0f), height = std::max(float(r.bottom) / scale_, 16.0f);
	if (!kSizes[size].width)
		return { 0, 0, width, height };
	const float shape = float(kSizes[size].width) / float(kSizes[size].height), w = std::min(width, height * shape), h = w / shape;
	return { 0.5f * (width - w), 0.5f * (height - h), 0.5f * (width + w), 0.5f * (height + h) };
}

void Window::resize()
{
	RECT r;
	GetClientRect(handle, &r);
	scale_ = float(GetDpiForWindow(handle)) / 96.0f;
	if (target_)
		target_->Resize(D2D1::SizeU(UINT32(r.right), UINT32(r.bottom)));
	const D2D1_RECT_F a = pictureArea();
	if (kSizes[size].width)
		renderer->setSize(kSizes[size].width, kSizes[size].height);
	else
		renderer->setSize(uint32_t((a.right - a.left) * scale_), uint32_t((a.bottom - a.top) * scale_));
	renderer->setLimit(kQualities[quality].samples);
}

std::string Window::path(uint32_t line) const
{
	const Branch& b = model_->tree[line];
	return b.parent == Branch::kNone ? b.key : path(b.parent) + "/" + b.key;
}

std::vector<uint32_t> Window::visible() const
{
	std::vector<uint32_t> lines;
	for (uint32_t i = 0; i < model_->tree.size();)
	{
		lines.push_back(i);
		i = model_->tree[i].design == Branch::kNone && !open_.count(path(i)) ? model_->tree[i].end : i + 1;
	}
	return lines;
}

void Window::mark(uint32_t line, int paint)
{
	line_ = int(line);
	uint32_t part = line;
	while (model_->tree[part].design == Branch::kNone)
		++part;                                 // a subassembly always holds something
	design_ = int(model_->tree[part].design);
	paint_ = part == line && paint < int(model_->designs[size_t(design_)].mesh->paints.size()) ? paint : -1;
	everywhere_ = false;
}

void Window::reveal(uint32_t line)
{
	for (uint32_t i = model_->tree[line].parent; i != Branch::kNone; i = model_->tree[i].parent)
		open_.insert(path(i));
	const std::vector<uint32_t> lines = visible();
	scroll_ = std::max(float(std::find(lines.begin(), lines.end(), line) - lines.begin()) * 26.0f - 60.0f, 0.0f);
}

void Window::select(const std::string& name, int paint)
{
	if (!model_)
		return;
	for (uint32_t i = 0; i < model_->tree.size(); ++i)
		if (model_->tree[i].key.rfind(name, 0) == 0 || model_->tree[i].name.rfind(name, 0) == 0)
		{
			mark(i, paint);
			reveal(i);
			return;
		}
}

std::vector<Target> Window::targets() const
{
	std::vector<Target> all;
	const Branch& b = model_->tree[size_t(line_)];
	if (b.design == Branch::kNone)
	{
		for (uint32_t i = uint32_t(line_) + 1; i < b.end; ++i)
			if (const uint32_t d = model_->tree[i].design; d != Branch::kNone)
				all.push_back({ model_->designs[d].key, std::nullopt });
		std::sort(all.begin(), all.end());
		all.erase(std::unique(all.begin(), all.end()), all.end());
		return all;
	}
	const Design& d = model_->designs[b.design];
	if (paint_ < 0)
		all.push_back({ d.key, std::nullopt });
	else
		all.push_back({ everywhere_ ? std::string() : d.key, d.mesh->paints[size_t(paint_)] });
	return all;
}

void Window::edit(const std::function<void(Finish&)>& change)
{
	for (const Target& t : targets())
	{
		// What is said of the whole part replaces what was said of its colours, and everywhere means here as well.
		if (!t.paint || t.part.empty())
			for (auto i = options.finishes.begin(); i != options.finishes.end();)
				i = i->first != t && (t.part.empty() ? i->first.paint == t.paint || (!i->first.paint && i->first.part == model_->designs[size_t(design_)].key) : i->first.part == t.part) ? options.finishes.erase(i) : std::next(i);
		Finish& f = options.finishes[t];
		change(f);
		if (f == Finish{})
			options.finishes.erase(t);
	}
}

void Window::text(const std::wstring& t, const D2D1_RECT_F& r, IDWriteTextFormat* f, const D2D1_COLOR_F& c, DWRITE_TEXT_ALIGNMENT a)
{
	f->SetTextAlignment(a);
	brush_->SetColor(c);
	target_->DrawTextW(t.c_str(), UINT32(t.size()), f, r, brush_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

bool Window::button(const std::wstring& t, const D2D1_RECT_F& r, bool active, bool loud)
{
	const bool over = hit(r) && dragging_ == 0;
	fill(r, active || loud ? kHot : over ? kEdge : kRaised);
	text(t, r, button12_, active || loud ? kInk : kPaper, DWRITE_TEXT_ALIGNMENT_CENTER);
	if (!over || !pressed_)
		return false;
	pressed_ = false;
	return true;
}

template <class E> bool Window::choice(const wchar_t* title, const char* const* names, E& value, float left, float& y, float width)
{
	if (title)
		label(title, left, y, width);
	const int count = int(E::COUNT);
	const float step = width / float(count);
	bool changed = false;
	for (int i = 0; i < count; ++i)
		if (button(wide(names[i]), { left + step * float(i) + (i ? 1.0f : 0.0f), y, left + step * float(i + 1), y + 28 }, int(value) == i) && int(value) != i)
		{
			value = E(i);
			changed = true;
		}
	y += 40;
	return changed;
}

bool Window::slider(const wchar_t* title, int id, float& value, float low, float high, const std::wstring& shown, float left, float& y, float width)
{
	text(title, { left, y, left + width, y + 18 }, small11_, kQuiet);
	text(shown, { left, y, left + width, y + 18 }, small11_, kPaper, DWRITE_TEXT_ALIGNMENT_TRAILING);
	const D2D1_RECT_F track{ left, y + 18, left + width, y + 36 };
	if (pressed_ && hit(track))
	{
		pressed_ = false;
		dragging_ = id;
	}
	bool changed = false;
	if (dragging_ == id)
	{
		const float v = low + (high - low) * std::clamp((mouse_.x - left) / width, 0.0f, 1.0f);
		changed = v != value;
		value = v;
	}
	const float at = left + width * (value - low) / (high - low);
	fill({ left, y + 26, left + width, y + 28 }, kEdge);
	fill({ left, y + 26, at, y + 28 }, kHot);
	fill({ at - 3, y + 20, at + 3, y + 34 }, dragging_ == id || hit(track) ? kHot : kPaper);
	y += 44;
	return changed;
}

bool Window::percent(const wchar_t* title, int id, float& value, float x, float& y, float width, float high)
{
	wchar_t shown[32];
	swprintf_s(shown, L"%d%%", int(std::lround(value * 100.0f)));
	return slider(title, id, value, 0.0f, high, shown, x, y, width);
}

void Window::partsTab(float x, float y, float width, float bottom)
{
	if (!model_)
		return;
	const float settings = line_ >= 0 ? 392.0f : 0.0f, list = std::max(bottom - settings - y, 90.0f), end = y + list;
	const D2D1_RECT_F area{ x, y, x + width, end };
	constexpr float kRow = 26.0f;
	const std::vector<uint32_t> lines = visible();
	scroll_ = std::clamp(scroll_, 0.0f, std::max(float(lines.size()) * kRow - list, 0.0f));
	const auto own = [&](uint32_t design) {
		const std::string& key = model_->designs[design].key;
		const auto found = options.finishes.lower_bound(Target{ key, std::nullopt });
		return found != options.finishes.end() && found->first.part == key;
	};
	target_->PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_ALIASED);
	for (size_t i = 0; i < lines.size(); ++i)
	{
		const float top = y + float(i) * kRow - scroll_;
		if (top > end || top < y - kRow)
			continue;
		const Branch& b = model_->tree[lines[i]];
		const D2D1_RECT_F row{ x, top, x + width, top + kRow - 1 };
		const bool over = hit(row) && hit(area) && dragging_ == 0, marked = line_ == int(lines[i]), group = b.design == Branch::kNone;
		if (over || marked)
			fill(row, marked ? kEdge : kRaised);
		const float from = x + 4 + float(std::min(b.depth, 10u)) * 14.0f;
		bool changed = false;
		if (group)
		{
			const bool open = open_.count(path(lines[i])) != 0;
			text(open ? L"\u25be" : L"\u25b8", { from, top, from + 16, top + kRow - 1 }, text13_, kQuiet);
			for (uint32_t k = lines[i] + 1; k < b.end && !open && !changed; ++k)
				changed = model_->tree[k].design != Branch::kNone && own(model_->tree[k].design);
		}
		else
		{
			const Design& d = model_->designs[b.design];
			const size_t shown = std::min<size_t>(d.mesh->paints.size(), 3);
			for (size_t c = 0; c < shown; ++c)
				swatch({ from + float(c) * 9, top + 6, from + 8 + float(c) * 9, top + 19 }, *finishOf(d, d.mesh->paints[c], options).colour);
			changed = own(b.design);
		}
		std::wstring name = wide(b.name);
		if (b.copies > 1)
			name += L"  \u00d7" + std::to_wstring(b.copies);
		text(name, { from + (group ? 16.0f : 32.0f), top, x + width - 18, top + kRow - 1 }, text13_, kPaper);
		if (changed)
			fill({ x + width - 12, top + 10, x + width - 6, top + 16 }, kHot);
		if (over && pressed_)
		{
			pressed_ = false;
			// The arrow opens and closes, and so does a second click on the name.
			if (group && (mouse_.x < from + 18 || marked))
			{
				const std::string key = path(lines[i]);
				if (!open_.erase(key))
					open_.insert(key);
			}
			else
				mark(lines[i]);
			InvalidateRect(handle, nullptr, FALSE);
		}
	}
	target_->PopAxisAlignedClip();
	if (line_ < 0)
		return;

	const Branch& chosen = model_->tree[size_t(line_)];
	const bool group = chosen.design == Branch::kNone;
	const std::vector<Target> selected = targets();
	const Design& d = model_->designs[size_t(design_)];
	y = end + 8;
	fill({ x, y, x + width, y + 1 }, kEdge);
	y += 8;
	text(wide(chosen.name), { x, y, x + width, y + 20 }, text13_, kPaper);
	y += 19;
	text(group ? L"Subassembly" : d.material.empty() ? L"No material in KOMPAS" : wide(d.material), { x, y, x + width, y + 18 }, small11_, kQuiet);
	y += 24;
	if (group)
		text(L"Changes apply to all " + std::to_wstring(selected.size()) + L" kinds of parts in it", { x, y, x + width, y + 24 }, small11_, kPaper);
	else
	{
		// Which of its colours.
		float at = x;
		if (button(L"All", { at, y, at + 40, y + 24 }, paint_ < 0))
			paint_ = -1, everywhere_ = false;
		at += 44;
		for (size_t i = 0; i < d.mesh->paints.size() && at + 24 < x + width - 84; ++i, at += 27)
		{
			const D2D1_RECT_F r{ at, y, at + 24, y + 24 };
			if (paint_ == int(i))
				fill({ r.left - 2, r.top - 2, r.right + 2, r.bottom + 2 }, kHot);
			swatch(r, *finishOf(d, d.mesh->paints[i], options).colour);
			if (pressed_ && hit(r))
			{
				pressed_ = false;
				paint_ = int(i);
			}
		}
		if (paint_ >= 0 && button(L"Everywhere", { x + width - 80, y, x + width, y + 24 }, everywhere_))
			everywhere_ = !everywhere_;
	}
	y += 34;

	Finish f = finishOf(d, d.mesh->paints[size_t(std::max(paint_, 0))], options);
	const float half = (width - 6) / 2;
	if (button(wide(kLookNames[int(f.look)]) + L"  \u25be", { x, y, x + half, y + 28 }, false))
		PostMessageW(handle, WM_COMMAND, LOOK, 0);
	const D2D1_RECT_F colour{ x + half + 6, y, x + width, y + 28 };
	if (button(L"     Colour", colour, false))
		PostMessageW(handle, WM_COMMAND, COLOUR, 0);
	swatch({ colour.left + 8, colour.top + 7, colour.left + 22, colour.top + 21 }, *f.colour);
	y += 36;
	bool changed = false;
	const auto value = [&](const wchar_t* title, int id, float Finish::* member) {
		if (percent(title, id, f.*member, x, y, width))
		{
			edit([&](Finish& e) { e.*member = f.*member; });
			changed = true;
		}
		y -= 6;
	};
	value(L"Roughness", 11, &Finish::roughness);
	value(L"Metal", 12, &Finish::metallic);
	value(L"Clear coat", 13, &Finish::coat);
	value(L"Relief", 14, &Finish::relief);
	value(L"Transparent", 15, &Finish::clear);
	value(L"Glow", 16, &Finish::glow);
	y += 4;
	if (std::any_of(selected.begin(), selected.end(), [&](const Target& t) { return options.finishes.count(t) != 0; }) && button(L"Back to KOMPAS", { x + half + 6, y, x + width, y + 24 }, false))
	{
		for (const Target& t : selected)
			options.finishes.erase(t);
		changed = true;
	}
	if (changed)
		renderer->setOptions(options);
}

void Window::lightTab(float x, float y, float width)
{
	wchar_t line[64];
	const Surroundings before = options.surroundings;
	bool changed = choice(L"Surroundings", kSurroundingsNames, options.surroundings, x, y, width);
	if (options.surroundings == Surroundings::PICTURE)
	{
		const std::wstring name = options.picture.empty() ? L"Choose a picture (.hdr)" : std::filesystem::path(wide(options.picture)).filename().wstring();
		if (button(name, { x, y - 6, x + width, y + 20 }, false) || (before != Surroundings::PICTURE && options.picture.empty()))
			PostMessageW(handle, WM_COMMAND, FILE_, 0);
		y += 30;
	}
	swprintf_s(line, L"%d\u00b0", int(std::lround(options.lightAngle * 360.0f)));
	changed |= slider(L"Direction", 21, options.lightAngle, 0.0f, 1.0f, line, x, y, width);
	if (options.surroundings == Surroundings::DAY || options.surroundings == Surroundings::SPACE)
	{
		swprintf_s(line, L"%d\u00b0", int(std::lround((0.06f + 0.88f * options.lightHeight) * 90.0f)));
		changed |= slider(L"Height of the sun", 22, options.lightHeight, 0.0f, 1.0f, line, x, y, width);
		changed |= percent(L"Softness of shadows", 23, options.sunSize, x, y, width);
	}
	swprintf_s(line, L"%+.1f", options.lightPower);
	changed |= slider(L"Strength", 24, options.lightPower, -4.0f, 4.0f, line, x, y, width);
	changed |= choice(L"Ground", kGroundNames, options.ground, x, y, width);
	changed |= choice(L"Background", kBackdropNames, options.backdrop, x, y, width);
	if (onPage(options))
	{
		const D2D1_RECT_F r{ x, y - 6, x + width, y + 22 };
		if (button(L"Colour of the background", r, false))
			PostMessageW(handle, WM_COMMAND, PAGE, 0);
		swatch({ r.left + 8, r.top + 7, r.left + 22, r.top + 21 }, options.page);
	}
	if (changed)
		renderer->setOptions(options);
}

void Window::cameraTab(float x, float y, float width)
{
	wchar_t line[64];
	const float half = (width - 6) / 2;
	if (button(L"Follow KOMPAS", { x, y, x + half, y + 28 }, follow))
		follow = !follow;
	if (button(L"Show all", { x + half + 6, y, x + width, y + 28 }, false))
		fit();
	y += 40;
	label(L"Look from", x, y, width);
	const float third = (width - 2) / 3;
	for (int i = 0; i < int(std::size(kDirections)); ++i)
	{
		const float left = x + float(i % 3) * (third + 1), top = y + float(i / 3) * 29;
		if (button(kDirections[i].name, { left, top, left + third, top + 28 }, false))
		{
			look(kDirections[i].azimuth, kDirections[i].elevation);
			fit();
		}
	}
	y += 70;
	float elevation = std::asin(std::clamp(-view.forward[1], -1.0f, 1.0f)) * 57.29578f, azimuth = std::atan2(view.forward[2], -view.forward[0]) * 57.29578f;
	swprintf_s(line, L"%d\u00b0", int(std::lround(azimuth)));
	bool turned = slider(L"Around", 31, azimuth, -180.0f, 180.0f, line, x, y, width);
	swprintf_s(line, L"%d\u00b0", int(std::lround(elevation)));
	turned |= slider(L"Height", 32, elevation, -89.0f, 89.0f, line, x, y, width);
	if (turned)
		look(azimuth, elevation);
	float zoom = std::log2(std::max(shownHeight(), 1e-3f));
	const float whole = std::log2(std::max({ high_[0] - low_[0], high_[1] - low_[1], high_[2] - low_[2], 1e-2f }));
	swprintf_s(line, L"%.0f mm", shownHeight() * 10.0f);
	if (slider(L"Height of the picture", 33, zoom, whole + 2.0f, whole - 6.0f, line, x, y, width))
	{
		showHeight(std::exp2(zoom));
		follow = false;
		renderer->setView(view);
	}
	float lens = options.focal <= 0.0f ? 0.0f : std::clamp(std::log2(options.focal / 18.0f) / std::log2(200.0f / 18.0f), 0.0f, 1.0f) * 0.94f + 0.06f;
	if (options.focal <= 0.0f)
		swprintf_s(line, view.perspective ? L"As in KOMPAS" : L"Parallel, as in KOMPAS");
	else
		swprintf_s(line, L"%.0f mm", options.focal);
	bool changed = false;
	if (slider(L"Lens", 34, lens, 0.0f, 1.0f, line, x, y, width))
	{
		options.focal = lens < 0.05f ? 0.0f : 18.0f * std::pow(200.0f / 18.0f, std::clamp((lens - 0.06f) / 0.94f, 0.0f, 1.0f));
		changed = true;
	}
	if (options.focal > 0.0f)
	{
		changed |= percent(L"Blur in front and behind", 35, options.blur, x, y, width);
		if (options.blur > 0.0f && button(focusing_ ? L"Click the sharp point in the picture" : L"Choose the sharp point", { x, y - 4, x + width, y + 24 }, focusing_))
			focusing_ = !focusing_;
	}
	if (changed)
		renderer->setOptions(options);
}

void Window::pictureTab(float x, float y, float width)
{
	wchar_t line[64];
	swprintf_s(line, L"%+.1f", options.exposure);
	bool changed = slider(L"Exposure", 41, options.exposure, -4.0f, 4.0f, line, x, y, width);
	changed |= percent(L"Contrast", 42, options.contrast, x, y, width, 2.0f);
	changed |= percent(L"Colourfulness", 43, options.saturation, x, y, width, 2.0f);
	changed |= percent(L"Soften bright places", 44, options.highlights, x, y, width);
	changed |= percent(L"Bloom", 45, options.bloom, x, y, width);
	changed |= percent(L"Darker corners", 46, options.vignette, x, y, width);
	label(L"Size", x, y, width);
	const int sizes = int(std::size(kSizes));
	for (int i = 0; i < sizes; ++i)
		if (button(kSizes[i].name, { x + width / sizes * i + (i ? 1.0f : 0.0f), y, x + width / sizes * (i + 1), y + 28 }, size == i) && size != i)
		{
			size = i;
			resize();
		}
	y += 40;
	label(L"Quality", x, y, width);
	const int qualities = int(std::size(kQualities));
	for (int i = 0; i < qualities; ++i)
		if (button(kQualities[i].name, { x + width / qualities * i + (i ? 1.0f : 0.0f), y, x + width / qualities * (i + 1), y + 28 }, quality == i) && quality != i)
		{
			quality = i;
			resize();
		}
	y += 40;
	if (button(L"Remove noise", { x, y, x + width, y + 28 }, options.denoise))
	{
		options.denoise = !options.denoise;
		changed = true;
	}
	if (changed)
		renderer->setOptions(options);
}

void Window::panel(float left, float height)
{
	// The arrow at its edge hides the panel and brings it back.
	const D2D1_RECT_F a = arrowArea();
	fill(a, hit(a) && dragging_ == 0 ? kEdge : kInk);
	brush_->SetColor(kPaper);
	const float middle = 0.5f * (a.left + a.right), centre = 0.5f * (a.top + a.bottom), way = hidden_ ? -3.0f : 3.0f;
	target_->DrawLine({ middle - way, centre - 6 }, { middle + way, centre }, brush_, 1.6f);
	target_->DrawLine({ middle + way, centre }, { middle - way, centre + 6 }, brush_, 1.6f);
	if (hidden_)
		return;
	fill({ left, 0, left + kPanel, height }, kInk);
	const float x = left + 16, width = kPanel - 32;
	float y = 14;
	choice(nullptr, kTabNames, tab, x, y, width);
	const float bottom = height - 72;
	switch (tab)
	{
		case Tab::LIGHT: lightTab(x, y, width); break;
		case Tab::CAMERA: cameraTab(x, y, width); break;
		case Tab::PICTURE: pictureTab(x, y, width); break;
		default: partsTab(x, y, width, bottom); break;
	}
	wchar_t line[160];
	if (reading_)
		swprintf_s(line, L"Reading the model, %d%%", int(reader_.progress() * 100.0f));
	else if (picture.samples)
		swprintf_s(line, L"%u of %u samples", std::min(picture.samples, kQualities[quality].samples), kQualities[quality].samples);
	else
		swprintf_s(line, L"%s", title_.empty() ? L"Open a model in KOMPAS" : L"Rendering");
	text(line, { x, height - 64, x + width, height - 46 }, small11_, kQuiet);
	const float half = (width - 6) / 2;
	if (button(paused_ ? L"Continue" : L"Pause", { x, height - 42, x + half, height - 12 }, paused_))
		renderer->setPaused(paused_ = !paused_);
	if (button(L"Save picture", { x + half + 6, height - 42, x + width, height - 12 }, false, true))
		PostMessageW(handle, WM_COMMAND, SAVE, 0);
}

void Window::paint()
{
	RECT r;
	GetClientRect(handle, &r);
	if (!target_)
	{
		_com_util::CheckError(factory_->CreateHwndRenderTarget(D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96.0f, 96.0f),
			D2D1::HwndRenderTargetProperties(handle, D2D1::SizeU(r.right, r.bottom)), &target_));
		_com_util::CheckError(target_->CreateSolidColorBrush(kPaper, &brush_));
		bitmap_ = nullptr;
		fresh_ = true;
	}
	if (fresh_ && picture.width)
	{
		if (!bitmap_ || bitmap_->GetPixelSize().width != picture.width || bitmap_->GetPixelSize().height != picture.height)
		{
			bitmap_ = nullptr;
			target_->CreateBitmap(D2D1::SizeU(picture.width, picture.height), D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)), &bitmap_);
		}
		if (bitmap_)
			bitmap_->CopyFromMemory(nullptr, picture.bgra.data(), picture.width * 4);
		fresh_ = false;
	}
	target_->BeginDraw();
	target_->SetTransform(D2D1::Matrix3x2F::Identity());
	target_->Clear(kInk);
	const float width = float(r.right) / scale_ - panelWidth();
	target_->SetTransform(D2D1::Matrix3x2F::Scale(scale_, scale_));
	if (bitmap_)
		target_->DrawBitmap(bitmap_, pictureArea(), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
	if (const std::string error = renderer->error(); !error.empty())
		text(wide(error), { 20, 20, width - 20, 60 }, text13_, kHot);
	else if (preparing_)
		text(L"Preparing shaders for this graphics card. The first start can take a few minutes.", { 20, 20, width - 20, 60 }, text13_, kHot);
	panel(width, float(r.bottom) / scale_);
	pressed_ = false;
	if (target_->EndDraw() == D2DERR_RECREATE_TARGET)
	{
		target_ = nullptr;
		InvalidateRect(handle, nullptr, FALSE);
	}
}

void Window::chooseLook()
{
	if (line_ < 0)
		return;
	const auto chosen = options.finishes.find(targets().front());
	const int current = chosen == options.finishes.end() ? 0 : int(chosen->second.look);
	HMENU menu = CreatePopupMenu();
	for (int i = 0; i < int(Look::COUNT); ++i)
		AppendMenuW(menu, MF_STRING | (current == i ? MF_CHECKED : 0), UINT_PTR(i + 1), wide(kLookNames[i]).c_str());
	POINT at;
	GetCursorPos(&at);
	const int picked = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, handle, nullptr);
	DestroyMenu(menu);
	if (picked <= 0)
		return;
	// A new look starts with its own numbers; only the colour stays.
	edit([&](Finish& f) { f = Finish{ Look(picked - 1), f.colour }; });
	post();
}

void Window::chooseColour(bool page)
{
	if (!page && line_ < 0)
		return;
	static COLORREF kept[16];
	std::array<float, 3> c = options.page;
	if (!page)
	{
		const Design& d = model_->designs[size_t(design_)];
		c = *finishOf(d, d.mesh->paints[size_t(std::max(paint_, 0))], options).colour;
	}
	CHOOSECOLORW dialog{ sizeof(dialog) };
	dialog.hwndOwner = handle;
	dialog.lpCustColors = kept;
	dialog.Flags = CC_FULLOPEN | CC_RGBINIT;
	dialog.rgbResult = RGB(int(c[0] * 255.0f + 0.5f), int(c[1] * 255.0f + 0.5f), int(c[2] * 255.0f + 0.5f));
	if (!ChooseColorW(&dialog))
		return;
	c = { float(GetRValue(dialog.rgbResult)) / 255.0f, float(GetGValue(dialog.rgbResult)) / 255.0f, float(GetBValue(dialog.rgbResult)) / 255.0f };
	if (page)
		options.page = c;
	else
		edit([&](Finish& f) { f.colour = c; });
	post();
}

// The picture of the sky lies next to the model as well, so that the folder can be handed on.
void Window::bringPicture()
{
	const std::filesystem::path folder = std::filesystem::path(wide(file_)).parent_path(), from(wide(options.picture));
	if (options.picture.empty() || beside().empty() || from.parent_path() == folder)
		return;
	std::error_code error;
	const std::filesystem::path to = folder / from.filename();
	if (!std::filesystem::exists(to, error))
		std::filesystem::copy_file(from, to, error);
	// Where nothing may be written the picture stays where it was.
	if (!error && std::filesystem::file_size(to, error) == std::filesystem::file_size(from, error) && !error)
		options.picture = reinterpret_cast<const char*>(to.u8string().c_str());
}

void Window::choosePicture()
{
	wchar_t path[1024] = L"";
	OPENFILENAMEW dialog{ sizeof(dialog) };
	dialog.hwndOwner = handle;
	dialog.lpstrFilter = L"Radiance pictures (*.hdr)\0*.hdr\0";
	dialog.lpstrFile = path;
	dialog.nMaxFile = DWORD(std::size(path));
	dialog.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
	if (!GetOpenFileNameW(&dialog))
		return;
	std::string name(size_t(WideCharToMultiByte(CP_UTF8, 0, path, -1, nullptr, 0, nullptr, nullptr)), '\0');
	WideCharToMultiByte(CP_UTF8, 0, path, -1, name.data(), int(name.size()), nullptr, nullptr);
	name.pop_back();
	options.picture = name;
	options.surroundings = Surroundings::PICTURE;
	bringPicture();
	post();
}

void Window::save()
{
	const Picture copy = picture;
	if (!copy.width)
		return;
	IFileSaveDialogPtr dialog;
	_com_util::CheckError(dialog.CreateInstance(CLSID_FileSaveDialog));
	const COMDLG_FILTERSPEC type{ L"PNG picture", L"*.png" };
	dialog->SetFileTypes(1, &type);
	dialog->SetDefaultExtension(L"png");
	dialog->SetFileName(std::filesystem::path(wide(title_)).stem().c_str());
	IShellItemPtr item;
	wchar_t* path = nullptr;
	if (dialog->Show(handle) != S_OK || FAILED(dialog->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
		return;
	writePng(path, copy);
	CoTaskMemFree(path);
}

LRESULT Window::message(UINT id, WPARAM w, LPARAM l)
{
	try
	{
		switch (id)
		{
			case WM_PAINT:
			{
				PAINTSTRUCT p;
				BeginPaint(handle, &p);
				paint();
				EndPaint(handle, &p);
				return 0;
			}
			case WM_ERASEBKGND: return 1;
			case WM_SIZE:
				if (renderer && w != SIZE_MINIMIZED)
					resize();
				return 0;
			case WM_TIMER: tick(); return 0;
			case kPictureReady:
				if (renderer->take(picture, serial_))
					fresh_ = true;
				if (const std::optional<Renderer::Hit> hit = renderer->picked())
				{
					if (focusing_)
					{
						options.focus = hit->position;
						focusing_ = false;
						post();
					}
					else if (hit->target && model_)
					{
						tab = Tab::PARTS;
						for (uint32_t i = 0; i < model_->tree.size(); ++i)
							if (const uint32_t design = model_->tree[i].design; design != Branch::kNone && model_->designs[design].key == hit->target->part)
							{
								const std::vector<Paint>& paints = model_->designs[design].mesh->paints;
								const auto found = std::find(paints.begin(), paints.end(), *hit->target->paint);
								if (found == paints.end())
									continue;
								mark(i, paints.size() > 1 ? int(found - paints.begin()) : -1);
								reveal(i);
								break;
							}
					}
				}
				InvalidateRect(handle, nullptr, FALSE);
				return 0;
			case WM_COMMAND:
				switch (w)
				{
					case UPDATE: update(); break;
					case SAVE: save(); break;
					case LOOK: chooseLook(); break;
					case COLOUR: chooseColour(false); break;
					case PAGE: chooseColour(true); break;
					case FILE_: choosePicture(); break;
					case FIT: fit(); break;
					default: break;
				}
				return 0;
			case WM_MOUSEMOVE:
			case WM_LBUTTONDOWN:
			case WM_LBUTTONUP:
			case WM_MBUTTONDOWN:
			case WM_MBUTTONUP:
			case WM_RBUTTONDOWN:
			case WM_RBUTTONUP:
			{
				mouse_ = { float(GET_X_LPARAM(l)) / scale_, float(GET_Y_LPARAM(l)) / scale_ };
				RECT r;
				GetClientRect(handle, &r);
				const float edge = float(r.right) / scale_ - panelWidth(), tall = float(r.bottom) / scale_;
				// As in KOMPAS: the wheel moves when pressed, the right button turns. The left one picks a part.
				if (id == WM_LBUTTONDOWN || id == WM_MBUTTONDOWN || id == WM_RBUTTONDOWN)
				{
					SetCapture(handle);
					last_ = mouse_;
					moved_ = false;
					upright_ = uprightAxis(view);
					if (id == WM_LBUTTONDOWN && hit(arrowArea()))
					{
						hidden_ = !hidden_;
						resize();
					}
					else if (mouse_.x < edge)
						dragging_ = id == WM_RBUTTONDOWN ? -1 : id == WM_MBUTTONDOWN ? -2 : -3;
					else if (id == WM_LBUTTONDOWN)
						pressed_ = true;
				}
				else if (id == WM_LBUTTONUP || id == WM_MBUTTONUP || id == WM_RBUTTONUP)
				{
					ReleaseCapture();
					if (const D2D1_RECT_F a = pictureArea(); dragging_ == -3 && !moved_ && hit(a))
						renderer->pick((mouse_.x - a.left) / (a.right - a.left), (mouse_.y - a.top) / (a.bottom - a.top));
					dragging_ = 0;
				}
				else if (dragging_ < 0)
				{
					const float dx = mouse_.x - last_.x, dy = mouse_.y - last_.y;
					if (!moved_ && std::abs(dx) + std::abs(dy) < 4.0f)
						return 0;
					moved_ = true;
					if (dragging_ == -3)
						return 0;
					follow = false;
					if (dragging_ == -1)
						orbit(dx, dy);
					else
					{
						const float unit = shownHeight() / tall;
						for (int i = 0; i < 3; ++i)
							view.position[i] += (-dx * view.right[i] + dy * view.up[i]) * unit;
						renderer->setView(view);
					}
					last_ = mouse_;
				}
				InvalidateRect(handle, nullptr, FALSE);
				return 0;
			}
			case WM_LBUTTONDBLCLK:
				if (float(GET_X_LPARAM(l)) / scale_ < [&] { RECT r; GetClientRect(handle, &r); return float(r.right) / scale_ - panelWidth(); }())
					fit();
				return 0;
			case WM_MOUSEWHEEL:
			{
				POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
				ScreenToClient(handle, &p);
				RECT r;
				GetClientRect(handle, &r);
				const float turns = float(GET_WHEEL_DELTA_WPARAM(w)) / float(WHEEL_DELTA);
				if (float(p.x) / scale_ > float(r.right) / scale_ - panelWidth())
					scroll_ -= turns * 78.0f;
				else
				{
					follow = false;
					showHeight(shownHeight() * std::pow(0.88f, turns));
					renderer->setView(view);
				}
				InvalidateRect(handle, nullptr, FALSE);
				return 0;
			}
			case WM_GETMINMAXINFO: reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = { 820, 760 }; return 0;
			case WM_CLOSE: PostMessageW(handle, WM_APP + 9, 0, 0); return 0;
			case WM_APP + 9: closeWindow(); return 0;
			default: break;
		}
	}
	catch (const _com_error&)
	{
		// KOMPAS refuses while one of its commands runs; the next tick tries again.
		reading_ = false;
		return 0;
	}
	catch (const std::exception& e)
	{
		writeLog("window message " + std::to_string(id) + ": " + e.what());
		return 0;
	}
	return DefWindowProcW(handle, id, w, l);
}

} // namespace

void showWindow(HINSTANCE module)
{
	if (g_window)
	{
		ShowWindow(g_window->handle, IsIconic(g_window->handle) ? SW_RESTORE : SW_SHOW);
		SetForegroundWindow(g_window->handle);
		return;
	}
	WNDCLASSW type{};
	type.lpfnWndProc = procedure;
	type.hInstance = module;
	type.style = CS_DBLCLKS;
	type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	type.lpszClassName = L"OctaKompas";
	type.hIcon = LoadIconW(module, MAKEINTRESOURCEW(101));
	// KOMPAS can take the library out and load it at another place; the class would keep the old address.
	UnregisterClassW(type.lpszClassName, module);
	RegisterClassW(&type);
	g_window = std::make_unique<Window>(module);
	const HWND handle = CreateWindowExW(0, type.lpszClassName, L"Octa", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 1400, 940, GetActiveWindow(), nullptr, module, nullptr);
	if (!handle)
	{
		g_window.reset();
		return;
	}
	g_window->renderer = std::make_unique<Renderer>([handle] { PostMessageW(handle, kPictureReady, 0, 0); });
	g_window->renderer->setOptions(g_window->options);
	SendMessageW(handle, WM_SIZE, 0, 0);
	ShowWindow(handle, SW_SHOW);
	try
	{
		g_window->update();
	}
	catch (const _com_error& e)
	{
		// No document yet, or KOMPAS is busy: the timer looks again.
		char code[16];
		snprintf(code, sizeof(code), "%08lX", static_cast<unsigned long>(e.Error()));
		writeLog(std::string("the model could not be read at once: ") + code);
	}
	SetTimer(handle, kTimer, 30, nullptr);
}

void closeWindow()
{
	if (!g_window)
		return;
	KillTimer(g_window->handle, kTimer);
	g_window->finish();
	const HWND handle = std::exchange(g_window->handle, nullptr);
	const std::unique_ptr<Window> window = std::move(g_window);
	if (window->renderer && window->renderer->preparing())
	{
		// The driver cannot be interrupted, and KOMPAS should not wait for it.
		HMODULE self;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<const wchar_t*>(&closeWindow), &self);
		std::thread([renderer = std::move(window->renderer)]() mutable { renderer.reset(); }).detach();
	}
	window->renderer.reset();
	DestroyWindow(handle);
	UnregisterClassW(L"OctaKompas", window->module());
}

bool saveWhenDone(const wchar_t* path, unsigned samples, double seconds)
{
	if (!g_window)
		return false;
	const double end = now() + seconds;
	while (now() < end && g_window && g_window->renderer->error().empty())
	{
		MSG m;
		while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
		{
			TranslateMessage(&m);
			DispatchMessageW(&m);
		}
		if (g_window && g_window->picture.samples >= samples)
		{
			writePng(path, g_window->picture);
			return true;
		}
		Sleep(5);
	}
	return false;
}

void command(const char* text)
{
	if (!g_window)
		return;
	Options& o = g_window->options;
	std::istringstream in(text);
	std::string name;
	while (in >> name)
	{
		int number = 0;
		if (name == "surroundings" && in >> number)
			o.surroundings = Surroundings(number);
		else if (name == "ground" && in >> number)
			o.ground = Ground(number);
		else if (name == "backdrop" && in >> number)
			o.backdrop = Backdrop(number);
		else if (name == "sidebar" && in >> number)
			g_window->sidebar(number != 0);
		else if (name == "tab" && in >> number)
			g_window->tab = Tab(number);
		else if (name == "size" && in >> number)
			g_window->size = number, g_window->resize();
		else if (name == "quality" && in >> number)
			g_window->quality = number, g_window->resize();
		else if (name == "focal")
			in >> o.focal;
		else if (name == "blur")
			in >> o.blur;
		else if (name == "angle")
			in >> o.lightAngle;
		else if (name == "height")
			in >> o.lightHeight;
		else if (name == "power")
			in >> o.lightPower;
		else if (name == "sun")
			in >> o.sunSize;
		else if (name == "exposure")
			in >> o.exposure;
		else if (name == "contrast")
			in >> o.contrast;
		else if (name == "map")
			in >> o.picture;
		else if (name == "follow" && in >> number)
			g_window->follow = number != 0;
		else if (name == "view")
		{
			float azimuth = 0.0f, elevation = 0.0f;
			in >> azimuth >> elevation;
			g_window->look(azimuth, elevation);
			g_window->fit();
		}
		else if (name == "finish")          // "finish <look> <start of the key of a part>", or * for all parts with a colour: "finish 6 #dfb04a"
		{
			std::string part;
			in >> number >> part;
			if (part[0] == '#')
			{
				const unsigned rgb = unsigned(std::stoul(part.substr(1), nullptr, 16));
				for (const int shine : { 74, 204 })
					o.finishes[{ {}, Paint{ uint8_t(rgb >> 16), uint8_t(rgb >> 8), uint8_t(rgb), uint8_t(shine == 74 ? 87 : 204), uint8_t(shine), 255 } }].look = Look(number);
			}
		}
		else if (name == "select")
		{
			std::string part;
			in >> part >> number;
			g_window->select(part, number);
		}
		else if (name == "clear")
			o.finishes.clear();
	}
	g_window->picture.samples = 0;
	g_window->post();
}

} // namespace octa
