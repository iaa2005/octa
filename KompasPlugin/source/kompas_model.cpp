#include "kompas_model.h"

#include "kompas_api.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace octa
{

namespace
{

using Matrix = std::array<double, 16>;          // row vectors: p * M, as in KOMPAS

constexpr Matrix kIdentity = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };

Matrix multiply(const Matrix& a, const Matrix& b)
{
	Matrix r{};
	for (int i = 0; i < 4; ++i)
		for (int j = 0; j < 4; ++j)
			for (int k = 0; k < 4; ++k)
				r[i * 4 + j] += a[i * 4 + k] * b[k * 4 + j];
	return r;
}

// KOMPAS has millimetres and z up.
std::array<float, 3> turned(double x, double y, double z, double scale) { return { float(x * scale), float(z * scale), float(-y * scale) }; }

// Numbers of a safe array, whatever type they have.
std::vector<double> numbers(const _variant_t& v)
{
	std::vector<double> out;
	if (!(v.vt & VT_ARRAY))
		return out;
	SAFEARRAY* array = v.vt & VT_BYREF ? *v.pparray : v.parray;
	if (!array || SafeArrayGetDim(array) < 1)
		return out;
	size_t count = 1;
	for (UINT d = 1; d <= SafeArrayGetDim(array); ++d)
	{
		LONG low = 0, high = -1;
		SafeArrayGetLBound(array, d, &low);
		SafeArrayGetUBound(array, d, &high);
		count *= size_t(std::max<LONG>(high - low + 1, 0));
	}
	VARTYPE type = VT_EMPTY;
	SafeArrayGetVartype(array, &type);
	void* data = nullptr;
	if (FAILED(SafeArrayAccessData(array, &data)))
		return out;
	out.resize(count);
	for (size_t i = 0; i < count; ++i)
		switch (type)
		{
			case VT_R4: out[i] = static_cast<float*>(data)[i]; break;
			case VT_R8: out[i] = static_cast<double*>(data)[i]; break;
			case VT_I4: case VT_INT: out[i] = static_cast<int32_t*>(data)[i]; break;
			case VT_UI4: case VT_UINT: out[i] = static_cast<uint32_t*>(data)[i]; break;
			case VT_I2: out[i] = static_cast<int16_t*>(data)[i]; break;
			case VT_VARIANT: out[i] = double(_variant_t(static_cast<VARIANT*>(data)[i])); break;
			default: break;
		}
	SafeArrayUnaccessData(array);
	return out;
}

std::string utf8(const _bstr_t& text)
{
	const wchar_t* w = text;
	if (!w)
		return {};
	std::string out(size_t(WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr)), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), int(out.size()), nullptr, nullptr);
	out.resize(out.empty() ? 0 : out.size() - 1);
	return out;
}

// Inside the program yes comes as 1, from outside as -1.
bool yes(VARIANT_BOOL v) { return v != VARIANT_FALSE; }

uint8_t share(double v) { return uint8_t(std::lround(std::clamp(v, 0.0, 1.0) * 255.0)); }

} // namespace

struct ModelReader::State
{
	api5::KompasObjectPtr app5;
	api7::IApplicationPtr app;
	api7::IKompasDocument3DPtr document;

	// A part somewhere in the assembly.
	struct Found
	{
		api7::IPart7Ptr part;
		Matrix place;
		std::string key;
		uint64_t look;                          // own colour and the like
		uint32_t group;                         // the subassembly it is in
	};
	struct Group
	{
		std::string key, name;
		uint32_t parent;
		uint32_t copies = 0;
	};
	struct Scan
	{
		std::vector<Found> found;
		std::vector<Group> groups;              // the first one is the document
	};
	struct Kept
	{
		uint64_t state = 0;
		std::shared_ptr<const Mesh> mesh;
	};
	struct Pending
	{
		api7::IPart7Ptr part;
		uint32_t design;
		uint64_t state;
	};
	std::vector<Pending> pending;
	size_t next = 0;
	std::map<std::string, Kept> kept;           // meshes of the last reading
	std::unique_ptr<Model> model;
	double fineness = 1.0;
	uint64_t state = 0;                         // of everything that was read
	std::map<uint32_t, std::string> ids;        // of the designs being read

