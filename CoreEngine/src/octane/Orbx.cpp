#include "octane/Orbx.h"

#include "backend/RenderBackend.h"

#include <algorithm>

namespace spektra::orbx
{

namespace
{

constexpr size_t kChunk = 1u << 20;
constexpr uint8_t kHeader[] = { 0x0e, 0x02, 'O', 'X', 0x12, 0x01, 0x1a, 0x1d, 0x61, 0x5e, 0x0e,
	'o', 'c', 't', 'a', 'n', 'e', '_', 'v', 'e', 'r', 's', 'i', 'o', 'n', 0x66 };
constexpr uint8_t kSignature[] = { 0x04, 0x11, 0x5a, 0x9f };
constexpr uint8_t kTable[] = { 0x79, 0x79, 0x1e, 0x04, 'f', 'i', 'l', 'e' };

class Reader
{
public:
	explicit Reader(const std::vector<uint8_t>& data) : d_(data) { }

	uint8_t byte()
	{
		need(1);
		return d_[i++];
	}
	uint64_t integer()
	{
		const uint8_t b = byte();
		int extra = b < 0x80 ? 0 : b < 0xc0 ? 1 : b < 0xe0 ? 2 : b < 0xf0 ? 3 : 4;
		uint64_t v = extra == 4 ? 0 : b & (0x7f >> extra);
		while (extra-- > 0)
			v = v << 8 | byte();
		return v;
	}
	void expect(uint8_t value)
	{
		if (byte() != value)
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "ORBX: unexpected data at byte " + std::to_string(i - 1));
	}
	void need(uint64_t count) const
	{
		if (count > d_.size() - i)
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "ORBX: the package is truncated");
	}
	uint8_t peek() const
	{
		need(1);
		return d_[i];
	}

	size_t i = 0;

private:
	const std::vector<uint8_t>& d_;
};

void put(std::vector<uint8_t>& out, uint64_t v)
{
	const int extra = v < 0x80 ? 0 : v < 0x4000 ? 1 : v < 0x200000 ? 2 : v < 0x10000000 ? 3 : 4;
	constexpr uint8_t prefix[] = { 0x00, 0x80, 0xc0, 0xe0, 0xf0 };
	out.push_back(uint8_t(prefix[extra] | (extra == 4 ? 0 : v >> (8 * extra))));
	for (int k = extra - 1; k >= 0; --k)
		out.push_back(uint8_t(v >> (8 * k)));
}

} // namespace

bool isPackage(const std::vector<uint8_t>& data)
{
	return data.size() > sizeof(kHeader) && std::equal(kHeader, kHeader + 4, data.begin());
}

Files read(const std::vector<uint8_t>& data, std::string& version)
{
	Reader r(data);
	for (uint8_t b : kHeader)
		r.expect(b);
	const uint64_t length = r.integer();
	r.need(length);
	version.assign(data.begin() + std::ptrdiff_t(r.i), data.begin() + std::ptrdiff_t(r.i + length));
	r.i += size_t(length);
	r.expect(0x00);

	struct Chunk
	{
		size_t begin, size;
	};
	std::vector<Chunk> chunks;
	while (r.peek() == 0x3f)
	{
		r.byte();
		const uint64_t size = r.integer();
		r.need(size);
		chunks.push_back({ r.i, size_t(size) });
		r.i += size_t(size);
	}
	for (uint8_t b : kTable)
		r.expect(b);
	r.expect(0x3b);
	if (r.integer() != chunks.size())
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "ORBX: the chunk table does not match the data");
	r.expect(0x43);
	r.integer();                        // sum of all sizes
	if (r.peek() == 0x4d)               // eight bytes that version 11 adds
	{
		r.need(9);
		r.i += 9;
	}
	r.expect(0x00);
	r.expect(0x00);
	r.expect(0x71);
	r.expect(0x71);
	while (r.peek() == 0x33)
	{
		r.byte();
		r.integer();                    // distance from the previous chunk
		r.expect(0x53);
		r.integer();                    // size
	}
	r.expect(0x00);
	r.expect(0x00);
	r.expect(0x69);
	r.expect(0x69);

	Files files;
	while (r.peek() == 0x23)
	{
		r.byte();
		size_t chunk = size_t(r.integer());
		r.expect(0x33);
		const uint64_t size = r.integer();
		r.expect(0x3e);
		const uint64_t nameLength = r.integer();
		r.need(nameLength);
		std::string name(data.begin() + std::ptrdiff_t(r.i), data.begin() + std::ptrdiff_t(r.i + nameLength));
		r.i += size_t(nameLength);
		if (size > data.size())
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "ORBX: " + name + " has an impossible size");
		std::vector<uint8_t> contents;
		contents.reserve(size_t(size));
		while (contents.size() < size)
		{
			if (chunk >= chunks.size())
				throw Error(SPK_ERROR_INVALID_ARGUMENT, "ORBX: " + name + " is incomplete");
			const Chunk& c = chunks[chunk++];
			contents.insert(contents.end(), data.begin() + std::ptrdiff_t(c.begin), data.begin() + std::ptrdiff_t(c.begin + c.size));
		}
		if (contents.size() != size)
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "ORBX: the size of " + name + " does not match its chunks");
		std::replace(name.begin(), name.end(), '\\', '/');
		files[name] = std::move(contents);
	}
	return files;
}

