// What a Minecraft Iris/OptiFine shader pack lets its player set, as JSON, for the Nimby3D manager
// (manager/): its options as the add-on finds them (src/iris/pack.h: the same reader, so a name or
// value the manager offers is one the add-on takes in shaderpack_options=), its profiles, its
// option screens and sliders as shaders.properties lays them out, and the names the pack gives
// them in English and Chinese (shaders/lang/en_us.lang, zh_cn.lang). The pack is read where it is
// (a ZIP or a folder), never unpacked or changed; nothing is compiled, no OpenGL is needed.
//
//   n3d_packinfo <pack.zip or pack folder> [--profile NAME]
//
// One JSON object on stdout:
//   {"ok":true,"error":null,"pack":<file name>,
//    "profiles":[{"name","label":{"en","zh"}}],"default_profile":<name>|null,
//    "screens":{"main":[...],"<screen>":[...]},"screen_labels":{"<screen>":{"en","zh"}},"sliders":[...],
//    "options":[{"name","kind":"toggle"|"value","default","values":[...],"label":{"en","zh"},
//                "comment":{"en","zh"},"value_labels":{"<value>":{"en","zh"}}}]}
// With --profile NAME each option's "default" is its value under that profile (applied over the
// pack's defaults as the add-on applies shaderpack_profile=). "default_profile": the first profile
// (in the order of shaders.properties) whose options all have the values "default" gives, as
// OptiFine shows a pack's profile; null if none. On any failure {"ok":false,"error":"..."} and
// exit code 1.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <exception>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../src/iris/pack.h"

using namespace n3d::iris;

