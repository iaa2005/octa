// Comes before every source file: differences between the SDKs of Cinema 4D 2024 and 2025.
#pragma once

#include "c4d.h"

// From 2025 on everything of the classic API lives in this namespace.
namespace cinema
{
}
using namespace cinema;

// The value behind an attribute of a graph node, or the default of its type.
#if API_VERSION >= 2025000
template <typename T> maxon::Result<T> ValueOrDefault(const maxon::Result<maxon::Opt<const T&>>& result)
{
	if (result == maxon::FAILED)
		return result.GetError();
	const maxon::Opt<const T&>& value = result.GetValue();
	return value ? T(*value) : T();
}
#else
template <typename R> auto ValueOrDefault(R&& result) { return result.GetValueOrDefault(); }
#endif