std::vector<uint8_t> write(const Files& files, const std::string& version)
{
	std::vector<uint8_t> out(std::begin(kHeader), std::end(kHeader));
	put(out, version.size());
	out.insert(out.end(), version.begin(), version.end());
	out.push_back(0x00);

	std::vector<const Files::value_type*> order;
	for (const auto& file : files)
		if (file.first != "project.ocs")
			order.push_back(&file);
	if (auto project = files.find("project.ocs"); project != files.end())
		order.push_back(&*project);

	std::vector<std::pair<size_t, size_t>> chunks;      // offset, size
	std::map<std::string, size_t> first;
	uint64_t total = 0;
	for (const auto* file : order)
	{
		first[file->first] = chunks.size();
		const std::vector<uint8_t>& contents = file->second;
		for (size_t begin = 0; begin < contents.size(); begin += kChunk)
		{
			const size_t size = std::min(kChunk, contents.size() - begin);
			chunks.emplace_back(out.size(), size);
			out.push_back(0x3f);
			put(out, size);
			out.insert(out.end(), contents.begin() + std::ptrdiff_t(begin), contents.begin() + std::ptrdiff_t(begin + size));
			total += size;
		}
	}
	const size_t directory = out.size();
	out.insert(out.end(), std::begin(kTable), std::end(kTable));
	out.push_back(0x3b);
	put(out, chunks.size());
	out.push_back(0x43);
	put(out, total);
	out.insert(out.end(), { 0x00, 0x00, 0x71, 0x71 });
	for (size_t i = 0; i < chunks.size(); ++i)
	{
		out.push_back(0x33);
		put(out, i ? chunks[i].first - chunks[i - 1].first : 0);
		out.push_back(0x53);
		put(out, chunks[i].second);
	}
	out.insert(out.end(), { 0x00, 0x00, 0x69, 0x69 });
	for (const auto& [name, contents] : files)          // the directory is sorted by name
	{
		out.push_back(0x23);
		put(out, first[name]);
		out.push_back(0x33);
		put(out, contents.size());
		out.push_back(0x3e);
		put(out, name.size());
		out.insert(out.end(), name.begin(), name.end());
	}
	out.insert(out.end(), { 0x00, 0x00 });
	// Readers find the directory from the end: its length and a signature follow it. Octane writes
	// all of this twice.
	const uint32_t length = uint32_t(out.size() - directory);
	for (int k = 0; k < 4; ++k)
		out.push_back(uint8_t(length >> (8 * k)));
	out.insert(out.end(), std::begin(kSignature), std::end(kSignature));
	const std::vector<uint8_t> copy(out.begin() + std::ptrdiff_t(directory), out.end());
	out.insert(out.end(), copy.begin(), copy.end());
	return out;
}

} // namespace spektra::orbx
