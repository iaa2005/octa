#include "window.h"

#include "kompas_api.h"
#include "renderer.h"

#include <d2d1.h>
#include <dwrite.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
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
_COM_SMARTPTR_TYPEDEF(IDWriteTextFormat, __uuidof(IDWriteTextFormat));
_COM_SMARTPTR_TYPEDEF(IWICImagingFactory, __uuidof(IWICImagingFactory));
_COM_SMARTPTR_TYPEDEF(IWICStream, __uuidof(IWICStream));
_COM_SMARTPTR_TYPEDEF(IWICBitmapEncoder, __uuidof(IWICBitmapEncoder));
_COM_SMARTPTR_TYPEDEF(IWICBitmapFrameEncode, __uuidof(IWICBitmapFrameEncode));
_COM_SMARTPTR_TYPEDEF(IFileSaveDialog, __uuidof(IFileSaveDialog));
_COM_SMARTPTR_TYPEDEF(IShellItem, __uuidof(IShellItem));

constexpr UINT kPictureReady = WM_APP + 1, kChooseLook = WM_APP + 2;
constexpr UINT_PTR kTimer = 1;
constexpr float kPanel = 300.0f;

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

class Window
{
public:
	explicit Window(HINSTANCE module);
	~Window();

	HWND handle = nullptr;
	Options options;
	std::unique_ptr<Renderer> renderer;
	Picture picture;
	bool follow = true;
	View view;

	void post() { renderer->setOptions(options); InvalidateRect(handle, nullptr, FALSE); }
	void update();
	void orbit(float dx, float dy);
	// Shows all of the model, from where the view looks or from a direction in degrees.
	void fit();
	void look(float azimuth, float elevation);
	LRESULT message(UINT id, WPARAM w, LPARAM l);

private:
	struct Row
	{
		Paint paint;
		uint32_t faces;
	};

	void tick();
	void paint();
	void panel(float left, float height);
	void save();
	void chooseLook(const Paint& paint);
	void resize();
	void loadLooks();
	void storeLooks() const;

	// Parts of the panel; they answer whether they were clicked.
	bool hit(const D2D1_RECT_F& r) const { return mouse_.x >= r.left && mouse_.x < r.right && mouse_.y >= r.top && mouse_.y < r.bottom; }
	void fill(const D2D1_RECT_F& r, const D2D1_COLOR_F& c) { brush_->SetColor(c); target_->FillRectangle(r, brush_); }
	void text(const std::wstring& t, const D2D1_RECT_F& r, IDWriteTextFormat* f, const D2D1_COLOR_F& c, DWRITE_TEXT_ALIGNMENT a = DWRITE_TEXT_ALIGNMENT_LEADING);
	bool button(const std::wstring& t, const D2D1_RECT_F& r, bool active, bool loud = false);
	template <class E> bool choice(const wchar_t* title, const char* const* names, E& value, float left, float& y, float width);
	bool slider(const wchar_t* title, int id, float& value, float low, float high, const std::wstring& shown, float left, float& y, float width);

	HINSTANCE module_;
	ModelReader reader_;
	bool reading_ = false;
	uintptr_t document_ = 0;
	std::string title_;
	std::vector<Row> rows_;
	std::optional<Paint> selected_;
	float scroll_ = 0.0f;
	uint64_t serial_ = 0;
	bool paused_ = false, fresh_ = false;
	float scale_ = 1.0f;
	std::array<float, 3> centre_{}, low_{}, high_{};

	D2D1_POINT_2F mouse_{}, last_{};
	bool pressed_ = false, down_ = false, moved_ = false;
	int dragging_ = 0;              // a slider, or -1: the view, -2: the view sideways

