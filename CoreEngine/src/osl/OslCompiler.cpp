#include "backend/RenderBackend.h"

namespace spektra::osl
{
struct Shader;
SPK_API Shader compile(const std::string& source, const std::string& prefix);
}

#include "osl/OslCompiler.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>
#include <sstream>

namespace spektra::osl
{
namespace
{

[[noreturn]] void fail(int line, const std::string& reason)
{
	throw Error(SPK_ERROR_INVALID_ARGUMENT, "line " + std::to_string(line) + ": " + reason);
}

struct Token
{
	std::string text;
	int line;
};

bool letter(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool digit(char c) { return c >= '0' && c <= '9'; }

std::vector<Token> lex(const std::string& source)
{
	std::vector<Token> tokens;
	std::map<std::string, std::vector<Token>> macros;
	int line = 1;
	size_t pos = 0;
	while (pos < source.size())
	{
		const size_t start = pos;
		const char c = source[pos++];
		if (std::isspace(static_cast<unsigned char>(c)))
		{
			line += c == '\n';
			continue;
		}
		if (c == '/' && source[pos] == '/')
		{
			pos = source.find('\n', pos);
			continue;
		}
		if (c == '/' && source[pos] == '*')
		{
			const auto end = source.find("*/", pos + 1);
			if (end == std::string::npos)
				fail(line, "unterminated comment");
			while (pos < end + 2)
				line += source[pos++] == '\n';
			continue;
		}
		if (c == '#')
		{
			const auto end = source.find('\n', pos);
			std::istringstream input(source.substr(pos, end - pos));
			pos = end;
			std::string directive, name, value;
			input >> directive >> name;
			if (directive == "include" && name.starts_with("<") && name.ends_with(">"))
				continue;
			if (directive != "define" || !letter(name[0]))
				fail(line, "unsupported directive #" + directive);
			std::getline(input, value);
			if (value.find('#') != std::string::npos)
				fail(line, "unsupported macro");
			auto replacement = lex(value);
			replacement.pop_back();
			auto& body = macros[name];
			body.clear();
			for (auto& t : replacement)
			{
				if (t.text != name && macros.contains(t.text))
					body.insert(body.end(), macros.at(t.text).begin(), macros.at(t.text).end());
				else
					body.push_back(t);
			}
			continue;
		}
		if (letter(c))
		{
			while (letter(source[pos]) || digit(source[pos]))
				++pos;
			const auto it = macros.find(source.substr(start, pos - start));
			if (it != macros.end())
			{
				for (const auto& t : it->second)
					tokens.push_back({ t.text, line });
				continue;
			}
		}
		else if (digit(c) || (c == '.' && digit(source[pos])))
		{
			char* end;
			std::strtod(source.c_str() + start, &end);
			pos = size_t(end - source.c_str());
		}
		else if (c == '"')
		{
			while (pos < source.size() && source[pos] != '"' && source[pos] != '\n')
			{
				if (source[pos] == '\\' && pos + 1 < source.size())
					++pos;
				++pos;
			}
			if (source[pos] != '"')
				fail(line, "unterminated string");
			++pos;
		}
		else
		{
			static const std::set<std::string> pairs = { "++", "--", "+=", "-=", "*=", "/=", "==", "!=", "<=", ">=", "&&", "||", "<<", ">>" };
			if (pairs.contains(source.substr(start, 2)))
				++pos;
		}
		tokens.push_back({ source.substr(start, pos - start), line });
	}
	tokens.push_back({ "", line });
	return tokens;
}

const std::map<std::string, Type> types = {
	{ "int", Type::Int }, { "float", Type::Float }, { "color", Type::Color }, { "point", Type::Point },
	{ "vector", Type::Vector }, { "normal", Type::Normal }, { "matrix", Type::Matrix }, { "_sdf", Type::Sdf },
	{ "string", Type::String }, { "void", Type::Void }
};

bool triple(Type t) { return t >= Type::Color && t <= Type::Normal; }
bool numeric(Type t) { return t == Type::Int || t == Type::Float || triple(t); }

std::string slang(Type t)
{
	if (triple(t))
		return "float3";
	if (t == Type::Matrix)
		return "float4x4";
	if (t == Type::Sdf)
		return "osl_Sdf";
	return t == Type::Int ? "int" : t == Type::Float ? "float" : "void";
}

struct Tree
{
	std::string op;
	Token token;
	std::vector<Tree> children{};
	Type type = Type::Void;
	int size = 0;
	bool output = false;
};

struct Function
{
	Token name;
	Type result;
	bool shader;
	std::vector<Tree> args;
	Tree body;
};

const std::map<std::string, int> precedence = {
	{ "=", 1 }, { "+=", 1 }, { "-=", 1 }, { "*=", 1 }, { "/=", 1 }, { "?", 2 }, { "||", 3 }, { "&&", 4 },
	{ "|", 5 }, { "^", 6 }, { "&", 7 }, { "==", 8 }, { "!=", 8 }, { "<", 9 }, { ">", 9 }, { "<=", 9 }, { ">=", 9 },
	{ "<<", 10 }, { ">>", 10 }, { "+", 11 }, { "-", 11 }, { "*", 12 }, { "/", 12 }, { "%", 12 }
};

class Parser
{
public:
	explicit Parser(const std::string& source) : tokens_(lex(source)) { }

	std::vector<Function> parse()
	{
		std::vector<Function> functions;
		while (!peek().text.empty())
		{
			const bool shader = take("shader");
			const Type result = shader ? Type::Void : type();
			Function f{ identifier(), result, shader, {}, {} };
			expect("(");
			if (!take(")"))
			{
				do
				{
					const bool output = take("output");
					Tree arg = variable(type());
					arg.output = output;
					if (take("["))
					{
						expect("[");
						do
						{
							const Type tag = type();
							auto name = identifier();
							expect("=");
							arg.children.push_back({ "tag", name, { expression() }, tag });
						} while (take(","));
						expect("]");
						expect("]");
					}
					f.args.push_back(std::move(arg));
				} while (take(","));
				expect(")");
			}
			f.body = block();
			functions.push_back(std::move(f));
			if (shader && !peek().text.empty())
				fail(peek().line, "expected end of shader");
		}
		if (functions.empty() || !functions.back().shader)
			fail(peek().line, "expected a shader");
		return functions;
	}

private:
	const Token& peek() const { return tokens_[pos_]; }
	bool take(const std::string& s)
	{
		if (peek().text != s)
			return false;
		++pos_;
		return true;
	}
	void expect(const std::string& s)
	{
		if (!take(s))
			fail(peek().line, "expected '" + s + "'");
	}
	Token identifier()
	{
		if (!letter(peek().text[0]))
			fail(peek().line, "expected identifier");
		return tokens_[pos_++];
	}
	Type type()
	{
		if (!types.contains(peek().text))
			fail(peek().line, "unknown type " + peek().text);
		return types.at(tokens_[pos_++].text);
	}

	Tree expression(int minimum = 1)
	{
		const Token t = peek();
		Tree a{ "atom", t };
		if (take("("))
		{
			if (types.contains(peek().text) && tokens_[pos_ + 1].text == ")")
			{
				const Token cast = peek();
				pos_ += 2;
				a = { "call", cast, { expression(13) } };
			}
			else
			{
				a = expression();
				expect(")");
			}
		}
		else if (take("+") || take("-") || take("!") || take("~") || take("++") || take("--"))
			a = { "prefix", t, { expression(13) } };
		else
		{
			if (!letter(t.text[0]) && !digit(t.text[0]) && t.text[0] != '"' && !(t.text[0] == '.' && t.text.size() > 1))
				fail(t.line, "expected expression");
			++pos_;
			if (letter(t.text[0]) && take("("))
			{
				a.op = "call";
				if (!take(")"))
				{
					do { a.children.push_back(expression()); } while (take(","));
					expect(")");
				}
			}
		}
		for (;;)
		{
			Token op = peek();
			if (op.text == "[" && tokens_[pos_ + 1].text != "[")
			{
				++pos_;
				a = { "index", op, { std::move(a), expression() } };
				expect("]");
			}
			else if (take("."))
				a = { "field", identifier(), { std::move(a) } };
			else if (take("++") || take("--"))
				a = { "postfix", op, { std::move(a) } };
			else
			{
				const auto it = precedence.find(op.text);
				if (it == precedence.end() || it->second < minimum)
					break;
				++pos_;
				if (op.text == "?")
				{
					Tree yes = expression();
					expect(":");
					a = { "select", op, { std::move(a), std::move(yes), expression(2) } };
				}
				else
					a = { "binary", op, { std::move(a), expression(it->second + (it->second != 1)) } };
			}
		}
		return a;
	}

	Tree variable(Type kind)
	{
		Tree var{ "var", identifier(), {}, kind };
		if (peek().text == "[" && tokens_[pos_ + 1].text != "[")
		{
			++pos_;
			const auto& n = peek();
			if (n.text.empty() || n.text.size() > 5 || !std::all_of(n.text.begin(), n.text.end(), digit) || (var.size = std::stoi(n.text)) < 1)
				fail(n.line, "expected positive array size");
			++pos_;
			expect("]");
		}
		if (take("="))
		{
			if (take("{"))
			{
				Tree list{ "list", var.token };
				do { list.children.push_back(expression()); } while (take(","));
				expect("}");
				var.children.push_back(std::move(list));
			}
			else
				var.children.push_back(expression());
		}
		return var;
	}

	Tree block()
	{
		Tree b{ "block", peek() };
		expect("{");
		while (!take("}"))
			b.children.push_back(statement());
		return b;
	}

	Tree statement()
	{
		const auto t = peek();
		if (t.text == "{")
			return block();
		Tree s{ t.text, t };
		if (take("if") || take("while") || take("for"))
		{
			expect("(");
			if (s.op == "for")
				s.children.push_back(statement());
			s.children.push_back(expression());
			if (s.op == "for")
			{
				expect(";");
				s.children.push_back({ "expr", peek(), { expression() } });
			}
			expect(")");
			s.children.push_back(statement());
			if (s.op == "if" && take("else"))
				s.children.push_back(statement());
			return s;
		}
		if (take("do"))
		{
			s.children.push_back(statement());
			expect("while");
			expect("(");
			s.children.push_back(expression());
			expect(")");
		}
		else if (take("return"))
		{
			if (peek().text != ";")
				s.children.push_back(expression());
		}
		else if (types.contains(t.text) && tokens_[pos_ + 1].text != "(")
		{
			const auto kind = type();
			s.op = "decl";
			do { s.children.push_back(variable(kind)); } while (take(","));
		}
		else if (!take("break") && !take("continue"))
		{
			s.op = "expr";
			s.children.push_back(expression());
		}
		expect(";");
		return s;
	}

	std::vector<Token> tokens_;
	size_t pos_ = 0;
};

struct Value
{
	Type type;
	std::string code;
	int size = 0;
	bool writable = false;
};

const std::map<std::string, std::string> constants = {
	{ "M_PI", "3.14159265" }, { "M_2PI", "6.28318531" }, { "M_PI_2", "1.57079633" },
	{ "M_E", "2.71828183" }, { "M_SQRT2", "1.41421356" }
};

float number(const Tree& e)
{
	const auto& s = e.token.text;
	if (e.op == "atom")
	{
		if (constants.contains(s))
			return std::stof(constants.at(s));
		if (digit(s[0]) || s[0] == '.')
			return std::strtof(s.c_str(), nullptr);
	}
	if (e.op == "prefix" && (s == "-" || s == "+"))
		return (s == "-" ? -1.0f : 1.0f) * number(e.children[0]);
	if (e.op == "binary")
	{
		const float x = number(e.children[0]), y = number(e.children[1]);
		if (s == "+") return x + y;
		if (s == "-") return x - y;
		if (s == "*") return x * y;
		if (s == "/") return y == 0 ? 0 : x / y;
	}
	fail(e.token.line, "expected numeric constant");
}

std::string convert(const Value& v, Type t, int line)
{
	if (v.size || !numeric(v.type) || !numeric(t) || (triple(v.type) && !triple(t)))
	{
		if (!v.size && t == v.type && t != Type::Void)
			return v.code;
		fail(line, "incompatible types");
	}
	return slang(t) == slang(v.type) ? v.code : slang(t) + "(" + v.code + ")";
}

Type common(Type a, Type b)
{
	return triple(a) ? a : triple(b) ? b : a == Type::Int && b == Type::Int ? Type::Int : Type::Float;
}

std::string condition(const Value& v, int line)
{
	if (v.size || (v.type != Type::Int && v.type != Type::Float))
		fail(line, "expected scalar condition");
	return "(" + v.code + " != 0)";
}

class Compiler
{
public:
	explicit Compiler(std::string prefix) : prefix_(std::move(prefix)) { }

	Shader run(const std::vector<Function>& functions)
	{
		for (const Function& f : functions)
		{
			if (functions_.contains(f.name.text))
				fail(f.name.line, "duplicate function");
			scopes_.emplace_back();
			result_ = f.result;
			return_.clear();
			std::string args = "OslGlobals g, uint texture", locals;
			int inputs = 0, strings = 0;
			for (const Tree& a : f.args)
			{
				const int line = a.token.line;
				const auto name = prefix_ + "v_" + a.token.text;
				Value value{ a.type, name, a.size, true };
				if (a.type == Type::Void)
					fail(line, "void parameter");
				if (!f.shader)
				{
					if (a.type == Type::String || !a.children.empty())
						fail(line, "unsupported helper parameter");
					args += std::string(a.output ? ", inout " : ", ") + slang(a.type) + " " + name + extent(a.size);
				}
				else
				{
					if (a.size || a.type == Type::Matrix || (!a.output && a.type == Type::Sdf))
						fail(line, "unsupported graph parameter type");
					Parameter p;
					p.type = a.type;
					p.output = a.output;
					p.label = p.name = a.token.text;
					const Tree* init = nullptr;
					for (const Tree& child : a.children)
					{
						if (child.op != "tag")
							init = &child;
						else if (child.token.text == "label")
							p.label = literal(child.children.front());
						else if (child.token.text == "min")
							p.low = number(child.children.front());
						else if (child.token.text == "max")
							p.high = number(child.children.front());
					}
					if (a.type == Type::String)
					{
						if (a.output || ++strings > 1)
							fail(line, "only one input string is supported");
						p.text = init ? literal(*init) : "";
						value = { Type::String, p.text };
					}
					else
					{
						std::string rhs = a.type == Type::Sdf ? "osl_default()" : slang(a.type) + "(0)";
						if (init)
							rhs = convert(expr(*init), a.type, line);
						if (numeric(a.type))
						{
							if (init && init->op == "call" && types.contains(init->token.text))
							{
								for (const auto& c : init->children)
									p.values.push_back(number(c));
							}
							else
								p.values.push_back(init ? number(*init) : 0);
							p.values.resize(triple(a.type) ? 3 : 1, p.values.front());
							if (a.type == Type::Int)
								p.values.front() = std::trunc(p.values.front());
						}
						if (!a.output)
						{
							if (inputs == 8)
								fail(line, "more than eight inputs");
							rhs = slang(a.type) + "(inputs[" + std::to_string(inputs++) + (triple(a.type) ? "].xyz)" : "].x)");
						}
						else if (return_.empty())
						{
							const bool sdf = a.type == Type::Sdf;
							shader_.entry = prefix_ + (sdf ? "distance" : "main");
							return_ = sdf ? name + ".dist" : "float4(" + name + (triple(a.type) ? ", 1.0)" : ")");
						}
						locals += slang(a.type) + " " + name + " = " + rhs + ";\n";
					}
					shader_.parameters.push_back(std::move(p));
				}
				declare(a.token, value);
			}
			if (f.shader)
			{
				if (return_.empty())
					fail(f.name.line, "shader needs an output");
				shader_.name = f.name.text;
				shader_.code += (shader_.entry == prefix_ + "distance" ? "float " : "float4 ") + shader_.entry
					+ "(OslGlobals g, float4 inputs[8], uint texture)\n{\n" + locals + statement(f.body) + "return " + return_ + ";\n}\n";
			}
			else
			{
				shader_.code += slang(f.result) + " " + prefix_ + "fn_" + f.name.text + "(" + args + ")\n" + statement(f.body);
				functions_[f.name.text] = &f;
			}
			scopes_.pop_back();
		}
		return shader_;
	}

private:
	static std::string extent(int n) { return n ? "[" + std::to_string(n) + "]" : ""; }
	void declare(const Token& t, const Value& v)
	{
		if (!scopes_.back().emplace(t.text, v).second)
			fail(t.line, "duplicate variable " + t.text);
	}

	std::string literal(const Tree& e)
	{
		auto v = expr(e);
		if (v.type != Type::String)
			fail(e.token.line, "expected string constant");
		return v.code;
	}

	Value expr(const Tree& e)
	{
		const auto& s = e.token.text;
		const int line = e.token.line;
		if (e.op == "atom")
		{
			if (s[0] == '"')
				return { Type::String, s.substr(1, s.size() - 2) };
			if (digit(s[0]) || s[0] == '.')
				return { s.find_first_of(".eE") == s.npos ? Type::Int : Type::Float, s };
			for (auto i = scopes_.rbegin(); i != scopes_.rend(); ++i)
				if (i->contains(s))
					return i->at(s);
			if (constants.contains(s))
				return { Type::Float, constants.at(s) };
			if (s == "_SDFDEF")
				return { Type::Sdf, "osl_default()" };
			if (s == "u" || s == "v" || s == "time")
				return { Type::Float, "g." + s };
			if (s == "P" || s == "N" || s == "Ng" || s == "I" || s == "dPdu" || s == "dPdv")
				return { s == "P" ? Type::Point : s == "N" || s == "Ng" ? Type::Normal : Type::Vector, "g." + s };
			fail(line, "unknown variable " + s);
		}
		std::vector<Value> values;
		for (const auto& c : e.children)
			values.push_back(expr(c));
		if (e.op == "call")
			return call(e.token, values);
		const Value& a = values.at(0);
		if (e.op == "field" && s == "dist" && a.type == Type::Sdf && !a.size)
			return { Type::Float, a.code + ".dist", 0, a.writable };
		if (e.op == "index")
		{
			const auto& index = values[1];
			if ((!a.size && !triple(a.type)) || index.type != Type::Int || index.size)
				fail(line, "invalid indexing");
			return { a.size ? a.type : Type::Float, a.code + "[" + index.code + "]", 0, a.writable };
		}
		if (e.op == "select")
		{
			const Type t = common(values[1].type, values[2].type);
			return { t, "(" + condition(a, line) + " ? " + convert(values[1], t, line) + " : " + convert(values[2], t, line) + ")" };
		}
		if (e.op == "binary" && s == "=" && a.writable && !a.size)
			return { a.type, "(" + a.code + " = " + convert(values[1], a.type, line) + ")" };
		if (!numeric(a.type) || a.size || e.op == "field")
			fail(line, "invalid operand for " + s);
		if (e.op == "prefix" || e.op == "postfix")
		{
			if (((s == "++" || s == "--") && !a.writable) || (s == "~" && a.type != Type::Int))
				fail(line, "invalid operand for " + s);
			if (s == "!")
				return { Type::Int, "int(!" + condition(a, line) + ")" };
			return { a.type, "(" + (e.op == "prefix" ? s + a.code : a.code + s) + ")" };
		}
		const auto& b = values[1];
		const int prec = precedence.at(s);
		const Type t = common(a.type, b.type);
		if (b.size || !numeric(b.type) || (prec == 1 && !a.writable) || (((prec >= 5 && prec <= 7) || prec == 10) && t != Type::Int))
			fail(line, "invalid operands for " + s);
		if (prec == 3 || prec == 4)
			return { Type::Int, "int(" + condition(a, line) + s + condition(b, line) + ")" };
		const auto x = convert(a, t, line), y = convert(b, t, line);
		if (prec == 8 || prec == 9)
		{
			if (triple(t) && prec == 9)
				fail(line, "expected scalar comparison");
			return { Type::Int, std::string(!triple(t) ? "int(" : s == "==" ? "int(all(" : "int(any(") + x + s + y + (triple(t) ? "))" : ")") };
		}
		if (s == "/" || s == "%")
			return { t, std::string(s == "/" ? "osl_div(" : "osl_rem(") + x + ", " + y + ")" };
		if (prec == 1)
		{
			const auto rhs = convert(b, a.type, line);
			if (s == "/=")
				return { a.type, "osl_assignDiv(" + a.code + ", " + rhs + ")" };
			return { a.type, "(" + a.code + s + rhs + ")" };
		}
		return { t, "(" + x + " " + s + " " + y + ")" };
	}

	Value call(const Token& token, const std::vector<Value>& v)
	{
		const int line = token.line;
		const auto& s = token.text;
		const size_t n = v.size();
		auto check = [&](bool ok) {
			if (!ok)
				fail(line, "invalid arguments to " + s);
		};
		auto scalar = [&](size_t i) { return convert(v[i], Type::Float, line); };
		auto vec = [&](size_t i) { return convert(v[i], Type::Vector, line); };
		if (functions_.contains(s))
		{
			const Function& f = *functions_.at(s);
			check(n == f.args.size());
			std::string args = "g, texture";
			for (size_t i = 0; i < n; ++i)
			{
				const auto& arg = f.args[i];
				check(v[i].size == arg.size && (!arg.output || v[i].writable));
				if (arg.size || arg.output)
					check(slang(arg.type) == slang(v[i].type));
				args += ", " + (arg.size ? v[i].code : convert(v[i], arg.type, line));
			}
			return { f.result, prefix_ + "fn_" + s + "(" + args + ")" };
		}
		if (types.contains(s))
		{
			const Type t = types.at(s);
			if (n == 1 && numeric(t))
				return { t, convert(v.front(), t, line) };
			if (t == Type::Color && n == 4 && v[0].type == Type::String)
			{
				check(v[0].code == "hsv" || v[0].code == "hsl");
				return { t, "osl_" + v[0].code + "(" + scalar(1) + "," + scalar(2) + "," + scalar(3) + ")" };
			}
			check((triple(t) && n == 3) || (t == Type::Matrix && n == 16));
			std::string args;
			for (size_t i = 0; i < n; ++i)
				args += (i ? "," : "") + scalar(i);
			return { t, slang(t) + "(" + args + ")" };
		}
		if (s == "texture")
		{
			check(n == 3 && v[0].type == Type::String);
			return { Type::Color, "osl_texture(texture," + scalar(1) + "," + scalar(2) + ")" };
		}
		if (s == "spline")
		{
			check(n == 3 && v[0].type == Type::String && numeric(v[2].type));
			const auto& mode = v[0].code;
			check(mode == "linear" || mode == "constant" || mode == "catmull-rom");
			check(v[2].size >= (mode == "catmull-rom" ? 4 : 2));
			return { v[2].type, "osl_spline(" + scalar(1) + "," + v[2].code + "," + (mode == "constant" ? "0" : mode == "linear" ? "1" : "2") + ")" };
		}
		if (s == "noise" || s == "snoise" || s == "cellnoise" || s == "hashnoise" || s == "pnoise")
		{
			size_t i = 0;
			std::string mode = s == "cellnoise" ? "cell" : s == "hashnoise" ? "hash" : s == "snoise" ? "perlin" : "uperlin";
			if (n && v[0].type == Type::String)
				mode = v[i++].code;
			static const std::map<std::string, int> modes = { { "perlin", 0 }, { "uperlin", 1 }, { "cell", 2 }, { "hash", 3 }, { "simplex", 4 } };
			check(modes.contains(mode));
			auto coords = [&](size_t end, int& count) {
				std::string args;
				for (; i < end; ++i)
				{
					args += (count ? "," : "") + (triple(v[i].type) ? vec(i) : scalar(i));
					count += triple(v[i].type) ? 3 : 1;
				}
				check(count > 0 && count <= 4);
				for (int k = count; k < 4; ++k)
					args += ",0.0";
				return "float4(" + args + ")";
			};
			int dim = 0, periods = 0;
			auto p = coords(s == "pnoise" ? i + (n - i) / 2 : n, dim);
			auto period = s == "pnoise" ? coords(n, periods) : "float4(0.0)";
			check(!periods || periods == dim);
			return { Type::Float, "osl_noise(" + p + "," + period + "," + std::to_string(dim) + "," + std::to_string(modes.at(mode)) + ")" };
		}
		if (s == "transform")
		{
			check(n == 2 && v[0].type == Type::Matrix && !v[0].size && triple(v[1].type));
			return { v[1].type, "mul(float4(" + vec(1) + (v[1].type == Type::Point ? ",1.0)," : ",0.0),") + v[0].code + ").xyz" };
		}
		if (s == "rotate")
		{
			check(n == 4);
			return { Type::Point, "osl_rotate(" + vec(0) + "," + scalar(1) + "," + vec(2) + "," + vec(3) + ")" };
		}
		static const std::set<std::string> unary = { "sin","cos","tan","asin","acos","atan","sinh","cosh","tanh","sqrt","inversesqrt",
			"cbrt","exp","exp2","log","log2","log10","abs","fabs","floor","ceil","round","trunc","sign","length","normalize",
			"isnan","isinf","isfinite","luminance" };
		static const std::set<std::string> binary = { "atan2","pow","fmod","mod","min","max","step","hypot","distance","dot","cross","reflect" };
		static const std::set<std::string> ternary = { "clamp","mix","smoothstep","linearstep","refract" };
		if (!unary.contains(s) && !binary.contains(s) && !ternary.contains(s))
			fail(line, "function \"" + s + "\" is not supported");
		check(n == (unary.contains(s) ? 1u : binary.contains(s) ? 2u : 3u));
		Type t = Type::Float;
		for (const auto& a : v)
		{
			check(numeric(a.type) && !a.size);
			t = common(t, a.type);
		}
		if (s == "cross" || s == "reflect" || s == "refract" || s == "luminance" || s == "normalize" || s == "dot")
			check(triple(t));
		static const std::map<std::string, std::string> names = {
			{ "mix","lerp" }, { "fabs","abs" }, { "fmod","osl_rem" }, { "mod","osl_mod" }, { "log","osl_log" },
			{ "log2","osl_log2" }, { "log10","osl_log10" }, { "sqrt","osl_sqrt" }, { "pow","osl_pow" },
			{ "inversesqrt","osl_inversesqrt" }, { "cbrt","osl_cbrt" }, { "hypot","osl_hypot" }, { "linearstep","osl_linearstep" }
		};
		std::string code = (names.contains(s) ? names.at(s) : s) + "(";
		for (size_t i = 0; i < n; ++i)
			code += (i ? "," : "") + convert(v[i], s == "refract" && i == 2 ? Type::Float : t, line);
		code += ")";
		if (s == "isnan" || s == "isinf" || s == "isfinite")
			return { Type::Int, triple(t) ? "int(" + std::string(s == "isfinite" ? "all(" : "any(") + code + "))" : "int(" + code + ")" };
		if (s == "length" || s == "dot" || s == "distance" || s == "luminance")
			t = Type::Float;
		return { t, code };
	}

	std::string statement(const Tree& s)
	{
		const auto& c = s.children;
		const int line = s.token.line;
		if (s.op == "expr")
		{
			const auto v = expr(c[0]);
			if (v.type == Type::String || v.size)
				fail(line, "invalid expression statement");
			return v.code + ";\n";
		}
		if (s.op == "decl")
		{
			std::string text;
			for (const Tree& a : c)
			{
				if (a.type == Type::Void)
					fail(line, "void variable");
				if (a.type == Type::String)
				{
					if (a.children.empty() || a.size)
						fail(line, "expected constant string");
					declare(a.token, { Type::String, literal(a.children[0]) });
					continue;
				}
				const auto name = prefix_ + "v_" + a.token.text;
				text += slang(a.type) + " " + name + extent(a.size);
				if (!a.children.empty())
				{
					const auto& init = a.children[0];
					if (init.op == "list")
					{
						if (a.size != int(init.children.size()))
							fail(line, "wrong array size");
						text += " = {";
						for (size_t i = 0; i < init.children.size(); ++i)
							text += (i ? "," : "") + convert(expr(init.children[i]), a.type, line);
						text += "}";
					}
					else
					{
						if (a.size)
							fail(line, "expected array initializer");
						text += " = " + convert(expr(init), a.type, line);
					}
				}
				declare(a.token, { a.type, name, a.size, true });
				text += ";\n";
			}
			return text;
		}
		if (s.op == "return")
		{
			if ((result_ == Type::Void) != c.empty())
				fail(line, "wrong return type");
			return "return " + (c.empty() ? return_ : convert(expr(c[0]), result_, line)) + ";\n";
		}
		if (s.op == "break" || s.op == "continue")
		{
			if (!loops_)
				fail(line, s.op + " outside loop");
			return s.op + ";\n";
		}
		scopes_.emplace_back();
		std::string text;
		auto cond = [&](size_t i) { return condition(expr(c[i]), line); };
		auto nested = [&](size_t i) {
			scopes_.emplace_back();
			auto body = statement(c[i]);
			scopes_.pop_back();
			return "{\n" + body + "}\n";
		};
		if (s.op == "block")
		{
			text = "{\n";
			for (const auto& child : c)
				text += statement(child);
			text += "}\n";
		}
		else if (s.op == "if")
		{
			text = "if " + cond(0) + nested(1);
			if (c.size() == 3)
				text += "else " + nested(2);
		}
		else
		{
			++loops_;
			// A loop that never ends would hang the graphics card.
			const std::string turns = prefix_ + "turns" + std::to_string(loopCount_++), going = turns + "++ < 4096";
			text = "{\nint " + turns + " = 0;\n";
			if (s.op == "for")
			{
				text += statement(c[0]);
				const auto step = statement(c[2]);
				text += "for (;" + going + " && " + cond(1) + ";" + step.substr(0, step.size() - 2) + ")" + nested(3);
			}
			else if (s.op == "while")
				text += "while (" + going + " && " + cond(0) + ")" + nested(1);
			else
				text += "do " + nested(0) + "while (" + going + " && " + cond(1) + ");\n";
			text += "}\n";
			--loops_;
		}
		scopes_.pop_back();
		return text;
	}

	std::string prefix_, return_;
	Shader shader_;
	Type result_ = Type::Void;
	int loops_ = 0, loopCount_ = 0;
	std::vector<std::map<std::string, Value>> scopes_;
	std::map<std::string, const Function*> functions_;
};

} // namespace

SPK_API Shader compile(const std::string& source, const std::string& prefix)
{
	return Compiler(prefix).run(Parser(source).parse());
}

} // namespace spektra::osl
