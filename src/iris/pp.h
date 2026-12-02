// The text side of a shader pack: #include expansion (as the Iris format has it: every include is
// read, whether or not it sits in an active #if, absolute paths from the shaders folder), the
// pack's options (found in its #define and const lines, and set by rewriting those lines), and a
// C-style preprocessor that decides which lines are active, so that the directives a pack writes
// in its code and comments (RENDERTARGETS, buffer formats, shadow settings) are read only where the
// pack's own #if logic keeps them. The driver compiles the expanded text itself; this preprocessor
// only decides what the backend reads out of it.
//
// Independently written for NIMBY 3D from the published description of the format.
#pragma once
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "source.h"

namespace n3d::iris
{
// ---------------------------------------------------------------- small text helpers
inline bool is_ident_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
inline bool is_ident(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
inline std::string trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
		++a;
	while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
		--b;
	return s.substr(a, b - a);
}
inline std::vector<std::string> split_lines(const std::string &text)
{
	std::vector<std::string> out;
	size_t i = 0;
	while (i <= text.size())
	{
		size_t j = text.find('\n', i);
		if (j == std::string::npos)
			j = text.size();
		std::string l = text.substr(i, j - i);
		if (!l.empty() && l.back() == '\r')
			l.pop_back();
		out.push_back(std::move(l));
		if (j == text.size())
			break;
		i = j + 1;
	}
	return out;
}
inline bool starts_with(const std::string &s, const char *p) { return s.compare(0, strlen(p), p) == 0; }
inline bool ends_with(const std::string &s, const std::string &p) { return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }

// ---------------------------------------------------------------- options
// An option of the pack, found in a line of its sources:
//   #define NAME VALUE // [v1 v2 v3]   a value option, its allowed values listed
//   #define NAME // comment            a switch that is on ...
//   //#define NAME // comment          ... or off (only when NAME is tested by an #if somewhere)
//   const float NAME = VALUE; // [v1 v2]   a const option
struct OptionDef
{
	enum Kind { Switch, Value, Const } kind = Switch;
	std::string name, def;            // the default as the pack has it ("true"/"false" for a switch)
	std::vector<std::string> allowed; // listed values (Value / Const)
	std::string file, comment;
	int line = 0;
};
using OptionValues = std::map<std::string, std::string>; // name -> value ("true"/"false" for a switch)

struct DefineLine
{
	bool commented = false, valid = false;
	size_t indent = 0;
	std::string name, value, comment; // comment: everything from the // after the define (with it)
};
// parses "  //#define NAME value // comment" or "#define NAME value // comment"
inline DefineLine parse_define_line(const std::string &l)
{
	DefineLine d;
	size_t i = 0;
	while (i < l.size() && (l[i] == ' ' || l[i] == '\t'))
		++i;
	d.indent = i;
	if (l.compare(i, 2, "//") == 0)
	{
		d.commented = true;
		i += 2;
		while (i < l.size() && (l[i] == ' ' || l[i] == '\t'))
			++i;
	}
	if (l.compare(i, 7, "#define") != 0)
		return d;
	i += 7;
	if (i >= l.size() || (l[i] != ' ' && l[i] != '\t'))
		return d;
	while (i < l.size() && (l[i] == ' ' || l[i] == '\t'))
		++i;
	const size_t n0 = i;
	while (i < l.size() && is_ident(l[i]))
		++i;
	if (i == n0 || !is_ident_start(l[n0]))
		return d;
	d.name = l.substr(n0, i - n0);
	if (i < l.size() && l[i] == '(')
		return d; // a function-like macro is never an option
	const size_t c = l.find("//", i);
	d.value = trim(l.substr(i, c == std::string::npos ? std::string::npos : c - i));
	d.comment = c == std::string::npos ? std::string() : l.substr(c);
	d.valid = true;
	return d;
}
// "[a b c]" inside a comment: the allowed values
inline std::vector<std::string> bracket_values(const std::string &comment)
{
	std::vector<std::string> out;
	const size_t a = comment.find('['), b = comment.find(']', a == std::string::npos ? 0 : a);
	if (a == std::string::npos || b == std::string::npos)
		return out;
	std::string cur;
	for (size_t i = a + 1; i < b; ++i)
	{
		if (std::isspace(static_cast<unsigned char>(comment[i])))
		{
			if (!cur.empty())
				out.push_back(cur);
			cur.clear();
		}
		else
			cur += comment[i];
	}
	if (!cur.empty())
		out.push_back(cur);
	return out;
}
struct ConstLine
{
	bool valid = false;
	std::string type, name, value, comment;
	size_t value_at = 0, value_len = 0;
};
// "const float sunPathRotation = -40.0; //[...]"
inline ConstLine parse_const_line(const std::string &l)
{
	ConstLine c;
	const std::string t = trim(l);
	if (!starts_with(t, "const "))
		return c;
	const size_t base = l.find("const ");
	size_t i = base + 6;
	while (i < l.size() && l[i] == ' ')
		++i;
	size_t j = i;
	while (j < l.size() && is_ident(l[j]))
		++j;
	c.type = l.substr(i, j - i);
	if (c.type != "float" && c.type != "int" && c.type != "bool")
		return c;
	i = j;
	while (i < l.size() && l[i] == ' ')
		++i;
	j = i;
	while (j < l.size() && is_ident(l[j]))
		++j;
	c.name = l.substr(i, j - i);
	i = l.find('=', j);
	const size_t semi = l.find(';', j);
	if (c.name.empty() || i == std::string::npos || semi == std::string::npos || semi < i)
		return c;
	size_t v0 = i + 1;
	while (v0 < semi && l[v0] == ' ')
		++v0;
	size_t v1 = semi;
	while (v1 > v0 && l[v1 - 1] == ' ')
		--v1;
	c.value = l.substr(v0, v1 - v0);
	c.value_at = v0;
	c.value_len = v1 - v0;
	const size_t cm = l.find("//", semi);
	c.comment = cm == std::string::npos ? std::string() : l.substr(cm);
	c.valid = !c.value.empty();
	return c;
}
// a line with the pack's options set (unchanged if it is not an option line)
inline std::string apply_option_line(const std::string &l, const std::map<std::string, OptionDef> &defs, const OptionValues &values)
{
	if (values.empty())
		return l;
	const DefineLine d = parse_define_line(l);
	if (d.valid)
	{
		const auto v = values.find(d.name);
		const auto def = defs.find(d.name);
		if (v == values.end() || def == defs.end())
			return l;
		const std::string ind = l.substr(0, d.indent), tail = d.comment.empty() ? "" : " " + d.comment;
		if (def->second.kind == OptionDef::Switch)
			return ind + (v->second == "true" ? "#define " : "//#define ") + d.name + (d.value.empty() ? "" : " " + d.value) + tail;
		if (def->second.kind == OptionDef::Value && !d.commented)
			return ind + "#define " + d.name + " " + v->second + tail;
		return l;
	}
	const ConstLine c = parse_const_line(l);
	if (c.valid)
	{
		const auto v = values.find(c.name);
		const auto def = defs.find(c.name);
		if (v != values.end() && def != defs.end() && def->second.kind == OptionDef::Const)
			return l.substr(0, c.value_at) + v->second + l.substr(c.value_at + c.value_len);
	}
	return l;
}

// ---------------------------------------------------------------- #include expansion
struct LineOrigin
{
	int file = -1; // index into the expander's file names
	int line = 0;  // 1-based
};
struct Expanded
{
	std::vector<std::string> lines;
	std::vector<LineOrigin> origin;
	std::string error; // empty if fine
};

class IncludeExpander
{
public:
	explicit IncludeExpander(const PackSource &src) : src_(src) {}
	void set_options(const std::map<std::string, OptionDef> *defs, const OptionValues *values)
	{
		defs_ = defs;
		values_ = values;
		cache_.clear();
	}
	const std::vector<std::string> &file_names() const { return names_; }
	std::string where(const LineOrigin &o) const
	{
		return (o.file >= 0 && size_t(o.file) < names_.size() ? names_[size_t(o.file)] : std::string("?")) + ":" + std::to_string(o.line);
	}
	// The most lines one file may expand to with its #includes. Every #include is put in place,
	// guarded or not (as the format has it), so a file that includes another twice, which includes a
	// third twice, and so on, doubles at each level: past this it is refused, not expanded to
	// billions of lines.
	static constexpr size_t kMaxLines = 500000;

