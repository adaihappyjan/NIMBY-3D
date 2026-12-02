// Writes what the add-on's settings are, as JSON, for the Nimby3D manager (manager/): every setting
// of nimby3d.ini with its kind, range, default, the panel's pages it is on, its flags, its name and
// explanation in both languages and, for a choice, the values its choices write. Read from the
// add-on's own table (src/settings.h) and the panel's page names (src/panel.h), so the manager
// never keeps a copy of them. build.py runs it to make build/settings_schema.json.
//
//   dump_settings [out.json]       (no file: the JSON on stdout)
//
// {"version":1,
//  "pages":[{"id":<page bit>,"name":{"en","zh"}}],
//  "settings":[{"key","kind":"toggle"|"slider"|"choice"|"date"|"zone"|"pick","default","min","max","step",
//               "pages":[<page bit>...],"flags":["restart","percent","metres","degrees","times","station","height","nofile"],
//               "name":{"en","zh"},"hint":{"en","zh"},
//               "choices":[{"value","label":{"en","zh"}}]   (a choice only)}]}
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include <fcntl.h>
#include <io.h>

#include <charconv>
#include <cstdio>
#include <string>

#include "../src/panel.h"

using namespace n3d;

namespace
{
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
// a number as JSON: the shortest text that reads back as the same double
std::string json_num(double x)
{
	if (!(x == x) || x > 1e300 || x < -1e300)
		return "0";
	char b[64];
	const std::to_chars_result r = std::to_chars(b, b + sizeof b, x);
	return r.ec == std::errc() ? std::string(b, r.ptr) : std::string("0");
}
std::string both(const char *en, const char *zh)
{
	return "{\"en\":" + json_str(en ? en : "") + ",\"zh\":" + json_str(zh ? zh : "") + "}";
}
std::string both(const std::string &en, const std::string &zh) { return both(en.c_str(), zh.c_str()); }

const char *kind_name(SetKind k)
{
	switch (k)
	{
	case SetKind::toggle: return "toggle";
	case SetKind::slider: return "slider";
	case SetKind::choice: return "choice";
	case SetKind::date: return "date";
	case SetKind::zone: return "zone";
	case SetKind::pick: return "pick";
	}
	return "toggle";
}

std::string schema()
{
	std::string o = "{\"version\":1,\"pages\":[";
	// the panel's pages with settings on them: the tab names (the last tab, the keys, has none)
	for (int p = 0; p < kPanelPages - 1; ++p)
	{
		o += p ? "," : "";
		o += "{\"id\":" + std::to_string(1 << p) + ",\"name\":" + both(panel_text(kTxPage0 + p, Lang::en), panel_text(kTxPage0 + p, Lang::zh)) + "}";
	}
	o += "],\"settings\":[";
	static const char *const flag_names[8] = { "restart", "percent", "metres", "degrees", "times", "station", "height", "nofile" };
	bool first = true;
	for (const SettingDef &d : setting_defs())
	{
		o += first ? "\n" : ",\n";
		first = false;
		o += "{\"key\":" + json_str(d.key) + ",\"kind\":\"" + kind_name(d.kind) + "\",\"default\":" + json_num(d.def) + ",\"min\":" + json_num(d.lo) + ",\"max\":" + json_num(d.hi) +
			",\"step\":" + json_num(d.step) + ",\"pages\":[";
		bool any = false;
		for (int b = 0; b < 8; ++b)
			if (d.pages & (1u << b))
			{
				o += (any ? "," : "") + std::to_string(1 << b);
				any = true;
			}
		o += "],\"flags\":[";
		any = false;
		for (int b = 0; b < 8; ++b)
			if (d.flags & (1u << b))
			{
				o += std::string(any ? "," : "") + "\"" + flag_names[b] + "\"";
				any = true;
			}
		o += "],\"name\":" + both(d.name[0], d.name[1]) + ",\"hint\":" + both(d.hint[0], d.hint[1]);
		if (d.kind == SetKind::choice)
		{
			o += ",\"choices\":[";
			const int n = choice_count(d);
			for (int k = 0; k < n && k < int(sizeof(d.values) / sizeof(d.values[0])); ++k)
				o += std::string(k ? "," : "") + "{\"value\":" + json_num(d.values[k]) + ",\"label\":" + both(choice_label(d, Lang::en, k), choice_label(d, Lang::zh, k)) + "}";
			o += "]";
		}
		o += "}";
	}
	o += "\n]}\n";
	return o;
}
} // namespace

int main()
{
	// the output's path as Windows has it (a folder with non-ASCII letters in its name)
	int argc = 0;
	LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	const std::string text = schema();
	if (argv == nullptr || argc < 2)
	{
		_setmode(_fileno(stdout), _O_BINARY); // (UTF-8 bytes as they are, "\n" not made "\r\n")
		fwrite(text.data(), 1, text.size(), stdout);
		return 0;
	}
	const std::wstring out = argv[1];
	const std::wstring tmp = out + L".tmp";
	FILE *f = _wfopen(tmp.c_str(), L"wb");
	if (f == nullptr)
	{
		fprintf(stderr, "dump_settings: cannot write %ls\n", tmp.c_str());
		return 1;
	}
	const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
	if (fclose(f) != 0 || !ok || !MoveFileExW(tmp.c_str(), out.c_str(), MOVEFILE_REPLACE_EXISTING))
	{
		DeleteFileW(tmp.c_str());
		fprintf(stderr, "dump_settings: cannot write %ls\n", out.c_str());
		return 1;
	}
	printf("dump_settings: %zu settings written to %ls\n", setting_defs().size(), out.c_str());
	LocalFree(argv);
	return 0;
}