	static uint64_t combine(uint64_t a, uint64_t b) { return (a ^ (b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2))) * 0xff51afd7ed558ccdull; }
	static uint64_t digest(const void* data, size_t size)
	{
		uint64_t h = 1469598103934665603ull;
		for (size_t i = 0; i < size; ++i)
			h = (h ^ static_cast<const uint8_t*>(data)[i]) * 1099511628211ull;
		return h;
	}

	static std::string idOf(const Found& f) { return f.key + '#' + std::to_string(f.look); }

	static Scan scan(const api7::IPart7Ptr& top)
	{
		Scan scan;
		scan.groups.push_back({ {}, {}, Branch::kNone });
		if (yes(top->Detail))
			add(scan.found, top, kIdentity, 0);
		else
			walk(scan, top, kIdentity, 0, 0);
		return scan;
	}

	static void walk(Scan& scan, const api7::IPart7Ptr& parent, const Matrix& outer, uint32_t group, int depth)
	{
		const api7::IParts7Ptr parts = parent->Parts;
		const long count = parts && depth < 32 ? parts->Count : 0;
		for (long i = 0; i < count; ++i)
		{
			const api7::IPart7Ptr part = parts->GetPart(_variant_t(i));
			if (!part)
				continue;
			const api7::IModelObjectPtr object = part;
			if (object && yes(object->Hidden))
				continue;
			const api7::IFeature7Ptr feature = part;
			if (feature && yes(feature->Excluded))
				continue;
			const std::vector<double> m = numbers(part->Placement->GetMatrix3D());
			Matrix place = kIdentity;
			if (m.size() == 16)
				std::copy(m.begin(), m.end(), place.begin());
			place = multiply(place, outer);
			if (yes(part->Detail))
				add(scan.found, part, place, group);
			else
			{
				const std::string key = keyOf(part);
				size_t at = 1;
				while (at < scan.groups.size() && (scan.groups[at].parent != group || scan.groups[at].key != key))
					++at;
				if (at == scan.groups.size())
					scan.groups.push_back({ key, object ? utf8(object->Name) : key, group });
				++scan.groups[at].copies;
				walk(scan, part, place, uint32_t(at), depth + 1);
			}
		}
	}

	static std::string keyOf(const api7::IPart7Ptr& part)
	{
		const std::string file = utf8(part->FileName);
		const api7::IModelObjectPtr object = part;
		std::string key = file.substr(file.find_last_of("\\/") + 1) + '|' + utf8(part->Marking);
		if (file.empty() && object)
			key += utf8(object->Name);          // designed inside the assembly
		return key;
	}

	static void add(std::vector<Found>& found, const api7::IPart7Ptr& part, const Matrix& place, uint32_t group)
	{
		const api7::IColorParam7Ptr color = part;
		found.push_back({ part, place, keyOf(part), color ? combine(uint64_t(uint32_t(color->Color)), uint64_t(color->UseColor)) : 0, group });
	}

	// Changes with the shape of a part, as far as that can be told without its mesh.
	uint64_t shape(const api7::IPart7Ptr& part) const
	{
		const api5::ksPartPtr part5 = app5->TransferInterface(part, 1, 0);
		if (!part5)
			return 0;
		double box[6]{};
		part5->GetGabarit(VARIANT_TRUE, VARIANT_TRUE, &box[0], &box[1], &box[2], &box[3], &box[4], &box[5]);
		const api5::ksEntityCollectionPtr faces = part5->EntityCollection(short(ks3d::o3d_face));
		return combine(digest(box, sizeof(box)), faces ? uint64_t(faces->GetCount()) : 0);
	}

	uint64_t stateOf(const std::vector<Found>& found, std::map<std::string, uint64_t>& shapes) const
	{
		uint64_t all = found.size();
		for (const Found& f : found)
		{
			const auto [known, fresh] = shapes.try_emplace(idOf(f), 0);
			if (fresh)
				known->second = combine(shape(f.part), f.look);
			all = combine(combine(all, known->second), digest(f.place.data(), sizeof(f.place)));
		}
		return all;
	}

	void place(const Found& f, uint32_t design)
	{
		Placed placed;
		placed.design = design;
		++model->designs[design].copies;
		const Matrix& m = f.place;
		// Columns are the images of the axes; both sides change to y up.
		const auto x = turned(m[0], m[1], m[2], 1.0), y = turned(m[8], m[9], m[10], 1.0), z = turned(-m[4], -m[5], -m[6], 1.0), t = turned(m[12], m[13], m[14], 0.1);
		for (int i = 0; i < 3; ++i)
		{
			placed.transform[i * 4] = x[i];
			placed.transform[i * 4 + 1] = y[i];
			placed.transform[i * 4 + 2] = z[i];
			placed.transform[i * 4 + 3] = t[i];
		}
		model->parts.push_back(placed);
	}

	void read(const Pending& job)
	{
		const auto made = std::make_shared<Mesh>();
		Mesh& mesh = *made;
		const api5::ksPartPtr part = app5->TransferInterface(job.part, 1, 0);
		const api5::ksEntityCollectionPtr faces = part ? part->EntityCollection(short(ks3d::o3d_face)) : nullptr;
		const long count = faces ? faces->GetCount() : 0;
		// Millimetres between a surface and its triangles. Fine for small parts: labels lie a tenth above what carries them.
		double box[6]{};
		if (part)
			part->GetGabarit(VARIANT_TRUE, VARIANT_TRUE, &box[0], &box[1], &box[2], &box[3], &box[4], &box[5]);
		const double size = std::sqrt((box[3] - box[0]) * (box[3] - box[0]) + (box[4] - box[1]) * (box[4] - box[1]) + (box[5] - box[2]) * (box[5] - box[2]));
		const double sag = size > 0.0 ? std::clamp(size / 3000.0, 0.02, 0.3) : 0.1;
		std::map<Paint, uint32_t> slots;
		for (long i = 0; i < count; ++i)
		{
			const api5::ksEntityPtr entity = faces->GetByIndex(i);
			// Surfaces that only helped to build the part are hidden and may lie right under its skin.
			if (!entity || yes(entity->hidden))
				continue;
			const api5::ksFaceDefinitionPtr face = entity->GetDefinition();
			const api5::ksTessellationPtr net = face ? face->GetTessellation() : nullptr;
			if (!net)
				continue;
			Paint paint;
			if (const api5::ksColorParamPtr c = entity->ColorParam())
			{
				const uint32_t rgb = uint32_t(c->color);
				paint = { uint8_t(rgb), uint8_t(rgb >> 8), uint8_t(rgb >> 16), share(c->specularity), share(c->shininess), share(c->transparency) };
			}
			const uint32_t slot = slots.try_emplace(paint, uint32_t(slots.size())).first->second;
			if (slot == mesh.paints.size())
				mesh.paints.push_back(paint);
			net->SetFacetSag(sag * fineness);
			net->SetFacetAngle(0.25 * std::sqrt(fineness));
			net->refresh();
			_variant_t points, indices, normals;
			net->GetFacetPoints(&points, &indices);
			net->GetFacetNormals(&normals);
			const std::vector<double> p = numbers(points), n = numbers(normals), index = numbers(indices);
			for (size_t t = 0; t + 2 < index.size(); t += 3)
			{
				size_t corner[3] = { size_t(index[t]), size_t(index[t + 1]), size_t(index[t + 2]) };
				if (std::max({ corner[0], corner[1], corner[2] }) * 3 + 2 >= p.size())
					continue;
				if (n.size() == p.size())
				{
					// The front side is the one the normals point to.
					double e[2][3], sum = 0.0;
					for (int k = 0; k < 3; ++k)
					{
						e[0][k] = p[corner[1] * 3 + k] - p[corner[0] * 3 + k];
						e[1][k] = p[corner[2] * 3 + k] - p[corner[0] * 3 + k];
					}
					for (int k = 0; k < 3; ++k)
						sum += (e[0][(k + 1) % 3] * e[1][(k + 2) % 3] - e[0][(k + 2) % 3] * e[1][(k + 1) % 3]) * n[corner[0] * 3 + k];
					if (sum < 0.0)
						std::swap(corner[1], corner[2]);
				}
				for (size_t c : corner)
				{
					const auto v = turned(p[c * 3], p[c * 3 + 1], p[c * 3 + 2], 0.1);
					mesh.positions.insert(mesh.positions.end(), v.begin(), v.end());
					if (n.size() == p.size())
					{
						const auto d = turned(n[c * 3], n[c * 3 + 1], n[c * 3 + 2], 1.0);
						mesh.normals.insert(mesh.normals.end(), d.begin(), d.end());
					}
				}
				mesh.slots.push_back(slot);
			}
		}
		if (mesh.normals.size() != mesh.positions.size())
			mesh.normals.clear();
		if (mesh.paints.empty())
			mesh.paints.emplace_back();         // nothing to see, but it has a line in the tree
		model->designs[job.design].mesh = made;
	}
};

