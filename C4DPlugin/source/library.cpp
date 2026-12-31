#include "library.h"

#include "c4d_symbols.h"
#include "node_editor_graph.h"
#include "node_materials.h"
#include "node_space.h"
#include "plugin_ids.h"
#include "preview_thread.h"

#include "maxon/graph_helper.h"
#include "maxon/iobrowse.h"
#include "maxon/node_undo.h"
#include "maxon/nodeslib.h"

namespace spektra
{

// ---- Recipes -----------------------------------------------------------------------------------

namespace
{

const NodeInfo* FindKind(const maxon::String& kind)
{
	Int32 count = 0;
	const NodeInfo* table = GetNodeTable(count);
	const maxon::String wanted = "net.spektra.node."_s + kind;
	for (Int32 i = 0; i < count; ++i)
		if (wanted == maxon::String(table[i].id))
			return &table[i];
	return nullptr;
}

maxon::String Part(const maxon::String& text, Int start, Int length)
{
	return length > 0 ? text.GetPart(start, length) : maxon::String();
}

Bool SplitAt(const maxon::String& text, maxon::Utf32Char mark, maxon::String& left, maxon::String& right)
{
	const Int length = text.GetLength();
	for (Int i = 0; i < length; ++i)
		if (text[i] == mark)
		{
			// Either result may be the text itself.
			const maxon::String whole = text;
			left = Part(whole, 0, i);
			right = Part(whole, i + 1, length - i - 1);
			return true;
		}
	return false;
}

// Whether a category is another one or lies below it.
Bool IsInside(const maxon::String& category, const maxon::String& path)
{
	if (path.IsEmpty() || category == path)
		return true;
	const Int length = path.GetLength();
	return category.GetLength() > length && category[length] == '/' && Part(category, 0, length) == path;
}

Float ToNumber(const maxon::String& text)
{
	iferr (const Float value = text.ToFloat64())
		return 0.0;
	return value;
}

class RecipeWriter
{
public:
	RecipeWriter(const maxon::nodes::NodesGraphModelRef& graph, const ColorSpace& colors, const Filename& folder) : _graph(graph), _colors(colors), _folder(folder) { }

	maxon::Result<void> Write(const NodeInfo& kind, const maxon::BaseArray<maxon::String>& fields)
	{
		iferr_scope;
		// Fields with a colon in front of any file name create nodes, the others belong to the material.
		maxon::GraphNode end;
		_graph.GetViewRoot().GetChildren([&end](const maxon::GraphNode& node) -> maxon::Result<Bool>
			{
				end = node;
				return false;
			}, maxon::NODE_KIND::NODE) iferr_return;
		for (const maxon::String& field : fields)
		{
			maxon::String name, value, type, inputs;
			if (!SplitAt(field, '=', name, value))
				continue;
			const Bool file = value.GetLength() > 0 && value[0] == '@';
			const NodeInfo* info = nullptr;
			if (!file && SplitAt(value, ':', type, inputs))
				info = FindKind(type);
			else if (!file)
				info = value.GetLength() > 0 && !FindPort(kind, name) ? FindKind(value) : nullptr;
			if (!info)
			{
				Set(end, kind, name, value) iferr_return;
				continue;
			}
			maxon::Id asset;
			asset.Init(maxon::String(info->id)) iferr_return;
			const maxon::nodes::NodeTemplate node = maxon::nodes::NodesLib::LoadTemplate(maxon::AssetInterface::GetBuiltinRepository(), asset) iferr_return;
			const maxon::GraphNode added = _graph.AddChild(maxon::Id(), node) iferr_return;
			_nodes.Append(maxon::Pair<maxon::String, maxon::GraphNode>(name, added)) iferr_return;
			while (!inputs.IsEmpty())
			{
				maxon::String first = inputs, rest, port, v;
				SplitAt(inputs, ';', first, rest);
				if (SplitAt(first, '=', port, v))
				{
					Set(added, *info, port, v) iferr_return;
				}
				inputs = rest;
			}
		}
		return maxon::OK;
	}

private:
	static const NodePortInfo* FindPort(const NodeInfo& info, const maxon::String& name)
	{
		for (Int32 i = 0; i < info.portCount; ++i)
			if (name == maxon::String(info.ports[i].id))
				return &info.ports[i];
		return nullptr;
	}