namespace
{
// ---------------------------------------------------------------- JSON
// a JSON string: quotes, backslashes and control characters escaped; bytes that are not UTF-8 as U+FFFD
std::string json_str(const std::string &s)
{
	std::string o = "\"";
	const unsigned char *u = reinterpret_cast<const unsigned char *>(s.data());
	const size_t n = s.size();
	for (size_t i = 0; i < n;)
	{
		const unsigned char c = u[i];
		if (c < 0x80)
		{
			if (c == '"')
				o += "\\\"";
			else if (c == '\\')
				o += "\\\\";
			else if (c == '\n')
				o += "\\n";
			else if (c == '\r')
				o += "\\r";
			else if (c == '\t')
				o += "\\t";
			else if (c < 0x20 || c == 0x7F)
			{
				char b[8];
				snprintf(b, sizeof b, "\\u%04x", c);
				o += b;
			}
			else
				o += char(c);
			++i;
			continue;
		}
		// a well-formed sequence (no overlong forms, no surrogates, nothing past U+10FFFF) is kept
		size_t len = 0;
		uint32_t cp = 0;
		if (c >= 0xC2 && c <= 0xDF)
			len = 2, cp = c & 0x1F;
		else if (c >= 0xE0 && c <= 0xEF)
			len = 3, cp = c & 0x0F;
		else if (c >= 0xF0 && c <= 0xF4)
			len = 4, cp = c & 0x07;
		bool ok = len != 0 && i + len <= n;
		for (size_t k = 1; ok && k < len; ++k)
		{
			ok = (u[i + k] & 0xC0) == 0x80;
			cp = (cp << 6) | (u[i + k] & 0x3F);
		}
		ok = ok && !(len == 3 && cp < 0x800) && !(len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) && !(cp >= 0xD800 && cp <= 0xDFFF);
		if (ok)
		{
			o.append(s, i, len);
			i += len;
		}
		else
		{
			o += "\xEF\xBF\xBD";
			++i;
		}
	}
	return o + "\"";
}
std::string both(const std::string &en, const std::string &zh) { return "{\"en\":" + json_str(en) + ",\"zh\":" + json_str(zh) + "}"; }
std::string fail_json(const std::string &why) { return "{\"ok\":false,\"error\":" + json_str(why.empty() ? std::string("unknown error") : why) + "}\n"; }

// ---------------------------------------------------------------- the pack's lang files
void put_utf8(std::string &o, uint32_t c)
{
	if (c < 0x80)
		o += char(c);
	else if (c < 0x800)
	{
		o += char(0xC0 | (c >> 6));
		o += char(0x80 | (c & 63));
	}
	else if (c < 0x10000)
	{
		o += char(0xE0 | (c >> 12));
		o += char(0x80 | ((c >> 6) & 63));
		o += char(0x80 | (c & 63));
	}
	else
	{
		o += char(0xF0 | (c >> 18));
		o += char(0x80 | ((c >> 12) & 63));
		o += char(0x80 | ((c >> 6) & 63));
		o += char(0x80 | (c & 63));
	}
}
bool valid_utf8(const std::string &s)
{
	return s.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0) > 0;
}
// A lang file is UTF-8 as Minecraft reads it; one saved in the system's old code page by a
// translator's editor (GBK for Chinese) is read in that one rather than shown as U+FFFD.
std::string as_utf8(const std::string &s, UINT fallback_cp)
{
	if (s.size() > (size_t(64) << 20) || valid_utf8(s))
		return s;
	const int n = MultiByteToWideChar(fallback_cp, 0, s.data(), int(s.size()), nullptr, 0);
	if (n <= 0)
		return s;
	std::wstring w(size_t(n), L'\0');
	MultiByteToWideChar(fallback_cp, 0, s.data(), int(s.size()), w.data(), n);
	return narrow(w);
}
// Minecraft's formatting codes (§ and the letter after it: colours, bold) are not text
std::string strip_formatting(const std::string &s)
{
	std::string o;
	o.reserve(s.size());
	for (size_t i = 0; i < s.size();)
	{
		if (i + 1 < s.size() && uint8_t(s[i]) == 0xC2 && uint8_t(s[i + 1]) == 0xA7)
		{
			i += 2;
			// the code: one character (its UTF-8 bytes)
			if (i < s.size())
			{
				++i;
				while (i < s.size() && (uint8_t(s[i]) & 0xC0) == 0x80)
					++i;
			}
			continue;
		}
		o += s[i++];
	}
	return trim(o);
}
// a key or value of a .properties line with its escapes undone (\uXXXX, \t \n \r \f, \x for x)
std::string unescape(const std::string &s)
{
	std::string o;
	o.reserve(s.size());
	for (size_t i = 0; i < s.size(); ++i)
	{
		if (s[i] != '\\' || i + 1 >= s.size())
		{
			o += s[i];
			continue;
		}
		const char c = s[++i];
		if (c == 'u')
		{
			const auto hex4 = [&](size_t at, uint32_t &v) {
				if (at + 4 > s.size())
					return false;
				v = 0;
				for (size_t k = at; k < at + 4; ++k)
				{
					const char h = s[k];
					v <<= 4;
					if (h >= '0' && h <= '9') v |= uint32_t(h - '0');
					else if (h >= 'a' && h <= 'f') v |= uint32_t(h - 'a' + 10);
					else if (h >= 'A' && h <= 'F') v |= uint32_t(h - 'A' + 10);
					else return false;
				}
				return true;
			};
			uint32_t v = 0, lo = 0;
			if (!hex4(i + 1, v))
			{
				o += 'u';
				continue;
			}
			i += 4;
			if (v >= 0xD800 && v <= 0xDBFF && i + 2 < s.size() && s[i + 1] == '\\' && s[i + 2] == 'u' && hex4(i + 3, lo) && lo >= 0xDC00 && lo <= 0xDFFF)
			{
				v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
				i += 6;
			}
			else if (v >= 0xD800 && v <= 0xDFFF)
				v = 0xFFFD;
			put_utf8(o, v);
		}
		else if (c == 't') o += '\t';
		else if (c == 'n') o += '\n';
		else if (c == 'r') o += '\r';
		else if (c == 'f') o += '\f';
		else o += c;
	}
	return o;
}
// A lang file read as Java reads .properties: # and ! comment lines, a line continued by an odd
// number of backslashes at its end, the key up to the first unescaped '=', ':' or blank. The last
// line for a key wins.
std::map<std::string, std::string> parse_lang(const std::string &text)
{
	std::map<std::string, std::string> out;
	const std::vector<std::string> lines = split_lines(text);
	const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\f'; };
	const auto continued = [](const std::string &l) {
		size_t n = 0;
		for (size_t k = l.size(); k-- > 0 && l[k] == '\\';)
			++n;
		return (n & 1) != 0;
	};
	for (size_t i = 0; i < lines.size(); ++i)
	{
		size_t a = 0;
		const std::string &first = lines[i];
		while (a < first.size() && blank(first[a]))
			++a;
		if (a >= first.size() || first[a] == '#' || first[a] == '!')
			continue;
		std::string l = first.substr(a);
		while (continued(l) && i + 1 < lines.size() && l.size() < (size_t(1) << 20))
		{
			l.pop_back();
			const std::string &next = lines[++i];
			size_t b = 0;
			while (b < next.size() && blank(next[b]))
				++b;
			l += next.substr(b);
		}
		size_t k = 0;
		while (k < l.size() && l[k] != '=' && l[k] != ':' && !blank(l[k]))
			k += l[k] == '\\' ? 2 : 1;
		k = std::min(k, l.size());
		size_t v = k;
		while (v < l.size() && blank(l[v]))
			++v;
		if (v < l.size() && (l[v] == '=' || l[v] == ':'))
			++v;
		while (v < l.size() && blank(l[v]))
			++v;
		const std::string key = unescape(l.substr(0, k));
		if (!key.empty())
			out[key] = strip_formatting(unescape(l.substr(v)));
	}
	return out;
}