ModelReader::ModelReader() : s_(new State)
{
	// Inside KOMPAS its own libraries hand out the application.
	wchar_t path[MAX_PATH];
	GetModuleFileNameW(nullptr, path, MAX_PATH);
	std::wstring folder(path);
	folder.resize(folder.find_last_of(L'\\') + 1);
	using Create = LPDISPATCH(WINAPI*)();
	if (HMODULE library = LoadLibraryW((folder + L"kAPI5.dll").c_str()))
		if (const auto create = reinterpret_cast<Create>(GetProcAddress(library, "CreateKompasObject")))
			s_->app5 = api5::KompasObjectPtr(IDispatchPtr(create(), false));
	if (HMODULE library = LoadLibraryW((folder + L"kAPI7.dll").c_str()))
		if (const auto create = reinterpret_cast<Create>(GetProcAddress(library, "CreateKompasApplication")))
			s_->app = api7::IApplicationPtr(IDispatchPtr(create(), false));
}

ModelReader::~ModelReader() = default;

bool ModelReader::begin(double fineness)
{
	s_->pending.clear();
	s_->next = 0;
	s_->model.reset();
	s_->document = s_->app ? api7::IKompasDocument3DPtr(s_->app->ActiveDocument) : nullptr;
	const api7::IPart7Ptr top = s_->document && s_->app5 ? s_->document->TopPart : nullptr;
	if (!top)
		return false;
	s_->fineness = fineness;
	s_->model = std::make_unique<Model>();
	s_->model->title = utf8(s_->document->Name);
	s_->model->file = utf8(s_->document->PathName);
	const State::Scan scan = State::scan(top);
	const std::vector<State::Found>& found = scan.found;
	std::map<std::string, uint64_t> shapes;
	s_->state = s_->stateOf(found, shapes);
	std::map<std::string, uint32_t> designs;
	for (const State::Found& f : found)
	{
		const std::string id = State::idOf(f);
		const auto [known, fresh] = designs.try_emplace(id, uint32_t(s_->model->designs.size()));
		if (fresh)
		{
			Design design;
			design.key = f.key;
			const api7::IModelObjectPtr object = f.part;
			design.name = object ? utf8(object->Name) : f.key;
			design.material = utf8(f.part->Material);
			const uint64_t state = State::combine(shapes[id], uint64_t(fineness * 1000.0));
			if (const auto old = s_->kept.find(id); old != s_->kept.end() && old->second.state == state)
				design.mesh = old->second.mesh;
			else
				s_->pending.push_back({ f.part, known->second, state });
			s_->model->designs.push_back(std::move(design));
		}
		s_->place(f, known->second);
	}
	// The tree: subassemblies and parts below each group by name, equal parts on one line.
	std::vector<std::map<uint32_t, uint32_t>> inside(scan.groups.size());
	for (const State::Found& f : found)
		++inside[f.group][designs[State::idOf(f)]];
	std::vector<Branch>& tree = s_->model->tree;
	const std::vector<Design>& all = s_->model->designs;
	const auto grow = [&](const auto& self, uint32_t group, uint32_t parent, uint32_t depth) -> void {
		std::vector<uint32_t> groups;
		for (uint32_t g = 1; g < scan.groups.size(); ++g)
			if (scan.groups[g].parent == group)
				groups.push_back(g);
		std::stable_sort(groups.begin(), groups.end(), [&](uint32_t a, uint32_t b) { return scan.groups[a].name < scan.groups[b].name; });
		for (const uint32_t g : groups)
		{
			const size_t line = tree.size();
			tree.push_back({ scan.groups[g].key, scan.groups[g].name, parent, Branch::kNone, depth, scan.groups[g].copies });
			self(self, g, uint32_t(line), depth + 1);
			if (tree.size() == line + 1)
				tree.pop_back();                // everything in it is hidden
			else
				tree[line].end = uint32_t(tree.size());
		}
		std::vector<std::pair<uint32_t, uint32_t>> parts(inside[group].begin(), inside[group].end());
		std::stable_sort(parts.begin(), parts.end(), [&](const auto& a, const auto& b) { return all[a.first].name < all[b.first].name; });
		for (const auto& [design, copies] : parts)
			tree.push_back({ all[design].key, all[design].name, parent, design, depth, copies, uint32_t(tree.size() + 1) });
	};
	grow(grow, 0, Branch::kNone, 0);
	s_->ids.clear();
	for (const auto& [id, design] : designs)
		s_->ids[design] = id;
	return true;
}

