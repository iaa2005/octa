#include "node_editor.h"

#include "code_editor.h"
#include "viewer_icons.h"

#include "c4d_symbols.h"
#include "node_editor_graph.h"
#include "node_materials.h"
#include "preview_thread.h"
#include "plugin_ids.h"
#include "viewer_create.h"

#include "customgui_filename.h"
#include "lib_clipmap.h"

namespace spektra
{

namespace
{

using maxon::Vector2d;

enum
{
	ID_PALETTE = 1000,
	ID_CANVAS,
	ID_SETTINGS_GROUP,
	ID_SETTINGS_SCROLL,
	ID_PARAMETERS,
	ID_SEARCH,
	ID_GET_ACTIVE,
	ID_MATERIAL_NAME,
	ID_NODE_NAME,
	ID_THUMBNAIL,
	ID_TABS,
	ID_MAIN,

	ID_EDIT_AUTO_LOAD = 1100,
	ID_EDIT_PREVIEWS,
	ID_EDIT_PREVIEW_ON_DRAG,
	ID_EDIT_CONTROLS,
	ID_EDIT_SNAP_GRID,
	ID_EDIT_SNAP_NODES,
	ID_EDIT_COPY,
	ID_EDIT_DUPLICATE,
	ID_EDIT_DELETE,
	ID_EDIT_DETACH,
	ID_EDIT_SELECT_ALL,
	ID_VIEW_SUB_NODES,
	ID_VIEW_ARRANGE,
	ID_VIEW_MINIMIZE,
	ID_VIEW_FRAME_ALL,
	ID_VIEW_FRAME_SELECTED,
	ID_VIEW_ZOOM_100,
	ID_NODE_APPLY,
	ID_NODE_SELECT_MATERIAL,

	ID_CREATE = 1300,           // + index of the node table
	ID_CHANGE_TYPE = 1400,      // + index of the node table
	ID_NEW_MATERIAL = 1500,     // + NewMaterial

	ID_PORT = 2000              // + port; ID_PORT_STEP elements for each
};

// Commands of the tests through SpecialEventAdd(ID_SPEKTRA_MESSAGES, command, value).
enum class Request : Int32
{
	ADD = 100,                  // index of the node table | x << 8 | y << 20, in units of 10
	LINK = 101,                 // source | target << 8 | port << 16, as listed in the container
	UNLINK = 102,               // target << 8 | port << 16
	SELECT = 103,
	REMOVE = 104,
	DUPLICATE = 105,
	DETACH = 106,
	CHANGE_TYPE = 107,          // node | index of the node table << 8
	INSERT = 108,               // node | target << 8 | port << 16
	ARRANGE = 109,
	PUBLISH = 110,
	FOLD = 111,
	SET = 112                   // node | port << 8 | percent << 16
};

const Vector kCategoryColors[] = { Vector(0.76, 0.2, 0.32), Vector(0.12, 0.45, 0.66), Vector(0.07, 0.56, 0.36), Vector(0.7, 0.18, 0.38), Vector(0.35) };
const Char* const kCategoryNames[] = { "Mat", "Tex", "Gen", "Map", "C4D" };
const Vector kCanvas(0.255), kGrid(0.225), kAxis(0.1), kBody(0.155), kText(0.78), kLinked(1.0, 0.55, 0.12), kGroup(0.45, 0.85, 0.6), kGold(0.92, 0.75, 0.35);
constexpr Float kNodeWidth = 190.0, kHeader = 22.0, kRow = 17.0, kThumb = 112.0;
// Wide enough for every kind of node, so that the canvas keeps its size.
constexpr Int32 kSettingsWidth = 420;

// ---- Text of any size --------------------------------------------------------------------------

// Lines of text drawn once on their background and kept as pictures. The fonts of a user area come
// in fixed sizes only, but the editor zooms.
class TextCache
{
public:
	struct Entry
	{
		AutoAlloc<BaseBitmap> bitmap;
		Int32 width = 0, height = 0;
	};

	Entry* Get(const maxon::String& text, Float size, const Vector& color, const Vector& background)
	{
		iferr_scope_handler
		{
			return nullptr;
		};
		const Int32 step = Int32(size * 2.0 + 0.5);
		UInt64 key = HashBytes(&step, SIZEOF(step), UInt64(text.GetHashCode()));
		key = HashBytes(&color, SIZEOF(color), key);
		key = HashBytes(&background, SIZEOF(background), key);
		if (auto* known = _entries.Find(key))
			return known->GetValue().GetPointer();
		if (_entries.GetCount() > 4000)
			_entries.Reset();
		auto entry = NewObj(Entry) iferr_return;
		AutoAlloc<GeClipMap> map;
		if (!map || !entry->bitmap || step < 2 || text.IsEmpty())
			return nullptr;
		if (map->Init(8, 8, 32) != IMAGERESULT::OK)
			return nullptr;
		if (_font.GetIndexId(0) == NOTOK)
			GeClipMap::GetDefaultFont(GE_FONT_DEFAULT_SYSTEM, &_font);
		map->BeginDraw();
		map->SetFont(&_font, step * 0.6);
		entry->width = map->GetTextWidth(text) + 2;
		entry->height = map->GetTextHeight();
		map->EndDraw();
		if (entry->width < 1 || entry->height < 1 || entry->width > 4000 || map->Init(entry->width, entry->height, 32) != IMAGERESULT::OK)
			return nullptr;
		auto byte = [](Float v) { return Int32(maxon::Clamp01(v) * 255.0 + 0.5); };
		map->BeginDraw();
		map->SetColor(byte(background.x), byte(background.y), byte(background.z), 255);
		map->FillRect(0, 0, entry->width, entry->height);
		map->SetFont(&_font, step * 0.6);
		map->SetColor(byte(color.x), byte(color.y), byte(color.z), 255);
		map->TextAt(0, 0, text);
		map->EndDraw();
		if (!map->GetBitmap() || !map->GetBitmap()->CopyTo(entry->bitmap))
			return nullptr;
		auto& stored = _entries.Insert(key, std::move(entry)) iferr_return;
		return stored.GetValue().GetPointer();
	}

private:
	BaseContainer _font;
	maxon::HashMap<UInt64, maxon::UniqueRef<Entry>> _entries;
};

// ---- Palette -----------------------------------------------------------------------------------

class EditorDialog;

class Palette : public GeUserArea
{
public:
	explicit Palette(EditorDialog& dialog) : _dialog(dialog) { }
	virtual Bool GetMinSize(Int32& w, Int32& h) override
	{
		w = 158;
		h = 200;
		return true;
	}
	virtual void DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg) override;
	virtual Bool InputEvent(const BaseContainer& msg) override;
	void SetFilter(const maxon::String& text) { _filter = text.ToUpper(); _scroll = 0; Redraw(); }

private:
	static constexpr Int32 kChips = 24, kItem = 17;
	maxon::Result<void> Collect(maxon::BaseArray<Int32>& items) const;

	EditorDialog& _dialog;
	maxon::String _filter;
	Bool _hidden[Int32(NodeCategory::COUNT)] = {};
	Int32 _scroll = 0;
};

// ---- Canvas ------------------------------------------------------------------------------------

class Canvas : public GeUserArea
{
public:
	explicit Canvas(EditorDialog& dialog) : _dialog(dialog) { }
	virtual Bool GetMinSize(Int32& w, Int32& h) override
	{
		w = 420;
		h = 320;
		return true;
	}
	virtual void DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg) override;
	virtual Bool InputEvent(const BaseContainer& msg) override;

	Vector2d ToWorld(Float x, Float y) const { return Vector2d((x - GetWidth() * 0.5) / zoom, (y - GetHeight() * 0.5) / zoom) + center; }
	Vector2d ToScreen(const Vector2d& p) const { return Vector2d((p.x - center.x) * zoom + GetWidth() * 0.5, (p.y - center.y) * zoom + GetHeight() * 0.5); }
	void Frame(Bool selectionOnly);
	// A node of the palette held over the canvas, in its pixels.
	void SetGhost(const NodeInfo* info, Float x, Float y);
	void DropGhost();
	Float GetHeightOf(const EditorNode& node) const;

	Vector2d center;
	Float zoom = 1.0;
	Float64 drawTime = 0.0;         // milliseconds

private:
	// A line of a node: a group or a port.
	struct Row
	{
		const Char* group = nullptr;
		Int32 groupIndex = 0;
		Int32 port = NOTOK;
		Bool open = false;
		Bool indented = false;
	};
	maxon::Result<void> GetRows(const EditorNode& node, maxon::BaseArray<Row>& rows) const;
	Float GetRowsTop(const EditorNode& node) const;
	// Place of the circle of a port, or of the group that hides it.
	Vector2d GetPortPosition(const EditorNode& node, Int32 port) const;
	Vector2d GetOutput(const EditorNode& node) const { return node.position + Vector2d(kNodeWidth - 11.0, kHeader * 0.5); }

	struct Hit
	{
		Int32 node = NOTOK;
		Int32 port = NOTOK;             // row of a port
		Int32 group = NOTOK;
		Bool output = false, input = false, header = false, triangle = false;
	};
	Hit Find(const Vector2d& p) const;
	// Link under a point; target is NOTOK without one.
	void FindLink(const Vector2d& p, Int32 ignored, Int32& target, Int32& port) const;

	void Text(const maxon::String& text, Float x, Float y, Float size, const Vector& color, const Vector& background, Float width, Bool right = false);
	void Fill(Float x0, Float y0, Float x1, Float y1, const Vector& color);
	void RoundFill(Float x0, Float y0, Float x1, Float y1, Float radius, const Vector& color);
	void Circle(const Vector2d& p, Float radius, const Vector& color);
	void Wire(const Vector2d& from, const Vector2d& to, const Vector& color, Float width);
	void DrawNode(const EditorNode& node, Bool selected);

	template <typename MOVE> void Drag(Int32 button, Float& mx, Float& my, const MOVE& move);
	void DragNodes(Float mx, Float my, Bool insert);
	void DragWire(Int32 node, Int32 port, Float mx, Float my);
	void ShowMenu(const Hit& hit, const Vector2d& place);

	EditorDialog& _dialog;
	TextCache _text;
	const NodeInfo* _ghost = nullptr;
	Vector2d _ghostPlace;
	Bool _wiring = false;
	Vector2d _wireFrom, _wireTo;
	Int32 _markTarget = NOTOK, _markPort = NOTOK;       // link that would take the dragged node
	Bool _marking = false;
	Vector2d _markA, _markB;
	Float _guideX = 0.0, _guideY = 0.0;
	Bool _hasGuideX = false, _hasGuideY = false;
};

// ---- Thumbnail in the settings -----------------------------------------------------------------

class Thumbnail : public GeUserArea
{
public:
	explicit Thumbnail(EditorDialog& dialog) : _dialog(dialog) { }
	virtual Bool GetMinSize(Int32& w, Int32& h) override
	{
		// Also holds the panel open at the width of the widest parameters.
		w = kSettingsWidth;
		h = kThumbPixels;
		return true;
	}
	virtual void DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg) override;

private:
	EditorDialog& _dialog;
};

// ---- Groups of parameters ----------------------------------------------------------------------

// Buttons in rows, one for each group of the selected node.
class Tabs : public GeUserArea
{
public:
	explicit Tabs(EditorDialog& dialog) : _dialog(dialog) { }
	virtual Bool GetMinSize(Int32& w, Int32& h) override
	{
		w = kWidth;
		h = Arrange(kWidth) + 2;
		return true;
	}
	virtual void DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg) override;
	virtual Bool InputEvent(const BaseContainer& msg) override;

	struct Tab
	{
		const Char* group = nullptr;
		maxon::String name;
		Int32 x = 0, y = 0, width = 0;
	};
	maxon::BaseArray<Tab> tabs;

