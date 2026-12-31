#pragma once

#include <string>
#include <vector>

namespace spektra::osl
{

enum class Type { Void, Int, Float, Color, Vector, Point, Normal, Matrix, String, Sdf };

struct Parameter
{
	std::string name;
	Type type = Type::Float;
	bool output = false;
	std::vector<float> values;      // default: 1 value for int and float, 3 for color, vector, point, normal
	std::string text;               // default of a string
	std::string label;              // [[string label = "..."]], otherwise the name
	float low = 0.0f, high = 0.0f;  // [[float min = ..., float max = ...]], equal when absent
};

struct Shader
{
	std::string name;
	std::vector<Parameter> parameters;  // inputs and outputs in the order of the source
	std::string code;                   // Slang, every global name starts with the prefix
	std::string entry;                  // name of the generated function
};

// Throws Error(SPK_ERROR_INVALID_ARGUMENT, "line 12: ...") for source that is not valid.
Shader compile(const std::string& source, const std::string& prefix);

} // namespace spektra::osl
