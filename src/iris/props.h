// shaders.properties and its expression language: the file is run through the preprocessor with
// the pack's options defined (packs #ifdef parts of it), then read as key = value lines (a
// trailing backslash continues a line). Expressions are those of custom uniforms, variables and
// program conditions: numbers, bools, vec2-4, the usual operators (and ?:), member access
// (cameraPosition.y), and the functions the format lists (if, smooth, between, equals, in,
// clamp, trigonometry and so on). smooth() keeps its state per call site.
#pragma once
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "pp.h"

namespace n3d::iris
{
struct PropLine
{
	std::string key, value;
	int line = 0;
};

class Properties
{
public:
	std::vector<PropLine> lines; // in order (later keys win in `get`)
	std::vector<std::string> warnings;

	// `pp` carries the macros to test against (options and the standard defines)
	bool parse(const std::string &text, Preprocessor pp, std::string &err)
	{
		lines.clear();
		Expanded ex;
		ex.lines = split_lines(text);
		for (size_t i = 0; i < ex.lines.size(); ++i)
			ex.origin.push_back(LineOrigin{ 0, int(i + 1) });
		std::vector<std::string> active;
		std::vector<LineOrigin> origin;
		if (!pp.run(ex, active, origin, err))
			return false;
		for (const std::string &w : pp.warnings)
			warnings.push_back(w);
		std::string acc;
		int acc_line = 0;
		for (size_t i = 0; i < active.size(); ++i)
		{
			std::string l = active[i];
			if (acc.empty())
			{
				const std::string t = trim(l);
				if (t.empty() || t[0] == '#' || t[0] == '!')
					continue;
				acc_line = origin[i].line;
			}
			// a backslash at the end continues the value on the next line
			const std::string r = trim(l);
			if (!r.empty() && r.back() == '\\')
			{
				acc += r.substr(0, r.size() - 1) + " ";
				continue;
			}
			acc += trim(l);
			add_line(acc, acc_line);
			acc.clear();
		}
		if (!acc.empty())
			add_line(acc, acc_line);
		return true;
	}
	const std::string *get(const std::string &key) const
	{
		for (size_t i = lines.size(); i-- > 0;)
			if (lines[i].key == key)
				return &lines[i].value;
		return nullptr;
	}
	bool get_bool(const std::string &key, bool def) const
	{
		const std::string *v = get(key);
		if (v == nullptr)
			return def;
		return *v == "true" || *v == "1" || *v == "on";
	}

private:
	void add_line(const std::string &l, int line)
	{
		// (whether there is an '=' at all, once: asked at every blank of a long line it took quadratic time)
		const bool has_eq = l.find('=') != std::string::npos;
		size_t k = 0;
		while (k < l.size() && l[k] != '=' && l[k] != ':' && !(l[k] == ' ' && !has_eq))
			++k;
		PropLine p;
		p.key = trim(l.substr(0, k));
		p.value = k < l.size() ? trim(l.substr(k + 1)) : std::string();
		p.line = line;
		if (!p.key.empty())
			lines.push_back(std::move(p));
	}
};

// ---------------------------------------------------------------- values and expressions
struct Value
{
	int n = 1;           // components: 1..4, or 16 for a matrix (column after column)
	bool is_bool = false;
	double v[16] = {};
	static Value num(double x)
	{
		Value r;
		r.v[0] = x;
		return r;
	}
	static Value boolean(bool b)
	{
		Value r;
		r.v[0] = b ? 1 : 0;
		r.is_bool = true;
		return r;
	}
	double s() const { return v[0]; }
	bool truth() const { return v[0] != 0.0; }
};

// what an expression may refer to besides other custom uniforms: the backend's own uniforms,
// the options, constants
using Lookup = std::function<bool(const std::string &name, Value &out)>;

class ExprNode
{
public:
	enum Kind { Num, Name, Member, Call, Unary, Binary, Ternary } kind = Num;
	double number = 0;
	bool is_bool = false;
	std::string name; // Name / Member (base) / Call
	std::string op;   // Unary / Binary
	int component = 0; // Member: 0..3
	int depth = 1;     // of the tree under it (the parser refuses one deeper than ExprParser::kMaxDepth)
	std::vector<std::unique_ptr<ExprNode>> kids;
	// smooth(): its state
	mutable bool smooth_started = false;
	mutable double smooth_value[4] = { 0, 0, 0, 0 };
};
// every smooth() in a tree starts again from its target (a new camera epoch)
inline void reset_smooth(const ExprNode &n)
{
	n.smooth_started = false;
	for (const auto &k : n.kids)
		if (k)
			reset_smooth(*k);
}

struct EvalContext
{
	Lookup lookup;
	double time = 0, dt = 0; // seconds (smooth)
	std::string error;       // the first name that could not be found
	unsigned random_state = 12345u;
};

class ExprParser
{
public:
	// A tree deeper than this is refused: evaluating it and destroying it recurse once a level, and
	// "1+1+1+..." is as deep as it is long. Parentheses and prefix operators nested deeper than
	// kMaxNesting are refused while parsing (each level is some ten calls deep).
	static constexpr int kMaxDepth = 256;
	static constexpr int kMaxNesting = 128;