	maxon::Result<void> Set(const maxon::GraphNode& node, const NodeInfo& info, const maxon::String& name, const maxon::String& value)
	{
		iferr_scope;
		EditorPort port;
		port.info = FindPort(info, name);
		if (!port.info || value.IsEmpty())
			return maxon::IllegalArgumentError(MAXON_SOURCE_LOCATION, FormatString("@ has no input \"@\".", maxon::String(info.name), name));
		if (value[0] == '#')
		{
			const maxon::String source = Part(value, 1, value.GetLength() - 1);
			for (const auto& known : _nodes)
				if (known.first == source)
				{
					maxon::Id id;
					id.Init(name) iferr_return;
					const maxon::GraphNode out = known.second.GetOutputs().FindChild(maxon::Id("result")) iferr_return;
					const maxon::GraphNode in = node.GetInputs().FindChild(id) iferr_return;
					out.Connect(in) iferr_return;
					return maxon::OK;
				}
			return maxon::IllegalArgumentError(MAXON_SOURCE_LOCATION, FormatString("The node \"@\" is missing.", source));
		}
		switch (port.info->type)
		{
			case NodePort::FILE:
			{
				Filename path = _folder;
				maxon::String rest = value[0] == '@' ? Part(value, 1, value.GetLength() - 1) : value;
				// Recipes use / on every system.
				while (!rest.IsEmpty())
				{
					maxon::String part = rest, next;
					SplitAt(rest, '/', part, next);
					path += Filename(part);
					rest = next;
				}
				port.file = path.GetString();
				break;
			}
			case NodePort::TEXT: port.file = value; break;
			case NodePort::CHOICE:
				for (Int32 i = 0; i < port.info->optionCount; ++i)
					if (value == maxon::String(port.info->options[i].id))
						port.option = i;
				break;
			default:
			{
				maxon::String x = value, rest, y, z;
				if (SplitAt(value, ',', x, rest) && SplitAt(rest, ',', y, z))
					port.value = Vector(ToNumber(x), ToNumber(y), ToNumber(z));
				else
					port.value = Vector(ToNumber(value));
				break;
			}
		}
		return WriteValue(node, port, _colors);
	}

	const maxon::nodes::NodesGraphModelRef& _graph;
	const ColorSpace& _colors;
	const Filename& _folder;
	maxon::BaseArray<maxon::Pair<maxon::String, maxon::GraphNode>> _nodes;
};

} // namespace

maxon::Result<void> BuildRecipe(BaseMaterial* material, BaseDocument* doc, const maxon::String& kind, const maxon::BaseArray<maxon::String>& fields, const Filename& folder)
{
	iferr_scope;
	const NodeInfo* info = FindKind(kind);
	if (!info || info->category != NodeCategory::MATERIAL)
		return maxon::IllegalArgumentError(MAXON_SOURCE_LOCATION, FormatString("There is no material \"@\".", kind));
	CreateNodeGraph(material, info->id) iferr_return;
	ColorSpace colors;
	colors.Init(doc);
	const maxon::nodes::NodesGraphModelRef& graph = static_cast<NodeMaterial*>(material)->GetGraph(GetNodeSpaceId()) iferr_return;
	// The material is not in the document yet, so its history must not hear of this.
	maxon::DataDictionary settings;
	settings.Set(maxon::nodes::UndoMode, maxon::nodes::UNDO_MODE::NONE) iferr_return;
	maxon::GraphTransaction transaction = graph.BeginTransaction(settings) iferr_return;
	RecipeWriter writer(graph, colors, folder);
	writer.Write(*info, fields) iferr_return;
	transaction.Commit() iferr_return;
	return maxon::OK;
}

// ---- Window ------------------------------------------------------------------------------------

namespace
{

enum
{
	ID_CATEGORIES = 1000,
	ID_GRID,
	ID_SEARCH,
	ID_ADD,
	ID_APPLY,
	ID_REPLACE,
	ID_COUNT,
	ID_FOLDER,
	ID_RESCAN
};

// Commands of the tests, after those of the node editor.
enum class Request : Int32
{
	SHOW = 200,                     // category
	ADD = 201,                      // recipe
	PUBLISH = 202
};

struct Recipe
{
	maxon::String category, name, kind;
	maxon::BaseArray<maxon::String> fields;
	Filename folder;
	UInt64 preview = 0;             // key of the thumbnail once it was asked for
	Bool failed = false;
};

class LibraryDialog;

class Categories : public GeUserArea
{
public:
	explicit Categories(LibraryDialog& dialog) : _dialog(dialog) { }
	virtual Bool GetMinSize(Int32& w, Int32& h) override
	{
		w = 190;
		h = 200;
		return true;
	}
	virtual void DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg) override;
	virtual Bool InputEvent(const BaseContainer& msg) override;

private:
	static constexpr Int32 kRow = 20;
	LibraryDialog& _dialog;
	Int32 _scroll = 0;
};

class Grid : public GeUserArea
{
public:
	explicit Grid(LibraryDialog& dialog) : _dialog(dialog) { }
	virtual Bool GetMinSize(Int32& w, Int32& h) override
	{
		w = 440;
		h = 320;
		return true;
	}
	virtual void DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg) override;
	virtual Bool InputEvent(const BaseContainer& msg) override;
	void Reset() { _scroll = 0; Redraw(); }
	// Entries of the list that can be seen now.
	void GetVisible(Int32& first, Int32& last) const;

private:
	static constexpr Int32 kCell = kThumbPixels + 10, kRow = kThumbPixels + 28;
	Int32 GetColumns() const { return maxon::Max(GetWidth() / kCell, Int32(1)); }
	LibraryDialog& _dialog;
	Int32 _scroll = 0;
};