	// the file with its #includes (and theirs) put in place; false and out.error on a missing file, a
	// cycle, or more than kMaxLines
	bool expand(const std::string &file, Expanded &out)
	{
		out = Expanded();
		std::vector<std::string> stack;
		return expand_into(file, out, stack, LineOrigin{});
	}
	// the lines of one file, options applied (cached)
	const std::vector<std::string> *file_lines(const std::string &file)
	{
		auto it = cache_.find(file);
		if (it != cache_.end())
			return &it->second;
		std::string text;
		if (!src_.read_text(file, text))
			return nullptr;
		std::vector<std::string> lines = split_lines(text);
		if (defs_ != nullptr && values_ != nullptr)
			for (std::string &l : lines)
				l = apply_option_line(l, *defs_, *values_);
		return &(cache_[file] = std::move(lines));
	}
	int file_index(const std::string &file)
	{
		for (size_t i = 0; i < names_.size(); ++i)
			if (names_[i] == file)
				return int(i);
		names_.push_back(file);
		return int(names_.size() - 1);
	}
	// the path of an #include line, or "" if the line is not one
	static std::string include_path(const std::string &l)
	{
		size_t i = 0;
		while (i < l.size() && (l[i] == ' ' || l[i] == '\t'))
			++i;
		if (i >= l.size() || l[i] != '#')
			return "";
		++i;
		while (i < l.size() && (l[i] == ' ' || l[i] == '\t'))
			++i;
		if (l.compare(i, 7, "include") != 0)
			return "";
		i += 7;
		while (i < l.size() && (l[i] == ' ' || l[i] == '\t'))
			++i;
		if (i >= l.size() || (l[i] != '"' && l[i] != '<'))
			return "";
		const char close = l[i] == '"' ? '"' : '>';
		const size_t e = l.find(close, i + 1);
		if (e == std::string::npos)
		{
			// (packs that work leave the closing quote off: the path runs to the end of the line)
			const size_t c = l.find("//", i + 1);
			return trim(l.substr(i + 1, c == std::string::npos ? std::string::npos : c - i - 1));
		}
		return l.substr(i + 1, e - i - 1);
	}

private:
	bool expand_into(const std::string &file, Expanded &out, std::vector<std::string> &stack, LineOrigin from)
	{
		for (const std::string &s : stack)
			if (s == file)
			{
				out.error = "#include cycle: " + file + " includes itself (from " + where(from) + ")";
				return false;
			}
		if (stack.size() > 48)
		{
			out.error = "#include nesting deeper than 48 at " + where(from);
			return false;
		}
		const std::string real = src_.real_name(file);
		const std::vector<std::string> *lines = real.empty() ? nullptr : file_lines(real);
		if (lines == nullptr)
		{
			out.error = "#include of a file the pack does not have: " + file + (from.file >= 0 ? " (at " + where(from) + ")" : "");
			return false;
		}
		const int fi = file_index(real);
		stack.push_back(real);
		bool in_block = false;
		for (size_t i = 0; i < lines->size(); ++i)
		{
			const std::string &l = (*lines)[i];
			const std::string inc = in_block ? std::string() : include_path(l);
			if (!inc.empty())
			{
				std::string target;
				if (!resolve_include(real, inc, target))
				{
					out.error = "#include path leaves the shaders folder: " + inc + " at " + real + ":" + std::to_string(i + 1);
					return false;
				}
				if (!expand_into(target, out, stack, LineOrigin{ fi, int(i + 1) }))
					return false;
				continue;
			}
			if (out.lines.size() >= kMaxLines)
			{
				out.error = "#includes expand " + (stack.empty() ? file : stack.front()) + " to more than " + std::to_string(kMaxLines) + " lines (at " + real + ":" + std::to_string(i + 1) + ")";
				return false;
			}
			// (an #include inside a /* */ comment is text)
			for (size_t k = 0; k + 1 < l.size(); ++k)
			{
				if (!in_block && l[k] == '/' && l[k + 1] == '/')
					break;
				if (!in_block && l[k] == '/' && l[k + 1] == '*')
				{
					in_block = true;
					++k;
				}
				else if (in_block && l[k] == '*' && l[k + 1] == '/')
				{
					in_block = false;
					++k;
				}
			}
			out.lines.push_back(l);
			out.origin.push_back(LineOrigin{ fi, int(i + 1) });
		}
		stack.pop_back();
		return true;
	}