// ---------------------------------------------------------------- the pack
struct LangFiles
{
	std::map<std::string, std::string> en, zh;
	std::string get_en(const std::string &k) const
	{
		const auto it = en.find(k);
		return it != en.end() ? it->second : std::string();
	}
	std::string get_zh(const std::string &k) const
	{
		const auto it = zh.find(k);
		return it != zh.end() ? it->second : std::string();
	}
	std::string label(const std::string &k) const { return both(get_en(k), get_zh(k)); }
};

// The graphics driver the add-on gives a pack (NVIDIA's, OpenGL 4.6 compatibility): the standard
// defines shaders.properties is read with, as the game reads it
GlCaps game_caps()
{
	GlCaps c;
	c.major = 4;
	c.minor = 6;
	c.compatibility = c.compute = c.ssbo = c.images = c.geometry = c.tessellation = c.dx_interop = true;
	c.vendor = "NVIDIA Corporation";
	c.renderer = "NVIDIA GeForce RTX";
	c.version = "4.6.0 NVIDIA";
	c.glsl = "4.60 NVIDIA";
	c.max_draw_buffers = c.max_color_attachments = 8;
	c.max_texture_size = 32768;
	c.max_image_units = 8;
	c.max_ssbo_bindings = 16;
	return c;
}

// the macros shaders.properties is preprocessed with: the standard defines and the options as set
// (as ShaderPack's own, which is private)
Preprocessor macros_for(const ShaderPack &pack, const OptionValues &vals)
{
	Preprocessor pp;
	for (const std::string &d : pack.standard_defines())
	{
		const std::vector<std::string> w = words(d);
		if (w.size() >= 2)
			pp.define(w[1], w.size() >= 3 ? w[2] : "");
	}
	for (const auto &kv : vals)
	{
		const auto it = pack.options.find(kv.first);
		if (it == pack.options.end())
			continue;
		if (it->second.kind == OptionDef::Switch)
		{
			if (kv.second == "true")
				pp.define(kv.first, "");
		}
		else
			pp.define(kv.first, kv.second);
	}
	return pp;
}

