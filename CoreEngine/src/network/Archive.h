// Turns the descriptions of the C interface into bytes and back. The same function does both, so they cannot differ.
#pragma once

#include "backend/RenderBackend.h"

#include <cstring>
#include <deque>
#include <type_traits>
#include <vector>

namespace spektra::net
{

// Bytes of one part of a scene. When reading, pointers lead into the buffer, which has to stay. Nothing in it is trusted:
// other computers send it.
class Archive
{
public:
	Archive() = default;                                                                    // writes
	explicit Archive(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)), reading_(true) { }

	bool reading() const { return reading_; }
	const std::vector<uint8_t>& bytes() const { return bytes_; }

	template <typename T> void value(T& v)
	{
		static_assert(std::is_trivially_copyable_v<T>);
		if (reading_)
			std::memcpy(static_cast<void*>(&v), take(sizeof(T)), sizeof(T));
		else
			append(&v, sizeof(T));
	}

	// An optional list. T may be void for raw bytes.
	template <typename T> void list(const T*& p, size_t count)
	{
		using Item = std::conditional_t<std::is_void_v<T>, uint8_t, T>;
		uint64_t stored = p ? count : 0;
		value(stored);
		align();
		if (!reading_)
		{
			append(p, size_t(stored) * sizeof(Item));
			return;
		}
		if (stored != 0 && stored != count)
			fail();
		p = stored ? reinterpret_cast<const T*>(take(size_t(stored), sizeof(Item))) : nullptr;
	}

	// Values of triangle corners, size numbers each. Corners that meet in a vertex mostly have the same one, so it is stored
	// once together with the vertex, and every corner says which of the values there is its own.
	void corners(const float*& p, size_t size, const uint32_t* indices, size_t cornerCount, size_t vertexCount)
	{
		std::vector<uint8_t> counts, codes;
		std::vector<float> values;
		uint32_t shared = !reading_ && p && indices && share(p, size, indices, cornerCount, vertexCount, counts, codes, values) ? 1 : 0;
		value(shared);
		if (!shared)
		{
			list(p, cornerCount * size);
			return;
		}
		uint64_t stored = values.size();
		value(stored);
		const uint8_t *count = counts.data(), *code = codes.data();
		const float* from = values.data();
		list(count, vertexCount);
		list(code, cornerCount);
		list(from, size_t(stored));
		if (!reading_)
			return;
		if (!indices || (vertexCount && !count) || (cornerCount && !code) || (stored && !from))
			fail();
		std::vector<size_t> first(vertexCount + 1);
		for (size_t v = 0; v < vertexCount; ++v)
			first[v + 1] = first[v] + count[v];
		if (first[vertexCount] * size != stored)
			fail();
		std::vector<float>& all = unpacked_.emplace_back(cornerCount * size);
		for (size_t c = 0; c < cornerCount; ++c)
		{
			const size_t v = indices[c];
			if (v >= vertexCount || code[c] >= count[v])
				fail();
			std::memcpy(all.data() + c * size, from + (first[v] + code[c]) * size, size * sizeof(float));
		}
		p = all.data();
	}

	void text(const char*& p)
	{
		uint64_t size = p ? std::strlen(p) + 1 : 0;
		value(size);
		if (!reading_)
		{
			append(p, size_t(size));
			return;
		}
		p = size ? reinterpret_cast<const char*>(take(size_t(size), 1)) : nullptr;
		if (p && p[size - 1] != '\0')
			fail();
	}

private:
	// False when it would save nothing.
	static bool share(const float* p, size_t size, const uint32_t* indices, size_t cornerCount, size_t vertexCount, std::vector<uint8_t>& counts,
		std::vector<uint8_t>& codes, std::vector<float>& values)
	{
		constexpr uint32_t none = ~0u;
		struct Found { uint32_t corner, next; };
		std::vector<uint32_t> first(vertexCount, none);
		std::vector<Found> found;
		found.reserve(vertexCount + vertexCount / 4);
		counts.assign(vertexCount, 0);
		codes.resize(cornerCount);
		const size_t most = cornerCount * 3 / 4, bytes = size * sizeof(float);
		for (size_t c = 0; c < cornerCount; ++c)
		{
			const size_t v = indices[c];
			if (v >= vertexCount || found.size() > most)
				return false;
			uint32_t code = 0, *link = &first[v];
			while (*link != none && std::memcmp(p + size_t(found[*link].corner) * size, p + c * size, bytes) != 0)
			{
				link = &found[*link].next;
				++code;
			}
			if (*link == none)
			{
				if (code == 255)
					return false;
				*link = uint32_t(found.size());     // before the list grows and moves
				found.push_back({ uint32_t(c), none });
				++counts[v];
			}
			codes[c] = uint8_t(code);
		}
		values.reserve(found.size() * size);
		for (uint32_t start : first)
			for (uint32_t i = start; i != none; i = found[i].next)
				values.insert(values.end(), p + size_t(found[i].corner) * size, p + size_t(found[i].corner + 1) * size);
		return true;
	}

	[[noreturn]] static void fail() { throw Error(SPK_ERROR_INVALID_ARGUMENT, "a part of the scene is damaged"); }

	void align()
	{
		const size_t rest = at() % 16 ? 16 - at() % 16 : 0;
		if (reading_)
			take(rest);
		else
			bytes_.resize(bytes_.size() + rest);
	}
	size_t at() const { return reading_ ? position_ : bytes_.size(); }
	void append(const void* p, size_t size)
	{
		if (!size)
			return;
		const size_t old = bytes_.size();
		bytes_.resize(old + size);
		std::memcpy(bytes_.data() + old, p, size);
	}
	uint8_t* take(size_t count, size_t size = 1)
	{
		if (count > (bytes_.size() - position_) / size)
			fail();
		uint8_t* p = bytes_.data() + position_;
		position_ += count * size;
		return p;
	}

	std::vector<uint8_t> bytes_;
	std::deque<std::vector<float>> unpacked_;
	size_t position_ = 0;
	bool reading_ = false;
};

} // namespace spektra::net