class LibraryDialog : public GeDialog
{
public:
	LibraryDialog() : _categories(*this), _grid(*this) { }
	virtual Bool CreateLayout() override;
	virtual Bool InitValues() override;
	virtual Bool Command(Int32 id, const BaseContainer& msg) override;
	virtual Bool CoreMessage(Int32 id, const BaseContainer& msg) override;
	virtual void Timer(const BaseContainer& msg) override;
	~LibraryDialog() { BaseDocument::Free(_workshop); }
	virtual void DestroyWindow() override { _previews.End(true); }
	void Stop() { _previews.End(true); }

	struct Category
	{
		maxon::String path, name;
		Int32 depth = 0, count = 0;
	};
	maxon::BaseArray<Category> categories;
	Int32 category = 0;
	maxon::BaseArray<Recipe> recipes;
	maxon::BaseArray<Int32> shown;          // recipes of the category that match the search
	Int32 selected = NOTOK;                 // recipe

	void Show(Int32 index);
	void Filter();
	BaseBitmap* GetThumbnail(const Recipe& recipe) { return recipe.preview ? _previews.GetBitmap(recipe.preview) : nullptr; }
	void Add(Int32 recipe, Bool apply, Bool replace);
	void ShowMenu(Int32 recipe);

private:
	maxon::Result<void> Scan();
	maxon::Result<void> ScanFolder(const Filename& folder, Int32 depth);
	maxon::Result<void> ReadFile(const Filename& file, const Filename& folder);
	maxon::Result<void> RequestThumbnail(Recipe& recipe);

	Categories _categories;
	Grid _grid;
	PreviewThread _previews;
	maxon::String _search;
	Int32 _shownPreviews = 0;
	Bool _scanned = false;
	BaseDocument* _workshop = nullptr;      // where thumbnails are built
};

void Categories::DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg)
{
	OffScreenOn();
	DrawSetPen(Vector(0.17));
	DrawRectangle(0, 0, GetWidth(), GetHeight());
	DrawSetFont(FONT_STANDARD);
	for (Int32 i = 0; i < _dialog.categories.GetCount(); ++i)
	{
		const LibraryDialog::Category& c = _dialog.categories[i];
		const Int32 y = i * kRow - _scroll;
		if (y < -kRow || y > GetHeight())
			continue;
		if (i == _dialog.category)
		{
			DrawSetPen(Vector(0.22, 0.42, 0.75));
			DrawRectangle(0, y, GetWidth(), y + kRow - 1);
		}
		DrawSetTextCol(i == _dialog.category ? Vector(1.0) : Vector(0.8), COLOR_TRANS);
		DrawText(c.name, 8 + c.depth * 14, y + kRow / 2, DRAWTEXT_HALIGN_LEFT | DRAWTEXT_VALIGN_CENTER);
		DrawSetTextCol(Vector(0.5), COLOR_TRANS);
		DrawText(FormatString("@", c.count), GetWidth() - 8, y + kRow / 2, DRAWTEXT_HALIGN_RIGHT | DRAWTEXT_VALIGN_CENTER);
	}
}