private:
	static constexpr Int32 kWidth = 300, kHeight = 20;
	// Places the buttons and returns the height they take.
	Int32 Arrange(Int32 width)
	{
		Int32 x = 0, y = 0;
		for (Tab& tab : tabs)
		{
			tab.width = DrawGetTextWidth(tab.name) + 18;
			if (x > 0 && x + tab.width > width)
			{
				x = 0;
				y += kHeight + 4;
			}
			tab.x = x;
			tab.y = y;
			x += tab.width + 4;
		}
		return y + kHeight;
	}

	EditorDialog& _dialog;
};

// ---- Dialog ------------------------------------------------------------------------------------

class EditorDialog : public GeDialog
{
public:
	EditorDialog() : _palette(*this), _canvas(*this), _thumbnail(*this), _tabs(*this) { }

	virtual Bool CreateLayout() override;
	virtual Bool InitValues() override;
	virtual Bool Command(Int32 id, const BaseContainer& msg) override;
	virtual Bool CoreMessage(Int32 id, const BaseContainer& msg) override;
	virtual void Timer(const BaseContainer& msg) override;
	virtual void DestroyWindow() override { Stop(); }

	void Stop() { _previews.End(true); }
	EditorGraph& GetGraph() { return _graph; }
	const EditorGraph& GetGraph() const { return _graph; }
	Canvas& GetCanvas() { return _canvas; }
	Bool IsSelected(const maxon::String& id) const;
	void Select(Int32 node, Bool add, Bool toggle = false);
	void SelectNone();
	maxon::Result<maxon::BaseArray<Int32>> GetSelection() const;
	Int32 GetActive() const { return _selection.IsEmpty() ? NOTOK : _graph.Find(_selection[_selection.GetCount() - 1]); }
	BaseBitmap* GetPreview(const EditorNode& node)
	{
		const auto* key = _keys.Find(node.id);
		return key ? _previews.GetBitmap(key->GetValue()) : nullptr;
	}
	Bool HasPreviews() const { return _showPreviews; }
	Bool SnapsToGrid() const { return _snapGrid; }
	Bool SnapsToNodes() const { return _snapNodes; }
	// After a change by the editor itself.
	void Changed(const maxon::Result<void>& result);
	void AddNode(const NodeInfo& info, const Vector2d& place);
	const Char* GetTab() const { return _settingsTab; }
	void SetTab(const Char* group)
	{
		_settingsTab = group;
		BuildSettings();
	}
	// A menu of the nodes that can be connected; returns the chosen one.
	const NodeInfo* AskForNode(Bool onlyMaterials, Bool onlyTextures, Bool needsInput);
	void Run(Int32 command);

private:
	void BuildMenu();
	void UpdateMenu();
	void Reload();
	void PlaceNodes(Bool all);
	void BuildSettings();
	void UpdateSettings();
	void RequestPreviews();
	void Execute(Request request, Int32 value);
	void Publish();
	Bool SettingsCommand(Int32 id, const BaseContainer& msg);

	EditorGraph _graph;
	Palette _palette;
	Canvas _canvas;
	Thumbnail _thumbnail;
	Tabs _tabs;
	PreviewThread _previews;
	maxon::BaseArray<maxon::String> _selection;             // the last one is active
	maxon::HashMap<maxon::String, UInt64> _keys;            // preview of each node
	UInt64 _stamp = 0;
	Bool _fresh = false;                                    // the view has to find the nodes
	Bool _autoLoad = true, _showPreviews = true, _previewOnDrag = false, _showControls = true, _snapGrid = false, _snapNodes = true;
	Bool _stale = false;                                    // previews are out of date
	Float64 _lastChange = 0.0;
	Int32 _shownPreviews = 0;
	maxon::String _settingsNode;                            // the node shown on the right
	const NodeInfo* _settingsInfo = nullptr;
	UInt64 _settingsShape = 0;
	const Char* _settingsTab = nullptr;                     // group; null: the ports without one
	Bool _scrubbing = false;
};

// ---- Palette -----------------------------------------------------------------------------------

maxon::Result<void> Palette::Collect(maxon::BaseArray<Int32>& items) const
{
	iferr_scope;
	Int32 count = 0;
	const NodeInfo* table = GetNodeTable(count);
	for (Int32 i = 0; i < count; ++i)
		if (!_hidden[Int32(table[i].category)] && (_filter.IsEmpty() || maxon::String(table[i].name).ToUpper().Find(_filter, nullptr)))
		{
			items.Append(i) iferr_return;
		}
	return maxon::OK;
}

void Palette::DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg)
{
	OffScreenOn();
	const Int32 w = GetWidth(), h = GetHeight();
	DrawSetPen(Vector(0.2));
	DrawRectangle(0, 0, w, h);
	DrawSetFont(FONT_STANDARD);
	maxon::BaseArray<Int32> items;
	iferr (Collect(items))
		return;
	Int32 count = 0;
	const NodeInfo* table = GetNodeTable(count);
	SetClippingRegion(0, kChips, w, maxon::Max(h - kChips, Int32(1)));
	Int32 y = kChips + 2 - _scroll;
	NodeCategory last = NodeCategory::COUNT;
	for (Int32 i : items)
	{
		if (last != NodeCategory::COUNT && last != table[i].category)
			y += 5;
		last = table[i].category;
		const Vector& color = kCategoryColors[Int32(table[i].category)];
		DrawSetPen(color);
		DrawRectangle(3, y, 11, y + kItem - 3);
		DrawSetPen(Vector(0.62));
		DrawRectangle(12, y, w - 4, y + kItem - 3);
		DrawSetTextCol(Vector(0.05), COLOR_TRANS);
		DrawText(maxon::String(table[i].name), 17, y + (kItem - 3) / 2, DRAWTEXT_HALIGN_LEFT | DRAWTEXT_VALIGN_CENTER);
		y += kItem;
	}
	SetClippingRegion(0, 0, w, h);
	DrawSetPen(Vector(0.2));
	DrawRectangle(0, 0, w, kChips - 1);
	const Int32 chips = Int32(NodeCategory::OTHER), width = (w - 4) / chips;
	for (Int32 i = 0; i < chips; ++i)
	{
		DrawSetPen(_hidden[i] ? Vector(0.28) : kCategoryColors[i]);
		DrawRectangle(3 + i * width, 3, 1 + (i + 1) * width, kChips - 5);
		DrawSetTextCol(_hidden[i] ? Vector(0.55) : Vector(1.0), COLOR_TRANS);
		DrawText(maxon::String(kCategoryNames[i]), 2 + i * width + width / 2, 1 + (kChips - 4) / 2, DRAWTEXT_HALIGN_CENTER | DRAWTEXT_VALIGN_CENTER);
	}
}

Bool Palette::InputEvent(const BaseContainer& msg)
{
	if (msg.GetInt32(BFM_INPUT_DEVICE) != BFM_INPUT_MOUSE)
		return GeUserArea::InputEvent(msg);
	const Int32 channel = msg.GetInt32(BFM_INPUT_CHANNEL);
	maxon::BaseArray<Int32> items;
	iferr (Collect(items))
		return true;
	Int32 count = 0;
	const NodeInfo* table = GetNodeTable(count);
	if (channel == BFM_INPUT_MOUSEWHEEL)
	{
		const Int32 limit = maxon::Max(Int32(items.GetCount()) * kItem + 30 - (GetHeight() - kChips), Int32(0));
		_scroll = maxon::ClampValue(_scroll + (msg.GetInt32(BFM_INPUT_VALUE) > 0 ? -3 : 3) * kItem, Int32(0), limit);
		Redraw();
		return true;
	}
	if (channel != BFM_INPUT_MOUSELEFT)
		return GeUserArea::InputEvent(msg);
	Float mx = msg.GetFloat(BFM_INPUT_X), my = msg.GetFloat(BFM_INPUT_Y);
	Global2Local(mx, my);
	if (my < kChips)
	{
		const Int32 chips = Int32(NodeCategory::OTHER), index = Int32((mx - 2) / ((GetWidth() - 4) / chips));
		if (index >= 0 && index < chips)
			_hidden[index] = !_hidden[index];
		_scroll = 0;
		Redraw();
		return true;
	}
	Int32 y = kChips + 2 - _scroll;
	NodeCategory last = NodeCategory::COUNT;
	const NodeInfo* info = nullptr;
	for (Int32 i : items)
	{
		if (last != NodeCategory::COUNT && last != table[i].category)
			y += 5;
		last = table[i].category;
		if (my >= y && my < y + kItem)
			info = &table[i];
		y += kItem;
	}
	if (!info)
		return true;
	Canvas& canvas = _dialog.GetCanvas();
	if (msg.GetBool(BFM_INPUT_DOUBLECLICK))
	{
		_dialog.AddNode(*info, canvas.center - Vector2d(kNodeWidth * 0.5, 60.0));
		return true;
	}
	// The node follows the mouse and appears where the button is released.
	MouseDragStart(BFM_INPUT_MOUSELEFT, mx, my, MOUSEDRAGFLAGS::NOMOVE | MOUSEDRAGFLAGS::DONTHIDEMOUSE);
	Float dx, dy;
	BaseContainer channels;
	Bool over = false;
	while (MouseDrag(&dx, &dy, &channels) == MOUSEDRAGRESULT::CONTINUE)
	{
		if (dx == 0.0 && dy == 0.0)
			continue;
		mx -= dx;
		my -= dy;
		Float x = mx, py = my;
		Local2Screen(x, py);
		canvas.Screen2Local(x, py);
		over = x >= 0 && py >= 0 && x < canvas.GetWidth() && py < canvas.GetHeight();
		canvas.SetGhost(over ? info : nullptr, x, py);
	}
	if (MouseDragEnd() == MOUSEDRAGRESULT::FINISHED && over)
		canvas.DropGhost();
	else
		canvas.SetGhost(nullptr, 0.0, 0.0);
	return true;
}

// ---- Canvas: shapes ----------------------------------------------------------------------------

void Canvas::Fill(Float x0, Float y0, Float x1, Float y1, const Vector& color)
{
	const Vector2d a = ToScreen(Vector2d(x0, y0)), b = ToScreen(Vector2d(x1, y1));
	DrawSetPen(color);
	DrawRectangle(Int32(a.x + 0.5), Int32(a.y + 0.5), maxon::Max(Int32(b.x + 0.5) - 1, Int32(a.x + 0.5)), maxon::Max(Int32(b.y + 0.5) - 1, Int32(a.y + 0.5)));
}

void Canvas::RoundFill(Float x0, Float y0, Float x1, Float y1, Float radius, const Vector& color)
{
	const Vector2d a = ToScreen(Vector2d(x0, y0)), b = ToScreen(Vector2d(x1, y1));
	const Float r = maxon::Min(radius * zoom, maxon::Min(b.x - a.x, b.y - a.y) * 0.5), k = r * 0.45;
	auto line = [](const Vector2d& from, const Vector2d& to) { return BezierPoint(from + (to - from) * (1.0 / 3.0), from + (to - from) * (2.0 / 3.0), to); };
	const Vector2d p[8] = { Vector2d(a.x + r, a.y), Vector2d(b.x - r, a.y), Vector2d(b.x, a.y + r), Vector2d(b.x, b.y - r),
		Vector2d(b.x - r, b.y), Vector2d(a.x + r, b.y), Vector2d(a.x, b.y - r), Vector2d(a.x, a.y + r) };
	const BezierPoint points[] = {
		line(p[0], p[1]), BezierPoint(Vector2d(b.x - k, a.y), Vector2d(b.x, a.y + k), p[2]),
		line(p[2], p[3]), BezierPoint(Vector2d(b.x, b.y - k), Vector2d(b.x - k, b.y), p[4]),
		line(p[4], p[5]), BezierPoint(Vector2d(a.x + k, b.y), Vector2d(a.x, b.y - k), p[6]),
		line(p[6], p[7]), BezierPoint(Vector2d(a.x, a.y + k), Vector2d(a.x + k, a.y), p[0]) };
	DrawSetPen(color);
	DrawBezierFill(p[0], maxon::Block<const BezierPoint>(points, 8), true);
}

