#include "octane/Wavefront.h"

#include "backend/RenderBackend.h"

#include <charconv>
#include <cstdio>
#include <cstring>
#include <map>

namespace spektra
{

WavefrontMesh readWavefront(const char* text, size_t size)
{
	WavefrontMesh mesh;
	std::vector<float> uvs, normals;
	std::map<std::string, uint32_t> slotIds;
	uint32_t slot = 0;
	const char* end = text + size;
	bool allUvs = true, allNormals = true;
	struct Corner
	{
		uint32_t v;
		int64_t t, n;
	};
	std::vector<Corner> polygon;
	size_t line = 0;
	auto fail = [&](const char* message) { return Error(SPK_ERROR_INVALID_ARGUMENT, "OBJ line " + std::to_string(line) + ": " + message); };
	auto slotOf = [&](const std::string& name) {
		const auto [it, isNew] = slotIds.emplace(name, uint32_t(mesh.slotNames.size()));
		if (isNew)
			mesh.slotNames.push_back(name);
		return it->second;
	};
	bool named = false;

	for (const char* p = text; p < end;)
	{
		++line;
		const char* stop = static_cast<const char*>(std::memchr(p, '\n', size_t(end - p)));
		if (!stop)
			stop = end;
		const char* q = p;
		auto space = [&] { while (q < stop && (*q == ' ' || *q == '\t' || *q == '\r')) ++q; };
		auto numbers = [&](std::vector<float>& target, int count) {
			for (int i = 0; i < count; ++i)
			{
				space();
				float v = 0.0f;
				const auto r = std::from_chars(q, stop, v);
				if (r.ec != std::errc())
				{
					// vt may leave out its second component.
					if (i == 0 || &target == &mesh.positions)
						throw fail("a number is missing");
					v = 0.0f;
				}
				else
					q = r.ptr;
				target.push_back(v);
			}
		};
		space();
		if (stop - q > 2 && q[0] == 'v' && (q[1] == ' ' || q[1] == '\t'))
		{
			q += 1;
			numbers(mesh.positions, 3);
		}
		else if (stop - q > 3 && q[0] == 'v' && q[1] == 't')
		{
			q += 2;
			numbers(uvs, 2);
		}
		else if (stop - q > 3 && q[0] == 'v' && q[1] == 'n')
		{
			q += 2;
			numbers(normals, 3);
		}
		else if (stop - q > 7 && std::strncmp(q, "usemtl ", 7) == 0)
		{
			q += 7;
			space();
			const char* last = stop;
			while (last > q && (last[-1] == '\r' || last[-1] == ' '))
				--last;
			slot = slotOf(std::string(q, last));
			named = true;
		}
		else if (stop - q > 2 && q[0] == 'f' && (q[1] == ' ' || q[1] == '\t'))
		{
			++q;
			polygon.clear();
			const int64_t counts[3] = { int64_t(mesh.positions.size() / 3), int64_t(uvs.size() / 2), int64_t(normals.size() / 3) };
			for (;;)
			{
				space();
				if (q >= stop)
					break;
				int64_t values[3] = { 0, 0, 0 };
				for (int k = 0; k < 3; ++k)
				{
					const auto r = std::from_chars(q, stop, values[k]);
					if (r.ec == std::errc())
						q = r.ptr;
					if (values[k] < 0)
						values[k] += counts[k] + 1;
					if (values[k] < 0 || values[k] > counts[k] || (k == 0 && values[k] == 0))
						throw fail("a face index is out of range");
					if (q < stop && *q == '/')
						++q;
					else
						break;
				}
				if (q < stop && *q != ' ' && *q != '\t' && *q != '\r')
					throw fail("malformed face");
				polygon.push_back({ uint32_t(values[0] - 1), values[1] - 1, values[2] - 1 });
			}
			if (!named && mesh.slotNames.empty())
				slot = slotOf("default");
			for (size_t k = 2; k < polygon.size(); ++k)
			{
				for (const Corner& c : { polygon[0], polygon[k - 1], polygon[k] })
				{
					mesh.indices.push_back(c.v);
					allUvs &= c.t >= 0;
					allNormals &= c.n >= 0;
					const float* t = c.t >= 0 ? &uvs[size_t(c.t) * 2] : nullptr;
					mesh.uvs.insert(mesh.uvs.end(), { t ? t[0] : 0.0f, t ? 1.0f - t[1] : 0.0f });
					const float* n = c.n >= 0 ? &normals[size_t(c.n) * 3] : nullptr;
					mesh.normals.insert(mesh.normals.end(), { n ? n[0] : 0.0f, n ? n[1] : 0.0f, n ? n[2] : 0.0f });
				}
				mesh.slots.push_back(slot);
			}
		}
		p = stop + 1;
	}
	if (mesh.uvs.size() && !allUvs && uvs.empty())
		mesh.uvs.clear();
	// Zero normals tell the engine to use the face normal, so mixed meshes keep theirs.
	if (normals.empty())
		mesh.normals.clear();
	if (mesh.indices.empty())
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "OBJ: the file has no faces");
	return mesh;
}

std::string writeWavefront(const spkMeshDesc& mesh, const std::vector<std::string>& slotNames)
{
	std::string out = "# Octa\n";
	char buffer[160];
	auto append = [&](const char* format, auto... values) {
		std::snprintf(buffer, sizeof(buffer), format, values...);
		out += buffer;
	};
	for (uint32_t i = 0; i < mesh.vertexCount; ++i)
		append("v %.9g %.9g %.9g\n", mesh.positions[i * 3], mesh.positions[i * 3 + 1], mesh.positions[i * 3 + 2]);
	const size_t corners = size_t(mesh.triangleCount) * 3;
	if (mesh.uvs)
		for (size_t i = 0; i < corners; ++i)
			append("vt %.9g %.9g\n", mesh.uvs[i * 2], 1.0f - mesh.uvs[i * 2 + 1]);
	if (mesh.normals)
		for (size_t i = 0; i < corners; ++i)
			append("vn %.6g %.6g %.6g\n", mesh.normals[i * 3], mesh.normals[i * 3 + 1], mesh.normals[i * 3 + 2]);
	for (uint32_t slot = 0; slot < slotNames.size(); ++slot)
	{
		out += "usemtl " + slotNames[slot] + "\n";
		for (uint32_t t = 0; t < mesh.triangleCount; ++t)
		{
			if ((mesh.materialSlots ? mesh.materialSlots[t] : 0) != slot)
				continue;
			out += "f";
			for (size_t c = size_t(t) * 3; c < size_t(t) * 3 + 3; ++c)
			{
				append(" %u", mesh.indices[c] + 1);
				if (mesh.uvs)
					append("/%zu", c + 1);
				else if (mesh.normals)
					out += "/";
				if (mesh.normals)
					append("/%zu", c + 1);
			}
			out += "\n";
		}
	}
	return out;
}

} // namespace spektra
