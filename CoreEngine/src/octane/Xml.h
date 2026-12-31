// The subset of XML that scene files use: elements, attributes, text, entities, comments.
#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace spektra::xml
{

struct Element
{
	std::string name;
	std::vector<std::pair<std::string, std::string>> attributes;
	std::string text;
	std::vector<std::unique_ptr<Element>> children;

	const std::string* attribute(const char* key) const;
	const Element* child(const char* tag, const char* key, const char* value) const;

	Element& add(std::string tag);
	Element& set(std::string key, std::string value);
};

// Throws spektra::Error with the line number of a syntax error.
std::unique_ptr<Element> parse(const std::string& source);
std::string write(const Element& root);

} // namespace spektra::xml