void Canvas::Circle(const Vector2d& p, Float radius, const Vector& color)
{
	RoundFill(p.x - radius, p.y - radius, p.x + radius, p.y + radius, radius, color);
}

void Canvas::Wire(const Vector2d& from, const Vector2d& to, const Vector& color, Float width)
{
	const Vector2d a = ToScreen(from), b = ToScreen(to);
	const Float bend = maxon::Max(Abs(b.x - a.x) * 0.5, 30.0 * zoom);
	const BezierPoint curve(Vector2d(a.x + bend, a.y), Vector2d(b.x - bend, b.y), b);
	DrawSetPen(color);
	DrawBezierLine(a, maxon::Block<const BezierPoint>(&curve, 1), false, maxon::Max(width * zoom, 1.0));
}

void Canvas::Text(const maxon::String& text, Float x, Float y, Float size, const Vector& color, const Vector& background, Float width, Bool right)
{
	const Float pixels = size * zoom;
	if (pixels < 5.0)
		return;
	TextCache::Entry* entry = _text.Get(text, pixels, color, background);
	if (!entry)
		return;
	const Vector2d p = ToScreen(Vector2d(x, y));
	const Int32 available = Int32(width * zoom), w = maxon::Min(entry->width, available);
	if (w < 1)
		return;
	const Int32 left = Int32(p.x + 0.5) - (right ? w : 0);
	DrawBitmap(entry->bitmap, left, Int32(p.y - entry->height * 0.5 + 0.5), w, entry->height, 0, 0, w, entry->height, BMP_NORMAL);
}

// ---- Canvas: layout of a node ------------------------------------------------------------------

maxon::Result<void> Canvas::GetRows(const EditorNode& node, maxon::BaseArray<Row>& rows) const
{
	iferr_scope;
	const Char* group = nullptr;
	Int32 groupIndex = -1;
	Bool open = true;
	for (Int32 i = 0; i < node.ports.GetCount(); ++i)
	{
		if (node.ports[i].hidden)
			continue;
		const NodePortInfo& info = *node.ports[i].info;
		if (info.group != group)
		{
			group = info.group;
			open = true;
			if (group)
			{
				++groupIndex;
				// Only the surface properties start unfolded, as they are used in every material.
				const Bool usually = maxon::String(group) == "Geometric properties"_s || node.info->category != NodeCategory::MATERIAL;
				open = usually != ((node.toggled >> groupIndex) & 1);
				Row row;
				row.group = group;
				row.groupIndex = groupIndex;
				row.open = open;
				rows.Append(row) iferr_return;
			}
		}
		if (!open)
			continue;
		Row row;
		row.port = i;
		row.indented = group != nullptr;
		rows.Append(row) iferr_return;
	}
	return maxon::OK;
}

Float Canvas::GetRowsTop(const EditorNode& node) const
{
	return kHeader + (_dialog.HasPreviews() && node.info ? kThumb + 10.0 : 4.0);
}

Float Canvas::GetHeightOf(const EditorNode& node) const
{
	maxon::BaseArray<Row> rows;
	iferr (GetRows(node, rows))
		return kHeader;
	return node.folded ? kHeader : GetRowsTop(node) + rows.GetCount() * kRow + 6.0;
}

Vector2d Canvas::GetPortPosition(const EditorNode& node, Int32 port) const
{
	if (node.folded)
		return node.position + Vector2d(0.0, kHeader * 0.5);
	maxon::BaseArray<Row> rows;
	iferr (GetRows(node, rows))
		return node.position;
	const Char* group = node.ports[port].info->group;
	for (Int32 i = 0; i < rows.GetCount(); ++i)
		if (rows[i].port == port || (rows[i].group && rows[i].group == group && !rows[i].open))
			return node.position + Vector2d(0.0, GetRowsTop(node) + (i + 0.5) * kRow);
	return node.position;
}

Canvas::Hit Canvas::Find(const Vector2d& p) const
{
	Hit hit;
	const EditorGraph& graph = _dialog.GetGraph();
	// The topmost node is drawn last.
	for (Int32 i = graph.GetCount() - 1; i >= 0; --i)
	{
		const EditorNode& n = graph.nodes[i];
		const Vector2d q = p - n.position;
		if (q.x < -9.0 || q.x > kNodeWidth + 6.0 || q.y < -3.0 || q.y > GetHeightOf(n))
			continue;
		if (q.y < kHeader)
		{
			hit.node = i;
			hit.triangle = q.x < 20.0;
			hit.output = q.x > kNodeWidth - 24.0;
			hit.header = true;
			return hit;
		}
		if (n.folded)
			continue;
		maxon::BaseArray<Row> rows;
		iferr (GetRows(n, rows))
			return hit;
		const Int32 row = Int32(Floor((q.y - GetRowsTop(n)) / kRow));
		if (q.x < 0.0 && (row < 0 || row >= rows.GetCount()))
			continue;
		hit.node = i;
		if (row >= 0 && row < rows.GetCount())
		{
			if (rows[row].group)
				hit.group = rows[row].groupIndex;
			hit.port = rows[row].port;
			hit.input = hit.port != NOTOK && n.ports[hit.port].info->IsConnectable() && q.x < 12.0;
		}
		return hit;
	}
	return hit;
}

void Canvas::FindLink(const Vector2d& p, Int32 ignored, Int32& target, Int32& port) const
{
	target = port = NOTOK;
	const EditorGraph& graph = _dialog.GetGraph();
	Float best = Sqr(8.0 / maxon::Max(zoom, 0.2));
	for (Int32 i = 0; i < graph.GetCount(); ++i)
		for (Int32 k = 0; k < graph.nodes[i].ports.GetCount(); ++k)
		{
			const Int32 source = graph.nodes[i].ports[k].source;
			if (source == NOTOK || source == ignored || i == ignored)
				continue;
			const Vector2d a = GetOutput(graph.nodes[source]), b = GetPortPosition(graph.nodes[i], k);
			const Float bend = maxon::Max(Abs(b.x - a.x) * 0.5, 30.0);
			for (Int32 s = 0; s <= 40; ++s)
			{
				const Float t = s / 40.0, u = 1.0 - t;
				const Vector2d q = a * (u * u * u) + Vector2d(a.x + bend, a.y) * (3.0 * u * u * t) + Vector2d(b.x - bend, b.y) * (3.0 * u * t * t) + b * (t * t * t);
				const Float d = Sqr(q.x - p.x) + Sqr(q.y - p.y);
				if (d < best)
				{
					best = d;
					target = i;
					port = k;
				}
			}
		}
}

void Canvas::Frame(Bool selectionOnly)
{
	const EditorGraph& graph = _dialog.GetGraph();
	Bool any = false;
	Vector2d low, high;
	for (const EditorNode& n : graph.nodes)
	{
		if (selectionOnly && !_dialog.IsSelected(n.id))
			continue;
		const Vector2d end = n.position + Vector2d(kNodeWidth, GetHeightOf(n));
		low = any ? Vector2d(maxon::Min(low.x, n.position.x), maxon::Min(low.y, n.position.y)) : n.position;
		high = any ? Vector2d(maxon::Max(high.x, end.x), maxon::Max(high.y, end.y)) : end;
		any = true;
	}
	if (!any || GetWidth() < 10 || GetHeight() < 10)
		return;
	center = (low + high) * 0.5;
	zoom = maxon::ClampValue(maxon::Min(GetWidth() / (high.x - low.x + 80.0), GetHeight() / (high.y - low.y + 60.0)), 0.15, 1.0);
	Redraw();
}

// ---- Canvas: drawing ---------------------------------------------------------------------------

void Canvas::DrawNode(const EditorNode& node, Bool selected)
{
	const Float x = node.position.x, y = node.position.y, w = kNodeWidth, h = GetHeightOf(node);
	const Vector2d a = ToScreen(node.position), b = ToScreen(node.position + Vector2d(w, h));
	if (b.x < 0.0 || b.y < 0.0 || a.x > GetWidth() || a.y > GetHeight())
		return;
	const Vector& color = kCategoryColors[Int32(node.info ? node.info->category : NodeCategory::OTHER)];
	const Float border = selected ? 2.0 : 1.0;
	RoundFill(x - border, y - border, x + w + border, y + h + border, 7.0, selected ? kLinked : Vector(0.08));
	RoundFill(x, y, x + w, y + h, 6.0, node.folded ? color : kBody);
	if (!node.folded)
	{
		RoundFill(x, y, x + w, y + kHeader, 6.0, color);
		Fill(x, y + kHeader * 0.5, x + w, y + kHeader, color);
	}
	// Triangle, name and output.
	const Vector2d t = ToScreen(Vector2d(x + 11.0, y + kHeader * 0.5));
	const Float s = 4.5 * zoom;
	const Vector2d corners[3] = { node.folded ? Vector2d(t.x - s, t.y - s) : Vector2d(t.x - s, t.y - s * 0.7), node.folded ? Vector2d(t.x + s, t.y) : Vector2d(t.x + s, t.y - s * 0.7),
		node.folded ? Vector2d(t.x - s, t.y + s) : Vector2d(t.x, t.y + s) };
	auto line = [](const Vector2d& from, const Vector2d& to) { return BezierPoint(from + (to - from) * (1.0 / 3.0), from + (to - from) * (2.0 / 3.0), to); };
	const BezierPoint triangle[3] = { line(corners[0], corners[1]), line(corners[1], corners[2]), line(corners[2], corners[0]) };
	DrawSetPen(Vector(0.95, 0.85, 0.3));
	DrawBezierFill(corners[0], maxon::Block<const BezierPoint>(triangle, 3), true);
	Text(node.name, x + 22.0, y + kHeader * 0.5, 12.0, Vector(1.0), color, w - 46.0);
	const Vector2d out = GetOutput(node);
	Circle(out, 5.0, Vector(0.1));
	Circle(out, 4.0, kGold);
	if (node.folded || zoom < 0.12)
		return;

	if (_dialog.HasPreviews() && node.info)
	{
		const Vector2d p = ToScreen(Vector2d(x + (w - kThumb) * 0.5, y + kHeader + 5.0));
		const Int32 size = Int32(kThumb * zoom + 0.5);
		if (BaseBitmap* bitmap = _dialog.GetPreview(node))
			DrawBitmap(bitmap, Int32(p.x), Int32(p.y), size, size, 0, 0, bitmap->GetBw(), bitmap->GetBh(), BMP_NORMALSCALED);
		else
		{
			DrawSetPen(Vector(0.22));
			DrawRectangle(Int32(p.x), Int32(p.y), Int32(p.x) + size, Int32(p.y) + size);
		}
	}
	maxon::BaseArray<Row> rows;
	iferr (GetRows(node, rows))
		return;
	Float cy = y + GetRowsTop(node) + kRow * 0.5;
	for (const Row& row : rows)
	{
		if (row.group)
		{
			Bool linked = false;
			for (const EditorPort& p : node.ports)
				linked |= p.info->group == row.group && p.source != NOTOK;
			Text(row.open ? "-"_s : "+"_s, x + 8.0, cy, 12.0, kGroup, kBody, 10.0);
			Text(maxon::String(row.group), x + 20.0, cy, 11.0, linked && !row.open ? kLinked : kGroup, kBody, w - 30.0);
			if (linked && !row.open)
				Circle(Vector2d(x, cy), 4.0, kLinked);
			cy += kRow;
			continue;
		}
		const EditorPort& port = node.ports[row.port];
		const NodePortInfo& info = *port.info;
		const Bool linked = port.source != NOTOK;
		const Float left = x + (row.indented ? 24.0 : 12.0), right = x + w - 10.0;
		if (info.IsConnectable())
		{
			Circle(Vector2d(x, cy), 5.0, Vector(0.1));
			Circle(Vector2d(x, cy), 4.0, linked ? kGold : Vector(0.62));
		}
		Text(port.GetName(), left, cy, 11.0, linked ? kLinked : kText, kBody, linked || info.type == NodePort::MATERIAL ? right - left : right - left - 46.0);
		if (!linked)
			switch (info.type)
			{
				case NodePort::COLOR:
					Fill(right - 26.0, cy - 5.0, right, cy + 5.0, Vector(0.05));
					Fill(right - 25.0, cy - 4.0, right - 1.0, cy + 4.0, Vector(maxon::Clamp01(port.value.x), maxon::Clamp01(port.value.y), maxon::Clamp01(port.value.z)));
					break;
				case NodePort::NUMBER: Text(FormatString("@{.3}", port.value.x), right, cy, 11.0, Vector(0.55), kBody, 46.0, true); break;
				case NodePort::INTEGER: Text(FormatString("@", Int(port.value.x)), right, cy, 11.0, Vector(0.55), kBody, 46.0, true); break;
				case NodePort::FLAG:
					Fill(right - 10.0, cy - 5.0, right, cy + 5.0, Vector(0.5));
					Fill(right - 9.0, cy - 4.0, right - 1.0, cy + 4.0, kBody);
					if (port.value.x > 0.5)
						Fill(right - 7.0, cy - 2.0, right - 3.0, cy + 2.0, Vector(0.85));
					break;
				case NodePort::CHOICE: Text(maxon::String(info.options[port.option].name), right, cy, 11.0, Vector(0.55), kBody, 80.0, true); break;
				case NodePort::FILE: Text(Filename(port.file).GetFileString(), right, cy, 11.0, Vector(0.55), kBody, w - 60.0, true); break;
				case NodePort::TEXT: Text("OSL"_s, right, cy, 11.0, Vector(0.55), kBody, w - 60.0, true); break;
				default: break;
			}
		cy += kRow;
	}
}