Bool Categories::InputEvent(const BaseContainer& msg)
{
	if (msg.GetInt32(BFM_INPUT_DEVICE) != BFM_INPUT_MOUSE)
		return GeUserArea::InputEvent(msg);
	if (msg.GetInt32(BFM_INPUT_CHANNEL) == BFM_INPUT_MOUSEWHEEL)
	{
		const Int32 limit = maxon::Max(Int32(_dialog.categories.GetCount()) * kRow - GetHeight(), Int32(0));
		_scroll = maxon::ClampValue(_scroll + (msg.GetInt32(BFM_INPUT_VALUE) > 0 ? -3 : 3) * kRow, Int32(0), limit);
		Redraw();
		return true;
	}
	if (msg.GetInt32(BFM_INPUT_CHANNEL) != BFM_INPUT_MOUSELEFT)
		return GeUserArea::InputEvent(msg);
	Int32 x = msg.GetInt32(BFM_INPUT_X), y = msg.GetInt32(BFM_INPUT_Y);
	Global2Local(&x, &y);
	_dialog.Show((y + _scroll) / kRow);
	Redraw();
	return true;
}

void Grid::GetVisible(Int32& first, Int32& last) const
{
	const Int32 columns = GetColumns(), count = Int32(_dialog.shown.GetCount());
	first = maxon::ClampValue(_scroll / kRow * columns, Int32(0), count);
	last = maxon::Min(first + (GetHeight() / kRow + 2) * columns, count);
}

void Grid::DrawMsg(Int32 x1, Int32 y1, Int32 x2, Int32 y2, const BaseContainer& msg)
{
	OffScreenOn();
	SetClippingRegion(0, 0, GetWidth(), GetHeight());
	DrawSetPen(Vector(0.13));
	DrawRectangle(0, 0, GetWidth(), GetHeight());
	DrawSetFont(FONT_STANDARD);
	if (_dialog.shown.IsEmpty())
	{
		DrawSetTextCol(Vector(0.6), COLOR_TRANS);
		DrawText(GeLoadString(IDS_LB_EMPTY), GetWidth() / 2, GetHeight() / 2, DRAWTEXT_HALIGN_CENTER | DRAWTEXT_VALIGN_CENTER);
		return;
	}
	Int32 first, last;
	GetVisible(first, last);
	const Int32 columns = GetColumns();
	for (Int32 i = first; i < last; ++i)
	{
		const Recipe& recipe = _dialog.recipes[_dialog.shown[i]];
		const Int32 x = (i % columns) * kCell + 5, y = i / columns * kRow + 5 - _scroll;
		const Bool selected = _dialog.shown[i] == _dialog.selected;
		DrawSetPen(selected ? Vector(1.0, 0.55, 0.12) : Vector(0.2));
		DrawRectangle(x - 2, y - 2, x + kThumbPixels + 1, y + kThumbPixels + 18);
		if (BaseBitmap* bitmap = _dialog.GetThumbnail(recipe))
			DrawBitmap(bitmap, x, y, kThumbPixels, kThumbPixels, 0, 0, kThumbPixels, kThumbPixels, BMP_NORMAL);
		else
		{
			DrawSetPen(Vector(0.24));
			DrawRectangle(x, y, x + kThumbPixels - 1, y + kThumbPixels - 1);
		}
		SetClippingRegion(x, y + kThumbPixels, kThumbPixels, 18);
		DrawSetTextCol(selected ? Vector(0.05) : Vector(0.82), COLOR_TRANS);
		DrawText(recipe.name, x + 3, y + kThumbPixels + 9, DRAWTEXT_HALIGN_LEFT | DRAWTEXT_VALIGN_CENTER);
		SetClippingRegion(0, 0, GetWidth(), GetHeight());
	}
}

Bool Grid::InputEvent(const BaseContainer& msg)
{
	if (msg.GetInt32(BFM_INPUT_DEVICE) != BFM_INPUT_MOUSE)
		return GeUserArea::InputEvent(msg);
	const Int32 channel = msg.GetInt32(BFM_INPUT_CHANNEL), columns = GetColumns(), count = Int32(_dialog.shown.GetCount());
	if (channel == BFM_INPUT_MOUSEWHEEL)
	{
		const Int32 limit = maxon::Max((count + columns - 1) / columns * kRow + 10 - GetHeight(), Int32(0));
		_scroll = maxon::ClampValue(_scroll + (msg.GetInt32(BFM_INPUT_VALUE) > 0 ? -kRow : kRow) / 2, Int32(0), limit);
		Redraw();
		return true;
	}
	if (channel != BFM_INPUT_MOUSELEFT && channel != BFM_INPUT_MOUSERIGHT)
		return GeUserArea::InputEvent(msg);
	Int32 x = msg.GetInt32(BFM_INPUT_X), y = msg.GetInt32(BFM_INPUT_Y);
	Global2Local(&x, &y);
	const Int32 column = x / kCell, index = (y + _scroll) / kRow * columns + column;
	if (column >= columns || index < 0 || index >= count)
		return true;
	_dialog.selected = _dialog.shown[index];
	Redraw();
	if (channel == BFM_INPUT_MOUSERIGHT)
		_dialog.ShowMenu(_dialog.selected);
	else if (msg.GetBool(BFM_INPUT_DOUBLECLICK))
		_dialog.Add(_dialog.selected, false, false);
	return true;
}