	const PackSource &src_;
	const std::map<std::string, OptionDef> *defs_ = nullptr;
	const OptionValues *values_ = nullptr;
	std::map<std::string, std::vector<std::string>> cache_;
	std::vector<std::string> names_;
};

// ---------------------------------------------------------------- the preprocessor
struct Macro
{
	bool function = false;
	std::vector<std::string> params;
	std::string body;
};

class Preprocessor
{
public:
	std::map<std::string, Macro> macros;
	std::vector<std::string> warnings;
	// Macro expansion is held to a budget of characters made: one expansion (an #if, a const line)
	// to kMaxExpansion, all of one preprocessor's to kMaxExpansionTotal. "#define A B B", "#define B
	// C C" and so on doubles at every level, and 64 levels of it would never end.
	static constexpr size_t kMaxExpansion = size_t(256) << 10;
	static constexpr size_t kMaxExpansionTotal = size_t(32) << 20;
	// a #if expression nested deeper than this (parentheses, ! - ~ and ?:) is refused
	static constexpr int kMaxNesting = 256;

	void define(const std::string &name, const std::string &body = "1")
	{
		Macro m;
		m.body = body;
		macros[name] = m;
	}
	// the active lines of `in` (comments kept), with where each came from; #define and #undef are
	// followed so that later #ifs see them. False on a broken #if structure.
	bool run(const Expanded &in, std::vector<std::string> &active, std::vector<LineOrigin> &origin, std::string &err)
	{
		struct Cond
		{
			bool active, taken, parent;
		};
		std::vector<Cond> stack;
		bool on = true, in_block = false;
		active.clear();
		origin.clear();
		for (size_t i = 0; i < in.lines.size(); ++i)
		{
			// a backslash at the end of a physical line splices the next one on (C's rule: it is the
			// line just added that decides, not what the joined line now ends with: a comment ending
			// in "\\\\" before an empty line takes that line only). A continued line does not
			// swallow a directive: packs end a properties value with a backslash right before #else.
			std::string l = in.lines[i];
			size_t joined = 0;
			std::string last = l;
			while (!last.empty() && last.back() == '\\' && i + 1 + joined < in.lines.size() && !starts_with(trim(in.lines[i + 1 + joined]), "#"))
			{
				l.pop_back();
				last = in.lines[i + 1 + joined];
				l += last;
				++joined;
			}
			// what is left at the end is not to be spliced again by whoever reads these lines next
			while (!l.empty() && l.back() == '\\')
				l.pop_back();
			const bool was_block = in_block;
			const std::string code = strip_comments(l, in_block);
			const std::string t = trim(code);
			if (!was_block && !t.empty() && t[0] == '#')
			{
				size_t p = 1;
				while (p < t.size() && t[p] == ' ')
					++p;
				size_t q = p;
				while (q < t.size() && is_ident(t[q]))
					++q;
				const std::string dir = t.substr(p, q - p), rest = trim(t.substr(q));
				if (dir == "if" || dir == "ifdef" || dir == "ifndef")
				{
					bool v = false;
					if (on)
					{
						if (dir == "if")
						{
							std::string e;
							if (!eval(rest, v, e))
								warnings.push_back("#if " + rest + ": " + e + " (taken as false)");
						}
						else
						{
							const std::string name = first_ident(rest);
							v = (macros.count(name) != 0) == (dir == "ifdef");
						}
					}
					stack.push_back({ on && v, on && v, on });
					on = on && v;
				}
				else if (dir == "elif")
				{
					if (stack.empty())
						return broken(err, "#elif without #if", in, i);
					Cond &c = stack.back();
					bool v = false;
					if (c.parent && !c.taken)
					{
						std::string e;
						if (!eval(rest, v, e))
							warnings.push_back("#elif " + rest + ": " + e + " (taken as false)");
					}
					c.active = c.parent && !c.taken && v;
					c.taken = c.taken || c.active;
					on = c.active;
				}
				else if (dir == "else")
				{
					if (stack.empty())
						return broken(err, "#else without #if", in, i);
					Cond &c = stack.back();
					c.active = c.parent && !c.taken;
					c.taken = true;
					on = c.active;
				}
				else if (dir == "endif")
				{
					if (stack.empty())
						return broken(err, "#endif without #if", in, i);
					on = stack.back().parent;
					stack.pop_back();
				}
				else if (on && dir == "define")
					define_line(rest);
				else if (on && dir == "undef")
					macros.erase(first_ident(rest));
				if (on && dir != "if" && dir != "ifdef" && dir != "ifndef" && dir != "elif" && dir != "else" && dir != "endif")
				{
					active.push_back(l);
					origin.push_back(in.origin[i]);
				}
			}
			else if (on)
			{
				active.push_back(l);
				origin.push_back(in.origin[i]);
			}
			i += joined;
		}
		if (!stack.empty())
		{
			err = "#if without #endif (" + std::to_string(stack.size()) + " left open)";
			return false;
		}
		return true;
	}

