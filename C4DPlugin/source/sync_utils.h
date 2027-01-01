// Small helpers shared by the translators.
#pragma once

#include <cstring>

#include "c4d.h"

#include "spektra/spektra.h"

namespace spektra
{

inline maxon::Result<void> Check(spkResult result)
{
	if (result == SPK_OK)
		return maxon::OK;
	return maxon::IllegalStateError(MAXON_SOURCE_LOCATION, String(spkGetLastError(), STRINGENCODING::UTF8));
}

// Whether the engine failed because its graphics card was reset. Only a new engine helps then.
inline Bool DeviceLost()
{
	return std::strstr(spkGetLastError(), "DEVICE_LOST") != nullptr;
}

// Files the plugin writes. The installer creates a folder "user" next to the plugin so that everything is
// in one place; without it they go to the preferences of Cinema 4D under a name of their own.
inline Filename GetUserPath(const Char* name, const Char* nameInPreferences)
{
	const Filename folder = GeGetPluginPath() + Filename("user"_s);
	// Without a look at the attributes: GeFExist() does not take a link for a folder.
	return GeFExist(folder + Filename("library"_s), true) ? folder + Filename(maxon::String(name)) : GeGetC4DPath(C4D_PATH_PREFS) + Filename(maxon::String(nameInPreferences));
}

inline Bool GetData(const BaseList2D* node, Int32 id, GeData& data)
{
	return node->GetParameter(CreateDescID(DescLevel(id)), data, DESCFLAGS_GET::NONE);
}
inline Float GetFloat(const BaseList2D* node, Int32 id, Float fallback)
{
	GeData data;
	return GetData(node, id, data) ? data.GetFloat() : fallback;
}
inline Int32 GetInt(const BaseList2D* node, Int32 id, Int32 fallback)
{
	GeData data;
	return GetData(node, id, data) ? data.GetInt32() : fallback;
}
inline Vector GetVector(const BaseList2D* node, Int32 id, const Vector& fallback)
{
	GeData data;
	return GetData(node, id, data) ? data.GetVector() : fallback;
}
inline Filename GetFilename(const BaseList2D* node, Int32 id)
{
	GeData data;
	if (!GetData(node, id, data))
		return Filename();
	// Scripts leave plain text in parameters of plugins.
	return data.GetType() == DA_STRING ? Filename(data.GetString()) : data.GetFilename();
}

inline UInt64 HashBytes(const void* data, Int size, UInt64 seed = 0xcbf29ce484222325ull)
{
	const UChar* bytes = static_cast<const UChar*>(data);
	UInt64 h = seed;
	Int i = 0;
	for (; i + 8 <= size; i += 8)
	{
		UInt64 word;
		CopyMemType(bytes + i, reinterpret_cast<UChar*>(&word), 8);
		h = (h ^ word) * 0x9e3779b97f4a7c15ull;
		h ^= h >> 32;
	}
	for (; i < size; ++i)
		h = (h ^ bytes[i]) * 0x100000001b3ull;
	return h;
}
template <typename T>
inline UInt64 HashArray(const maxon::BaseArray<T>& values, UInt64 seed = 0xcbf29ce484222325ull)
{
	return HashBytes(values.GetFirst(), values.GetCount() * SIZEOF(T), seed);
}
inline UInt64 Combine(UInt64 a, UInt64 b) { return HashBytes(&b, 8, a); }

// Colours of the document to the linear sRGB of the engine and back.
struct ColorSpace
{
	Bool ocio = false;
	Bool linearWorkflow = true;
	maxon::SquareMatrix64 linearToRender;
	maxon::SquareMatrix64 renderToLinear;

	void Init(const BaseDocument* doc);
	Vector ToLinear(const Vector& color) const;
	Vector FromLinear(const Vector& color) const;
};

inline void Store(const Vector& v, Float scale, float (&target)[3])
{
	target[0] = float(v.x * scale);
	target[1] = float(v.y * scale);
	target[2] = float(v.z * scale);
}
inline void StorePositive(const Vector& v, Float scale, float (&target)[3])
{
	Store(Vector(maxon::Max(v.x, 0.0), maxon::Max(v.y, 0.0), maxon::Max(v.z, 0.0)), scale, target);
}

} // namespace spektra