	static std::unique_ptr<ExprNode> parse(const std::string &text, std::string &err)
	{
		ExprParser p(text);
		auto n = p.ternary();
		p.skip();
		if (n == nullptr || !p.err_.empty() || p.at_ != p.s_.size())
		{
			err = p.err_.empty() ? "cannot read \"" + text.substr(std::min(p.at_, text.size())) + "\"" : p.err_;
			return nullptr;
		}
		return n;
	}

private:
	explicit ExprParser(const std::string &s) : s_(s) {}
	const std::string &s_;
	size_t at_ = 0;
	std::string err_;
	int nesting_ = 0;
	struct Nest
	{
		int &n;
		explicit Nest(int &x) : n(x) { ++n; }
		~Nest() { --n; }
	};
	// the first error, and nothing more read
	std::unique_ptr<ExprNode> fail(const std::string &e)
	{
		if (err_.empty())
			err_ = e;
		at_ = s_.size();
		return nullptr;
	}
	// a node with its depth; refused past kMaxDepth
	std::unique_ptr<ExprNode> finish(std::unique_ptr<ExprNode> n)
	{
		int d = 0;
		for (const auto &k : n->kids)
			d = std::max(d, k ? k->depth : 0);
		n->depth = d + 1;
		if (n->depth > kMaxDepth)
			return fail("an expression deeper than " + std::to_string(kMaxDepth));
		return n;
	}
	void skip()
	{
		while (at_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[at_])))
			++at_;
	}
	bool take(const char *op)
	{
		skip();
		const size_t n = strlen(op);
		if (s_.compare(at_, n, op) != 0)
			return false;
		if (n == 1 && at_ + 1 < s_.size())
		{
			const char c = op[0], d = s_[at_ + 1];
			if ((c == '<' || c == '>' || c == '!' || c == '=') && d == '=')
				return false;
			if ((c == '&' && d == '&') || (c == '|' && d == '|'))
				return false;
		}
		at_ += n;
		return true;
	}
	std::unique_ptr<ExprNode> make(ExprNode::Kind k, const std::string &op, std::unique_ptr<ExprNode> a, std::unique_ptr<ExprNode> b = nullptr)
	{
		auto n = std::make_unique<ExprNode>();
		n->kind = k;
		n->op = op;
		n->kids.push_back(std::move(a));
		if (b)
			n->kids.push_back(std::move(b));
		return finish(std::move(n));
	}
	std::unique_ptr<ExprNode> ternary()
	{
		Nest nest(nesting_);
		if (nesting_ > kMaxNesting)
			return fail("an expression nested deeper than " + std::to_string(kMaxNesting));
		auto c = lor();
		if (c && take("?"))
		{
			auto a = ternary();
			if (!take(":"))
				return fail("? without :");
			auto b = ternary();
			auto n = std::make_unique<ExprNode>();
			n->kind = ExprNode::Ternary;
			n->kids.push_back(std::move(c));
			n->kids.push_back(std::move(a));
			n->kids.push_back(std::move(b));
			return finish(std::move(n));
		}
		return c;
	}
	std::unique_ptr<ExprNode> lor()
	{
		auto v = land();
		while (v && take("||"))
			v = make(ExprNode::Binary, "||", std::move(v), land());
		return v;
	}
	std::unique_ptr<ExprNode> land()
	{
		auto v = eq();
		while (v && take("&&"))
			v = make(ExprNode::Binary, "&&", std::move(v), eq());
		return v;
	}
	std::unique_ptr<ExprNode> eq()
	{
		auto v = rel();
		for (;;)
		{
			if (take("=="))
				v = make(ExprNode::Binary, "==", std::move(v), rel());
			else if (take("!="))
				v = make(ExprNode::Binary, "!=", std::move(v), rel());
			else
				return v;
		}
	}
	std::unique_ptr<ExprNode> rel()
	{
		auto v = add();
		for (;;)
		{
			if (take("<="))
				v = make(ExprNode::Binary, "<=", std::move(v), add());
			else if (take(">="))
				v = make(ExprNode::Binary, ">=", std::move(v), add());
			else if (take("<"))
				v = make(ExprNode::Binary, "<", std::move(v), add());
			else if (take(">"))
				v = make(ExprNode::Binary, ">", std::move(v), add());
			else
				return v;
		}
	}
	std::unique_ptr<ExprNode> add()
	{
		auto v = mul();
		for (;;)
		{
			if (take("+"))
				v = make(ExprNode::Binary, "+", std::move(v), mul());
			else if (take("-"))
				v = make(ExprNode::Binary, "-", std::move(v), mul());
			else
				return v;
		}
	}
	std::unique_ptr<ExprNode> mul()
	{
		auto v = unary();
		for (;;)
		{
			if (take("*"))
				v = make(ExprNode::Binary, "*", std::move(v), unary());
			else if (take("/"))
				v = make(ExprNode::Binary, "/", std::move(v), unary());
			else if (take("%"))
				v = make(ExprNode::Binary, "%", std::move(v), unary());
			else
				return v;
		}
	}
	std::unique_ptr<ExprNode> unary()
	{
		Nest nest(nesting_);
		if (nesting_ > kMaxNesting)
			return fail("an expression nested deeper than " + std::to_string(kMaxNesting));
		if (take("!"))
			return make(ExprNode::Unary, "!", unary());
		if (take("-"))
			return make(ExprNode::Unary, "-", unary());
		if (take("+"))
			return unary();
		return postfix();
	}
	std::unique_ptr<ExprNode> postfix()
	{
		auto v = primary();
		while (v)
		{
			skip();
			if (at_ < s_.size() && s_[at_] == '.' && at_ + 1 < s_.size() && (is_ident_start(s_[at_ + 1]) || std::isdigit(static_cast<unsigned char>(s_[at_ + 1]))))
			{
				++at_;
				size_t j = at_;
				while (j < s_.size() && is_ident(s_[j]))
					++j;
				const std::string m = s_.substr(at_, j - at_);
				at_ = j;
				int comp = -1;
				if (m.size() == 1 && m[0] >= '0' && m[0] <= '3')
					comp = m[0] - '0'; // matrix.column.row, or vector.index
				else if (m == "x" || m == "r" || m == "s")
					comp = 0;
				else if (m == "y" || m == "g" || m == "t")
					comp = 1;
				else if (m == "z" || m == "b" || m == "p")
					comp = 2;
				else if (m == "w" || m == "a" || m == "q")
					comp = 3;
				if (comp < 0)
					return fail("unknown member ." + m);
				auto n = std::make_unique<ExprNode>();
				n->kind = ExprNode::Member;
				n->component = comp;
				n->kids.push_back(std::move(v));
				v = finish(std::move(n));
				continue;
			}
			return v;
		}
		return v;
	}
	std::unique_ptr<ExprNode> primary()
	{
		skip();
		if (take("("))
		{
			auto v = ternary();
			if (!take(")"))
				return fail("missing )");
			return v;
		}
		if (at_ < s_.size() && (std::isdigit(static_cast<unsigned char>(s_[at_])) || s_[at_] == '.'))
		{
			const char *b = s_.c_str() + at_;
			char *e = nullptr;
			auto n = std::make_unique<ExprNode>();
			n->kind = ExprNode::Num;
			n->number = strtod(b, &e);
			at_ += size_t(e - b);
			while (at_ < s_.size() && (s_[at_] == 'f' || s_[at_] == 'F'))
				++at_;
			return n;
		}
		if (at_ < s_.size() && is_ident_start(s_[at_]))
		{
			size_t j = at_;
			while (j < s_.size() && is_ident(s_[j]))
				++j;
			const std::string w = s_.substr(at_, j - at_);
			at_ = j;
			auto n = std::make_unique<ExprNode>();
			if (w == "true" || w == "false")
			{
				n->kind = ExprNode::Num;
				n->number = w == "true" ? 1 : 0;
				n->is_bool = true;
				return n;
			}
			if (take("("))
			{
				n->kind = ExprNode::Call;
				n->name = w;
				if (!take(")"))
				{
					for (;;)
					{
						auto a = ternary();
						if (!a)
							return nullptr;
						n->kids.push_back(std::move(a));
						if (n->kids.size() > 4096)
							return fail(w + "() with more than 4096 arguments"); // (each evaluated every frame)
						if (take(")"))
							break;
						if (!take(","))
							return fail("missing , or ) in " + w + "()");
					}
				}
				return finish(std::move(n));
			}
			n->kind = ExprNode::Name;
			n->name = w;
			return n;
		}
		return fail("unexpected \"" + s_.substr(at_, 12) + "\"");
	}
};