Bool LibraryDialog::CreateLayout()
{
	SetTitle(GeLoadString(IDS_LB_TITLE));
	MenuFlushAll();
	MenuSubBegin(GeLoadString(IDS_LV_FILE));
	MenuAddString(ID_FOLDER, GeLoadString(IDS_LB_FOLDER));
	MenuAddString(ID_RESCAN, GeLoadString(IDS_LB_RESCAN));
	MenuSubEnd();
	MenuFinished();
	GroupBegin(0, BFH_SCALEFIT | BFV_TOP, 0, 1, ""_s, 0);
	GroupBorderSpace(6, 3, 6, 3);
	GroupSpace(8, 0);
	AddButton(ID_ADD, BFH_LEFT, 0, 0, GeLoadString(IDS_LB_ADD));
	AddButton(ID_APPLY, BFH_LEFT, 0, 0, GeLoadString(IDS_LB_APPLY));
	AddButton(ID_REPLACE, BFH_LEFT, 0, 0, GeLoadString(IDS_LB_REPLACE));
	AddStaticText(ID_COUNT, BFH_SCALEFIT, 0, 0, ""_s, BORDER_NONE);
	AddStaticText(0, BFH_RIGHT, 0, 0, GeLoadString(IDS_NE_SEARCH), BORDER_NONE);
	AddEditText(ID_SEARCH, BFH_RIGHT, 160);
	GroupEnd();
	GroupBegin(0, BFH_SCALEFIT | BFV_SCALEFIT, 2, 1, ""_s, 0);
	GroupSpace(3, 0);
	AddUserArea(ID_CATEGORIES, BFH_LEFT | BFV_SCALEFIT, 0, 0);
	AttachUserArea(_categories, ID_CATEGORIES);
	AddUserArea(ID_GRID, BFH_SCALEFIT | BFV_SCALEFIT, 0, 0);
	AttachUserArea(_grid, ID_GRID);
	GroupEnd();
	return true;
}

Bool LibraryDialog::InitValues()
{
	if (!_scanned)
	{
		iferr (Scan())
			GePrint(FormatString("Octa: @", err));
	}
	_previews.Start(THREADMODE::ASYNC, THREADPRIORITYEX::BELOW);
	Filter();
	SetTimer(40);
	return true;
}

maxon::Result<void> LibraryDialog::ReadFile(const Filename& name, const Filename& folder)
{
	iferr_scope;
	AutoAlloc<BaseFile> file;
	if (!file || !file->Open(name, FILEOPEN::READ, FILEDIALOG::NONE))
		return maxon::OK;
	maxon::BaseArray<Char> bytes;
	bytes.Resize(Int(file->GetLength())) iferr_return;
	if (bytes.IsEmpty() || file->ReadBytes(bytes.GetFirst(), bytes.GetCount()) != bytes.GetCount())
		return maxon::OK;
	Int start = 0;
	for (Int i = 0; i <= bytes.GetCount(); ++i)
	{
		if (i < bytes.GetCount() && bytes[i] != '\n')
			continue;
		Int end = i;
		if (end > start && bytes[end - 1] == '\r')
			--end;
		if (end > start && bytes[start] != '/')         // comments begin with //
		{
			Recipe recipe;
			recipe.folder = folder;
			Int32 field = 0;
			Int from = start;
			for (Int k = start; k <= end; ++k)
				if (k == end || bytes[k] == '\t')
				{
					String text;
					text.SetCString(bytes.GetFirst() + from, k - from, STRINGENCODING::UTF8);
					if (field == 0)
						recipe.category = text;
					else if (field == 1)
						recipe.name = text;
					else if (field == 2)
						recipe.kind = text;
					else if (!text.IsEmpty())
					{
						recipe.fields.Append(text) iferr_return;
					}
					++field;
					from = k + 1;
				}
			if (field >= 3)
			{
				recipes.Append(std::move(recipe)) iferr_return;
			}
		}
		start = i + 1;
	}
	return maxon::OK;
}

