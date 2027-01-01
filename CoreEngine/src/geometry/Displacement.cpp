#include "geometry/Displacement.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <thread>
#include <unordered_map>

namespace spektra
{

namespace
{

struct Vec3
{
	float x = 0, y = 0, z = 0;
	Vec3 operator+(const Vec3& o) const { return { x + o.x, y + o.y, z + o.z }; }
	Vec3 operator-(const Vec3& o) const { return { x - o.x, y - o.y, z - o.z }; }
	Vec3 operator*(float s) const { return { x * s, y * s, z * s }; }
	Vec3& operator+=(const Vec3& o) { return *this = *this + o; }
};
Vec3 cross(const Vec3& a, const Vec3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 normalized(const Vec3& v, const Vec3& fallback = { 0, 1, 0 })
{
	const float l = std::sqrt(dot(v, v));
	return l > 1e-20f ? v * (1.0f / l) : fallback;
}

struct Corner
{
	uint32_t vertex = 0;
	Vec3 normal;
	float u = 0, v = 0;
};

struct Triangle
{
	Corner c[3];
	uint32_t slot = 0;
};

// Heights of a picture, reduced to the detail the mesh can show.
class HeightMap
{
public:
	explicit HeightMap(const spkDisplacement& d) : d_(d), width_(int(d.width)), height_(int(d.height))
	{
		values_.resize(size_t(width_) * size_t(height_));
		float decoded[256];
		for (int i = 0; i < 256; ++i)
		{
			const float v = float(i) / 255.0f;
			decoded[i] = d.format == SPK_TEXTURE_RGBA8_LINEAR ? v : v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
		}
		for (size_t i = 0; i < values_.size(); ++i)
		{
			if (d.format == SPK_TEXTURE_R32F)
			{
				values_[i] = static_cast<const float*>(d.pixels)[i];
				continue;
			}
			float sum = 0;
			for (size_t k = 0; k < 3; ++k)
			{
				if (d.format == SPK_TEXTURE_RGBA32F)
				{
					const float v = static_cast<const float*>(d.pixels)[i * 4 + k];
					sum += std::isfinite(v) ? v : 0.0f;
					continue;
				}
				sum += decoded[static_cast<const uint8_t*>(d.pixels)[i * 4 + k]];
			}
			values_[i] = sum / 3.0f;
		}
		// Texels finer than the triangles would only alias.
		while (d.levelOfDetail > 0 && width_ > 1 && height_ > 1 && std::max(width_, height_) >= int(d.levelOfDetail) * 2)
		{
			halve(values_, width_, height_, values_);
			width_ /= 2;
			height_ /= 2;
		}
		levels_.push_back({ std::move(values_), width_, height_ });
		while (levels_.back().width > 1 && levels_.back().height > 1)
		{
			const Level& fine = levels_.back();
			Level half{ {}, fine.width / 2, fine.height / 2 };
			halve(fine.values, fine.width, fine.height, half.values);
			levels_.push_back(std::move(half));
		}
	}

	// Distance along the normal at a texture coordinate, with the placement of image nodes, averaged over half of
	// what the point stands for: steps stay steep and single texels do not show.
	float at(float u, float v, float footprint) const
	{
		const float texels = footprint * float(std::max(levels_[0].width, levels_[0].height));
		const Level& level = levels_[std::min(size_t(std::max(std::log2(std::max(0.5f * texels, 1.0f)), 0.0f)), levels_.size() - 1)];
		const float x = u - 0.5f, y = v - 0.5f, c = std::cos(d_.rotation), s = std::sin(d_.rotation);
		const float px = (c * x - s * y) * d_.scale[0] + 0.5f + d_.offset[0], py = (s * x + c * y) * d_.scale[1] + 0.5f + d_.offset[1];
		const float fx = px * float(level.width) - 0.5f, fy = py * float(level.height) - 0.5f;
		const float x0 = std::floor(fx), y0 = std::floor(fy), tx = fx - x0, ty = fy - y0;
		const int ix = int(x0), iy = int(y0);
		const float value = (wrapped(level, ix, iy) * (1 - tx) + wrapped(level, ix + 1, iy) * tx) * (1 - ty)
			+ (wrapped(level, ix, iy + 1) * (1 - tx) + wrapped(level, ix + 1, iy + 1) * tx) * ty;
		return ((d_.invert ? 1.0f - value : value) - d_.midLevel) * d_.height3d;
	}

private:
	struct Level
	{
		std::vector<float> values;
		int width, height;
	};

	static void halve(const std::vector<float>& source, int width, int height, std::vector<float>& target)
	{
		const int w = width / 2, h = height / 2;
		std::vector<float> half(size_t(w) * size_t(h));
		auto texel = [&](int x, int y) { return source[size_t(y) * size_t(width) + size_t(x)]; };
		for (int y = 0; y < h; ++y)
			for (int x = 0; x < w; ++x)
				half[size_t(y) * size_t(w) + size_t(x)] = 0.25f * (texel(2 * x, 2 * y) + texel(2 * x + 1, 2 * y) + texel(2 * x, 2 * y + 1) + texel(2 * x + 1, 2 * y + 1));
		target = std::move(half);
	}

	float wrapped(const Level& level, int x, int y) const
	{
		bool inside = true;
		x = wrap(x, level.width, inside);
		y = wrap(y, level.height, inside);
		return inside ? level.values[size_t(y) * size_t(level.width) + size_t(x)] : 0.0f;
	}
	int wrap(int i, int n, bool& inside) const
	{
		switch (d_.wrap)
		{
			case SPK_WRAP_CLAMP: return std::clamp(i, 0, n - 1);
			case SPK_WRAP_BLACK:
				inside &= i >= 0 && i < n;
				return std::clamp(i, 0, n - 1);
			case SPK_WRAP_MIRROR:
			{
				const int m = ((i % (2 * n)) + 2 * n) % (2 * n);
				return m < n ? m : 2 * n - 1 - m;
			}
			default: return ((i % n) + n) % n;
		}
	}

	const spkDisplacement& d_;
	int width_, height_;
	std::vector<float> values_;     // only while the levels are built
	std::vector<Level> levels_;     // each half as fine as the one before
};

// Edges and their middle points. One flat table: a mesh has millions of edges, and a node for each would take longer than all the rest.
class EdgeTable
{
public:
	explicit EdgeTable(size_t expected)
	{
		size_t size = 1024;
		while (size < expected * 2)
			size *= 2;
		resize(size);
	}
	void insert(uint64_t key)
	{
		if ((count_ + 1) * 2 > keys_.size())
		{
			std::vector<uint64_t> old = std::move(keys_);
			resize(old.size() * 2);
			for (const uint64_t k : old)
				if (k != kFree)
					keys_[slot(k)] = k;
		}
		uint64_t& entry = keys_[slot(key)];
		count_ += entry == kFree;
		entry = key;
	}
	// The middle point, 0 until it is set; null for an edge that stays whole. Only after the last insert.
	uint32_t* find(uint64_t key)
	{
		if (points_.empty())
			points_.resize(keys_.size());
		const size_t i = slot(key);
		return keys_[i] == key ? &points_[i] : nullptr;
	}
	bool empty() const { return count_ == 0; }

private:
	static constexpr uint64_t kFree = ~0ull;
	void resize(size_t size)
	{
		keys_.assign(size, kFree);
		mask_ = size - 1;
	}
	size_t slot(uint64_t key) const
	{
		uint64_t h = key * 0x9E3779B97F4A7C15ull;
		size_t i = size_t(h ^ h >> 32) & mask_;
		while (keys_[i] != kFree && keys_[i] != key)
			i = (i + 1) & mask_;
		return i;
	}

	std::vector<uint64_t> keys_;
	std::vector<uint32_t> points_;
	size_t count_ = 0, mask_ = 0;
};

// Lets a long calculation stop when nobody waits for it any more.
void stopIf(const volatile uint32_t* cancel)
{
	if (cancel && *cancel)
		throw Error(SPK_CANCELLED, "cancelled");
}

uint64_t edgeKey(uint32_t a, uint32_t b) { return a < b ? uint64_t(a) << 32 | b : uint64_t(b) << 32 | a; }

struct PositionHash
{
	size_t operator()(const std::array<int32_t, 3>& p) const
	{
		return size_t(uint32_t(p[0])) * 73856093u ^ size_t(uint32_t(p[1])) * 19349663u ^ size_t(uint32_t(p[2])) * 83492791u;
	}
};

Corner middle(const Corner& a, const Corner& b, uint32_t vertex)
{
	return { vertex, normalized(a.normal + b.normal, a.normal), 0.5f * (a.u + b.u), 0.5f * (a.v + b.v) };
}

// How many pixels long an edge looks. Judged by its ends and its middle alone, so both sides of it agree.
class PixelLength
{
public:
	explicit PixelLength(const spkDisplacementView& view) : v_(view) { }

	float operator()(const Vec3& a, const Vec3& b) const
	{
		constexpr float beyond = 8.0f;      // coarser out of the picture
		const Vec3 edge = b - a, m = (a + b) * 0.5f;
		const float* t = v_.toCamera;
		const Vec3 p = { t[0] * m.x + t[1] * m.y + t[2] * m.z + t[3], t[4] * m.x + t[5] * m.y + t[6] * m.z + t[7], t[8] * m.x + t[9] * m.y + t[10] * m.z + t[11] };
		const Vec3 e = { t[0] * edge.x + t[1] * edge.y + t[2] * edge.z, t[4] * edge.x + t[5] * edge.y + t[6] * edge.z, t[8] * edge.x + t[9] * edge.y + t[10] * edge.z };
		const float length = std::sqrt(dot(e, e));
		// The nearest the edge can come.
		const float distance = v_.orthographic ? 1.0f : std::max(std::sqrt(dot(p, p)) - 0.5f * length, 0.05f * length);
		float pixels = length / std::max(v_.pixel * distance, 1e-12f);
		// An edge that points away from the eye looks short. Steps of the relief stand upright on it, though, so it
		// counts for more than it shows.
		const float along = v_.orthographic ? e.z : dot(e, p) / std::max(std::sqrt(dot(p, p)), 1e-12f);
		const float seen = length > 0.0f ? std::sqrt(std::max(1.0f - along * along / (length * length), 0.0f)) : 1.0f;
		pixels *= std::sqrt(std::max(seen, 0.02f));
		if (v_.left < v_.right)
		{
			const float depth = v_.orthographic ? 1.0f : std::max(p.z, 0.0f) + length;
			const float margin = length + 0.05f * depth * (v_.right - v_.left);
			if (p.x < v_.left * depth - margin || p.x > v_.right * depth + margin || p.y < v_.bottom * depth - margin || p.y > v_.top * depth + margin
				|| p.z + length < 0.0f)
				pixels /= beyond;
		}
		return pixels;
	}

private:
	const spkDisplacementView& v_;
};

// Splits every edge whose texture length exceeds a texel and, with a view, that is longer than a pixel. Edges are judged as a whole, so
// neighbours always agree and no gaps can open.
bool refine(std::vector<Vec3>& points, std::vector<Triangle>& triangles, const spkDisplacement* const* slots, uint32_t slotCount, uint32_t maxTriangles,
	const spkDisplacementView* view, const volatile uint32_t* cancel)
{
	auto measure = [&](const Triangle& t) {
		std::array<float, 3> result{};
		const spkDisplacement* d = t.slot < slotCount ? slots[t.slot] : nullptr;
		if (d && d->levelOfDetail)
			for (int i = 0; i < 3; ++i)
			{
				const Corner &a = t.c[i], &b = t.c[(i + 1) % 3];
				if (a.vertex == b.vertex)
					continue;       // no edge, as at the poles of a sphere
				const float du = (a.u - b.u) * d->scale[0], dv = (a.v - b.v) * d->scale[1];
				result[i] = std::sqrt(du * du + dv * dv) * float(d->levelOfDetail);
				if (view && result[i] > 1.0f)
					result[i] = std::min(result[i], PixelLength(*view)(points[a.vertex], points[b.vertex]));
			}
		return result;
	};
	for (int pass = 0; pass < 20; ++pass)
	{
		stopIf(cancel);
		// Half of the processor at most: someone may be working next to this.
		std::vector<std::array<float, 3>> lengths(triangles.size());
		{
			const size_t workers = triangles.size() < 20000 ? 1 : std::clamp<size_t>(std::thread::hardware_concurrency() / 2, 1, 16);
			auto part = [&](size_t index) {
				for (size_t i = triangles.size() * index / workers, end = triangles.size() * (index + 1) / workers; i < end; ++i)
					lengths[i] = measure(triangles[i]);
			};
			std::vector<std::jthread> threads;
			for (size_t i = 1; i < workers; ++i)
				threads.emplace_back(part, i);
			part(0);
		}
		// Count requests before building a potentially huge edge table. Each
		// requested side costs at least one triangle, including shared edges.
		const size_t remaining = maxTriangles - triangles.size();
		bool longestOnly = false;
		if (remaining < 3 * triangles.size())
		{
			size_t sides = 0, faces = 0;
			for (const auto& l : lengths)
			{
				const int count = int(l[0] > 1) + int(l[1] > 1) + int(l[2] > 1);
				sides += count;
				faces += count != 0;
				if (faces > remaining)
					return true;
			}
			// A full pass would exceed the cap. On regular grids both triangles
			// nominate the same diagonal, adding the missing height at each cell centre.
			longestOnly = sides > remaining;
		}
		EdgeTable split(triangles.size());
		size_t added = 0;
		for (size_t index = 0; index < triangles.size(); ++index)
		{
			const Triangle& t = triangles[index];
			const auto& l = lengths[index];
			const int longest = int(std::max_element(l.begin(), l.end()) - l.begin());
			for (int i = 0; i < 3; ++i)
			{
				const Corner &a = t.c[i], &b = t.c[(i + 1) % 3];
				if (l[i] > 1.0f && (!longestOnly || i == longest))
					split.insert(edgeKey(a.vertex, b.vertex));
			}
		}
		if (split.empty())
			return false;
		stopIf(cancel);
		for (const Triangle& t : triangles)
			for (int i = 0; i < 3; ++i)
				added += split.find(edgeKey(t.c[i].vertex, t.c[(i + 1) % 3].vertex)) != nullptr;
		if (triangles.size() + added > maxTriangles)
			return true;
		for (const Triangle& t : triangles)             // in order of appearance: the result must not depend on hashing
			for (int i = 0; i < 3; ++i)
			{
				const uint32_t a = t.c[i].vertex, b = t.c[(i + 1) % 3].vertex;
				uint32_t* found = split.find(edgeKey(a, b));
				if (found && *found == 0)
				{
					points.push_back((points[a] + points[b]) * 0.5f);
					*found = uint32_t(points.size() - 1);
				}
			}
		stopIf(cancel);
		std::vector<Triangle> next;
		next.reserve(triangles.size() + added);
		for (const Triangle& t : triangles)
		{
			Corner m[3];
			bool cut[3];
			int cuts = 0;
			for (int i = 0; i < 3; ++i)
			{
				const Corner &a = t.c[i], &b = t.c[(i + 1) % 3];
				const uint32_t* found = split.find(edgeKey(a.vertex, b.vertex));
				cut[i] = found != nullptr;
				if (cut[i])
				{
					m[i] = middle(a, b, *found);
					++cuts;
				}
			}
			auto add = [&](const Corner& a, const Corner& b, const Corner& c) { next.push_back({ { a, b, c }, t.slot }); };
			if (cuts == 0)
				next.push_back(t);
			else if (cuts == 3)
			{
				add(t.c[0], m[0], m[2]);
				add(m[0], t.c[1], m[1]);
				add(m[2], m[1], t.c[2]);
				add(m[0], m[1], m[2]);
			}
			else
			{
				// Rotated so that edge 0 is cut, and with two cuts edge 2 is not.
				int r = 0;
				while (!(cut[r] && (cuts == 1 || cut[(r + 1) % 3])))
					++r;
				const Corner &a = t.c[r], &b = t.c[(r + 1) % 3], &c = t.c[(r + 2) % 3];
				const Corner &ab = m[r], &bc = m[(r + 1) % 3];
				if (cuts == 1)
				{
					add(a, ab, c);
					add(ab, b, c);
				}
				else
				{
					add(ab, b, bc);
					add(a, ab, bc);
					add(a, bc, c);
				}
			}
		}
		triangles = std::move(next);
		if (longestOnly)
			return true;
	}
	return false;
}

} // namespace

DisplacedMesh displaceMesh(const spkMeshDesc& mesh, const spkDisplacement* const* slots, uint32_t slotCount, uint32_t maxTriangles,
	const spkDisplacementView* view, const volatile uint32_t* cancel)
{
	auto require = [](bool condition, const char* message) {
		if (!condition)
			throw Error(SPK_ERROR_INVALID_ARGUMENT, message);
	};
	require(mesh.positions && mesh.indices && mesh.vertexCount && mesh.triangleCount, "a mesh needs vertices and triangles");
	require(mesh.uvs, "displacement needs texture coordinates");
	std::vector<std::unique_ptr<HeightMap>> maps(slotCount);
	for (uint32_t i = 0; i < slotCount; ++i)
		if (const spkDisplacement* d = slots[i])
		{
			require(d->pixels && d->width && d->height && d->width <= 32768 && d->height <= 32768, "a displacement needs a height map");
			require(std::isfinite(d->height3d) && std::isfinite(d->midLevel) && std::isfinite(d->rotation), "a displacement has a non-finite parameter");
			maps[i] = std::make_unique<HeightMap>(*d);
		}

	// Points at the same place move together, whether the mesh shares them or not. Rounding
	// forgives the last digits, in which the ends of a closed surface often differ.
	float extent = 0;
	for (size_t i = 0; i < size_t(mesh.vertexCount) * 3; ++i)
		extent = std::max(extent, std::abs(mesh.positions[i]));
	const float grid = extent > 0 ? 500000.0f / extent : 1.0f;
	std::vector<Vec3> points;
	std::vector<uint32_t> welded(mesh.vertexCount);
	{
		std::unordered_map<std::array<int32_t, 3>, uint32_t, PositionHash> known;
		known.reserve(mesh.vertexCount);
		for (uint32_t i = 0; i < mesh.vertexCount; ++i)
		{
			const float* p = mesh.positions + size_t(i) * 3;
			const std::array<int32_t, 3> key = { int32_t(std::lround(p[0] * grid)), int32_t(std::lround(p[1] * grid)), int32_t(std::lround(p[2] * grid)) };
			const auto [entry, isNew] = known.emplace(key, uint32_t(points.size()));
			if (isNew)
				points.push_back({ p[0], p[1], p[2] });
			welded[i] = entry->second;
		}
	}
	std::vector<Triangle> triangles(mesh.triangleCount);
	for (uint32_t i = 0; i < mesh.triangleCount; ++i)
	{
		Triangle& t = triangles[i];
		t.slot = mesh.materialSlots ? mesh.materialSlots[i] : 0;
		for (uint32_t k = 0; k < 3; ++k)
		{
			const size_t corner = size_t(i) * 3 + k;
			require(mesh.indices[corner] < mesh.vertexCount, "a mesh index is out of range");
			t.c[k].vertex = welded[mesh.indices[corner]];
			t.c[k].u = mesh.uvs[corner * 2];
			t.c[k].v = mesh.uvs[corner * 2 + 1];
		}
		const Vec3 face = normalized(cross(points[t.c[1].vertex] - points[t.c[0].vertex], points[t.c[2].vertex] - points[t.c[0].vertex]));
		for (uint32_t k = 0; k < 3; ++k)
		{
			const float* n = mesh.normals ? mesh.normals + (size_t(i) * 3 + k) * 3 : nullptr;
			t.c[k].normal = n ? normalized({ n[0], n[1], n[2] }, face) : face;
		}
	}

	std::erase_if(triangles, [](const Triangle& t) { return t.c[0].vertex == t.c[1].vertex || t.c[1].vertex == t.c[2].vertex || t.c[2].vertex == t.c[0].vertex; });

	DisplacedMesh result;
	result.limited = refine(points, triangles, slots, slotCount, std::max(maxTriangles, mesh.triangleCount), view, cancel);
	stopIf(cancel);

	// Every point gets one direction and one height: the averages over its corners. That keeps
	// hard edges and texture seams closed.
	std::vector<Vec3> direction(points.size());
	std::vector<double> height(points.size(), 0.0);
	std::vector<uint32_t> count(points.size(), 0);
	// The distance to the neighbours in the texture.
	std::vector<float> reach(points.size(), 0.0f);
	std::vector<uint32_t> neighbours(points.size(), 0);
	for (const Triangle& t : triangles)
		if (const spkDisplacement* d = t.slot < slotCount ? slots[t.slot] : nullptr)
			for (int i = 0; i < 3; ++i)
			{
				const Corner &a = t.c[i], &b = t.c[(i + 1) % 3];
				const float length = std::hypot((a.u - b.u) * d->scale[0], (a.v - b.v) * d->scale[1]);
				for (const uint32_t vertex : { a.vertex, b.vertex })
				{
					reach[vertex] += length;
					++neighbours[vertex];
				}
			}
	for (const Triangle& t : triangles)
	{
		const HeightMap* map = t.slot < slotCount ? maps[t.slot].get() : nullptr;
		for (const Corner& c : t.c)
		{
			direction[c.vertex] += c.normal;
			height[c.vertex] += map ? map->at(c.u, c.v, slots[t.slot]->levelOfDetail && neighbours[c.vertex] ? reach[c.vertex] / float(neighbours[c.vertex]) : 0.0f) : 0.0f;
			++count[c.vertex];
		}
	}
	stopIf(cancel);
	std::vector<Vec3> moved(points.size());
	for (size_t i = 0; i < points.size(); ++i)
		moved[i] = count[i] ? points[i] + normalized(direction[i], {}) * float(height[i] / count[i]) : points[i];

	// Shading normals follow the new surface. Corners that were smooth stay smooth, hard edges
	// stay hard: only corners that shared a normal are averaged.
	struct Group
	{
		int16_t normal[3];
		uint32_t next;              // of the same point
		Vec3 sum;
	};
	// The first group of every point stands at its index, further ones follow behind all points.
	constexpr uint32_t kEnd = ~0u, kUnset = ~0u - 1;
	std::vector<Group> smooth(points.size(), Group{ {}, kUnset, {} });
	auto group = [&](const Corner& c) -> Vec3& {
		auto round = [](float v) { return int16_t(std::lround(v * 200.0f)); };
		const int16_t normal[3] = { round(c.normal.x), round(c.normal.y), round(c.normal.z) };
		uint32_t i = c.vertex;
		if (smooth[i].next == kUnset)
		{
			std::memcpy(smooth[i].normal, normal, sizeof(normal));
			smooth[i].next = kEnd;
		}
		while (std::memcmp(smooth[i].normal, normal, sizeof(normal)) != 0)
		{
			if (smooth[i].next == kEnd)
			{
				Group added{ { normal[0], normal[1], normal[2] }, kEnd, {} };
				smooth[i].next = uint32_t(smooth.size());
				smooth.push_back(added);
			}
			i = smooth[i].next;
		}
		return smooth[i].sum;
	};
	for (const Triangle& t : triangles)
	{
		const Vec3 face = cross(moved[t.c[1].vertex] - moved[t.c[0].vertex], moved[t.c[2].vertex] - moved[t.c[0].vertex]);
		for (const Corner& c : t.c)
			group(c) += face;
	}
	stopIf(cancel);
	result.positions.reserve(points.size() * 3);
	for (const Vec3& p : moved)
		result.positions.insert(result.positions.end(), { p.x, p.y, p.z });
	result.indices.reserve(triangles.size() * 3);
	result.normals.reserve(triangles.size() * 9);
	result.uvs.reserve(triangles.size() * 6);
	result.slots.reserve(triangles.size());
	for (const Triangle& t : triangles)
	{
		const bool displaced = t.slot < slotCount && maps[t.slot];
		for (const Corner& c : t.c)
		{
			result.indices.push_back(c.vertex);
			const Vec3 n = displaced ? normalized(group(c), c.normal) : c.normal;
			result.normals.insert(result.normals.end(), { n.x, n.y, n.z });
			result.uvs.insert(result.uvs.end(), { c.u, c.v });
		}
		result.slots.push_back(t.slot);
	}
	return result;
}

} // namespace spektra