// What profile `p` sets, the profiles it names put in where they are named (as ShaderPack applies a
// profile: each once, none deeper than 16): !OPT false, OPT:value or OPT=value, OPT true.
void profile_values(const std::map<std::string, std::string> &profiles, const std::string &p, std::set<std::string> &seen, OptionValues &out, int depth = 0)
{
	if (depth > 16 || !seen.insert(p).second)
		return;
	const auto it = profiles.find(p);
	if (it == profiles.end())
		return;
	for (const std::string &w : words(it->second))
	{
		if (starts_with(w, "profile."))
			profile_values(profiles, w.substr(8), seen, out, depth + 1);
		else if (w[0] == '!')
			out[w.substr(1)] = "false";
		else
		{
			const size_t c = w.find_first_of(":=");
			if (c != std::string::npos)
				out[w.substr(0, c)] = w.substr(c + 1);
			else
				out[w] = "true";
		}
	}
}

struct Request
{
	std::string path, profile;
	bool has_profile = false;
};

std::string pack_info(const Request &rq, std::string &err)
{
	auto pack = std::make_unique<ShaderPack>();
	std::string path = rq.path;
	while (path.size() > 3 && (path.back() == '\\' || path.back() == '/'))
		path.pop_back();
	pack->name = path.substr(path.find_last_of("/\\") + 1);
	if (!pack->src.open(path, err))
		return "";
	// The options and profiles exactly as the add-on finds them: ShaderPack::load_opened reads them
	// first, then stops at a profile the pack does not have, before anything is compiled or checked.
	{
		std::string stop;
		pack->load_opened(game_caps(), {}, std::string("\x01n3d_packinfo: options only"), stop);
	}
	OptionValues values;
	for (const std::string &n : pack->option_order)
		values[n] = pack->options[n].def;

	// shaders.properties: the profiles in its order (their words from the first pass, with the
	// defaults, as the add-on reads them)
	std::string props_text;
	const bool has_props = pack->src.read_text("shaders.properties", props_text);
	Properties props;
	std::vector<std::string> profile_order;
	std::map<std::string, std::string> profiles = pack->profiles;
	if (has_props)
	{
		std::string e;
		if (!props.parse(props_text, macros_for(*pack, values), e))
		{
			err = "shaders.properties: " + e;
			return "";
		}
		std::set<std::string> seen;
		for (const PropLine &p : props.lines)
			if (starts_with(p.key, "profile.") && p.key.size() > 8)
			{
				const std::string n = p.key.substr(8);
				if (seen.insert(n).second)
					profile_order.push_back(n);
				if (!pack->profiles.count(n))
					profiles[n] = p.value;
			}
	}
	for (const auto &kv : profiles)
		if (std::find(profile_order.begin(), profile_order.end(), kv.first) == profile_order.end())
			profile_order.push_back(kv.first);
	if (rq.has_profile)
	{
		if (!profiles.count(rq.profile))
		{
			err = "the pack has no profile \"" + rq.profile + "\"";
			return "";
		}
		std::set<std::string> seen;
		OptionValues set;
		profile_values(profiles, rq.profile, seen, set);
		for (const auto &kv : set)
			values[kv.first] = kv.second;
		// the screens as the pack lays them out with these values
		std::string e;
		if (has_props && !props.parse(props_text, macros_for(*pack, values), e))
		{
			err = "shaders.properties: " + e;
			return "";
		}
	}
	// the profile these values are (OptiFine's way: the first whose every option, of those the pack
	// has, is at the profile's value)
	std::string default_profile;
	bool has_default_profile = false;
	for (const std::string &p : profile_order)
	{
		std::set<std::string> seen;
		OptionValues set;
		profile_values(profiles, p, seen, set);
		bool match = true;
		for (const auto &kv : set)
		{
			if (!pack->options.count(kv.first))
				continue;
			const auto v = values.find(kv.first);
			match = match && v != values.end() && v->second == kv.second;
		}
		if (match)
		{
			default_profile = p;
			has_default_profile = true;
			break;
		}
	}

	// the screens: "screen" (main) and "screen.NAME", not their ".columns"; later lines win, each
	// keeps the place of its first
	std::vector<std::pair<std::string, std::string>> screens;
	for (const PropLine &p : props.lines)
	{
		std::string n;
		if (p.key == "screen")
			n = "main";
		else if (starts_with(p.key, "screen.") && p.key.size() > 7 && p.key.find('.', 7) == std::string::npos && p.key != "screen.columns")
			n = p.key.substr(7);
		else
			continue;
		bool found = false;
		for (auto &s : screens)
			if (s.first == n)
			{
				s.second = p.value;
				found = true;
			}
		if (!found)
			screens.push_back({ n, p.value });
	}
	const std::string *sliders = props.get("sliders");

	// the names the pack gives (lang/en_us.lang, lang/zh_cn.lang beside its programs)
	LangFiles lang;
	{
		std::string t;
		if (pack->src.read_text("lang/en_us.lang", t))
			lang.en = parse_lang(as_utf8(t, 1252));
		if (pack->src.read_text("lang/zh_cn.lang", t))
			lang.zh = parse_lang(as_utf8(t, 936));
	}
	// value.NAME.VALUE labels, by option
	std::map<std::string, std::map<std::string, std::pair<std::string, std::string>>> value_labels;
	for (int which = 0; which < 2; ++which)
		for (const auto &kv : which == 0 ? lang.en : lang.zh)
		{
			if (!starts_with(kv.first, "value."))
				continue;
			const size_t dot = kv.first.find('.', 6);
			if (dot == std::string::npos || dot == 6 || dot + 1 >= kv.first.size())
				continue;
			const std::string opt = kv.first.substr(6, dot - 6);
			if (!pack->options.count(opt))
				continue;
			auto &l = value_labels[opt][kv.first.substr(dot + 1)];
			(which == 0 ? l.first : l.second) = kv.second;
		}

	// ---- the JSON
	std::string o = "{\"ok\":true,\"error\":null,\"pack\":" + json_str(pack->name) + ",\"profiles\":[";
	for (size_t i = 0; i < profile_order.size(); ++i)
		o += std::string(i ? "," : "") + "{\"name\":" + json_str(profile_order[i]) + ",\"label\":" + lang.label("profile." + profile_order[i]) + "}";
	o += "],\"default_profile\":" + (has_default_profile ? json_str(default_profile) : std::string("null")) + ",\n\"screens\":{";
	for (size_t i = 0; i < screens.size(); ++i)
	{
		o += std::string(i ? ",\n" : "\n") + json_str(screens[i].first) + ":[";
		const std::vector<std::string> w = words(screens[i].second);
		for (size_t k = 0; k < w.size(); ++k)
			o += std::string(k ? "," : "") + json_str(w[k]);
		o += "]";
	}
	o += "},\n\"screen_labels\":{";
	for (size_t i = 0; i < screens.size(); ++i)
		o += std::string(i ? "," : "") + json_str(screens[i].first) + ":" + (screens[i].first == "main" ? both("", "") : lang.label("screen." + screens[i].first));
	o += "},\n\"sliders\":[";
	if (sliders != nullptr)
	{
		const std::vector<std::string> w = words(*sliders);
		for (size_t k = 0; k < w.size(); ++k)
			o += std::string(k ? "," : "") + json_str(w[k]);
	}
	o += "],\n\"options\":[";
	bool first = true;
	for (const std::string &n : pack->option_order)
	{
		const OptionDef &d = pack->options[n];
		const bool toggle = d.kind == OptionDef::Switch;
		o += first ? "\n" : ",\n";
		first = false;
		o += "{\"name\":" + json_str(n) + ",\"kind\":\"" + (toggle ? "toggle" : "value") + "\",\"default\":" + json_str(values[n]) + ",\"values\":[";
		const std::vector<std::string> vals = toggle ? std::vector<std::string>{ "false", "true" } : d.allowed;
		for (size_t k = 0; k < vals.size(); ++k)
			o += std::string(k ? "," : "") + json_str(vals[k]);
		o += "],\"label\":" + lang.label("option." + n) + ",\"comment\":" + lang.label("option." + n + ".comment") + ",\"value_labels\":{";
		const auto vl = value_labels.find(n);
		if (vl != value_labels.end())
		{
			bool f2 = true;
			for (const auto &kv : vl->second)
			{
				o += std::string(f2 ? "" : ",") + json_str(kv.first) + ":" + both(kv.second.first, kv.second.second);
				f2 = false;
			}
		}
		o += "}}";
	}
	o += "\n]}\n";
	return o;
}