maxon::Result<void> LibraryDialog::ScanFolder(const Filename& folder, Int32 depth)
{
	iferr_scope;
	if (depth > 4)
		return maxon::OK;
	ReadFile(folder + Filename("materials.txt"_s), folder) iferr_return;
	if (!GeFExist(folder, true) && depth == 0)
		return maxon::OK;
	// BrowseFiles leaves out links to folders (Tools/link_library.ps1). This iterator lists them,
	// but GeFExist() does not call them folders, so look for what should be inside.
	const maxon::Url directory = MaxonConvert(folder, MAXONCONVERTMODE::READ);
	for (const auto& entry : directory.GetBrowseIterator(maxon::GETBROWSEITERATORFLAGS::NONE))
	{
		const maxon::IoBrowseRef& found = (entry) iferr_return;
		const maxon::Url url = found.GetCurrentPath();
		const Filename child = MaxonConvert(url);
		if (GeFExist(child, true) || GeFExist(child + Filename("materials.txt"_s)))
		{
			ScanFolder(child, depth + 1) iferr_return;
		}
	}
	return maxon::OK;
}

maxon::Result<void> LibraryDialog::Scan()
{
	iferr_scope;
	recipes.Reset();
	categories.Reset();
	selected = NOTOK;
	category = 0;
	ScanFolder(GeGetPluginPath() + Filename("library"_s), 0) iferr_return;
	const Filename own = GetUserPath("library", "spektra_library"), old = GeGetC4DPath(C4D_PATH_PREFS) + Filename("spektra_library"_s);
	ScanFolder(own, 0) iferr_return;
	if (own != old)
	{
		ScanFolder(old, 0) iferr_return;
	}
	Category& all = categories.Append() iferr_return;
	all.name = GeLoadString(IDS_LB_ALL);
	all.count = Int32(recipes.GetCount());
	// Every part of a path is a line of the tree, sorted by name.
	maxon::BaseArray<maxon::String> paths;
	for (const Recipe& r : recipes)
	{
		maxon::String path, rest = r.category;
		while (!rest.IsEmpty())
		{
			maxon::String part = rest, next;
			SplitAt(rest, '/', part, next);
			path = path.IsEmpty() ? part : path + "/"_s + part;
			Int at = 0;
			Bool known = false;
			for (const maxon::String& p : paths)
			{
				const maxon::COMPARERESULT order = p.Compare(path);
				if (order == maxon::COMPARERESULT::EQUAL)
					known = true;
				if (order == maxon::COMPARERESULT::LESS)
					++at;
			}
			if (!known)
			{
				paths.Insert(at, path) iferr_return;
			}
			rest = next;
		}
	}
	for (const maxon::String& path : paths)
	{
		Category& c = categories.Append() iferr_return;
		c.path = path;
		maxon::String rest = path, part, next;
		c.name = path;
		while (SplitAt(rest, '/', part, next))
		{
			++c.depth;
			c.name = rest = next;
		}
		for (const Recipe& r : recipes)
			c.count += IsInside(r.category, path);
	}
	_scanned = true;
	return maxon::OK;
}

void LibraryDialog::Show(Int32 index)
{
	if (index < 0 || index >= categories.GetCount())
		return;
	category = index;
	Filter();
}

void LibraryDialog::Filter()
{
	iferr_scope_handler
	{
		return;
	};
	shown.Flush();
	if (categories.IsEmpty())
		return;
	const maxon::String& path = categories[category].path;
	for (Int32 i = 0; i < recipes.GetCount(); ++i)
	{
		const Recipe& r = recipes[i];
		if (!IsInside(r.category, path) || (!_search.IsEmpty() && !r.name.ToUpper().Find(_search, nullptr) && !r.category.ToUpper().Find(_search, nullptr)))
			continue;
		shown.Append(i) iferr_return;
	}
	SetString(ID_COUNT, FormatString("@", shown.GetCount()));
	_grid.Reset();
	_categories.Redraw();
}