inline Value eval_expr(const ExprNode &n, EvalContext &c);

inline Value componentwise(const Value &a, const Value &b, double (*f)(double, double))
{
	Value r;
	r.n = std::max(a.n, b.n);
	for (int i = 0; i < r.n; ++i)
		r.v[i] = f(a.v[a.n == 1 ? 0 : std::min(i, a.n - 1)], b.v[b.n == 1 ? 0 : std::min(i, b.n - 1)]);
	return r;
}

inline Value eval_call(const ExprNode &n, EvalContext &c)
{
	const std::string &f = n.name;
	std::vector<Value> a;
	if (f != "if" && f != "smooth")
		for (const auto &k : n.kids)
			a.push_back(eval_expr(*k, c));
	const auto arg = [&](size_t i) { return i < a.size() ? a[i] : Value(); };
	const auto one = [&](double (*fn)(double)) {
		Value r = arg(0);
		r.is_bool = false;
		for (int i = 0; i < r.n; ++i)
			r.v[i] = fn(r.v[i]);
		return r;
	};
	if (f == "if")
	{
		// if(c1, v1, c2, v2, ..., else)
		size_t i = 0;
		for (; i + 1 < n.kids.size(); i += 2)
			if (eval_expr(*n.kids[i], c).truth())
				return eval_expr(*n.kids[i + 1], c);
		return i < n.kids.size() ? eval_expr(*n.kids[i], c) : Value();
	}
	if (f == "smooth")
	{
		// smooth([id,] value, [fadeUp, [fadeDown]]): with four arguments the first is the id; with two
		// or three, a number literal in first place followed by something that is not one is the id.
		// (The state is kept per call site here, so the id itself is not needed.)
		const size_t k = n.kids.size();
		size_t first = 0;
		if (k == 4)
			first = 1;
		else if ((k == 2 || k == 3) && n.kids[0]->kind == ExprNode::Num && n.kids[1]->kind != ExprNode::Num)
			first = 1;
		if (first >= k)
			return Value();
		const Value target = eval_expr(*n.kids[first], c);
		if (target.n > 4)
		{
			// (its state holds four components: a matrix is not smoothed)
			if (c.error.empty())
				c.error = "smooth() of a matrix";
			return target;
		}
		const double up = first + 1 < n.kids.size() ? eval_expr(*n.kids[first + 1], c).s() : 1.0;
		const double down = first + 2 < n.kids.size() ? eval_expr(*n.kids[first + 2], c).s() : up;
		Value r = target;
		if (!n.smooth_started)
		{
			for (int i = 0; i < 4; ++i)
				n.smooth_value[i] = target.v[i];
			n.smooth_started = true;
			return target;
		}
		for (int i = 0; i < target.n && i < 4; ++i)
		{
			const double t = target.v[i] > n.smooth_value[i] ? up : down;
			const double k = t <= 1e-6 ? 1.0 : 1.0 - std::exp(-c.dt / t);
			n.smooth_value[i] += (target.v[i] - n.smooth_value[i]) * k;
			r.v[i] = n.smooth_value[i];
		}
		r.is_bool = false;
		return r;
	}
	if (f == "sin") return one([](double x) { return std::sin(x); });
	if (f == "cos") return one([](double x) { return std::cos(x); });
	if (f == "tan") return one([](double x) { return std::tan(x); });
	if (f == "asin") return one([](double x) { return std::asin(x); });
	if (f == "acos") return one([](double x) { return std::acos(x); });
	if (f == "atan") return a.size() >= 2 ? componentwise(arg(0), arg(1), [](double y, double x) { return std::atan2(y, x); }) : one([](double x) { return std::atan(x); });
	if (f == "atan2") return componentwise(arg(0), arg(1), [](double y, double x) { return std::atan2(y, x); });
	if (f == "torad") return one([](double x) { return x * 3.14159265358979323846 / 180.0; });
	if (f == "todeg") return one([](double x) { return x * 180.0 / 3.14159265358979323846; });
	if (f == "abs") return one([](double x) { return std::fabs(x); });
	if (f == "floor") return one([](double x) { return std::floor(x); });
	if (f == "ceil") return one([](double x) { return std::ceil(x); });
	if (f == "round") return one([](double x) { return std::round(x); });
	if (f == "exp") return one([](double x) { return std::exp(x); });
	if (f == "exp2") return one([](double x) { return std::exp2(x); });
	if (f == "log") return one([](double x) { return std::log(x); });
	if (f == "log2") return one([](double x) { return std::log2(x); });
	if (f == "sqrt") return one([](double x) { return std::sqrt(x); });
	if (f == "frac" || f == "fract") return one([](double x) { return x - std::floor(x); });
	if (f == "signum" || f == "sign") return one([](double x) { return double((x > 0) - (x < 0)); });
	if (f == "pow") return componentwise(arg(0), arg(1), [](double x, double y) { return std::pow(x, y); });
	if (f == "fmod" || f == "mod") return componentwise(arg(0), arg(1), [](double x, double y) { return y != 0 ? x - y * std::floor(x / y) : 0.0; });
	if (f == "min" || f == "max")
	{
		Value r = arg(0);
		for (size_t i = 1; i < a.size(); ++i)
			r = componentwise(r, a[i], f == "min" ? +[](double x, double y) { return std::min(x, y); } : +[](double x, double y) { return std::max(x, y); });
		r.is_bool = false;
		return r;
	}
	if (f == "clamp")
		return componentwise(componentwise(arg(0), arg(1), [](double x, double y) { return std::max(x, y); }), arg(2), [](double x, double y) { return std::min(x, y); });
	if (f == "mix" || f == "lerp")
	{
		Value r = componentwise(arg(0), arg(1), [](double x, double y) { return y - x; });
		r = componentwise(r, arg(2), [](double d, double t) { return d * t; });
		return componentwise(arg(0), r, [](double x, double d) { return x + d; });
	}
	if (f == "step") return componentwise(arg(0), arg(1), [](double e, double x) { return x < e ? 0.0 : 1.0; });
	if (f == "smoothstep")
	{
		const double e0 = arg(0).s(), e1 = arg(1).s();
		Value r = arg(2);
		for (int i = 0; i < r.n; ++i)
		{
			const double t = std::clamp((r.v[i] - e0) / (e1 - e0 == 0 ? 1e-9 : e1 - e0), 0.0, 1.0);
			r.v[i] = t * t * (3 - 2 * t);
		}
		return r;
	}
	if (f == "between") return Value::boolean(arg(0).s() >= arg(1).s() && arg(0).s() <= arg(2).s());
	if (f == "equals") return Value::boolean(std::fabs(arg(0).s() - arg(1).s()) <= arg(2).s());
	if (f == "in")
	{
		for (size_t i = 1; i < a.size(); ++i)
			if (a[i].s() == arg(0).s())
				return Value::boolean(true);
		return Value::boolean(false);
	}
	if (f == "random")
	{
		c.random_state = c.random_state * 1664525u + 1013904223u;
		return Value::num(double(c.random_state >> 8) / double(1u << 24));
	}
	if (f == "vec2" || f == "vec3" || f == "vec4")
	{
		Value r;
		r.n = f[3] - '0';
		int k = 0;
		for (const Value &x : a)
			for (int i = 0; i < x.n && k < r.n; ++i)
				r.v[k++] = x.v[i];
		if (a.size() == 1 && a[0].n == 1)
			for (int i = 1; i < r.n; ++i)
				r.v[i] = r.v[0];
		return r;
	}
	if (f == "length")
	{
		const Value x = arg(0);
		double s = 0;
		for (int i = 0; i < x.n; ++i)
			s += x.v[i] * x.v[i];
		return Value::num(std::sqrt(s));
	}
	if (f == "dot")
	{
		const Value x = arg(0), y = arg(1);
		double s = 0;
		for (int i = 0; i < std::min(x.n, y.n); ++i)
			s += x.v[i] * y.v[i];
		return Value::num(s);
	}
	if (f == "normalize")
	{
		Value x = arg(0);
		double s = 0;
		for (int i = 0; i < x.n; ++i)
			s += x.v[i] * x.v[i];
		s = std::sqrt(s);
		for (int i = 0; i < x.n && s > 0; ++i)
			x.v[i] /= s;
		return x;
	}
	if (f == "float") { Value r = arg(0); r.is_bool = false; return r; }
	if (f == "int") { Value r = arg(0); r.is_bool = false; r.v[0] = std::trunc(r.v[0]); return r; }
	if (c.error.empty())
		c.error = "unknown function " + f + "()";
	return Value();
}