void Canvas::DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg)
{
	const Float64 started = GeGetMilliSeconds();
	OffScreenOn();
	const Int32 w = GetWidth(), h = GetHeight();
	SetClippingRegion(0, 0, w, h);
	DrawSetPen(kCanvas);
	DrawRectangle(0, 0, w, h);
	const Float cell = zoom < 0.4 ? 100.0 : 20.0;
	const Vector2d first = ToWorld(0.0, 0.0), last = ToWorld(w, h);
	for (Float gx = Ceil(first.x / cell) * cell; gx < last.x; gx += cell)
	{
		const Int32 sx = Int32(ToScreen(Vector2d(gx, 0.0)).x);
		DrawSetPen(Abs(gx) < 0.5 ? kAxis : kGrid);
		DrawLine(sx, 0, sx, h);
	}
	for (Float gy = Ceil(first.y / cell) * cell; gy < last.y; gy += cell)
	{
		const Int32 sy = Int32(ToScreen(Vector2d(0.0, gy)).y);
		DrawSetPen(Abs(gy) < 0.5 ? kAxis : kGrid);
		DrawLine(0, sy, w, sy);
	}

	const EditorGraph& graph = _dialog.GetGraph();
	for (Int32 i = 0; i < graph.GetCount(); ++i)
		for (Int32 k = 0; k < graph.nodes[i].ports.GetCount(); ++k)
		{
			const Int32 source = graph.nodes[i].ports[k].source;
			if (source == NOTOK)
				continue;
			const Bool marked = i == _markTarget && k == _markPort;
			const Bool active = _dialog.IsSelected(graph.nodes[i].id) || _dialog.IsSelected(graph.nodes[source].id);
			Wire(GetOutput(graph.nodes[source]), GetPortPosition(graph.nodes[i], k), marked ? Vector(1.0, 0.9, 0.1) : active ? kLinked : Vector(0.82), marked ? 3.0 : 1.6);
		}
	for (const EditorNode& n : graph.nodes)
		DrawNode(n, _dialog.IsSelected(n.id));
	if (_wiring)
		Wire(_wireFrom, _wireTo, Vector(1.0, 0.9, 0.1), 2.0);
	if (_marking)
	{
		const Vector2d a = ToScreen(_markA), b = ToScreen(_markB);
		DrawSetPen(kLinked);
		DrawFrame(Int32(maxon::Min(a.x, b.x)), Int32(maxon::Min(a.y, b.y)), Int32(maxon::Max(a.x, b.x)), Int32(maxon::Max(a.y, b.y)));
	}
	DrawSetPen(Vector(0.3, 0.9, 0.4));
	if (_hasGuideX)
	{
		const Int32 sx = Int32(ToScreen(Vector2d(_guideX, 0.0)).x);
		DrawLine(sx, 0, sx, h);
	}
	if (_hasGuideY)
	{
		const Int32 sy = Int32(ToScreen(Vector2d(0.0, _guideY)).y);
		DrawLine(0, sy, w, sy);
	}
	if (_ghost)
	{
		RoundFill(_ghostPlace.x, _ghostPlace.y, _ghostPlace.x + kNodeWidth, _ghostPlace.y + kHeader, 6.0, kCategoryColors[Int32(_ghost->category)]);
		Text(maxon::String(_ghost->name), _ghostPlace.x + 22.0, _ghostPlace.y + kHeader * 0.5, 12.0, Vector(1.0), kCategoryColors[Int32(_ghost->category)], kNodeWidth - 30.0);
	}
	if (!graph.IsLoaded())
	{
		DrawSetTextCol(Vector(0.7), COLOR_TRANS);
		DrawText(GeLoadString(IDS_NE_EMPTY), w / 2, h / 2, DRAWTEXT_HALIGN_CENTER | DRAWTEXT_VALIGN_CENTER);
	}
	drawTime = GeGetMilliSeconds() - started;
}

// ---- Canvas: mouse -----------------------------------------------------------------------------

template <typename MOVE> void Canvas::Drag(Int32 button, Float& mx, Float& my, const MOVE& move)
{
	MouseDragStart(button, mx, my, MOUSEDRAGFLAGS::NOMOVE | MOUSEDRAGFLAGS::DONTHIDEMOUSE);
	Float dx, dy;
	BaseContainer channels;
	while (MouseDrag(&dx, &dy, &channels) == MOUSEDRAGRESULT::CONTINUE)
	{
		if (dx == 0.0 && dy == 0.0)
			continue;
		mx -= dx;
		my -= dy;
		move(-dx, -dy);
		Redraw();
	}
	MouseDragEnd();
	// The last movement before the button goes up may not have been reported.
	BaseContainer state;
	if (GetInputState(BFM_INPUT_MOUSE, button, state))
	{
		Float x = state.GetFloat(BFM_INPUT_X), y = state.GetFloat(BFM_INPUT_Y);
		Global2Local(x, y);
		const Float ex = x - mx, ey = y - my;
		if ((ex != 0.0 || ey != 0.0) && Abs(ex) + Abs(ey) < 200.0)
		{
			mx = x;
			my = y;
			move(ex, ey);
			Redraw();
		}
	}
}

void Canvas::SetGhost(const NodeInfo* info, Float x, Float y)
{
	_ghost = info;
	_ghostPlace = ToWorld(x, y) - Vector2d(20.0, kHeader * 0.5);
	_markTarget = _markPort = NOTOK;
	if (info && info->category != NodeCategory::MATERIAL)
	{
		FindLink(ToWorld(x, y), NOTOK, _markTarget, _markPort);
		if (_markTarget != NOTOK && _dialog.GetGraph().nodes[_markTarget].ports[_markPort].info->type == NodePort::MATERIAL)
			_markTarget = _markPort = NOTOK;
	}
	Redraw();
}

void Canvas::DropGhost()
{
	const NodeInfo* info = _ghost;
	const Int32 target = _markTarget, port = _markPort;
	_ghost = nullptr;
	_markTarget = _markPort = NOTOK;
	if (!info)
		return;
	EditorGraph& graph = _dialog.GetGraph();
	const maxon::String targetId = target != NOTOK ? graph.nodes[target].id : maxon::String();
	_dialog.AddNode(*info, _ghostPlace);
	const Int32 node = _dialog.GetActive(), found = graph.Find(targetId);
	if (target != NOTOK && node != NOTOK && found != NOTOK)
		_dialog.Changed(graph.Insert(node, found, port));
}

void Canvas::DragNodes(Float mx, Float my, Bool insert)
{
	EditorGraph& graph = _dialog.GetGraph();
	iferr_scope_handler
	{
		return;
	};
	const maxon::BaseArray<Int32> selection = _dialog.GetSelection() iferr_return;
	if (selection.IsEmpty())
		return;
	maxon::BaseArray<Vector2d> starts;
	for (Int32 i : selection)
	{
		starts.Append(graph.nodes[i].position) iferr_return;
	}
	const Int32 active = selection[selection.GetCount() - 1];
	const Vector2d start = ToWorld(mx, my);
	Bool moved = false;
	Drag(BFM_INPUT_MOUSELEFT, mx, my, [&](Float dx, Float dy) {
		moved = true;
		Vector2d offset = ToWorld(mx, my) - start;
		const Vector2d origin = starts[starts.GetCount() - 1];
		_hasGuideX = _hasGuideY = false;
		if (_dialog.SnapsToGrid())
			offset = Vector2d(Floor((origin.x + offset.x) / 20.0 + 0.5) * 20.0, Floor((origin.y + offset.y) / 20.0 + 0.5) * 20.0) - origin;
		else if (_dialog.SnapsToNodes())
			for (const EditorNode& other : graph.nodes)
			{
				if (_dialog.IsSelected(other.id))
					continue;
				if (!_hasGuideX && Abs(other.position.x - origin.x - offset.x) < 5.0 / zoom)
				{
					offset.x = other.position.x - origin.x;
					_guideX = other.position.x;
					_hasGuideX = true;
				}
				if (!_hasGuideY && Abs(other.position.y - origin.y - offset.y) < 5.0 / zoom)
				{
					offset.y = other.position.y - origin.y;
					_guideY = other.position.y;
					_hasGuideY = true;
				}
			}
		for (Int k = 0; k < selection.GetCount(); ++k)
			graph.nodes[selection[k]].position = starts[k] + offset;
		_markTarget = _markPort = NOTOK;
		if (insert && selection.GetCount() == 1)
			FindLink(ToWorld(mx, my), active, _markTarget, _markPort);
	});
	_hasGuideX = _hasGuideY = false;
	const Int32 target = _markTarget, port = _markPort;
	_markTarget = _markPort = NOTOK;
	if (moved)
		graph.StoreLayout();
	if (target != NOTOK)
		_dialog.Changed(graph.Insert(active, target, port));
	Redraw();
}

// Pulls a wire out of an output (port is NOTOK) or an input.
void Canvas::DragWire(Int32 node, Int32 port, Float mx, Float my)
{
	EditorGraph& graph = _dialog.GetGraph();
	const Vector2d fixed = port == NOTOK ? GetOutput(graph.nodes[node]) : GetPortPosition(graph.nodes[node], port);
	_wiring = true;
	_wireFrom = _wireTo = fixed;
	const Float startX = mx, startY = my;
	Drag(BFM_INPUT_MOUSELEFT, mx, my, [&](Float, Float) {
		(port == NOTOK ? _wireTo : _wireFrom) = ToWorld(mx, my);
	});
	_wiring = false;
	Redraw();
	if (Abs(mx - startX) + Abs(my - startY) < 5.0)
		return;
	const Vector2d place = ToWorld(mx, my);
	const Hit hit = Find(place);
	if (port == NOTOK)
	{
		Int32 target = hit.node, input = hit.port;
		if (target != NOTOK && target != node)
		{
			// Dropped on the head: the first free input that fits.
			if (input == NOTOK)
				for (Int32 k = 0; k < graph.nodes[target].ports.GetCount() && input == NOTOK; ++k)
					if (graph.nodes[target].ports[k].source == NOTOK && graph.CanLink(node, target, k))
						input = k;
			if (input != NOTOK && graph.CanLink(node, target, input))
				_dialog.Changed(graph.Link(node, target, input));
			return;
		}
		if (target == node)
			return;
		const Bool material = graph.IsMaterial(node);
		const maxon::String source = graph.nodes[node].id;
		if (const NodeInfo* info = _dialog.AskForNode(material, false, true))
		{
			_dialog.AddNode(*info, place - Vector2d(0.0, kHeader));
			const Int32 added = _dialog.GetActive(), from = graph.Find(source), first = EditorGraph::FindInput(*info, material);
			if (added != NOTOK && from != NOTOK && first != NOTOK)
				_dialog.Changed(graph.Link(from, added, first));
		}
		return;
	}
	if (hit.node != NOTOK && hit.node != node)
	{
		if (graph.CanLink(hit.node, node, port))
			_dialog.Changed(graph.Link(hit.node, node, port));
		return;
	}
	if (hit.node == node)
		return;
	const maxon::String target = graph.nodes[node].id;
	const Bool material = graph.nodes[node].ports[port].info->type == NodePort::MATERIAL;
	if (const NodeInfo* info = _dialog.AskForNode(material, !material, false))
	{
		_dialog.AddNode(*info, place - Vector2d(kNodeWidth, kHeader * 0.5));
		const Int32 added = _dialog.GetActive(), to = graph.Find(target);
		if (added != NOTOK && to != NOTOK)
			_dialog.Changed(graph.Link(added, to, port));
	}
}