maxon::Result<void> LibraryDialog::RequestThumbnail(Recipe& recipe)
{
	iferr_scope;
	BaseDocument* doc = GetActiveDocument();
	recipe.failed = true;
	// Creating a graph writes an undo step into the document of the material, and without one into
	// the active document. Browsing must not touch the history of the user.
	if (!_workshop)
		_workshop = BaseDocument::Alloc();
	BaseMaterial* material = BaseMaterial::Alloc(Mmaterial);
	if (!material || !_workshop)
	{
		BaseMaterial::Free(material);
		return maxon::OutOfMemoryError(MAXON_SOURCE_LOCATION);
	}
	_workshop->InsertMaterial(material);
	finally
	{
		BaseMaterial::Free(material);
		_workshop->FlushUndoBuffer();
	};
	BuildRecipe(material, doc, recipe.kind, recipe.fields, recipe.folder) iferr_return;
	EditorGraph graph;
	graph.Load(material, doc) iferr_return;
	const Int32 end = graph.GetEnd();
	if (end == NOTOK)
		return maxon::UnexpectedError(MAXON_SOURCE_LOCATION, "The recipe has no material."_s);
	ColorSpace colors;
	colors.Init(doc);
	auto subject = NewObj(PreviewSubject) iferr_return;
	subject->Read(graph.nodes[end].node, doc, colors) iferr_return;
	recipe.preview = maxon::Max(Combine(subject->GetHash(), 77), UInt64(1));
	recipe.failed = false;
	if (!_previews.Has(recipe.preview))
		_previews.Request(recipe.preview, std::move(subject));
	return maxon::OK;
}

void LibraryDialog::Timer(const BaseContainer& msg)
{
	const Int32 finished = _previews.finished.LoadAcquire();
	if (finished != _shownPreviews)
	{
		_shownPreviews = finished;
		_grid.Redraw();
	}
	// Only what can be seen, and little at a time: building a graph takes the main thread.
	if (_previews.GetWaiting() > 4)
		return;
	Int32 first, last;
	_grid.GetVisible(first, last);
	const Float64 start = GeGetMilliSeconds();
	for (Int32 i = first; i < last && GeGetMilliSeconds() - start < 12.0; ++i)
	{
		Recipe& recipe = recipes[shown[i]];
		if (recipe.failed || (recipe.preview && _previews.GetBitmap(recipe.preview)))
			continue;
		if (recipe.preview && _previews.GetWaiting() > 0)
			continue;
		iferr (RequestThumbnail(recipe))
			GePrint(FormatString("Octa: @: @", recipe.name, err));
	}
}

// The next object of the hierarchy, children first.
static BaseObject* NextObject(BaseObject* op)
{
	if (op->GetDown())
		return op->GetDown();
	while (op && !op->GetNext())
		op = op->GetUp();
	return op ? op->GetNext() : nullptr;
}

void LibraryDialog::Add(Int32 index, Bool apply, Bool replace)
{
	if (index < 0 || index >= recipes.GetCount())
		return;
	Recipe& recipe = recipes[index];
	BaseDocument* doc = GetActiveDocument();
	StopAllThreads();
	BaseMaterial* material = BaseMaterial::Alloc(Mmaterial);
	if (!material)
		return;
	material->SetName(recipe.name);
	// Creating the graph belongs to the same step as the rest.
	doc->StartUndo();
	iferr (BuildRecipe(material, doc, recipe.kind, recipe.fields, recipe.folder))
	{
		doc->EndUndo();
		GePrint(FormatString("Octa: @: @", recipe.name, err));
		recipe.failed = true;
		BaseMaterial::Free(material);
		return;
	}
	BaseMaterial* old = replace ? doc->GetActiveMaterial() : nullptr;
	doc->InsertMaterial(material, old);
	doc->AddUndo(UNDOTYPE::NEWOBJ, material);
	if (old)
	{
		// Every tag that shows the old material takes the new one.
		for (BaseObject* op = doc->GetFirstObject(); op; op = NextObject(op))
		{
			for (BaseTag* tag = op->GetFirstTag(); tag; tag = tag->GetNext())
				if (tag->IsInstanceOf(Ttexture) && static_cast<TextureTag*>(tag)->GetMaterial() == old)
				{
					doc->AddUndo(UNDOTYPE::CHANGE_SMALL, tag);
					static_cast<TextureTag*>(tag)->SetMaterial(material);
				}
		}
		doc->AddUndo(UNDOTYPE::DELETEOBJ, old);
		BaseMaterial::Free(old);
	}
	AutoAlloc<AtomArray> objects;
	if (apply && objects)
	{
		doc->GetActiveObjects(*objects, GETACTIVEOBJECTFLAGS::NONE);
		for (Int32 i = 0; i < objects->GetCount(); ++i)
		{
			BaseObject* op = static_cast<BaseObject*>(objects->GetIndex(i));
			BaseTag* known = op->GetTag(Ttexture);
			TextureTag* tag = static_cast<TextureTag*>(known ? known : op->MakeTag(Ttexture));
			if (!tag)
				continue;
			doc->AddUndo(known ? UNDOTYPE::CHANGE_SMALL : UNDOTYPE::NEWOBJ, tag);
			if (!known)
				tag->SetParameter(CreateDescID(DescLevel(TEXTURETAG_PROJECTION)), GeData(Int32(TEXTURETAG_PROJECTION_UVW)), DESCFLAGS_SET::NONE);
			tag->SetMaterial(material);
		}
	}
	doc->SetActiveMaterial(material);
	doc->EndUndo();
	EventAdd();
}