	ID2D1FactoryPtr factory_;
	IDWriteFactoryPtr write_;
	ID2D1HwndRenderTargetPtr target_;
	ID2D1SolidColorBrushPtr brush_;
	ID2D1BitmapPtr bitmap_;
	IDWriteTextFormatPtr title14_, text13_, small11_, big22_;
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

Window::Window(HINSTANCE module) : module_(module)
{
	_com_util::CheckError(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(&factory_)));
	_com_util::CheckError(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&write_)));
	const auto format = [&](float size, DWRITE_FONT_WEIGHT weight) {
		IDWriteTextFormatPtr f;
		_com_util::CheckError(write_->CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f));
		f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
		f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
		return f;
	};
	title14_ = format(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
	text13_ = format(13.0f, DWRITE_FONT_WEIGHT_NORMAL);
	small11_ = format(11.0f, DWRITE_FONT_WEIGHT_NORMAL);
	big22_ = format(24.0f, DWRITE_FONT_WEIGHT_BOLD);
	loadLooks();
}

Window::~Window()
{
	renderer.reset();
	if (handle)
		DestroyWindow(handle);
}

std::filesystem::path looksFile()
{
	wchar_t folder[MAX_PATH];
	GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH);
	return std::filesystem::path(folder) / L"Octa" / L"kompas-looks.txt";
}

void Window::loadLooks()
{
	std::ifstream file(looksFile());
	int r, g, b, s, h, o, look;
	while (file >> r >> g >> b >> s >> h >> o >> look)
		if (look > 0 && look < int(Look::COUNT))
			options.looks[{ uint8_t(r), uint8_t(g), uint8_t(b), uint8_t(s), uint8_t(h), uint8_t(o) }] = Look(look);
}

void Window::storeLooks() const
{
	std::error_code ignored;
	std::filesystem::create_directories(looksFile().parent_path(), ignored);
	std::ofstream file(looksFile());
	for (const auto& [p, look] : options.looks)
		file << int(p.r) << ' ' << int(p.g) << ' ' << int(p.b) << ' ' << int(p.specularity) << ' ' << int(p.shininess) << ' ' << int(p.opacity) << ' ' << int(look) << '\n';
}

void Window::update()
{
	document_ = reader_.document();
	reading_ = reader_.begin(1.0);
	InvalidateRect(handle, nullptr, FALSE);
}