void Canvas::ShowMenu(const Hit& hit, const Vector2d& place)
{
	EditorGraph& graph = _dialog.GetGraph();
	constexpr Int32 kFirst = FIRST_POPUP_ID;
	Int32 count = 0;
	const NodeInfo* table = GetNodeTable(count);
	BaseContainer menu;
	if (hit.node == NOTOK)
	{
		BaseContainer groups[Int32(NodeCategory::OTHER)];
		for (Int32 c = 0; c < Int32(NodeCategory::OTHER); ++c)
			groups[c].SetString(1, GeLoadString(IDS_NE_MATERIALS + c));
		for (Int32 i = 0; i < count; ++i)
			groups[Int32(table[i].category)].SetString(kFirst + ID_CREATE + i, maxon::String(table[i].name));
		for (Int32 c = 0; c < Int32(NodeCategory::OTHER); ++c)
			menu.SetContainer(kFirst + c, groups[c]);
	}
	else
	{
		auto add = [&menu](Int32 id, Int32 name) { menu.SetString(FIRST_POPUP_ID + id, GeLoadString(name)); };
		add(ID_EDIT_DUPLICATE, IDS_NE_DUPLICATE);
		add(ID_EDIT_DELETE, IDS_NE_DELETE);
		add(ID_EDIT_DETACH, IDS_NE_DETACH);
		menu.SetString(0, ""_s);
		add(ID_VIEW_SUB_NODES, IDS_NE_SELECT_SUB);
		add(ID_VIEW_ARRANGE, IDS_NE_ARRANGE);
		add(ID_VIEW_MINIMIZE, IDS_NE_MINIMIZE);
		if (graph.IsMaterial(hit.node))
		{
			menu.SetString(0, ""_s);
			add(ID_NODE_APPLY, IDS_NE_APPLY);
			add(ID_NODE_SELECT_MATERIAL, IDS_NE_SELECT_MATERIAL);
			BaseContainer types;
			types.SetString(1, GeLoadString(IDS_NE_CHANGE_TYPE));
			for (Int32 i = 0; i < count; ++i)
				if (table[i].category == NodeCategory::MATERIAL && &table[i] != graph.nodes[hit.node].info && maxon::String(table[i].id) != "net.spektra.node.mixmaterial"_s)
					types.SetString(kFirst + ID_CHANGE_TYPE + i, maxon::String(table[i].name));
			menu.SetContainer(kFirst + 1, types);
		}
	}
	const Int32 choice = ShowPopupMenu(nullptr, MOUSEPOS, MOUSEPOS, menu) - kFirst;
	if (choice >= ID_CREATE && choice < ID_CREATE + count)
		_dialog.AddNode(table[choice - ID_CREATE], place);
	else if (choice > 0)
		_dialog.Run(choice);
}

Bool Canvas::InputEvent(const BaseContainer& msg)
{
	const Int32 channel = msg.GetInt32(BFM_INPUT_CHANNEL), qualifier = msg.GetInt32(BFM_INPUT_QUALIFIER);
	EditorGraph& graph = _dialog.GetGraph();
	if (msg.GetInt32(BFM_INPUT_DEVICE) == BFM_INPUT_KEYBOARD)
	{
		const maxon::String key = msg.GetString(BFM_INPUT_ASC).ToUpper();
		if (channel == KEY_DELETE || channel == KEY_BACKSPACE)
			_dialog.Run(ID_EDIT_DELETE);
		else if ((qualifier & QCTRL) && (channel == 'D' || channel == 'd'))
			_dialog.Run(ID_EDIT_DUPLICATE);
		else if ((qualifier & QCTRL) && (channel == 'A' || channel == 'a'))
			_dialog.Run(ID_EDIT_SELECT_ALL);
		else if (qualifier & QCTRL)
			return GeUserArea::InputEvent(msg);
		else if ((qualifier & QSHIFT) && key == "C"_s)
		{
			if (const NodeInfo* info = _dialog.AskForNode(false, false, false))
				_dialog.AddNode(*info, center - Vector2d(kNodeWidth * 0.5, 60.0));
		}
		else if (key == "H"_s)
			Frame(false);
		else if (key == "S"_s || key == "O"_s)
			Frame(true);
		else
			return GeUserArea::InputEvent(msg);
		return true;
	}
	if (msg.GetInt32(BFM_INPUT_DEVICE) != BFM_INPUT_MOUSE)
		return GeUserArea::InputEvent(msg);
	Float mx = msg.GetFloat(BFM_INPUT_X), my = msg.GetFloat(BFM_INPUT_Y);
	Global2Local(mx, my);
	const Vector2d place = ToWorld(mx, my);
	auto scale = [&](Float factor, Float x, Float y) {
		const Vector2d before = ToWorld(x, y);
		zoom = maxon::ClampValue(zoom * factor, 0.1, 3.0);
		center += before - ToWorld(x, y);
	};
	if (channel == BFM_INPUT_MOUSEWHEEL)
	{
		scale(msg.GetInt32(BFM_INPUT_VALUE) > 0 ? 1.15 : 1.0 / 1.15, mx, my);
		Redraw();
		return true;
	}
	if (channel == BFM_INPUT_MOUSEMIDDLE || (channel == BFM_INPUT_MOUSELEFT && (qualifier & QALT) && Find(place).node == NOTOK))
	{
		Drag(channel, mx, my, [&](Float dx, Float dy) { center -= Vector2d(dx, dy) * (1.0 / zoom); });
		return true;
	}
	if (channel == BFM_INPUT_MOUSERIGHT)
	{
		if (qualifier & QALT)
		{
			const Float x = mx, y = my;
			Drag(channel, mx, my, [&](Float dx, Float dy) { scale(Exp((dx - dy) * 0.006), x, y); });
			return true;
		}
		const Hit hit = Find(place);
		if (hit.node != NOTOK && !_dialog.IsSelected(graph.nodes[hit.node].id))
			_dialog.Select(hit.node, false);
		ShowMenu(hit, place);
		return true;
	}
	if (channel != BFM_INPUT_MOUSELEFT)
		return GeUserArea::InputEvent(msg);

	const Bool twice = msg.GetBool(BFM_INPUT_DOUBLECLICK);
	const Hit hit = Find(place);
	if (hit.node == NOTOK)
	{
		Int32 target, port;
		FindLink(place, NOTOK, target, port);
		if (twice && target != NOTOK)
		{
			_dialog.Changed(graph.Unlink(target, port));
			return true;
		}
		// A frame around nodes selects them; a click on the empty canvas selects nothing.
		if (!(qualifier & QSHIFT))
			_dialog.SelectNone();
		_marking = true;
		_markA = _markB = place;
		Drag(channel, mx, my, [&](Float, Float) { _markB = ToWorld(mx, my); });
		_marking = false;
		const Vector2d low(maxon::Min(_markA.x, _markB.x), maxon::Min(_markA.y, _markB.y)), high(maxon::Max(_markA.x, _markB.x), maxon::Max(_markA.y, _markB.y));
		if (high.x - low.x + high.y - low.y > 6.0)
			for (Int32 i = 0; i < graph.GetCount(); ++i)
			{
				const EditorNode& n = graph.nodes[i];
				if (n.position.x < high.x && n.position.x + kNodeWidth > low.x && n.position.y < high.y && n.position.y + GetHeightOf(n) > low.y)
					_dialog.Select(i, true);
			}
		Redraw();
		return true;
	}
	EditorNode& node = graph.nodes[hit.node];
	if (hit.triangle || (twice && hit.header && !hit.output))
	{
		node.folded = !node.folded;
		graph.StoreLayout();
		Redraw();
		return true;
	}
	if (hit.output)
	{
		DragWire(hit.node, NOTOK, mx, my);
		return true;
	}
	if (hit.input)
	{
		// A linked input gives its wire away: it can be put on another input or dropped.
		const Int32 source = node.ports[hit.port].source;
		if (source == NOTOK)
			DragWire(hit.node, hit.port, mx, my);
		else
		{
			const maxon::String from = graph.nodes[source].id;
			_dialog.Changed(graph.Unlink(hit.node, hit.port));
			const Int32 found = graph.Find(from);
			if (found != NOTOK)
				DragWire(found, NOTOK, mx, my);
		}
		return true;
	}
	if (hit.group != NOTOK)
	{
		node.toggled ^= 1u << hit.group;
		graph.StoreLayout();
		Redraw();
		return true;
	}
	if (hit.port != NOTOK && node.ports[hit.port].info->type == NodePort::FLAG && place.x > node.position.x + kNodeWidth - 26.0)
	{
		_dialog.Changed(graph.SetValue(hit.node, hit.port, Vector(node.ports[hit.port].value.x > 0.5 ? 0.0 : 1.0), true));
		return true;
	}
	if (qualifier & QSHIFT)
	{
		_dialog.Select(hit.node, true, true);
		return true;
	}
	if (!_dialog.IsSelected(node.id))
		_dialog.Select(hit.node, false);
	else
		_dialog.Select(hit.node, true);         // becomes the active one
	DragNodes(mx, my, (qualifier & QALT) != 0);
	return true;
}

void Thumbnail::DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg)
{
	OffScreenOn();
	DrawSetPen(GetGuiWorldColor(COLOR_BG));
	DrawRectangle(0, 0, GetWidth(), GetHeight());
	const Int32 node = _dialog.GetActive();
	if (node == NOTOK)
		return;
	if (BaseBitmap* bitmap = _dialog.GetPreview(_dialog.GetGraph().nodes[node]))
		DrawBitmap(bitmap, 0, 0, kThumbPixels, kThumbPixels, 0, 0, bitmap->GetBw(), bitmap->GetBh(), BMP_NORMAL);
}

void Tabs::DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg)
{
	OffScreenOn();
	DrawSetFont(FONT_STANDARD);
	DrawSetPen(GetGuiWorldColor(COLOR_BG));
	DrawRectangle(0, 0, GetWidth(), GetHeight());
	Arrange(GetWidth());
	for (const Tab& tab : tabs)
	{
		const Bool active = tab.group == _dialog.GetTab();
		DrawSetPen(active ? Vector(0.22, 0.42, 0.75) : Vector(0.29));
		DrawRectangle(tab.x, tab.y, tab.x + tab.width - 1, tab.y + kHeight - 1);
		DrawSetTextCol(active ? Vector(1.0) : Vector(0.8), COLOR_TRANS);
		DrawText(tab.name, tab.x + tab.width / 2, tab.y + kHeight / 2, DRAWTEXT_HALIGN_CENTER | DRAWTEXT_VALIGN_CENTER);
	}
}