	// a #if expression's value
	bool eval(const std::string &expr, bool &value, std::string &err)
	{
		double v = 0;
		if (!eval_number(expr, v, err))
			return false;
		value = v != 0.0;
		return true;
	}
	bool eval_number(const std::string &expr, double &value, std::string &err)
	{
		// defined X / defined(X) first, then the macros, then whatever name is left is 0
		std::string s;
		for (size_t i = 0; i < expr.size();)
		{
			if (is_ident_start(expr[i]))
			{
				size_t j = i;
				while (j < expr.size() && is_ident(expr[j]))
					++j;
				const std::string w = expr.substr(i, j - i);
				if (w == "defined")
				{
					size_t k = j;
					while (k < expr.size() && expr[k] == ' ')
						++k;
					const bool paren = k < expr.size() && expr[k] == '(';
					if (paren)
						++k;
					while (k < expr.size() && expr[k] == ' ')
						++k;
					size_t e = k;
					while (e < expr.size() && is_ident(expr[e]))
						++e;
					s += macros.count(expr.substr(k, e - k)) ? " 1 " : " 0 ";
					if (paren)
					{
						while (e < expr.size() && expr[e] != ')')
							++e;
						++e;
					}
					i = e;
					continue;
				}
				s += w;
				i = j;
				continue;
			}
			s += expr[i++];
		}
		std::string x;
		if (!expand(s, x))
		{
			err = "its macros expand to more than " + std::to_string(kMaxExpansion >> 10) + " KiB";
			return false;
		}
		Expr p{ x, 0, true, "" };
		value = p.ternary();
		p.skip();
		if (!p.ok || p.at != x.size())
		{
			err = p.err.empty() ? "cannot read \"" + x + "\"" : p.err;
			return false;
		}
		return true;
	}