void Window::tick()
{
	if (reading_)
	{
		reading_ = reader_.step(0.05);
		if (!reading_)
			if (std::shared_ptr<const Model> model = reader_.take(); model && !model->parts.empty())
			{
				title_ = model->title;
				std::map<Paint, uint32_t> count;
				for (const Placed& part : model->parts)
					for (uint32_t slot : model->meshes[part.mesh].slots)
						++count[model->meshes[part.mesh].paints[slot]];
				rows_.clear();
				for (const auto& [p, n] : count)
					rows_.push_back({ p, n });
				std::sort(rows_.begin(), rows_.end(), [](const Row& a, const Row& b) { return a.faces > b.faces; });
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
	View current;
	if (follow && !IsIconic(handle) && reader_.readView(current))
	{
		// Rounding of the pick rays is not a movement.
		float change = std::abs(current.height - view.height) / view.height + (current.perspective != view.perspective ? 1.0f : 0.0f);
		for (int i = 0; i < 3; ++i)
			change += std::abs(current.forward[i] - view.forward[i]) + std::abs(current.up[i] - view.up[i]) + std::abs(current.position[i] - view.position[i]) / view.height;
		if (change > 2e-4f)
		{
			view = current;
			renderer->setView(view);
		}
	}
}

void Window::orbit(float dx, float dy)
{
	// About the middle of the model; the vertical axis stays vertical.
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
	both({ 0, 1, 0 }, -dx * 0.008f);
	both(view.right, -dy * 0.008f);
	renderer->setView(view);
}

void Window::fit()
{
	RECT r;
	GetClientRect(handle, &r);
	const float aspect = std::max(float(r.right) - kPanel * scale_, 16.0f) / float(std::max(r.bottom, 16L));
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
	view.forward = { -std::cos(e) * std::cos(a), -std::sin(e), std::cos(e) * std::sin(a) };
	view.right = { -std::sin(a), 0.0f, -std::cos(a) };
	view.up = { -std::sin(e) * std::cos(a), std::cos(e), std::sin(e) * std::sin(a) };
	fit();
}

void Window::resize()
{
	RECT r;
	GetClientRect(handle, &r);
	scale_ = float(GetDpiForWindow(handle)) / 96.0f;
	if (target_)
		target_->Resize(D2D1::SizeU(r.right, r.bottom));
	renderer->setSize(uint32_t(std::max(float(r.right) - kPanel * scale_, 16.0f)), uint32_t(std::max(r.bottom, 16L)));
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
	text(t, r, text13_, active || loud ? kInk : kPaper, DWRITE_TEXT_ALIGNMENT_CENTER);
	if (!over || !pressed_)
		return false;
	pressed_ = false;
	return true;
}

template <class E> bool Window::choice(const wchar_t* title, const char* const* names, E& value, float left, float& y, float width)
{
	text(title, { left, y, left + width, y + 18 }, small11_, kQuiet);
	y += 20;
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

void Window::panel(float left, float height)
{
	fill({ left, 0, left + kPanel, height }, kInk);
	const float x = left + 16, width = kPanel - 32;
	float y = 14;
	text(L"Octa", { x, y, x + width, y + 30 }, big22_, kPaper);
	wchar_t line[160];
	if (reading_)
		swprintf_s(line, L"Reading the model, %d%%", int(reader_.progress() * 100.0f));
	else if (picture.samples)
		swprintf_s(line, L"%u samples, %.1f M/s", picture.samples, picture.speed);
	else
		swprintf_s(line, L"%s", title_.empty() ? L"Open a model in KOMPAS" : L"Starting");
	text(line, { x, y, x + width, y + 30 }, small11_, kQuiet, DWRITE_TEXT_ALIGNMENT_TRAILING);
	y += 32;
	text(wide(title_), { x, y, x + width, y + 18 }, small11_, kQuiet);
	y += 28;

	bool changed = choice(L"Surroundings", kSurroundingsNames, options.surroundings, x, y, width);
	swprintf_s(line, L"%d\u00b0", int(std::lround(options.lightAngle * 360.0f)));
	changed |= slider(L"Light direction", 1, options.lightAngle, 0.0f, 1.0f, line, x, y, width);
	if (options.surroundings == Surroundings::DAY || options.surroundings == Surroundings::SPACE)
	{
		swprintf_s(line, L"%d\u00b0", int(std::lround((0.06f + 0.88f * options.lightHeight) * 90.0f)));
		changed |= slider(L"Height of the sun", 2, options.lightHeight, 0.0f, 1.0f, line, x, y, width);
	}
	swprintf_s(line, L"%+.1f", options.exposure);
	changed |= slider(L"Exposure", 3, options.exposure, -4.0f, 4.0f, line, x, y, width);
	changed |= choice(L"Ground", kGroundNames, options.ground, x, y, width);
	changed |= choice(L"Lens", kLensNames, options.lens, x, y, width);

	text(L"Materials by colour", { x, y, x + width, y + 18 }, small11_, kQuiet);
	y += 22;
	const float bottom = height - 92, list = bottom - y;
	const D2D1_RECT_F area{ x, y, x + width, bottom };
	scroll_ = std::clamp(scroll_, 0.0f, std::max(float(rows_.size()) * 30.0f - list, 0.0f));
	target_->PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_ALIASED);
	for (size_t i = 0; i < rows_.size(); ++i)
	{
		const float top = y + float(i) * 30.0f - scroll_;
		if (top > bottom || top < y - 30.0f)
			continue;
		const Paint& p = rows_[i].paint;
		const D2D1_RECT_F row{ x, top, x + width, top + 29 };
		const bool over = hit(row) && hit(area) && dragging_ == 0, marked = selected_ == p;
		if (over || marked)
			fill(row, marked ? kEdge : kRaised);
		fill({ x + 4, top + 5, x + 24, top + 24 }, D2D1::ColorF(float(p.r) / 255.0f, float(p.g) / 255.0f, float(p.b) / 255.0f));
		const auto chosen = options.looks.find(p);
		const Look look = chosen != options.looks.end() ? chosen->second : guessLook(p);
		text(wide(kLookNames[int(look)]), { x + 34, top, x + width - 60, top + 29 }, text13_, kPaper);
		text(chosen != options.looks.end() ? L"Chosen" : L"Auto", { x + width - 62, top, x + width - 6, top + 29 }, small11_, chosen != options.looks.end() ? kHot : kQuiet, DWRITE_TEXT_ALIGNMENT_TRAILING);
		if (over && pressed_)
		{
			pressed_ = false;
			selected_ = p;
			PostMessageW(handle, kChooseLook, i, 0);
		}
	}
	target_->PopAxisAlignedClip();

	const float half = (width - 6) / 2;
	if (button(L"Update model", { x, height - 78, x + half, height - 48 }, false))
		PostMessageW(handle, WM_COMMAND, 1, 0);
	if (button(L"Follow KOMPAS", { x + half + 6, height - 78, x + width, height - 48 }, follow))
		follow = !follow;
	if (button(paused_ ? L"Continue" : L"Pause", { x, height - 42, x + half, height - 12 }, paused_))
		renderer->setPaused(paused_ = !paused_);
	if (button(L"Save picture", { x + half + 6, height - 42, x + width, height - 12 }, false, true))
		PostMessageW(handle, WM_COMMAND, 2, 0);
	if (changed)
		renderer->setOptions(options);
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
	const float width = float(r.right) - kPanel * scale_;
	if (bitmap_)
		target_->DrawBitmap(bitmap_, D2D1::RectF(0, 0, width, float(r.bottom)), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
	target_->SetTransform(D2D1::Matrix3x2F::Scale(scale_, scale_));
	if (const std::string error = renderer->error(); !error.empty())
		text(wide(error), { 20, 20, width / scale_ - 20, 60 }, text13_, kHot);
	panel(width / scale_, float(r.bottom) / scale_);
	pressed_ = false;
	if (target_->EndDraw() == D2DERR_RECREATE_TARGET)
	{
		target_ = nullptr;
		InvalidateRect(handle, nullptr, FALSE);
	}
}

void Window::chooseLook(const Paint& paint)
{
	HMENU menu = CreatePopupMenu();
	const auto chosen = options.looks.find(paint);
	for (int i = 0; i < int(Look::COUNT); ++i)
		AppendMenuW(menu, MF_STRING | ((chosen == options.looks.end() ? 0 : int(chosen->second)) == i ? MF_CHECKED : 0), UINT_PTR(i + 1), wide(kLookNames[i]).c_str());
	POINT at;
	GetCursorPos(&at);
	const int picked = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, 0, handle, nullptr);
	DestroyMenu(menu);
	if (picked <= 0)
		return;
	if (picked == 1)
		options.looks.erase(paint);
	else
		options.looks[paint] = Look(picked - 1);
	storeLooks();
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
				if (const std::optional<Paint> p = renderer->picked())
				{
					selected_ = p;
					for (size_t i = 0; i < rows_.size(); ++i)
						if (rows_[i].paint == *p)
							scroll_ = std::max(float(i) * 30.0f - 60.0f, 0.0f);
				}
				InvalidateRect(handle, nullptr, FALSE);
				return 0;
			case kChooseLook:
				if (w < rows_.size())
					chooseLook(rows_[w].paint);
				return 0;
			case WM_COMMAND:
				if (w == 1)
					update();
				else if (w == 2)
					save();
				return 0;
			case WM_MOUSEMOVE:
			case WM_LBUTTONDOWN:
			case WM_LBUTTONUP:
			case WM_MBUTTONDOWN:
			case WM_MBUTTONUP:
			{
				mouse_ = { float(GET_X_LPARAM(l)) / scale_, float(GET_Y_LPARAM(l)) / scale_ };
				RECT r;
				GetClientRect(handle, &r);
				const float edge = float(r.right) / scale_ - kPanel, tall = float(r.bottom) / scale_;
				if (id == WM_LBUTTONDOWN || id == WM_MBUTTONDOWN)
				{
					SetCapture(handle);
					last_ = mouse_;
					moved_ = false;
					if (mouse_.x < edge)
						dragging_ = id == WM_LBUTTONDOWN ? -1 : -2;
					else
						pressed_ = true;
				}
				else if (id == WM_LBUTTONUP || id == WM_MBUTTONUP)
				{
					ReleaseCapture();
					if (dragging_ == -1 && !moved_)
						renderer->pick(mouse_.x / edge, mouse_.y / tall);
					dragging_ = 0;
				}
				else if (dragging_ < 0)
				{
					const float dx = mouse_.x - last_.x, dy = mouse_.y - last_.y;
					if (!moved_ && std::abs(dx) + std::abs(dy) < 4.0f)
						return 0;
					moved_ = true;
					follow = false;
					if (dragging_ == -1)
						orbit(dx, dy);
					else
					{
						const float unit = view.height / tall;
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
				if (float(GET_X_LPARAM(l)) / scale_ < [&] { RECT r; GetClientRect(handle, &r); return float(r.right) / scale_ - kPanel; }())
					fit();
				return 0;
			case WM_MOUSEWHEEL:
			{
				POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
				ScreenToClient(handle, &p);
				RECT r;
				GetClientRect(handle, &r);
				const float turns = float(GET_WHEEL_DELTA_WPARAM(w)) / float(WHEEL_DELTA);
				if (float(p.x) / scale_ > float(r.right) / scale_ - kPanel)
					scroll_ -= turns * 60.0f;
				else
				{
					follow = false;
					view.height *= std::pow(0.88f, turns);
					renderer->setView(view);
				}
				InvalidateRect(handle, nullptr, FALSE);
				return 0;
			}
			case WM_GETMINMAXINFO: reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = { 760, 620 }; return 0;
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
	RegisterClassW(&type);
	g_window = std::make_unique<Window>(module);
	const HWND handle = CreateWindowExW(0, type.lpszClassName, L"Octa", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 1360, 900, GetActiveWindow(), nullptr, module, nullptr);
	if (!handle)
	{
		g_window.reset();
		return;
	}
	g_window->renderer = std::make_unique<Renderer>([handle] { PostMessageW(handle, kPictureReady, 0, 0); });
	g_window->renderer->setOptions(g_window->options);
	SendMessageW(handle, WM_SIZE, 0, 0);
	ShowWindow(handle, SW_SHOW);
	g_window->update();
	SetTimer(handle, kTimer, 30, nullptr);
}

void closeWindow()
{
	if (!g_window)
		return;
	KillTimer(g_window->handle, kTimer);
	const HWND handle = std::exchange(g_window->handle, nullptr);
	const std::unique_ptr<Window> window = std::move(g_window);
	window->renderer.reset();
	DestroyWindow(handle);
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
		else if (name == "lens" && in >> number)
			o.lens = Lens(number);
		else if (name == "angle")
			in >> o.lightAngle;
		else if (name == "height")
			in >> o.lightHeight;
		else if (name == "exposure")
			in >> o.exposure;
		else if (name == "limit" && in >> number)
			g_window->renderer->setLimit(unsigned(number));
		else if (name == "follow" && in >> number)
			g_window->follow = number != 0;
		else if (name == "view")
		{
			float azimuth = 0.0f, elevation = 0.0f;
			in >> azimuth >> elevation;
			g_window->look(azimuth, elevation);
		}
		else if (name == "look")
		{
			int r, g, b, look;
			in >> r >> g >> b >> look;
			for (const int shine : { 74, 204 })
				o.looks[{ uint8_t(r), uint8_t(g), uint8_t(b), uint8_t(shine == 74 ? 87 : 204), uint8_t(shine), 255 }] = Look(look);
		}
	}
	g_window->picture.samples = 0;
	g_window->post();
}

} // namespace octa