Bool Tabs::InputEvent(const BaseContainer& msg)
{
	if (msg.GetInt32(BFM_INPUT_DEVICE) != BFM_INPUT_MOUSE || msg.GetInt32(BFM_INPUT_CHANNEL) != BFM_INPUT_MOUSELEFT)
		return GeUserArea::InputEvent(msg);
	Int32 x = msg.GetInt32(BFM_INPUT_X), y = msg.GetInt32(BFM_INPUT_Y);
	Global2Local(&x, &y);
	for (const Tab& tab : tabs)
		if (x >= tab.x && x < tab.x + tab.width && y >= tab.y && y < tab.y + kHeight)
		{
			// Builds the settings anew, and with them this list.
			_dialog.SetTab(tab.group);
			break;
		}
	return true;
}

// ---- Dialog: layout ----------------------------------------------------------------------------

void EditorDialog::BuildMenu()
{
	auto add = [this](Int32 id, Int32 name) { MenuAddString(id, GeLoadString(name)); };
	MenuFlushAll();
	MenuSubBegin(GeLoadString(IDS_NE_EDIT));
	add(ID_GET_ACTIVE, IDS_NE_GET_ACTIVE);
	add(ID_EDIT_AUTO_LOAD, IDS_NE_AUTO_LOAD);
	MenuAddSeparator();
	add(ID_EDIT_PREVIEWS, IDS_NE_PREVIEWS);
	add(ID_EDIT_PREVIEW_ON_DRAG, IDS_NE_PREVIEW_ON_DRAG);
	add(ID_EDIT_CONTROLS, IDS_NE_CONTROLS);
	MenuSubBegin(GeLoadString(IDS_NE_SNAP));
	add(ID_EDIT_SNAP_GRID, IDS_NE_SNAP_GRID);
	add(ID_EDIT_SNAP_NODES, IDS_NE_SNAP_NODES);
	MenuSubEnd();
	MenuAddSeparator();
	add(ID_EDIT_DUPLICATE, IDS_NE_DUPLICATE);
	add(ID_EDIT_DELETE, IDS_NE_DELETE);
	add(ID_EDIT_DETACH, IDS_NE_DETACH);
	add(ID_EDIT_SELECT_ALL, IDS_NE_SELECT_ALL);
	MenuSubEnd();

	MenuSubBegin(GeLoadString(IDS_NE_CREATE));
	Int32 count = 0;
	const NodeInfo* table = GetNodeTable(count);
	for (Int32 c = 0; c < Int32(NodeCategory::OTHER); ++c)
	{
		MenuSubBegin(GeLoadString(IDS_NE_MATERIALS + c));
		for (Int32 i = 0; i < count; ++i)
			if (Int32(table[i].category) == c)
				MenuAddString(ID_CREATE + i, maxon::String(table[i].name));
		MenuSubEnd();
	}
	MenuSubEnd();

	MenuSubBegin(GeLoadString(IDS_NE_VIEW));
	add(ID_VIEW_SUB_NODES, IDS_NE_SELECT_SUB);
	add(ID_VIEW_ARRANGE, IDS_NE_ARRANGE);
	add(ID_VIEW_MINIMIZE, IDS_NE_MINIMIZE);
	add(ID_VIEW_FRAME_ALL, IDS_NE_FRAME_ALL);
	add(ID_VIEW_FRAME_SELECTED, IDS_NE_FRAME_SELECTED);
	add(ID_VIEW_ZOOM_100, IDS_NE_ZOOM_100);
	MenuSubEnd();
	MenuFinished();
}

void EditorDialog::UpdateMenu()
{
	MenuInitString(ID_EDIT_AUTO_LOAD, true, _autoLoad);
	MenuInitString(ID_EDIT_PREVIEWS, true, _showPreviews);
	MenuInitString(ID_EDIT_PREVIEW_ON_DRAG, true, _previewOnDrag);
	MenuInitString(ID_EDIT_CONTROLS, true, _showControls);
	MenuInitString(ID_EDIT_SNAP_GRID, true, _snapGrid);
	MenuInitString(ID_EDIT_SNAP_NODES, true, _snapNodes);
}

Bool EditorDialog::CreateLayout()
{
	SetTitle(GeLoadString(IDS_NE_TITLE));
	BuildMenu();
	GroupBegin(0, BFH_SCALEFIT | BFV_TOP, 0, 1, ""_s, 0);
	GroupBorderSpace(6, 3, 6, 3);
	GroupSpace(8, 0);
	AddStaticText(0, BFH_LEFT | BFV_CENTER, 0, 0, GeLoadString(IDS_NE_SEARCH), BORDER_NONE);
	AddEditText(ID_SEARCH, BFH_LEFT | BFV_CENTER, 110);
	AddButton(ID_GET_ACTIVE, BFH_LEFT | BFV_CENTER, 0, 0, GeLoadString(IDS_NE_GET_ACTIVE));
	AddStaticText(ID_MATERIAL_NAME, BFH_SCALEFIT | BFV_CENTER, 0, 0, ""_s, BORDER_NONE);
	GroupEnd();

	GroupBegin(ID_MAIN, BFH_SCALEFIT | BFV_SCALEFIT, 3, 1, ""_s, 0);
	GroupSpace(2, 0);
	AddUserArea(ID_PALETTE, BFH_LEFT | BFV_SCALEFIT, 158, 200);
	AttachUserArea(_palette, ID_PALETTE);
	AddUserArea(ID_CANVAS, BFH_SCALEFIT | BFV_SCALEFIT, 0, 0);
	AttachUserArea(_canvas, ID_CANVAS, USERAREAFLAGS::TABSTOP | USERAREAFLAGS::HANDLEFOCUS | USERAREAFLAGS::COREMESSAGE);
	GroupBegin(ID_SETTINGS_GROUP, BFH_RIGHT | BFV_SCALEFIT, 1, 0, ""_s, 0, kSettingsWidth);
	ScrollGroupBegin(ID_SETTINGS_SCROLL, BFH_SCALEFIT | BFV_SCALEFIT, SCROLLGROUP_VERT | SCROLLGROUP_AUTOVERT, kSettingsWidth, 200);
	GroupBegin(ID_PARAMETERS, BFH_SCALEFIT | BFV_TOP, 1, 0, ""_s, 0);
	GroupEnd();
	GroupEnd();
	GroupEnd();
	GroupEnd();
	return true;
}

Bool EditorDialog::InitValues()
{
	UpdateMenu();
	HideElement(ID_SETTINGS_GROUP, !_showControls);
	_previews.Start(THREADMODE::ASYNC, THREADPRIORITYEX::BELOW);
	_stamp = 0;
	_settingsInfo = nullptr;
	_settingsShape = 0;
	_settingsNode = maxon::String();
	Reload();
	SetTimer(30);
	return true;
}

// ---- Dialog: selection and graph ---------------------------------------------------------------

Bool EditorDialog::IsSelected(const maxon::String& id) const
{
	for (const maxon::String& s : _selection)
		if (s == id)
			return true;
	return false;
}

maxon::Result<maxon::BaseArray<Int32>> EditorDialog::GetSelection() const
{
	iferr_scope;
	maxon::BaseArray<Int32> result;
	for (const maxon::String& id : _selection)
	{
		const Int32 node = _graph.Find(id);
		if (node != NOTOK)
		{
			result.Append(node) iferr_return;
		}
	}
	return result;
}

void EditorDialog::Select(Int32 node, Bool add, Bool toggle)
{
	iferr_scope_handler
	{
		return;
	};
	const maxon::String id = _graph.nodes[node].id;
	if (!add)
		_selection.Flush();
	for (Int i = 0; i < _selection.GetCount(); ++i)
		if (_selection[i] == id)
		{
			_selection.Erase(i) iferr_return;
			if (toggle)
			{
				BuildSettings();
				_canvas.Redraw();
				return;
			}
			break;
		}
	_selection.Append(id) iferr_return;
	BuildSettings();
	_canvas.Redraw();
}

void EditorDialog::SelectNone()
{
	_selection.Flush();
	BuildSettings();
	_canvas.Redraw();
}

void EditorDialog::Reload()
{
	BaseDocument* doc = GetActiveDocument();
	BaseMaterial* shown = _graph.GetMaterial(doc);
	BaseMaterial* wanted = _autoLoad || !shown ? doc->GetActiveMaterial() : shown;
	if (!wanted)
		wanted = shown;
	const UInt64 stamp = wanted ? Combine(GetNodeStamp(wanted), HashBytes(&wanted, SIZEOF(wanted))) : 1;
	if (stamp == _stamp)
		return;
	const Bool other = wanted != shown || !_graph.IsLoaded();
	_stamp = stamp;
	iferr (_graph.Load(wanted, doc))
		GePrint(FormatString("Octa: @", err));
	SetString(ID_MATERIAL_NAME, wanted ? wanted->GetName() : maxon::String());
	PlaceNodes(false);
	if (other)
	{
		_selection.Flush();
		_fresh = true;
		const Int32 end = _graph.GetEnd();
		if (end != NOTOK)
		{
			iferr (_selection.Append(_graph.nodes[end].id))
				return;
		}
	}
	_stale = true;
	_lastChange = other ? 0.0 : GeGetMilliSeconds();
	BuildSettings();
	_canvas.Redraw();
}

void EditorDialog::Changed(const maxon::Result<void>& result)
{
	iferr (result)
		GePrint(FormatString("Octa: @", err));
	// The graph was read again already.
	BaseMaterial* material = _graph.GetMaterial(GetActiveDocument());
	_stamp = material ? Combine(GetNodeStamp(material), HashBytes(&material, SIZEOF(material))) : 0;
	PlaceNodes(false);
	_graph.StoreLayout();
	_stale = true;
	_lastChange = GeGetMilliSeconds();
	BuildSettings();
	_canvas.Redraw();
}

void EditorDialog::AddNode(const NodeInfo& info, const Vector2d& place)
{
	maxon::String id;
	Changed(_graph.Add(info, place, id));
	const Int32 node = _graph.Find(id);
	if (node != NOTOK)
		Select(node, false);
}

// Columns from right to left by the distance to the material, without overlaps.
void EditorDialog::PlaceNodes(Bool all)
{
	const Int32 count = _graph.GetCount();
	Bool missing = all;
	for (const EditorNode& n : _graph.nodes)
		missing |= !n.placed;
	if (!missing || count == 0)
		return;
	iferr_scope_handler
	{
		return;
	};
	maxon::BaseArray<Int32> depth;
	depth.Resize(count) iferr_return;
	for (Int32 pass = 0; pass < count; ++pass)
	{
		Bool moved = false;
		for (Int32 i = 0; i < count; ++i)
			for (const EditorPort& p : _graph.nodes[i].ports)
				if (p.source != NOTOK && depth[p.source] < depth[i] + 1 && depth[i] < 60)
				{
					depth[p.source] = depth[i] + 1;
					moved = true;
				}
		if (!moved)
			break;
	}
	maxon::BaseArray<Float> next;
	next.Resize(64) iferr_return;
	for (Int32 column = 0; column < 62; ++column)
	{
		// In the order of the inputs that use them.
		maxon::BaseArray<Int32> order;
		if (column == 0)
		{
			for (Int32 i = 0; i < count; ++i)
				if (depth[i] == 0)
				{
					order.Append(i) iferr_return;
				}
		}
		else
			for (Int32 i = 0; i < count; ++i)
				for (const EditorPort& p : _graph.nodes[i].ports)
				{
					if (p.source == NOTOK || depth[p.source] != column)
						continue;
					Bool known = false;
					for (Int32 o : order)
						known |= o == p.source;
					if (!known)
					{
						order.Append(p.source) iferr_return;
					}
				}
		if (order.IsEmpty())
			break;
		for (Int32 i : order)
		{
			EditorNode& n = _graph.nodes[i];
			const Float height = _canvas.GetHeightOf(n);
			if (all || !n.placed)
				n.position = Vector2d(-column * (kNodeWidth + 60.0), next[column]);
			n.placed = true;
			next[column] = maxon::Max(next[column], n.position.y + height + 24.0);
		}
	}
	_graph.StoreLayout();
}