	// macro expansion of a piece of code (comments must be gone); what was made so far if it went
	// over the budget
	std::string expand(const std::string &text, int depth = 0) const
	{
		std::string out;
		expand(text, out, depth);
		return out;
	}
	// ... and false if it went over the budget
	bool expand(const std::string &text, std::string &out, int depth = 0) const
	{
		std::set<std::string> busy;
		Budget b;
		b.left = std::min(kMaxExpansion, kMaxExpansionTotal - std::min(kMaxExpansionTotal, spent_));
		const size_t start = b.left;
		out = expand_with(text, busy, depth, b);
		spent_ += start - b.left;
		return !b.over;
	}

	static std::string strip_comments(const std::string &l, bool &in_block)
	{
		std::string out;
		out.reserve(l.size());
		for (size_t k = 0; k < l.size(); ++k)
		{
			if (in_block)
			{
				if (k + 1 < l.size() && l[k] == '*' && l[k + 1] == '/')
				{
					in_block = false;
					++k;
					out += ' ';
				}
				continue;
			}
			if (k + 1 < l.size() && l[k] == '/' && l[k + 1] == '/')
				break;
			if (k + 1 < l.size() && l[k] == '/' && l[k + 1] == '*')
			{
				in_block = true;
				++k;
				continue;
			}
			out += l[k];
		}
		return out;
	}

private:
	static std::string first_ident(const std::string &s)
	{
		size_t i = 0;
		while (i < s.size() && !is_ident_start(s[i]))
			++i;
		size_t j = i;
		while (j < s.size() && is_ident(s[j]))
			++j;
		return s.substr(i, j - i);
	}
	bool broken(std::string &err, const char *what, const Expanded &in, size_t i)
	{
		err = std::string(what) + " (line " + std::to_string(in.origin[i].line) + ")";
		return false;
	}
	// what an expansion may still make; once over, every level returns at once
	struct Budget
	{
		size_t left = 0;
		bool over = false;
		bool take(size_t n)
		{
			if (over || n > left)
			{
				over = true;
				left = 0;
				return false;
			}
			left -= n;
			return true;
		}
	};
	mutable size_t spent_ = 0;