void LibraryDialog::ShowMenu(Int32 recipe)
{
	BaseContainer menu;
	menu.SetString(FIRST_POPUP_ID + ID_ADD, GeLoadString(IDS_LB_ADD));
	menu.SetString(FIRST_POPUP_ID + ID_APPLY, GeLoadString(IDS_LB_APPLY));
	menu.SetString(FIRST_POPUP_ID + ID_REPLACE, GeLoadString(IDS_LB_REPLACE));
	const Int32 choice = ShowPopupMenu(nullptr, MOUSEPOS, MOUSEPOS, menu) - FIRST_POPUP_ID;
	if (choice > 0)
		Add(recipe, choice == ID_APPLY, choice == ID_REPLACE);
}

Bool LibraryDialog::Command(Int32 id, const BaseContainer& msg)
{
	switch (id)
	{
		case ID_SEARCH:
			GetString(id, _search);
			_search = _search.ToUpper();
			Filter();
			break;
		case ID_ADD: Add(selected, false, false); break;
		case ID_APPLY: Add(selected, true, false); break;
		case ID_REPLACE: Add(selected, false, true); break;
		case ID_FOLDER:
		{
			const Filename folder = GetUserPath("library", "spektra_library");
			GeFCreateDir(folder);
			GeExecuteFile(folder);
			break;
		}
		case ID_RESCAN:
			iferr (Scan())
				GePrint(FormatString("Octa: @", err));
			Filter();
			break;
		default: break;
	}
	return true;
}

Bool LibraryDialog::CoreMessage(Int32 id, const BaseContainer& msg)
{
	if (id == ID_SPEKTRA_MESSAGES)
	{
		const Request request = Request(Int32(UInt(msg.GetVoid(BFM_CORE_PAR1))));
		const Int32 value = Int32(UInt32(UInt(msg.GetVoid(BFM_CORE_PAR2))));
		if (request == Request::SHOW)
			Show(value);
		else if (request == Request::ADD)
			Add(value, true, false);
		else if (request == Request::PUBLISH)
		{
			BaseContainer list;
			list.SetInt32(1, Int32(recipes.GetCount()));
			list.SetInt32(2, Int32(categories.GetCount()));
			list.SetInt32(3, Int32(shown.GetCount()));
			Int32 failed = 0, ready = 0, first, last;
			_grid.GetVisible(first, last);
			for (const Recipe& r : recipes)
				failed += r.failed;
			for (Int32 i = first; i < last; ++i)
				ready += GetThumbnail(recipes[shown[i]]) != nullptr;
			list.SetInt32(4, failed);
			list.SetInt32(5, ready);
			list.SetInt32(6, last - first);
			for (Int32 i = 0; i < recipes.GetCount(); ++i)
				list.SetString(1000 + i, recipes[i].name);
			SetWorldPluginData(ID_SPEKTRA_CONVERT_MATERIALS, list, false);
		}
	}
	return GeDialog::CoreMessage(id, msg);
}

LibraryDialog* g_library = nullptr;

} // namespace

Bool ToggleLibrary()
{
	if (!g_library)
		g_library = NewObjClear(LibraryDialog);
	if (!g_library)
		return false;
	return g_library->IsOpen() ? g_library->Close() : g_library->Open(DLG_TYPE::ASYNC, ID_SPEKTRA_NEW_MATERIAL, -1, -1, 900, 680);
}

Bool RestoreLibrary(void* secret)
{
	if (!g_library)
		g_library = NewObjClear(LibraryDialog);
	return g_library && g_library->RestoreLayout(ID_SPEKTRA_NEW_MATERIAL, 0, secret);
}

void FreeLibrary()
{
	if (!g_library)
		return;
	g_library->Stop();
	if (g_library->IsOpen())
		g_library->Close();
	DeleteObj(g_library);
}

} // namespace spektra