void EditorDialog::RequestPreviews()
{
	if (!_showPreviews || !_graph.IsLoaded())
		return;
	BaseDocument* doc = GetActiveDocument();
	ColorSpace colors;
	colors.Init(doc);
	auto request = [&](const EditorNode& n) -> maxon::Result<void> {
		iferr_scope;
		auto subject = NewObj(PreviewSubject) iferr_return;
		subject->Read(n.node, doc, colors) iferr_return;
		const UInt64 key = Combine(subject->GetHash(), UInt64(subject->IsMaterial()));
		_keys.Insert(n.id, key) iferr_return;
		if (!_previews.Has(key))
			_previews.Request(key, std::move(subject));
		return maxon::OK;
	};
	for (const EditorNode& n : _graph.nodes)
		if (n.info)
		{
			iferr (request(n))
				GePrint(FormatString("Octa: preview: @", err));
		}
}

void EditorDialog::Timer(const BaseContainer& msg)
{
	Reload();
	if (_fresh && _canvas.GetWidth() > 50)
	{
		_fresh = false;
		_canvas.Frame(false);
	}
	// While a slider moves, the previews wait unless they are asked for.
	if (_stale && (_previewOnDrag || GeGetMilliSeconds() - _lastChange > 200.0))
	{
		_stale = false;
		RequestPreviews();
		_canvas.Redraw();
		_thumbnail.Redraw();
	}
	const Int32 finished = _previews.finished.LoadAcquire();
	if (finished != _shownPreviews)
	{
		_shownPreviews = finished;
		_canvas.Redraw();
		_thumbnail.Redraw();
	}
}

const NodeInfo* EditorDialog::AskForNode(Bool onlyMaterials, Bool onlyTextures, Bool needsInput)
{
	Int32 count = 0;
	const NodeInfo* table = GetNodeTable(count);
	BaseContainer menu;
	for (Int32 i = 0; i < count; ++i)
	{
		const Bool material = table[i].category == NodeCategory::MATERIAL;
		if ((needsInput && EditorGraph::FindInput(table[i], onlyMaterials) == NOTOK) || (onlyTextures && material) || (onlyMaterials && !material))
			continue;
		menu.SetString(FIRST_POPUP_ID + 1 + i, maxon::String(table[i].name));
	}
	const Int32 choice = ShowPopupMenu(nullptr, MOUSEPOS, MOUSEPOS, menu) - FIRST_POPUP_ID - 1;
	return choice >= 0 && choice < count ? &table[choice] : nullptr;
}

// ---- Dialog: settings of the node --------------------------------------------------------------

void EditorDialog::BuildSettings()
{
	const Int32 active = GetActive();
	const EditorNode* node = active != NOTOK ? &_graph.nodes[active] : nullptr;
	const NodeInfo* info = node ? node->info : nullptr;
	const maxon::String id = node ? node->id : maxon::String();
	if (info != _settingsInfo)
		_settingsTab = nullptr;
	// A linked port shows its source instead of a value, so links decide about the elements.
	UInt64 shape = HashBytes(&_settingsTab, SIZEOF(_settingsTab), HashBytes(&info, SIZEOF(info)));
	if (node)
		for (const EditorPort& p : node->ports)
			shape = Combine(shape, Combine(UInt64(p.source != NOTOK), HashBytes(&p.high, SIZEOF(p.high), UInt64(p.label.GetHashCode()) + (p.hidden ? 1 : 0))));
	if (shape == _settingsShape && id == _settingsNode)
	{
		UpdateSettings();
		return;
	}
	_settingsInfo = info;
	_settingsNode = id;
	_settingsShape = shape;
	LayoutFlushGroup(ID_PARAMETERS);
	AddUserArea(ID_THUMBNAIL, BFH_LEFT, 0, 0);
	AttachUserArea(_thumbnail, ID_THUMBNAIL);
	if (info)
	{
		AddEditText(ID_NODE_NAME, BFH_SCALEFIT);
		// One tab for each group, as the parameters of a material are many.
		_tabs.tabs.Flush();
		if (info->category == NodeCategory::MATERIAL)
		{
			iferr_scope_handler
			{
				return;
			};
			Tabs::Tab& basic = _tabs.tabs.Append() iferr_return;
			basic.name = GeLoadString(IDS_NE_BASIC);
			const Char* group = nullptr;
			for (const EditorPort& p : node->ports)
				if (p.info->group != group)
				{
					group = p.info->group;
					if (!group)
						continue;
					Tabs::Tab& tab = _tabs.tabs.Append() iferr_return;
					tab.group = group;
					tab.name = maxon::String(group);
				}
			if (_tabs.tabs.GetCount() > 1)
			{
				AddUserArea(ID_TABS, BFH_SCALEFIT, 300, 0);
				AttachUserArea(_tabs, ID_TABS);
			}
		}
		GroupBegin(0, BFH_SCALEFIT, 2, 0, ""_s, 0);
		GroupSpace(8, 4);
		for (Int32 i = 0; i < node->ports.GetCount(); ++i)
		{
			const EditorPort& p = node->ports[i];
			if (p.hidden || (info->category == NodeCategory::MATERIAL && p.info->group != _settingsTab))
				continue;
			const Int32 gadget = ID_PORT + i * 4;
			AddStaticText(gadget + 1, BFH_LEFT, 128, 0, p.GetName(), BORDER_NONE);
			if (p.source != NOTOK || p.info->type == NodePort::MATERIAL)
			{
				AddButton(gadget + 2, BFH_SCALEFIT, 0, 0, p.source != NOTOK ? _graph.nodes[p.source].name : GeLoadString(IDS_NE_NOT_LINKED));
				Enable(gadget + 2, p.source != NOTOK);
				continue;
			}
			switch (p.info->type)
			{
				case NodePort::COLOR: AddColorField(gadget, BFH_SCALEFIT, 150, 14, DR_COLORFIELD_NO_BRIGHTNESS); break;
				case NodePort::NUMBER:
					if (p.high > p.low || (p.info->high < 1e6 && p.info->low > -1e6))
						AddEditSlider(gadget, BFH_SCALEFIT, 60);
					else
						AddEditNumberArrows(gadget, BFH_LEFT, 90);
					break;
				case NodePort::INTEGER: AddEditNumberArrows(gadget, BFH_LEFT, 90); break;
				case NodePort::FLAG: AddCheckbox(gadget, BFH_LEFT, 0, 0, ""_s); break;
				case NodePort::CHOICE:
					AddComboBox(gadget, BFH_SCALEFIT, 120);
					for (Int32 k = 0; k < p.info->optionCount; ++k)
						AddChild(gadget, k, maxon::String(p.info->options[k].name));
					break;
				case NodePort::FILE: AddCustomGui<FilenameCustomGui>(gadget, ""_s, BFH_SCALEFIT, 150, 14, BaseContainer()); break;
				case NodePort::TEXT: AddButton(gadget, BFH_SCALEFIT, 0, 0, GeLoadString(IDS_NE_EDIT_CODE)); break;
				default: break;
			}
		}
		GroupEnd();
	}
	LayoutChanged(ID_PARAMETERS);
	UpdateSettings();
	_thumbnail.Redraw();
}

void EditorDialog::UpdateSettings()
{
	const Int32 active = GetActive();
	if (active == NOTOK || !_settingsInfo)
		return;
	const EditorNode& node = _graph.nodes[active];
	SetString(ID_NODE_NAME, node.name);
	for (Int32 i = 0; i < node.ports.GetCount(); ++i)
	{
		const EditorPort& p = node.ports[i];
		if (p.hidden || (_settingsInfo->category == NodeCategory::MATERIAL && p.info->group != _settingsTab))
			continue;
		const Int32 gadget = ID_PORT + i * 4;
		const Bool linked = p.source != NOTOK || p.info->type == NodePort::MATERIAL;
		if (linked)
		{
			SetString(gadget + 2, p.source != NOTOK ? _graph.nodes[p.source].name : GeLoadString(IDS_NE_NOT_LINKED));
			Enable(gadget + 2, p.source != NOTOK);
			continue;
		}
		switch (p.info->type)
		{
			case NodePort::COLOR: SetColorField(gadget, p.value, 1.0, 1.0, DR_COLORFIELD_NO_BRIGHTNESS); break;
			case NodePort::NUMBER:
				if (p.high > p.low)
					SetFloat(gadget, p.value.x, p.low, p.high, (p.high - p.low) * 0.01);
				else
					SetFloat(gadget, p.value.x, p.info->low < -1e6 ? GUI_MINRANGE : p.info->low, p.info->high > 1e6 ? GUI_MAXRANGE : p.info->high, p.info->step);
				break;
			case NodePort::INTEGER: SetInt32(gadget, Int32(p.value.x), Int32(maxon::Max(p.info->low, -1e6)), Int32(maxon::Min(p.info->high, 1e6))); break;
			case NodePort::FLAG: SetBool(gadget, p.value.x > 0.5); break;
			case NodePort::CHOICE: SetInt32(gadget, p.option); break;
			case NodePort::FILE:
				if (FilenameCustomGui* gui = static_cast<FilenameCustomGui*>(FindCustomGui(gadget, CUSTOMGUI_FILENAME)))
					gui->SetData(TriState<GeData>(GeData(Filename(p.file))));
				break;
			default: break;
		}
	}
}

Bool EditorDialog::SettingsCommand(Int32 id, const BaseContainer& msg)
{
	const Int32 active = GetActive();
	if (active == NOTOK)
		return true;
	if (id == ID_NODE_NAME)
	{
		maxon::String name;
		GetString(id, name);
		if (name != _graph.nodes[active].name)
			Changed(_graph.Rename(active, name));
		return true;
	}
	const Int32 port = (id - ID_PORT) / 4, part = (id - ID_PORT) % 4;
	if (port < 0 || port >= _graph.nodes[active].ports.GetCount())
		return true;
	const EditorPort& p = _graph.nodes[active].ports[port];
	if (part == 2)
	{
		if (p.source != NOTOK)
			Select(p.source, false);
		return true;
	}
	// One undo step for a whole drag of a slider or in a colour field.
	const Bool dragging = msg.GetBool(BFM_ACTION_INDRAG), first = !_scrubbing;
	_scrubbing = dragging;
	switch (p.info->type)
	{
		case NodePort::COLOR:
		{
			Vector color;
			Float brightness = 1.0;
			GetColorField(id, color, brightness);
			Changed(_graph.SetValue(active, port, color, first));
			break;
		}
		case NodePort::NUMBER:
		{
			Float value = 0.0;
			GetFloat(id, value);
			Changed(_graph.SetValue(active, port, Vector(value), first));
			break;
		}
		case NodePort::INTEGER:
		{
			Int32 value = 0;
			GetInt32(id, value);
			Changed(_graph.SetValue(active, port, Vector(Float(value)), first));
			break;
		}
		case NodePort::FLAG:
		{
			Bool value = false;
			GetBool(id, value);
			Changed(_graph.SetValue(active, port, Vector(value ? 1.0 : 0.0), true));
			break;
		}
		case NodePort::CHOICE:
		{
			Int32 value = 0;
			GetInt32(id, value);
			Changed(_graph.SetOption(active, port, value));
			break;
		}
		case NodePort::FILE:
			if (FilenameCustomGui* gui = static_cast<FilenameCustomGui*>(FindCustomGui(id, CUSTOMGUI_FILENAME)))
				Changed(_graph.SetFile(active, port, gui->GetData().GetValue().GetFilename()));
			break;
		case NodePort::TEXT:
		{
			const maxon::String node = _graph.nodes[active].id;
			OpenCodeEditor(_graph.nodes[active].name, p.file, [this, node](const maxon::String& code, maxon::String& message) -> Bool
				{
					// The node may be gone, or another material be active.
					const Int32 index = _graph.Find(node);
					const EditorPort* target = index != NOTOK ? _graph.nodes[index].Find("code") : nullptr;
					if (!target)
					{
						message = GeLoadString(IDS_NE_CODE_GONE);
						return false;
					}
					Changed(_graph.SetCode(index, Int32(target - _graph.nodes[index].ports.GetFirst()), code));
					return true;
				});
			break;
		}
		default: break;
	}
	return true;
}