	void define_line(const std::string &rest)
	{
		size_t i = 0;
		while (i < rest.size() && is_ident(rest[i]))
			++i;
		const std::string name = rest.substr(0, i);
		if (name.empty())
			return;
		Macro m;
		if (i < rest.size() && rest[i] == '(')
		{
			m.function = true;
			const size_t e = rest.find(')', i);
			if (e == std::string::npos)
				return;
			std::string cur;
			for (size_t k = i + 1; k < e; ++k)
			{
				if (rest[k] == ',')
				{
					m.params.push_back(trim(cur));
					cur.clear();
				}
				else
					cur += rest[k];
			}
			if (!trim(cur).empty())
				m.params.push_back(trim(cur));
			m.body = trim(rest.substr(e + 1));
		}
		else
			m.body = trim(rest.substr(i));
		macros[name] = m;
	}
	std::string expand_with(const std::string &text, std::set<std::string> &busy, int depth, Budget &bud) const
	{
		if (!bud.take(text.size()))
			return std::string();
		if (depth > 64)
			return text;
		std::string out;
		for (size_t i = 0; i < text.size() && !bud.over;)
		{
			if (std::isdigit(static_cast<unsigned char>(text[i])))
			{
				// a number (1e5, 0x1F, 2.0f): its letters are not names
				size_t j = i;
				while (j < text.size() && (is_ident(text[j]) || text[j] == '.'))
					++j;
				out += text.substr(i, j - i);
				i = j;
				continue;
			}
			if (!is_ident_start(text[i]))
			{
				out += text[i++];
				continue;
			}
			size_t j = i;
			while (j < text.size() && is_ident(text[j]))
				++j;
			const std::string w = text.substr(i, j - i);
			const auto it = macros.find(w);
			if (it == macros.end() || busy.count(w))
			{
				out += w;
				i = j;
				continue;
			}
			const Macro &m = it->second;
			if (!m.function)
			{
				busy.insert(w);
				out += expand_with(m.body, busy, depth + 1, bud);
				busy.erase(w);
				i = j;
				continue;
			}
			size_t k = j;
			while (k < text.size() && text[k] == ' ')
				++k;
			if (k >= text.size() || text[k] != '(')
			{
				out += w;
				i = j;
				continue;
			}
			std::vector<std::string> args;
			std::string cur;
			int level = 0;
			size_t e = k + 1;
			for (; e < text.size(); ++e)
			{
				const char c = text[e];
				if (c == '(')
					++level;
				if (c == ')')
				{
					if (level == 0)
						break;
					--level;
				}
				if (c == ',' && level == 0)
				{
					args.push_back(cur);
					cur.clear();
					continue;
				}
				cur += c;
			}
			if (!trim(cur).empty() || !args.empty())
				args.push_back(cur);
			// each argument expanded once, however often the body names its parameter
			std::vector<std::string> expanded(args.size());
			std::vector<bool> have(args.size(), false);
			std::string body;
			const std::string &b = m.body;
			for (size_t p = 0; p < b.size() && !bud.over;)
			{
				if (is_ident_start(b[p]))
				{
					size_t q = p;
					while (q < b.size() && is_ident(b[q]))
						++q;
					const std::string name = b.substr(p, q - p);
					bool done = false;
					for (size_t a = 0; a < m.params.size(); ++a)
						if (m.params[a] == name)
						{
							if (a < args.size() && !have[a])
							{
								expanded[a] = expand_with(args[a], busy, depth + 1, bud);
								have[a] = true;
							}
							if (a < args.size())
							{
								if (!bud.take(expanded[a].size()))
									break;
								body += expanded[a];
							}
							done = true;
							break;
						}
					if (!done)
						body += name;
					p = q;
				}
				else if (b[p] == '#' && p + 1 < b.size() && b[p + 1] == '#')
				{
					while (!body.empty() && body.back() == ' ')
						body.pop_back();
					p += 2;
					while (p < b.size() && b[p] == ' ')
						++p;
				}
				else
					body += b[p++];
			}
			busy.insert(w);
			out += expand_with(body, busy, depth + 1, bud);
			busy.erase(w);
			i = e < text.size() ? e + 1 : e;
		}
		return out;
	}