bool ModelReader::changed()
{
	const api7::IKompasDocument3DPtr active = s_->app ? api7::IKompasDocument3DPtr(s_->app->ActiveDocument) : nullptr;
	const api7::IPart7Ptr top = active && s_->app5 ? active->TopPart : nullptr;
	if (!top)
		return false;
	std::map<std::string, uint64_t> shapes;
	return s_->stateOf(State::scan(top).found, shapes) != s_->state;
}

bool ModelReader::step(double seconds)
{
	const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
	while (s_->next < s_->pending.size())
	{
		s_->read(s_->pending[s_->next++]);
		if (std::chrono::steady_clock::now() >= end)
			break;
	}
	return s_->next < s_->pending.size();
}

float ModelReader::progress() const { return s_->pending.empty() ? 1.0f : float(s_->next) / float(s_->pending.size()); }

std::unique_ptr<Model> ModelReader::take()
{
	std::unique_ptr<Model> model = std::move(s_->model);
	if (!model)
		return model;
	std::map<std::string, State::Kept> kept;
	for (uint32_t i = 0; i < model->designs.size(); ++i)
		if (const auto old = s_->kept.find(s_->ids[i]); old != s_->kept.end() && old->second.mesh == model->designs[i].mesh)
			kept[s_->ids[i]] = old->second;
	for (const State::Pending& p : s_->pending)
		kept[s_->ids[p.design]] = { p.state, model->designs[p.design].mesh };
	s_->kept = std::move(kept);
	s_->pending.clear();
	model->low = { 1e30f, 1e30f, 1e30f };
	model->high = { -1e30f, -1e30f, -1e30f };
	for (const Placed& part : model->parts)
	{
		const std::vector<float>& p = model->designs[part.design].mesh->positions;
		for (size_t i = 0; i + 2 < p.size(); i += 3)
			for (int k = 0; k < 3; ++k)
			{
				const float* m = &part.transform[size_t(k) * 4];
				const float v = m[0] * p[i] + m[1] * p[i + 1] + m[2] * p[i + 2] + m[3];
				model->low[k] = std::min(model->low[k], v);
				model->high[k] = std::max(model->high[k], v);
			}
	}
	if (model->low[0] > model->high[0])
		model->low = model->high = { 0, 0, 0 };
	return model;
}

