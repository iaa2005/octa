#include "octane/Xml.h"

#include "backend/RenderBackend.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace spektra::xml
{

const std::string* Element::attribute(const char* key) const
{
	for (const auto& [k, v] : attributes)
		if (k == key)
			return &v;
	return nullptr;
}

const Element* Element::child(const char* tag, const char* key, const char* value) const
{
	for (const auto& c : children)
		if (c->name == tag)
			if (const std::string* v = c->attribute(key); v && *v == value)
				return c.get();
	return nullptr;
}

Element& Element::add(std::string tag)
{
	children.push_back(std::make_unique<Element>());
	children.back()->name = std::move(tag);
	return *children.back();
}

Element& Element::set(std::string key, std::string value)
{
	attributes.emplace_back(std::move(key), std::move(value));
	return *this;
}

namespace
{

class Parser
{
public:
	explicit Parser(const std::string& source) : s_(source) { }

	std::unique_ptr<Element> document()
	{
		if (s_.compare(0, 3, "\xef\xbb\xbf") == 0)
			i_ = 3;
		skipMisc();
		if (!starts("<"))
			fail("no root element");
		return element(0);
	}

private:
	[[noreturn]] void fail(const char* message) const
	{
		const auto line = 1 + std::count(s_.begin(), s_.begin() + std::ptrdiff_t(std::min(i_, s_.size())), '\n');
		throw Error(SPK_ERROR_INVALID_ARGUMENT, "XML line " + std::to_string(line) + ": " + message);
	}
	bool starts(const char* text) const { return s_.compare(i_, std::strlen(text), text) == 0; }
	void skipSpace()
	{
		while (i_ < s_.size() && std::strchr(" \t\r\n", s_[i_]))
			++i_;
	}
	void skipTo(const char* end)
	{
		const size_t found = s_.find(end, i_);
		if (found == std::string::npos)
			fail("unterminated markup");
		i_ = found + std::strlen(end);
	}
	void skipMisc()
	{
		for (;;)
		{
			skipSpace();
			if (starts("<?"))
				skipTo("?>");
			else if (starts("<!--"))
				skipTo("-->");
			else if (starts("<!"))
				skipTo(">");
			else
				return;
		}
	}
	std::string identifier()
	{
		const size_t begin = i_;
		while (i_ < s_.size() && !std::strchr(" \t\r\n=/><\"'", s_[i_]))
			++i_;
		if (i_ == begin)
			fail("a name is missing");
		return s_.substr(begin, i_ - begin);
	}
	std::string decode(size_t begin, size_t end) const
	{
		std::string out;
		for (size_t i = begin; i < end; ++i)
		{
			if (s_[i] != '&')
			{
				out += s_[i];
				continue;
			}
			const size_t stop = s_.find(';', i);
			if (stop == std::string::npos || stop >= end)
				fail("unterminated entity");
			const std::string name = s_.substr(i + 1, stop - i - 1);
			if (name == "lt")
				out += '<';
			else if (name == "gt")
				out += '>';
			else if (name == "amp")
				out += '&';
			else if (name == "quot")
				out += '"';
			else if (name == "apos")
				out += '\'';
			else if (name.size() > 1 && name[0] == '#')
			{
				const unsigned long c = name[1] == 'x' ? std::strtoul(name.c_str() + 2, nullptr, 16) : std::strtoul(name.c_str() + 1, nullptr, 10);
				if (c < 0x80)
					out += char(c);
				else if (c < 0x800)
					(out += char(0xc0 | c >> 6)) += char(0x80 | (c & 63));
				else if (c < 0x10000)
					((out += char(0xe0 | c >> 12)) += char(0x80 | (c >> 6 & 63))) += char(0x80 | (c & 63));
				else
					(((out += char(0xf0 | c >> 18)) += char(0x80 | (c >> 12 & 63))) += char(0x80 | (c >> 6 & 63))) += char(0x80 | (c & 63));
			}
			else
				fail("unknown entity");
			i = stop;
		}
		return out;
	}

	std::unique_ptr<Element> element(int depth)
	{
		if (depth > 512)
			fail("elements are nested too deeply");
		++i_;
		auto e = std::make_unique<Element>();
		e->name = identifier();
		for (;;)
		{
			skipSpace();
			if (starts("/>"))
			{
				i_ += 2;
				return e;
			}
			if (starts(">"))
			{
				++i_;
				break;
			}
			std::string key = identifier();
			skipSpace();
			if (!starts("="))
				fail("an attribute has no value");
			++i_;
			skipSpace();
			const char quote = i_ < s_.size() ? s_[i_] : 0;
			if (quote != '"' && quote != '\'')
				fail("an attribute value is not quoted");
			const size_t end = s_.find(quote, i_ + 1);
			if (end == std::string::npos)
				fail("unterminated attribute");
			e->attributes.emplace_back(std::move(key), decode(i_ + 1, end));
			i_ = end + 1;
		}
		for (;;)
		{
			const size_t open = s_.find('<', i_);
			if (open == std::string::npos)
				fail("a closing tag is missing");
			e->text += decode(i_, open);
			i_ = open;
			if (starts("</"))
			{
				i_ += 2;
				if (identifier() != e->name)
					fail("mismatched closing tag");
				skipSpace();
				if (!starts(">"))
					fail("malformed closing tag");
				++i_;
				break;
			}
			if (starts("<!--"))
				skipTo("-->");
			else if (starts("<![CDATA["))
			{
				const size_t begin = i_ + 9;
				skipTo("]]>");
				e->text.append(s_, begin, i_ - 3 - begin);
			}
			else
				e->children.push_back(element(depth + 1));
		}
		// Indentation around child elements is not content.
		if (!e->children.empty() && e->text.find_first_not_of(" \t\r\n") == std::string::npos)
			e->text.clear();
		return e;
	}

	const std::string& s_;
	size_t i_ = 0;
};

void encode(std::string& out, const std::string& text)
{
	for (char c : text)
		switch (c)
		{
			case '<': out += "&lt;"; break;
			case '>': out += "&gt;"; break;
			case '&': out += "&amp;"; break;
			case '\'': out += "&apos;"; break;
			case '"': out += "&quot;"; break;
			default: out += c;
		}
}

void write(std::string& out, const Element& e, int depth)
{
	out.append(size_t(depth), ' ');
	out += '<' + e.name;
	for (const auto& [key, value] : e.attributes)
	{
		out += ' ' + key + "='";
		encode(out, value);
		out += '\'';
	}
	out += '>';
	encode(out, e.text);
	if (!e.children.empty())
	{
		out += '\n';
		for (const auto& c : e.children)
			write(out, *c, depth + 1);
		out.append(size_t(depth), ' ');
	}
	out += "</" + e.name + ">\n";
}

} // namespace

std::unique_ptr<Element> parse(const std::string& source) { return Parser(source).document(); }

std::string write(const Element& root)
{
	std::string out = "<?xml version='1.0' encoding='utf-8'?>\n";
	write(out, root, 0);
	return out;
}

} // namespace spektra::xml