// ---------------------------------------------------------------- running it safely
std::atomic<bool> g_written{ false };
void write_out(const std::string &s)
{
	if (g_written.exchange(true))
		return;
	fwrite(s.data(), 1, s.size(), stdout);
	fflush(stdout);
}
// whatever goes wrong in a pack no one has checked, the caller gets JSON saying so
LONG WINAPI on_crash(EXCEPTION_POINTERS *e)
{
	char b[160];
	snprintf(b, sizeof b, "{\"ok\":false,\"error\":\"the pack could not be read (exception 0x%08lX)\"}\n", e && e->ExceptionRecord ? e->ExceptionRecord->ExceptionCode : 0ul);
	write_out(b);
	TerminateProcess(GetCurrentProcess(), 1);
	return EXCEPTION_EXECUTE_HANDLER;
}

struct Job
{
	Request rq;
	std::string out;
	bool ok = false;
};
DWORD WINAPI work(void *p)
{
	Job &j = *static_cast<Job *>(p);
	try
	{
		std::string err;
		j.out = pack_info(j.rq, err);
		j.ok = !j.out.empty();
		if (!j.ok)
			j.out = fail_json(err);
	}
	catch (const std::bad_alloc &)
	{
		j.out = fail_json("the pack could not be read: out of memory");
	}
	catch (const std::exception &e)
	{
		j.out = fail_json(std::string("the pack could not be read: ") + e.what());
	}
	catch (...)
	{
		j.out = fail_json("the pack could not be read");
	}
	return 0;
}
} // namespace