uintptr_t ModelReader::document() const
{
	const api7::IKompasDocument3DPtr active = s_->app ? api7::IKompasDocument3DPtr(s_->app->ActiveDocument) : nullptr;
	return active ? uintptr_t(active->Reference) : 0;
}

bool ModelReader::readView(View& view) const
{
	const api7::IKompasDocument3DPtr active = s_->app ? api7::IKompasDocument3DPtr(s_->app->ActiveDocument) : nullptr;
	if (!active)
		return false;
	const api7::IDocumentFramesPtr frames = active->DocumentFrames;
	const api7::IDocumentFramePtr frame = frames && frames->Count > 0 ? frames->GetItem(_variant_t(0L)) : nullptr;
	if (!frame)
		return false;
	RECT area{};
	GetClientRect(HWND(LONG_PTR(frame->GetHWND())), &area);
	const long cx = area.right / 2, cy = area.bottom / 2, reach = std::max(area.bottom / 4, 1L);
	double o[3][3], d[3][3];
	const long at[3][2] = { { cx, cy }, { cx + reach, cy }, { cx, cy - reach } };
	for (int i = 0; i < 3; ++i)
		if (!yes(frame->GetPickRay(at[i][0], at[i][1], &o[i][0], &o[i][1], &o[i][2], &d[i][0], &d[i][1], &d[i][2])))
			return false;
	const auto unit = [](std::array<float, 3> v) {
		const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
		return l > 0.0f ? std::array<float, 3>{ v[0] / l, v[1] / l, v[2] / l } : v;
	};
	const auto cross = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
		return std::array<float, 3>{ a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
	};
	view.perspective = yes(active->Perspective);
	view.forward = unit(turned(d[0][0], d[0][1], d[0][2], 1.0));
	view.position = turned(o[0][0], o[0][1], o[0][2], 0.1);
	std::array<float, 3> side, rise;
	if (view.perspective)
	{
		const auto a = unit(turned(d[1][0], d[1][1], d[1][2], 1.0)), b = unit(turned(d[2][0], d[2][1], d[2][2], 1.0));
		side = { a[0] - view.forward[0], a[1] - view.forward[1], a[2] - view.forward[2] };
		const float c = b[0] * view.forward[0] + b[1] * view.forward[1] + b[2] * view.forward[2];
		rise = { b[0] / c - view.forward[0], b[1] / c - view.forward[1], b[2] / c - view.forward[2] };
		// The rays begin somewhere between the eye and the model. The eye is where they meet.
		double across = 0.0, spread = 0.0;
		for (int k = 0; k < 3; ++k)
		{
			across += (o[1][k] - o[0][k]) * (d[1][k] - d[0][k]);
			spread += (d[1][k] - d[0][k]) * (d[1][k] - d[0][k]);
		}
		const double t = spread > 0.0 ? -across / spread : 0.0;
		view.position = turned(o[0][0] + t * d[0][0], o[0][1] + t * d[0][1], o[0][2] + t * d[0][2], 0.1);
	}
	else
	{
		side = turned(o[1][0] - o[0][0], o[1][1] - o[0][1], o[1][2] - o[0][2], 0.1);
		rise = turned(o[2][0] - o[0][0], o[2][1] - o[0][1], o[2][2] - o[0][2], 0.1);
	}
	view.height = std::sqrt(rise[0] * rise[0] + rise[1] * rise[1] + rise[2] * rise[2]) / float(reach) * float(area.bottom);
	view.right = unit(side);
	view.up = unit(cross(view.right, view.forward));
	if (view.up[0] * rise[0] + view.up[1] * rise[1] + view.up[2] * rise[2] < 0.0f)
		view.up = { -view.up[0], -view.up[1], -view.up[2] };
	view.right = unit(cross(view.forward, view.up));
	if (view.right[0] * side[0] + view.right[1] * side[1] + view.right[2] * side[2] < 0.0f)
		view.right = { -view.right[0], -view.right[1], -view.right[2] };
	return view.height > 0.0f;
}

} // namespace octa