inline Value eval_expr(const ExprNode &n, EvalContext &c)
{
	switch (n.kind)
	{
	case ExprNode::Num:
	{
		Value v = Value::num(n.number);
		v.is_bool = n.is_bool;
		return v;
	}
	case ExprNode::Name:
	{
		Value v;
		if (!c.lookup || !c.lookup(n.name, v))
		{
			if (n.name == "pi" || n.name == "PI")
				return Value::num(3.14159265358979323846);
			if (c.error.empty())
				c.error = "unknown name " + n.name;
			return Value();
		}
		return v;
	}
	case ExprNode::Member:
	{
		const Value b = eval_expr(*n.kids[0], c);
		if (b.n == 16)
		{
			// a matrix's column
			Value col;
			col.n = 4;
			for (int i = 0; i < 4; ++i)
				col.v[i] = b.v[n.component * 4 + i];
			return col;
		}
		return Value::num(n.component < b.n ? b.v[n.component] : 0.0);
	}
	case ExprNode::Call:
		return eval_call(n, c);
	case ExprNode::Unary:
	{
		Value a = eval_expr(*n.kids[0], c);
		if (n.op == "!")
			return Value::boolean(!a.truth());
		for (int i = 0; i < a.n; ++i)
			a.v[i] = -a.v[i];
		a.is_bool = false;
		return a;
	}
	case ExprNode::Ternary:
		return eval_expr(*n.kids[eval_expr(*n.kids[0], c).truth() ? 1 : 2], c);
	case ExprNode::Binary:
	{
		const std::string &op = n.op;
		if (op == "&&")
			return Value::boolean(eval_expr(*n.kids[0], c).truth() && eval_expr(*n.kids[1], c).truth());
		if (op == "||")
			return Value::boolean(eval_expr(*n.kids[0], c).truth() || eval_expr(*n.kids[1], c).truth());
		const Value a = eval_expr(*n.kids[0], c), b = eval_expr(*n.kids[1], c);
		if (op == "==") return Value::boolean(a.s() == b.s());
		if (op == "!=") return Value::boolean(a.s() != b.s());
		if (op == "<") return Value::boolean(a.s() < b.s());
		if (op == ">") return Value::boolean(a.s() > b.s());
		if (op == "<=") return Value::boolean(a.s() <= b.s());
		if (op == ">=") return Value::boolean(a.s() >= b.s());
		if (op == "+") return componentwise(a, b, [](double x, double y) { return x + y; });
		if (op == "-") return componentwise(a, b, [](double x, double y) { return x - y; });
		if (op == "*") return componentwise(a, b, [](double x, double y) { return x * y; });
		if (op == "/") return componentwise(a, b, [](double x, double y) { return y != 0 ? x / y : 0.0; });
		if (op == "%") return componentwise(a, b, [](double x, double y) { return y != 0 ? std::fmod(x, y) : 0.0; });
		return Value();
	}
	}
	return Value();
}
} // namespace n3d::iris