int main()
{
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	SetUnhandledExceptionFilter(on_crash);
	_setmode(_fileno(stdout), _O_BINARY); // (UTF-8 bytes as they are, "\n" not made "\r\n")
	// the arguments as Windows has them (a pack's name in Chinese, a § in it)
	int argc = 0;
	LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	auto job = std::make_unique<Job>();
	bool usage = argv == nullptr || argc < 2;
	for (int i = 1; !usage && i < argc; ++i)
	{
		const std::string a = narrow(argv[i]);
		if (a == "--profile")
		{
			if (i + 1 >= argc)
				usage = true;
			else
			{
				job->rq.profile = narrow(argv[++i]);
				job->rq.has_profile = true;
			}
		}
		else if (job->rq.path.empty())
			job->rq.path = a;
		else
			usage = true;
	}
	if (usage || job->rq.path.empty())
	{
		write_out(fail_json("usage: n3d_packinfo <pack.zip or pack folder> [--profile NAME]"));
		return 1;
	}
	// on a thread of its own: a deep stack for the readers, and a limit on the time a pack may take
	HANDLE t = CreateThread(nullptr, size_t(64) << 20, work, job.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
	if (t == nullptr)
		work(job.get());
	else if (WaitForSingleObject(t, 30000) != WAIT_OBJECT_0)
	{
		write_out(fail_json("the pack took more than 30 s to read"));
		TerminateProcess(GetCurrentProcess(), 1);
	}
	write_out(job->out);
	return job->ok ? 0 : 1;
}