// ---- Dialog: commands --------------------------------------------------------------------------

void EditorDialog::Run(Int32 command)
{
	iferr_scope_handler
	{
		GePrint(FormatString("Octa: @", err));
		return;
	};
	Int32 count = 0;
	const NodeInfo* table = GetNodeTable(count);
	if (command >= ID_CREATE && command < ID_CREATE + count)
	{
		AddNode(table[command - ID_CREATE], _canvas.center - Vector2d(kNodeWidth * 0.5, 60.0));
		return;
	}
	const maxon::BaseArray<Int32> selection = GetSelection() iferr_return;
	const Int32 active = GetActive();
	if (command >= ID_CHANGE_TYPE && command < ID_CHANGE_TYPE + count)
	{
		if (active != NOTOK && _graph.IsMaterial(active))
		{
			const Vector2d place = _graph.nodes[active].position;
			Changed(_graph.ChangeType(active, table[command - ID_CHANGE_TYPE]));
			for (Int32 i = 0; i < _graph.GetCount(); ++i)
				if (_graph.nodes[i].position == place && _graph.IsMaterial(i))
					Select(i, false);
		}
		return;
	}
	switch (command)
	{
		case ID_GET_ACTIVE:
		{
			const Bool automatic = _autoLoad;
			_autoLoad = true;
			_stamp = 0;
			Reload();
			_autoLoad = automatic;
			break;
		}
		case ID_EDIT_AUTO_LOAD: _autoLoad = !_autoLoad; break;
		case ID_EDIT_PREVIEWS:
			_showPreviews = !_showPreviews;
			_stale = true;
			break;
		case ID_EDIT_PREVIEW_ON_DRAG: _previewOnDrag = !_previewOnDrag; break;
		case ID_EDIT_CONTROLS:
			_showControls = !_showControls;
			HideElement(ID_SETTINGS_GROUP, !_showControls);
			LayoutChanged(ID_MAIN);
			break;
		case ID_EDIT_SNAP_GRID: _snapGrid = !_snapGrid; break;
		case ID_EDIT_SNAP_NODES: _snapNodes = !_snapNodes; break;
		case ID_EDIT_DELETE:
			if (!selection.IsEmpty())
				Changed(_graph.Remove(selection));
			break;
		case ID_EDIT_DUPLICATE:
		{
			if (selection.IsEmpty())
				break;
			maxon::BaseArray<maxon::String> ids;
			Changed(_graph.Duplicate(selection, ids));
			_selection = std::move(ids);
			BuildSettings();
			break;
		}
		case ID_EDIT_DETACH:
			if (active != NOTOK)
				Changed(_graph.Detach(active));
			break;
		case ID_EDIT_SELECT_ALL:
			for (Int32 i = 0; i < _graph.GetCount(); ++i)
				Select(i, true);
			break;
		case ID_VIEW_SUB_NODES:
		{
			maxon::BaseArray<Int32> open;
			open.CopyFrom(selection) iferr_return;
			while (!open.IsEmpty())
			{
				const Int32 node = open[open.GetCount() - 1];
				open.Pop();
				for (const EditorPort& p : _graph.nodes[node].ports)
					if (p.source != NOTOK && !IsSelected(_graph.nodes[p.source].id))
					{
						_selection.Insert(0, _graph.nodes[p.source].id) iferr_return;
						open.Append(p.source) iferr_return;
					}
			}
			break;
		}
		case ID_VIEW_ARRANGE:
			PlaceNodes(true);
			_canvas.Frame(false);
			break;
		case ID_VIEW_MINIMIZE:
			for (Int32 i : selection)
				_graph.nodes[i].folded = !_graph.nodes[i].folded;
			_graph.StoreLayout();
			break;
		case ID_VIEW_FRAME_ALL: _canvas.Frame(false); break;
		case ID_VIEW_FRAME_SELECTED: _canvas.Frame(true); break;
		case ID_VIEW_ZOOM_100: _canvas.zoom = 1.0; break;
		case ID_NODE_SELECT_MATERIAL:
			if (BaseMaterial* material = _graph.GetMaterial(GetActiveDocument()))
			{
				GetActiveDocument()->SetActiveMaterial(material);
				EventAdd();
			}
			break;
		case ID_NODE_APPLY:
		{
			BaseDocument* doc = GetActiveDocument();
			BaseMaterial* material = _graph.GetMaterial(doc);
			AutoAlloc<AtomArray> objects;
			if (!material || !objects)
				break;
			StopAllThreads();
			doc->GetActiveObjects(*objects, GETACTIVEOBJECTFLAGS::NONE);
			doc->StartUndo();
			for (Int32 i = 0; i < objects->GetCount(); ++i)
			{
				BaseObject* op = static_cast<BaseObject*>(objects->GetIndex(i));
				if (TextureTag* tag = static_cast<TextureTag*>(op->MakeTag(Ttexture)))
				{
					tag->SetParameter(CreateDescID(DescLevel(TEXTURETAG_PROJECTION)), GeData(Int32(TEXTURETAG_PROJECTION_UVW)), DESCFLAGS_SET::NONE);
					tag->SetMaterial(material);
					doc->AddUndo(UNDOTYPE::NEWOBJ, tag);
				}
			}
			doc->EndUndo();
			EventAdd();
			break;
		}
		default: break;
	}
	UpdateMenu();
	_canvas.Redraw();
}

Bool EditorDialog::Command(Int32 id, const BaseContainer& msg)
{
	if (id == ID_SEARCH)
	{
		maxon::String text;
		GetString(id, text);
		_palette.SetFilter(text);
		return true;
	}
	if (id == ID_NODE_NAME || id >= ID_PORT)
		return SettingsCommand(id, msg);
	Run(id);
	return true;
}

Bool EditorDialog::CoreMessage(Int32 id, const BaseContainer& msg)
{
	if (id == EVMSG_CHANGE)
		Reload();
	else if (id == ID_SPEKTRA_MESSAGES)
		Execute(Request(Int32(UInt(msg.GetVoid(BFM_CORE_PAR1)))), Int32(UInt32(UInt(msg.GetVoid(BFM_CORE_PAR2)))));
	return GeDialog::CoreMessage(id, msg);
}

void EditorDialog::Execute(Request request, Int32 value)
{
	Int32 count = 0;
	const NodeInfo* table = GetNodeTable(count);
	const Int32 a = value & 255, b = (value >> 8) & 255, c = (value >> 16) & 255;
	const Int32 nodes = _graph.GetCount();
	switch (request)
	{
		case Request::ADD:
			if (a < count)
				AddNode(table[a], Vector2d(Float((value >> 8) & 4095) * 10.0 - 20480.0, Float((value >> 20) & 4095) * 10.0 - 20480.0));
			break;
		case Request::LINK:
			if (a < nodes && b < nodes)
				Changed(_graph.Link(a, b, c));
			break;
		case Request::UNLINK:
			if (b < nodes && c < _graph.nodes[b].ports.GetCount())
				Changed(_graph.Unlink(b, c));
			break;
		case Request::SELECT:
			if (a < nodes)
				Select(a, false);
			break;
		case Request::REMOVE: Run(ID_EDIT_DELETE); break;
		case Request::DUPLICATE: Run(ID_EDIT_DUPLICATE); break;
		case Request::DETACH: Run(ID_EDIT_DETACH); break;
		case Request::CHANGE_TYPE:
			if (a < nodes && b < count)
			{
				Select(a, false);
				Run(ID_CHANGE_TYPE + b);
			}
			break;
		case Request::INSERT:
			if (a < nodes && b < nodes && c < _graph.nodes[b].ports.GetCount())
				Changed(_graph.Insert(a, b, c));
			break;
		case Request::ARRANGE: Run(ID_VIEW_ARRANGE); break;
		case Request::FOLD:
			if (a < nodes)
			{
				Select(a, false);
				Run(ID_VIEW_MINIMIZE);
			}
			break;
		case Request::SET:
			if (a < nodes && b < _graph.nodes[a].ports.GetCount())
				Changed(_graph.SetValue(a, b, Vector(Float((value >> 16) & 32767) * 0.01), true));
			break;
		case Request::PUBLISH: Publish(); break;
		default: break;
	}
}

// The list as the tests see it: a container for each node.
void EditorDialog::Publish()
{
	BaseContainer list;
	list.SetInt32(1, _graph.GetCount());
	list.SetInt32(2, GetActive());
	list.SetInt32(3, Int32(_selection.GetCount()));
	list.SetInt32(4, _previews.finished.LoadAcquire());
	list.SetFloat(5, _canvas.drawTime);
	list.SetInt32(6, _canvas.GetWidth());
	for (Int32 i = 0; i < _graph.GetCount(); ++i)
	{
		const EditorNode& n = _graph.nodes[i];
		BaseContainer entry;
		entry.SetString(1, n.info ? maxon::String(n.info->id) : maxon::String());
		entry.SetString(2, n.name);
		entry.SetFloat(3, n.position.x);
		entry.SetFloat(4, n.position.y);
		entry.SetFloat(5, _canvas.GetHeightOf(n));
		entry.SetBool(6, n.folded);
		const Vector2d s = _canvas.ToScreen(n.position);
		Int32 sx = Int32(s.x), sy = Int32(s.y);
		_canvas.Local2Screen(&sx, &sy);
		entry.SetInt32(7, sx);
		entry.SetInt32(8, sy);
		entry.SetFloat(9, _canvas.zoom);
		entry.SetBool(10, GetPreview(n) != nullptr);
		for (Int32 k = 0; k < n.ports.GetCount(); ++k)
		{
			BaseContainer port;
			port.SetString(1, maxon::String(n.ports[k].info->id));
			port.SetInt32(2, n.ports[k].source);
			port.SetVector(3, n.ports[k].value);
			port.SetInt32(4, n.ports[k].option);
			port.SetString(5, n.ports[k].file);
			entry.SetContainer(100 + k, port);
		}
		list.SetContainer(100 + i, entry);
	}
	SetWorldPluginData(ID_SPEKTRA_NEW_MATERIAL, list, false);
}

EditorDialog* g_editor = nullptr;

void Open()
{
	if (!g_editor)
		g_editor = NewObjClear(EditorDialog);
	if (!g_editor || g_editor->IsOpen())
		return;
	BaseDocument* doc = GetActiveDocument();
	if (!doc->GetFirstMaterial())
		CreateMaterial(doc, NewMaterial::UNIVERSAL);
	g_editor->Open(DLG_TYPE::ASYNC, ID_SPEKTRA_NODE_EDITOR, -1, -1, 1320, 760);
}

class EditorCommand : public CommandData
{
	INSTANCEOF(EditorCommand, CommandData)

public:
	virtual Bool Execute(BaseDocument* doc, GeDialog* parentManager) override { return ToggleNodeEditor(); }
	virtual Int32 GetState(BaseDocument* doc, GeDialog* parentManager) override { return CMD_ENABLED | (g_editor && g_editor->IsOpen() ? CMD_VALUE : 0); }
	virtual Bool RestoreLayout(void* secret) override
	{
		if (!g_editor)
			g_editor = NewObjClear(EditorDialog);
		return g_editor && g_editor->RestoreLayout(ID_SPEKTRA_NODE_EDITOR, 0, secret);
	}
};

} // namespace

Bool ToggleNodeEditor()
{
	if (g_editor && g_editor->IsOpen())
		return g_editor->Close();
	Open();
	return true;
}

void FreeNodeEditor()
{
	FreeCodeEditor();
	if (!g_editor)
		return;
	g_editor->Stop();
	if (g_editor->IsOpen())
		g_editor->Close();
	DeleteObj(g_editor);
}

} // namespace spektra

Bool RegisterSpektraNodeEditor()
{
	return spektra::RegisterCommand(ID_SPEKTRA_NODE_EDITOR, GeLoadString(IDS_NE_TITLE), GeLoadString(IDS_NE_HELP),
		NewObjClear(spektra::EditorCommand));
}