	// recursive descent over a #if expression (numbers as doubles: lenient where packs are)
	struct Expr
	{
		const std::string &s;
		size_t at;
		bool ok;
		std::string err;
		int nesting = 0;
		// a double as the integer the bitwise operators work on: NaN is 0, past either end of int64 that end
		// (the plain cast is undefined there)
		static int64_t as_int(double v)
		{
			if (std::isnan(v))
				return 0;
			if (v >= 9.2e18)
				return INT64_MAX;
			if (v <= -9.2e18)
				return INT64_MIN;
			return int64_t(v);
		}
		// a shift by a count outside 0..63 is undefined in C++; here it shifts everything out
		static double shift_left(double a, double n)
		{
			const int64_t c = as_int(n);
			return c < 0 || c > 63 ? 0.0 : double(int64_t(uint64_t(as_int(a)) << c));
		}
		static double shift_right(double a, double n)
		{
			const int64_t v = as_int(a), c = as_int(n);
			return c < 0 || c > 63 ? (v < 0 ? -1.0 : 0.0) : double(v >> c);
		}
		// entering a nested part; false (and the expression refused) past kMaxNesting
		bool enter()
		{
			if (++nesting <= kMaxNesting)
				return true;
			fail("nested deeper than " + std::to_string(kMaxNesting));
			return false;
		}
		void skip()
		{
			while (at < s.size() && std::isspace(static_cast<unsigned char>(s[at])))
				++at;
		}
		bool take(const char *op)
		{
			skip();
			const size_t n = strlen(op);
			if (s.compare(at, n, op) != 0)
				return false;
			// do not read "<" out of "<<" or "<=", "&" out of "&&", "|" out of "||", "=" out of "=="
			if (n == 1 && at + 1 < s.size() && ((op[0] == '<' && (s[at + 1] == '<' || s[at + 1] == '=')) || (op[0] == '>' && (s[at + 1] == '>' || s[at + 1] == '=')) ||
				(op[0] == '&' && s[at + 1] == '&') || (op[0] == '|' && s[at + 1] == '|') || (op[0] == '!' && s[at + 1] == '=')))
				return false;
			at += n;
			return true;
		}
		double ternary()
		{
			if (!enter())
				return 0;
			double c = lor();
			if (take("?"))
			{
				const double a = ternary();
				if (!take(":"))
				{
					fail("? without :");
					--nesting;
					return 0;
				}
				const double b = ternary();
				c = c != 0 ? a : b;
			}
			--nesting;
			return c;
		}
		double lor()
		{
			double v = land();
			while (take("||"))
			{
				const double r = land();
				v = (v != 0 || r != 0) ? 1 : 0;
			}
			return v;
		}
		double land()
		{
			double v = bor();
			while (take("&&"))
			{
				const double r = bor();
				v = (v != 0 && r != 0) ? 1 : 0;
			}
			return v;
		}
		double bor()
		{
			double v = bxor();
			while (take("|"))
				v = double(as_int(v) | as_int(bxor()));
			return v;
		}
		double bxor()
		{
			double v = band();
			while (take("^"))
				v = double(as_int(v) ^ as_int(band()));
			return v;
		}
		double band()
		{
			double v = eq();
			while (take("&"))
				v = double(as_int(v) & as_int(eq()));
			return v;
		}
		double eq()
		{
			double v = rel();
			for (;;)
			{
				if (take("=="))
					v = v == rel() ? 1 : 0;
				else if (take("!="))
					v = v != rel() ? 1 : 0;
				else
					return v;
			}
		}
		double rel()
		{
			double v = shift();
			for (;;)
			{
				if (take("<="))
					v = v <= shift() ? 1 : 0;
				else if (take(">="))
					v = v >= shift() ? 1 : 0;
				else if (take("<"))
					v = v < shift() ? 1 : 0;
				else if (take(">"))
					v = v > shift() ? 1 : 0;
				else
					return v;
			}
		}
		double shift()
		{
			double v = add();
			for (;;)
			{
				if (take("<<"))
					v = shift_left(v, add());
				else if (take(">>"))
					v = shift_right(v, add());
				else
					return v;
			}
		}
		double add()
		{
			double v = mul();
			for (;;)
			{
				if (take("+"))
					v += mul();
				else if (take("-"))
					v -= mul();
				else
					return v;
			}
		}
		double mul()
		{
			double v = unary();
			for (;;)
			{
				if (take("*"))
					v *= unary();
				else if (take("/"))
				{
					const double d = unary();
					if (d == 0)
					{
						fail("division by zero");
						return 0;
					}
					v /= d;
				}
				else if (take("%"))
				{
					const double d = unary();
					if (d == 0)
					{
						fail("division by zero");
						return 0;
					}
					v = std::fmod(v, d);
				}
				else
					return v;
			}
		}
		double unary()
		{
			if (!enter())
				return 0;
			double v;
			if (take("!"))
				v = unary() == 0 ? 1 : 0;
			else if (take("-"))
				v = -unary();
			else if (take("+"))
				v = unary();
			else if (take("~"))
				v = double(~as_int(unary()));
			else
				v = primary();
			--nesting;
			return v;
		}
		double primary()
		{
			skip();
			if (take("("))
			{
				const double v = ternary();
				if (!take(")"))
					fail("missing )");
				return v;
			}
			if (at < s.size() && (std::isdigit(static_cast<unsigned char>(s[at])) || s[at] == '.'))
			{
				const char *b = s.c_str() + at;
				char *e = nullptr;
				double v;
				if (s.compare(at, 2, "0x") == 0 || s.compare(at, 2, "0X") == 0)
					v = double(strtoll(b, &e, 16));
				else
					v = strtod(b, &e);
				at += size_t(e - b);
				while (at < s.size() && (s[at] == 'u' || s[at] == 'U' || s[at] == 'f' || s[at] == 'F' || s[at] == 'l' || s[at] == 'L'))
					++at;
				return v;
			}
			if (at < s.size() && is_ident_start(s[at]))
			{
				// a name that is no macro: 0 (true/false as GLSL has them)
				size_t j = at;
				while (j < s.size() && is_ident(s[j]))
					++j;
				const std::string w = s.substr(at, j - at);
				at = j;
				if (w == "true")
					return 1;
				return 0;
			}
			fail("unexpected \"" + s.substr(at, 12) + "\"");
			return 0;
		}
		void fail(const std::string &e)
		{
			if (ok)
				err = e;
			ok = false;
			at = s.size();
		}
	};
};
} // namespace n3d::iris
