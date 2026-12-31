// Translation of exceptions into result codes at the C boundary.
#pragma once

#include "backend/RenderBackend.h"

#include <new>
#include <string>

namespace spektra
{

// Message of the last failure on the calling thread.
std::string& lastError();

// No exception may cross the C boundary.
template <typename Function>
spkResult guard(Function&& function) noexcept
{
	try
	{
		return function();
	}
	catch (const Error& error)
	{
		lastError() = error.what();
		return error.code();
	}
	catch (const std::bad_alloc&)
	{
		lastError() = "out of system memory";
		return SPK_ERROR_OUT_OF_MEMORY;
	}
	catch (const std::exception& error)
	{
		lastError() = error.what();
		return SPK_ERROR_INTERNAL;
	}
	catch (...)
	{
		lastError() = "unknown error";
		return SPK_ERROR_INTERNAL;
	}
}

template <typename... Pointers>
void requireArguments(Pointers... pointers)
{
	if (((pointers == nullptr) || ...))
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "a required argument is null");
}

} // namespace spektra
