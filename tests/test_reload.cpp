// Offline test of reading the mods again while the game runs (src/stock_reload.h, src/stock_files.h),
// of what that needs of the lists and the unit hashes (RollingStock::fingerprint, UnitBook::restock),
// and of the health lines the manager reads out of the log (src/health.h). No game, no graphics card:
// the mods are folders made here, under the folder given, and the card's buffers are counted numbers.
// Usage: test_reload [<a folder to make the mods in>]
#include "../src/car_identity.h"
#include "../src/health.h"
#include "../src/rollingstock.h"
#include "../src/stock_files.h"
#include "../src/stock_reload.h"
#include "../src/vehicle_models.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace n3d;
namespace fs = std::filesystem;

static int failures = 0;
static void check(bool ok, const char *what)
{
	printf("  %s: %s\n", ok ? "PASS" : "FAIL", what);
	failures += ok ? 0 : 1;
}
static double now()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---- a health line read back, by the grammar health.h states (as the manager reads it)
struct Parsed
{
	bool ok = false;
	std::string name;
	std::vector<std::pair<std::string, std::string>> keys;
	const std::string *get(const char *k) const
	{
		for (const auto &kv : keys)
			if (kv.first == k)
				return &kv.second;
		return nullptr;
	}
};
static bool lower_word(const std::string &s)
{
	if (s.empty())
		return false;
	for (char c : s)
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
			return false;
	return true;
}
static Parsed parse(const std::string &line)
{
	Parsed p;
	const std::string head = "health: ";
	if (line.compare(0, head.size(), head) != 0 || line.find('\n') != std::string::npos || line.find('\r') != std::string::npos)
		return p;
	size_t at = head.size();
	size_t end = line.find(' ', at);
	p.name = line.substr(at, end == std::string::npos ? std::string::npos : end - at);
	if (!lower_word(p.name))
		return p;
	at = end == std::string::npos ? line.size() : end;
	while (at < line.size())
	{
		if (line[at] != ' ')
			return p;
		++at;
		const size_t eq = line.find('=', at);
		if (eq == std::string::npos)
			return p;
		const std::string key = line.substr(at, eq - at);
		if (!lower_word(key))
			return p;
		at = eq + 1;
		std::string value;
		if (at < line.size() && line[at] == '"')
		{
			++at;
			bool closed = false;
			while (at < line.size())
			{
				const char c = line[at++];
				if (c == '\\')
				{
					if (at >= line.size() || (line[at] != '\\' && line[at] != '"'))
						return p;
					value += line[at++];
				}
				else if (c == '"')
				{
					closed = true;
					break;
				}
				else
					value += c;
			}
			if (!closed)
				return p;
		}
		else
		{
			const size_t sp = line.find(' ', at);
			value = line.substr(at, sp == std::string::npos ? std::string::npos : sp - at);
			if (!health_token(value))
				return p;
			at = sp == std::string::npos ? line.size() : sp;
		}
		p.keys.push_back({ key, value });
	}
	p.ok = true;
	return p;
}

// ---- a GOV2 file of one material and two parts (as tests/test_vehicles.cpp makes it); `nose`: how
// far its first triangle reaches, so that two files differ; `paint`: its material's name, so that
// they differ in size too
struct GovWriter
{
	std::vector<uint8_t> b;
	void u32(uint32_t v) { for (int k = 0; k < 4; ++k) b.push_back(uint8_t(v >> (8 * k))); }
	void f32(float f) { uint32_t v; memcpy(&v, &f, 4); u32(v); }
	void text(const char *s) { u32(uint32_t(strlen(s))); b.insert(b.end(), s, s + strlen(s)); }
};
static std::vector<uint8_t> small_gov(float nose = 1.f, const char *paint = "paint")
{
	GovWriter w;
	w.u32(0x32564f47u); // GOV2
	w.u32(1); w.u32(2);
	w.text(paint); w.f32(0.2f); w.f32(0.5f); w.f32(0.1f); w.f32(1.f); w.f32(0.75f); w.f32(0.5f);
	w.f32(0.f); w.f32(0.f); w.f32(0.f); w.u32(0); w.u32(0);
	w.text("root"); w.u32(0xffffffffu); w.f32(0); w.f32(0); w.f32(0);
	w.text("vehicle_root"); w.u32(0); for (int k = 0; k < 3; ++k) w.f32(0); w.f32(0); w.f32(0); w.f32(0); for (int k = 0; k < 3; ++k) w.f32(0); w.f32(0);
	w.u32(1); w.u32(0); w.u32(3); w.u32(3);
	for (int v = 0; v < 3; ++v) { w.f32(nose + v); w.f32(0.5f); w.f32(0); w.f32(0); w.f32(1); w.f32(0); w.f32(0); w.f32(0); }
	w.u32(0); w.u32(1); w.u32(2);
	w.text("door"); w.u32(0); w.f32(0); w.f32(1.0f); w.f32(1.5f);
	w.text("door_leaf"); w.u32(2); w.f32(1.f); w.f32(0); w.f32(0); w.f32(0.6f); w.f32(1.6f); w.f32(0.7f); for (int k = 0; k < 3; ++k) w.f32(0); w.f32(0);
	w.u32(1); w.u32(0); w.u32(3); w.u32(3);
	for (int v = 0; v < 3; ++v) { w.f32(0); w.f32(float(v)); w.f32(0); w.f32(0); w.f32(0); w.f32(1); w.f32(0); w.f32(0); }
	w.u32(0); w.u32(1); w.u32(2);
	return w.b;
}
static std::string sum_of(const std::vector<uint8_t> &b) { return sha256_hex(b.data(), b.size()); }

// ---- a pack in memory: its files by name. `reads` counts the files asked for.
struct MemPack
{
	std::map<std::string, std::vector<uint8_t>> files;
	// a manifest for `mod` naming each of `units` (unit, file, the hash it names)
	void manifest(const std::string &mod, const std::vector<std::array<std::string, 3>> &units)
	{
		std::string m = "{\"schema\": 2, \"native_format\": \"GOV2\", \"source_workshop_id\": \"" + mod + "\", \"models\": [";
		for (size_t i = 0; i < units.size(); ++i)
			m += std::string(i ? ", " : "") + "{\"unit_id\": \"" + units[i][0] + "\", \"length_m\": 20, \"width_m\": 3.0, \"variants\": [{\"lod\": 0, \"native_mesh\": \"" + units[i][1] +
				"\", \"native_sha256\": \"" + units[i][2] + "\"}]}";
		m += "]}";
		files["manifest.json"] = std::vector<uint8_t>(m.begin(), m.end());
	}
};
static int g_reads = 0;
static PackSource source_of(const std::string &mod, const MemPack &pack, uint64_t sig)
{
	PackSource s;
	s.mod = mod;
	s.sig = sig;
	s.read = [&pack](const std::string &name, std::vector<uint8_t> &out) {
		++g_reads;
		const auto it = pack.files.find(name);
		if (it == pack.files.end())
			return false;
		out = it->second;
		return true;
	};
	return s;
}
static bool has_issue(const PacksRead &r, const char *code, const char *unit = nullptr)
{
	for (const VehicleIssue &i : r.issues)
		if (strcmp(i.code, code) == 0 && (unit == nullptr || i.unit == unit))
			return true;
	return false;
}
static std::string table_text(const std::vector<ModelPtr> &models)
{
	std::string s;
	for (const ModelPtr &m : models)
		s += m->mod + "/" + m->unit + ":" + m->made_of + "\n";
	return s;
}

// ---- files on the disk
static void write_file(const fs::path &p, const std::string &text)
{
	fs::create_directories(p.parent_path());
	FILE *f = _wfopen(p.c_str(), L"wb");
	if (f != nullptr)
	{
		fwrite(text.data(), 1, text.size(), f);
		fclose(f);
	}
}
static void write_file(const fs::path &p, const std::vector<uint8_t> &bytes)
{
	write_file(p, std::string(bytes.begin(), bytes.end()));
}
static PackSource source_on_disk(const std::string &mod, const std::wstring &folder, uint64_t sig)
{
	PackSource s;
	s.mod = mod;
	s.sig = sig;
	s.read = [folder](const std::string &name, std::vector<uint8_t> &out) {
		out.clear();
		FILE *f = _wfopen((folder + std::wstring(name.begin(), name.end())).c_str(), L"rb");
		if (f == nullptr)
			return false;
		uint8_t buf[4096];
		size_t n;
		while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
			out.insert(out.end(), buf, buf + n);
		fclose(f);
		return true;
	};
	return s;
}
static const ModSeen *seen_of(const StockSeen &s, const char *mod)
{
	for (const ModSeen &m : s.mods)
		if (m.mod == mod)
			return &m;
	return nullptr;
}
static bool in(const std::vector<std::string> &v, const char *name)
{
	return std::find(v.begin(), v.end(), name) != v.end();
}

int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);

	printf("health lines\n");
	{
		check(HealthLine("stock").word("state", "ready").num("gen", 2).tenths("card_mb", 12.34).str() == "health: stock state=ready gen=2 card_mb=12.3",
			"a line: its name, then key=value with a blank between");
		check(HealthLine("x").tenths("a", 0.05).tenths("b", 768.0).tenths("c", -1.26).tenths("d", 0).str() == "health: x a=0.1 b=768.0 c=-1.3 d=0.0", "a number with one decimal, a point whatever the locale");
		check(HealthLine("addon").text("version", "0.1.1").str() == "health: addon version=\"0.1.1\"", "a string is always in quotes");
		check(HealthLine("x").word("why", "two words").word("code", "hash_mismatch").str() == "health: x why=\"two words\" code=hash_mismatch", "a word that is no bare token is quoted");
		check(HealthLine("x").text_if("unit", "").num("n", 3).str() == "health: x n=3", "a key with nothing to say is left out");
		check(health_quoted("a\\b \"c\"") == "a\\\\b \\\"c\\\"", "a backslash and a quote are escaped");
		check(health_quoted("one\r\ntwo\tthree\x7f" "four") == "one  two three four", "no line break in a value: control characters are blanks");
		check(health_quoted("caf\xC3\xA9 \xE5\x88\x97\xE8\xBD\xA6 \xF0\x9F\x9A\x86") == "caf\xC3\xA9 \xE5\x88\x97\xE8\xBD\xA6 \xF0\x9F\x9A\x86", "UTF-8 is written as it is");
		check(health_quoted("bad \xFF\xC3 \xE5\x88 \xC0\xAF \xED\xA0\x80 end") == "bad ?? ?? ?? ??? end", "a byte that is no UTF-8 is a question mark");
		{
			// cut at a character, never in the middle of one
			std::string longs;
			for (int k = 0; k < 200; ++k)
				longs += "\xE5\x88\x97";
			const std::string q = health_quoted(longs);
			check(q.size() == 240 + 3 && q.compare(q.size() - 3, 3, "...") == 0 && q.compare(237, 3, "\xE5\x88\x97") == 0, "a long string is cut at a character, with ... at its end");
		}
		// every line reads back by the grammar, whatever the values hold
		const std::string nasty[] = { "", "plain", "My Train Pack", "a\"b\\c", "\\", "\"", "x=y z=\"w\"", "line\nbreak", std::string("nul\0in", 6), "\xE5\x88\x97\xE8\xBD\xA6", "\xFF\xFE", "tab\there",
			"C:\\mods\\my pack\\nimby3d\\car.gov", "ends with a backslash\\" };
		bool all = true;
		for (const std::string &v : nasty)
		{
			const std::string line = HealthLine("issue").num("gen", 3).word("kind", "model").word("code", "hash_mismatch").text("mod", v).text_if("unit", v).text("file", v).text("detail", "not used (" + v + ")").str();
			const Parsed p = parse(line);
			all = all && p.ok && p.name == "issue" && p.get("gen") != nullptr && *p.get("gen") == "3" && p.get("mod") != nullptr && p.get("detail") != nullptr &&
				(v.empty() ? p.get("unit") == nullptr : p.get("unit") != nullptr) && p.get("mod")->find('\n') == std::string::npos;
			// (what is clean comes back as it went in)
			if (v == "My Train Pack" || v == "a\"b\\c" || v == "\\" || v == "\"" || v == "x=y z=\"w\"" || v == "\xE5\x88\x97\xE8\xBD\xA6" || v == "C:\\mods\\my pack\\nimby3d\\car.gov" || v == "ends with a backslash\\")
				all = all && *p.get("mod") == v && *p.get("file") == v;
		}
		check(all, "an issue's line reads back by the grammar whatever a mod, a unit or a file is called");
		check(!parse("health: Bad state=ready").ok && !parse("health: stock State=ready").ok && !parse("health: stock state=\"open").ok && parse("health: view state=open opened=2").ok,
			"(the reader here holds lines to the grammar)");
	}

	printf("what is watched, and what changed\n");
	{
		StockSeen a;
		a.mods.push_back({ "", 0, true, 1000, 11, false, 0 });
		a.mods.push_back({ "2388066983", 1, true, 500, 22, true, 33 });
		a.mods.push_back({ "my pack", 2, true, 80, 44, true, 55 });
		a.other_sig = 0;
		StockSeen b = a;
		check(a.all() == b.all() && !diff_seen(a, b).any(), "two looks at the same files: the same number, nothing changed");
		b.mods[1].pack_sig = 34;
		SeenDiff d = diff_seen(a, b);
		check(a.all() != b.all() && d.packs == std::vector<std::string>{ "2388066983" } && d.lists.empty() && d.added.empty() && d.removed.empty() && !d.other,
			"a file of a nimby3d folder changed: that mod's models, nothing else");
		check(d.text() == "the models (nimby3d folder) of 2388066983 changed", "... in words, for the log");
		b = a;
		b.mods[2].list_sig = 45;
		b.mods[0].pack_sig = 7;
		b.mods[0].manifest = true;
		d = diff_seen(a, b);
		check(d.lists == std::vector<std::string>{ "my pack" } && d.packs == std::vector<std::string>{ "game" }, "a list edited, and a pack for the game's own trains put in: each by its mod (the game's as \"game\")");
		b = a;
		b.mods.erase(b.mods.begin() + 1);
		b.mods.push_back({ "new mod", 2, true, 10, 66, false, 0 });
		b.other_sig = 9;
		d = diff_seen(a, b);
		check(a.all() != b.all() && d.added == std::vector<std::string>{ "new mod" } && d.removed == std::vector<std::string>{ "2388066983" } && d.other && d.lists.empty() && d.packs.empty(),
			"a mod unsubscribed, a local one made, nimby3d_vehicles.txt written: appeared, vanished, and the other file");
		// a Workshop item and a local folder of one name are two places
		b = a;
		b.mods[2].mod = "2388066983";
		check(diff_seen(a, b).added.size() == 1 && diff_seen(a, b).removed.size() == 1, "a local folder renamed is one mod gone and one come");
		StockSeen c = a;
		std::swap(c.mods[1], c.mods[2]);
		check(c.all() != a.all(), "the order the mods are read in is part of what is seen (the first of a name wins)");
	}

	printf("when to read again\n");
	{
		ReloadTimer t;
		t.read_done(10000, 111);
		check(!t.look(12000, 111) && !t.look(14000, 111) && t.wait() == kReloadPollMs, "nothing changed: nothing read, looked at every two seconds");
		// an export: files change at 20000, 20250, 20500 (the manifest last), then rest
		check(!t.look(20000, 222) && t.wait() == kReloadSettlePollMs, "a change is seen: not read at once, looked at more often");
		check(!t.look(20250, 223) && !t.look(20500, 224) && !t.look(20750, 224) && !t.look(21250, 224), "while files are still being written, and for a second after the last: not read");
		check(t.look(21500, 224), "a second after the last change it is read");
		t.read_done(21900, 224);
		check(!t.look(22150, 224) && t.wait() == kReloadPollMs, "read: back to looking every two seconds");
		// a change right after a read: no sooner than two seconds after it
		check(!t.look(22000, 300) && !t.look(23100, 300) && !t.look(23800, 300) && t.look(23900, 300), "a change that settles within two seconds of the last read waits until they are over");
		t.read_done(24000, 300);
		// a temporary file that comes and goes
		check(!t.look(30000, 301) && !t.look(30250, 300) && !t.look(31500, 300) && !t.look(33000, 300) && t.wait() == kReloadPollMs, "a file that came and went (as it was before): nothing is read");
		// files that never stop changing
		bool early = false, late = false;
		int64_t at = 0;
		for (int64_t ms = 40000; ms <= 60000 && !late; ms += 250)
		{
			const bool go = t.look(ms, uint64_t(1000 + ms));
			early = early || (go && ms < 40000 + kReloadOverdueMs);
			late = go;
			at = ms;
		}
		check(!early && late && at == 40000 + kReloadOverdueMs, "files that never stop changing are read all the same, a quarter of a minute after they began to");
		// no storm: a minute of a file rewritten ten times a second
		ReloadTimer s;
		s.read_done(0, 1);
		int reads = 0;
		int64_t last = 0, least = 1 << 30;
		for (int64_t ms = 100; ms <= 60000; ms += 100)
		{
			if (s.look(ms, uint64_t(ms)))
			{
				++reads;
				least = std::min(least, ms - last);
				s.read_done(ms + 50, uint64_t(ms)); // (a read of 50 ms)
				last = ms + 50;
			}
		}
		check(reads >= 1 && reads <= 4 && least >= kReloadRestMs, "a file rewritten ten times a second for a minute: a handful of reads, never two within two seconds");
		// what a read was made from is what was seen before it began: a change while it ran is read next
		ReloadTimer w;
		w.read_done(0, 1);
		w.look(5000, 2);
		check(w.look(6000, 2), "(a change, settled)");
		w.read_done(6400, 2); // (the files became 3 while it was read)
		check(!w.look(6500, 3) && !w.look(7400, 3) && w.look(8400, 3), "a file that changed while the mods were being read is read with the next look that finds it settled");
	}

	printf("a file that could not be opened\n");
	{
		// A file held by another program for the moment it is asked for - Steam still writing an item, a
		// virus scanner looking at it - cannot be opened, and once it is let go nothing of its name, size
		// or time is any different: no look at the folder would ever say "read me again".
		// The timer: such a read is made again without a change, a few times, some seconds apart.
		ReloadTimer t;
		t.read_done(0, 7);          // (the reader says what it is about to read from)
		t.read_done(1000, 7, true); // ... and that a file could not be opened
		check(t.wait() == kReloadSettlePollMs && !t.look(1500, 7) && !t.look(3999, 7), "a read that could not open a file: not made again at once");
		check(t.look(4000, 7) && t.again_now && t.again == 1, "three seconds later the mods are read again, though nothing of their files changed");
		t.read_done(4100, 7, true);
		check(!t.look(14099, 7) && t.look(14100, 7) && t.again == 2, "the file still not to be opened: again ten seconds later");
		t.read_done(14200, 7, true);
		check(!t.look(44199, 7) && t.look(44200, 7) && t.again == 3, "... and thirty seconds after that");
		t.read_done(44300, 7, true);
		bool more = false;
		for (int64_t ms = 44300; ms < 44300 + 3600000; ms += 2000)
			more = more || t.look(ms, 7);
		check(!more && t.wait() == kReloadPollMs && t.again_at < 0, "a file that is truly not to be had: after three tries the mods are not read for it any more");
		// a change of the files is read as any change is, and the tries are counted anew
		check(!t.look(4000000, 8) && t.look(4001000, 8) && !t.again_now, "(the files change: read for that)");
		t.read_done(4001100, 8, true);
		check(t.again == 0 && t.look(4004100, 8) && t.again_now && t.again == 1, "a change of the files begins the count anew");
		// the read made again could open the file: that is the end of it
		t.read_done(4004200, 8, false);
		more = false;
		for (int64_t ms = 4004200; ms < 4004200 + 120000; ms += 500)
			more = more || t.look(ms, 8);
		check(!more && t.again_at < 0 && t.wait() == kReloadPollMs, "the read made again could open it: no further read");
		// a change while another try is due
		ReloadTimer u;
		u.read_done(0, 1, true);
		check(!u.look(2500, 2) && u.look(3600, 2) && !u.again_now, "the files change while another try is due: read for the change, when it has settled");
		u.read_done(3700, 2, true);
		check(u.again == 0 && !u.look(6699, 2) && u.look(6700, 2) && u.again == 1, "... and the tries begin anew after it");
		SeenDiff why;
		why.again = true;
		check(why.text() == "the read before could not open a file, and it may be there now" && !why.any(), "(the log is told why the mods are read though nothing changed)");

		// The packs: one a file of which could not be opened is not taken as it was at the next read.
		const std::vector<uint8_t> g = small_gov(1.f);
		MemPack held;
		held.manifest("m", { { "car", "car.gov", sum_of(g) }, { "van", "van.gov", sum_of(g) } });
		held.files["van.gov"] = g; // (car.gov is there too, but cannot be opened)
		const PacksRead h1 = read_packs({ source_of("m", held, 5) }, PackCache());
		check(h1.models.size() == 1 && has_issue(h1, "file_unreadable", "car") && h1.not_opened == 1 && !h1.cache.at("m").whole,
			"a model's file that cannot be opened: the model is left out, and its pack is not one read whole");
		// the file is let go: the folder looks as it did (the same names, sizes and times)
		held.files["car.gov"] = g;
		g_reads = 0;
		const PacksRead h2 = read_packs({ source_of("m", held, 5) }, h1.cache);
		check(g_reads == 3 && h2.packs_read == 1 && h2.packs_as_were == 0 && h2.models.size() == 2 && h2.issues.empty() && h2.not_opened == 0 && h2.cache.at("m").whole,
			"read again with its folder looking as it did: the pack is read, not taken as it was, and the model is there");
		check(h2.models.size() == 2 && h2.models[1] == h1.models[0] && h2.models_as_were == 1 && h2.models_new == 1, "(the model read the first time is the model it was)");
		g_reads = 0;
		const PacksRead h3 = read_packs({ source_of("m", held, 5) }, h2.cache);
		check(g_reads == 0 && h3.packs_as_were == 1 && h3.models.size() == 2, "(from then on it is taken as it was, like any pack)");
		// the manifest itself
		MemPack none;
		const PacksRead n1 = read_packs({ source_of("m", none, 5) }, PackCache());
		check(n1.models.empty() && has_issue(n1, "manifest_unreadable") && n1.not_opened == 1 && !n1.cache.at("m").whole, "a manifest that cannot be opened: the same");
		const PacksRead n2 = read_packs({ source_of("m", held, 5) }, n1.cache);
		check(n2.models.size() == 2 && n2.issues.empty() && n2.not_opened == 0, "... it is read at the next read, the folder looking as it did");
		// (a file that is there and is not the one named is another matter: nothing but a change of the folder mends that)
		VehicleIssue no_file, wrong_file, no_texture;
		no_file.code = "file_unreadable";
		wrong_file.code = "hash_mismatch";
		no_texture.code = "texture_unreadable";
		check(issue_of_a_file_not_opened(no_file) && issue_of_a_file_not_opened(no_texture) && !issue_of_a_file_not_opened(wrong_file), "(a file that could not be opened - not one that is the wrong file)");
	}

	printf("the packs, read again\n");
	{
		const std::vector<uint8_t> g1 = small_gov(1.f), g2 = small_gov(1.5f), g3 = small_gov(2.f), g4 = small_gov(2.5f);
		MemPack a, b;
		a.files["one.gov"] = g1;
		a.files["two.gov"] = g2;
		a.manifest("a", { { "one", "one.gov", sum_of(g1) }, { "two", "two.gov", sum_of(g2) } });
		b.files["car.gov"] = g3;
		b.manifest("b", { { "car", "car.gov", sum_of(g3) } });
		g_reads = 0;
		const PacksRead r1 = read_packs({ source_of("a", a, 1), source_of("b", b, 1) }, PackCache());
		check(r1.models.size() == 3 && r1.models_new == 3 && r1.packs_read == 2 && r1.packs_as_were == 0 && r1.issues.empty() && g_reads == 5 && find_model(r1.models, "b", "car") == 2,
			"the first time every pack is read: its manifest and each file it names");
		check(r1.kept_bytes > 0 && r1.cache.size() == 2 && r1.cache.at("a").whole && r1.cache.at("a").models.size() == 2, "(each is kept as it was read)");

		// nothing changed
		g_reads = 0;
		const PacksRead r2 = read_packs({ source_of("a", a, 1), source_of("b", b, 1) }, r1.cache);
		check(g_reads == 0 && r2.packs_read == 0 && r2.packs_as_were == 2 && r2.models_as_were == 3 && r2.models_new == 0 && r2.notes.empty(), "folders as they were: no file is opened");
		check(r2.models.size() == 3 && r2.models[0] == r1.models[0] && r2.models[1] == r1.models[1] && r2.models[2] == r1.models[2] && r2.kept_bytes == r1.kept_bytes,
			"... and the models are the very same ones");

		// one model of a pack exported again
		a.files["two.gov"] = g4;
		a.manifest("a", { { "one", "one.gov", sum_of(g1) }, { "two", "two.gov", sum_of(g4) } });
		g_reads = 0;
		const PacksRead r3 = read_packs({ source_of("a", a, 2), source_of("b", b, 1) }, r2.cache);
		check(g_reads == 3 && r3.packs_read == 1 && r3.packs_as_were == 1, "one pack's folder changed: that pack is read, the other is not");
		check(r3.models.size() == 3 && r3.models[0] == r1.models[0] && r3.models[1] != r1.models[1] && r3.models[2] == r1.models[2] && r3.models_as_were == 2 && r3.models_new == 1,
			"of the pack read again, the model made from the same file is the same model; only the one exported again is new");
		{
			const PacksRead fresh = read_packs({ source_of("a", a, 2), source_of("b", b, 1) }, PackCache());
			check(table_text(fresh.models) == table_text(r3.models) && fresh.kept_bytes == r3.kept_bytes, "what comes of it is what a start of the game would have read");
		}

		// an export part way: the manifest names the new file already, the file is still the old one
		MemPack half = b;
		half.manifest("b", { { "car", "car.gov", sum_of(g2) } });
		const PacksRead r4 = read_packs({ source_of("a", a, 2), source_of("b", half, 2) }, r3.cache);
		check(r4.models.size() == 2 && find_model(r4.models, "b", "car") < 0 && has_issue(r4, "hash_mismatch", "car") && r4.issues.size() == 1 && r4.issues[0].file == "car.gov" &&
			strcmp(r4.issues[0].kind, "model") == 0 && r4.issues[0].mod == "b",
			"a model whose file is not yet the one its manifest names is left out, with an issue that says which and why");
		// ... looked at again with nothing changed: still left out, nothing read
		g_reads = 0;
		const PacksRead r5 = read_packs({ source_of("a", a, 2), source_of("b", half, 2) }, r4.cache);
		check(g_reads == 0 && r5.models.size() == 2 && has_issue(r5, "hash_mismatch", "car") && r5.notes.empty(), "while its files stay as they are it stays left out (and the issue stays told), without a file read");
		// ... and the file arrives
		half.files["car.gov"] = g2;
		const PacksRead r6 = read_packs({ source_of("a", a, 2), source_of("b", half, 3) }, r5.cache);
		check(r6.models.size() == 3 && find_model(r6.models, "b", "car") == 2 && r6.issues.empty() && r6.models_new == 1, "with the next change it is read again and taken: nothing is refused for the session");

		// a pack that is gone, and one that comes
		MemPack c;
		c.files["tram.gov"] = g3;
		c.manifest("c", { { "tram", "tram.gov", sum_of(g3) } });
		const PacksRead r7 = read_packs({ source_of("b", half, 3), source_of("c", c, 1) }, r6.cache);
		check(r7.models.size() == 2 && r7.cache.size() == 2 && r7.cache.count("a") == 0 && r7.models[0] == r6.models[2] && r7.packs_read == 1 && r7.packs_as_were == 1,
			"a mod gone: its models are no longer in the table, nor is it kept; one that came is read");

		// a manifest that names nothing usable, then is put right
		MemPack bad;
		const std::string junk = "{ not json";
		bad.files["manifest.json"] = std::vector<uint8_t>(junk.begin(), junk.end());
		const PacksRead r8 = read_packs({ source_of("d", bad, 1) }, PackCache());
		check(r8.models.empty() && has_issue(r8, "manifest_not_json") && strcmp(r8.issues[0].kind, "manifest") == 0, "a manifest that is not JSON: an issue of the manifest");
		bad.files["car.gov"] = g1;
		bad.manifest("d", { { "car", "car.gov", sum_of(g1) }, { "", "x.gov", sum_of(g1) }, { "car", "car.gov", sum_of(g1) }, { "ghost", "ghost.gov", sum_of(g1) } });
		const PacksRead r9 = read_packs({ source_of("d", bad, 2) }, r8.cache);
		check(r9.models.size() == 1 && has_issue(r9, "model_entry_incomplete") && has_issue(r9, "model_named_twice", "car") && has_issue(r9, "file_unreadable", "ghost") && r9.issues.size() == 3,
			"put right, it is read; an entry without a unit, a unit named twice and a file that is not there are each an issue");
		check(r9.notes.size() == 3, "(the log's own notes are as they were: the model read, the two turned down, and nothing of the entry skipped without a word)");

		// what all the packs together may take
		PackRead was;
		was.whole = true;
		was.sig = 5;
		was.models.resize(10);
		was.read_bytes = 1000;
		was.kept_bytes = 2000;
		PackTotals room, full_models, full_kept, full_read;
		full_models.models = kLibraryModels - 5;
		full_kept.kept_bytes = kLibraryKeptBytes - 1000;
		full_read.read_bytes = kLibraryReadBytes - 1000;
		check(pack_as_it_was(was, 5, room) && !pack_as_it_was(was, 6, room) && !pack_as_it_was(was, 5, full_models) && !pack_as_it_was(was, 5, full_kept) && !pack_as_it_was(was, 5, full_read),
			"a pack is taken as it was only with its folder as it was and room for it as there was");
		was.whole = false;
		check(!pack_as_it_was(was, 5, room), "one that a limit of all the packs cut is read again (there may be room now)");
		VehicleIssue lim;
		lim.code = "limit_kept_total";
		VehicleIssue own;
		own.code = "limit_manifest_models";
		check(issue_of_all_packs(lim) && !issue_of_all_packs(own), "(which limits are of all the packs together)");
		{
			// the limit on the models, with the packs before counted in
			VehicleLibrary lib;
			lib.models_before = kLibraryModels;
			check(!lib.add_mod("a", source_of("a", a, 0).read) && lib.models.empty() && lib.issues.size() == 2 && strcmp(lib.issues[0].code, "limit_models_total") == 0 && strcmp(lib.issues[0].kind, "limit") == 0,
				"a pack read into a library of its own counts the models of the packs before it");
		}

		// many reloads: nothing is kept that is not in use
		std::vector<std::weak_ptr<const VehicleModel>> made;
		PackCache cache;
		std::vector<ModelPtr> table;
		MemPack p;
		bool steady = true;
		for (int k = 0; k < 200; ++k)
		{
			const std::vector<uint8_t> g = small_gov(1.f + float(k % 7) * 0.25f);
			p.files["car.gov"] = g;
			p.files["same.gov"] = g1;
			p.manifest("p", { { "car", "car.gov", sum_of(g) }, { "same", "same.gov", sum_of(g1) } });
			PacksRead r = read_packs({ source_of("p", p, uint64_t(k + 1)) }, cache);
			steady = steady && r.models.size() == 2 && (k == 0 || r.models[1] == table[1]);
			for (const ModelPtr &m : r.models)
				made.push_back(m);
			cache = std::move(r.cache);
			table = std::move(r.models);
		}
		size_t alive = 0;
		for (const auto &w : made)
			alive += w.expired() ? 0 : 1;
		// (each read's two were noted: of them the two in use are alive - one of them noted 200 times)
		check(steady && cache.size() == 1 && alive == 201, "two hundred exports of one model: the other stays the same model throughout, and only the models in use are still held");
	}

	printf("what the graphics card holds, carried over\n");
	{
		struct Level
		{
			int buffer = 0; // 0: none
			int bytes = 0;
		};
		int next_buffer = 1, live = 0, live_bytes = 0;
		const auto send = [&](std::vector<Level> &levels, std::vector<uint8_t> &sent, size_t m, int bytes) {
			for (size_t l = 0; l < 3; ++l)
			{
				levels[m * 3 + l] = { next_buffer++, bytes };
				++live;
				live_bytes += bytes;
			}
			sent[m] = 1;
		};
		const auto let_go = [&](Level &l) {
			if (l.buffer != 0)
			{
				--live;
				live_bytes -= l.bytes;
			}
			l = Level();
		};
		const auto on_card = [](const Level &l) { return l.buffer != 0; };
		std::vector<ModelPtr> was;
		for (int k = 0; k < 4; ++k)
		{
			VehicleModel vm;
			vm.unit = "u" + std::to_string(k);
			was.push_back(std::make_shared<const VehicleModel>(vm));
		}
		std::vector<Level> levels(12);
		std::vector<uint8_t> sent(4, 0);
		send(levels, sent, 0, 100);
		send(levels, sent, 1, 200);
		send(levels, sent, 3, 400);
		sent[2] = 1; // (tried, and the card had no room for it)
		const int buffer_of_0 = levels[0].buffer, buffer_of_1 = levels[3].buffer;
		// the new table: model 1, a new one, model 0, model 2
		VehicleModel fresh;
		fresh.unit = "new";
		const std::vector<ModelPtr> now_models = { was[1], std::make_shared<const VehicleModel>(fresh), was[0], was[2] };
		const CarryPlan plan = plan_carry(was, now_models);
		check(plan.from == std::vector<int32_t>{ 1, -1, 0, 2 } && plan.kept == 3 && plan.gone == 1, "the models of the new table that are the very ones of the old: where each was");
		carry_levels(plan, levels, sent, let_go, on_card);
		check(levels.size() == 12 && sent.size() == 4 && levels[0].buffer == buffer_of_1 && levels[6].buffer == buffer_of_0 && levels[3].buffer == 0 && levels[9].buffer == 0,
			"what the card holds of a model that stays moves to the model's new place: nothing is sent again");
		check(live == 6 && live_bytes == 3 * 100 + 3 * 200, "what it holds of a model that is gone is let go");
		check(sent == std::vector<uint8_t>{ 1, 0, 1, 0 }, "a new model is to be sent when first wanted; one the card had no room for is tried again, now that there may be");
		// a model made anew from other files under the same name is not the same model
		VehicleModel again;
		again.unit = "u1";
		const std::vector<ModelPtr> replaced = { std::make_shared<const VehicleModel>(again), now_models[2] };
		const CarryPlan plan2 = plan_carry(now_models, replaced);
		carry_levels(plan2, levels, sent, let_go, on_card);
		check(plan2.from == std::vector<int32_t>{ -1, 2 } && live == 3 && levels.size() == 6 && levels[3].buffer == buffer_of_0 && sent == std::vector<uint8_t>{ 0, 1 },
			"a model exported again takes the name's place: the old one's buffers are let go, the others' stay");
		// many swaps: the card never holds more than the table in use
		std::vector<ModelPtr> table = replaced;
		bool bounded = true;
		for (int k = 0; k < 300; ++k)
		{
			std::vector<ModelPtr> next;
			for (size_t m = 0; m < table.size(); ++m)
				if ((k + int(m)) % 3 != 0)
					next.push_back(table[m]); // (it stays)
			for (int n = 0; n < 2; ++n)
			{
				VehicleModel vm;
				vm.unit = "k" + std::to_string(k) + "_" + std::to_string(n);
				next.push_back(std::make_shared<const VehicleModel>(vm));
			}
			const CarryPlan pl = plan_carry(table, next);
			carry_levels(pl, levels, sent, let_go, on_card);
			table = next;
			for (size_t m = 0; m < table.size(); ++m)
				if (sent[m] == 0 && (k + int(m)) % 2 == 0)
					send(levels, sent, m, 10);
			int held = 0;
			for (const Level &l : levels)
				held += l.buffer != 0 ? 1 : 0;
			bounded = bounded && held == live && levels.size() == table.size() * 3 && table.size() <= 8;
		}
		check(bounded && live <= 24, "three hundred swaps: the buffers held are those of the table in use, no more");
		// an empty table, and back
		const CarryPlan none = plan_carry(table, std::vector<ModelPtr>());
		carry_levels(none, levels, sent, let_go, on_card);
		check(live == 0 && live_bytes == 0 && levels.empty() && sent.empty(), "every pack gone: nothing is left on the card");
	}

	printf("the lists, read again\n");
	{
		const char *go = "[TrainUnit]\nid=mp40_bl\nlength=20.73\ntags=locomotive,diesel\n"
						 "[TrainUnit]\nid=bilevel1\nlength=25.91\ntags=coach\n"
						 "[TrainUnit]\nid=bicab1\nlength=25.91\ntags=coach,end-of-train\n"
						 "[TrainMultipleUnit]\nid=go\ncomposition=go,GO,mp40_bl,bilevel1 1 6 10,bicab1\n";
		const char *lrc = "[TrainUnit]\nid=Ago_LRC_Loco_F\nlength=19.41\ntags=locomotive\n"
						  "[TrainUnit]\nid=Ago_LRC_Car\nlength=25.91\ntags=coach\n"
						  "[TrainMultipleUnit]\nid=lrc\ncomposition=lrc,LRC,Ago_LRC_Loco_F,Ago_LRC_Car 1 5 8\n";
		const char *tram = "[TrainUnit]\nid=tram\nlength=30.0\ntags=tram\n";
		const auto lists = [&](std::initializer_list<std::pair<const char *, const char *>> mods) {
			RollingStock rs;
			for (const auto &m : mods)
				rs.add_text(m.second, strlen(m.second), m.first);
			rs.finish();
			return rs;
		};
		const auto named = [](const RollingStock &rs, const char *id) {
			for (size_t u = 0; u < rs.units.size(); ++u)
				if (rs.units[u].id == id)
					return int32_t(u);
			return int32_t(-1);
		};
		const RollingStock a = lists({ { "2388066983", go }, { "2489524731", lrc } });
		const RollingStock same = lists({ { "2388066983", go }, { "2489524731", lrc } });
		check(a.fingerprint() == same.fingerprint(), "the same lists read twice come to the same number: every unit keeps its number, nothing is told anew");
		std::string longer = go;
		longer.replace(longer.find("25.91"), 5, "26.40");
		check(lists({ { "2388066983", longer.c_str() }, { "2489524731", lrc } }).fingerprint() != a.fingerprint(), "a unit's length edited: not the same lists");
		check(lists({ { "2489524731", lrc }, { "2388066983", go } }).fingerprint() != a.fingerprint() && lists({ { "2388066983", go } }).fingerprint() != a.fingerprint(),
			"another order, a mod less: not the same lists");

		// a mod comes in front (every number moves), one goes
		const RollingStock b = lists({ { "1111", tram }, { "2388066983", go } });
		const std::vector<int32_t> to_b = units_now(a, b);
		check(to_b.size() == a.units.size() && to_b[size_t(named(a, "bilevel1"))] == named(b, "bilevel1") && named(b, "bilevel1") != named(a, "bilevel1") && to_b[size_t(named(a, "Ago_LRC_Car"))] == -1,
			"each unit of the lists as they were is found in the new ones by its mod and id, or is gone");

		UnitBook book;
		book.load_text("n3d-units 2\n"
					   "0000000000000060\t2388066983/bilevel1\tfrom=cars\tsure=90\tseen=6\n"
					   "0000000000000070\t2489524731/Ago_LRC_Loco_F\tfrom=composition\tsure=90\tseen=3\n"
					   "0000000000000080\t1111/tram\tfrom=cars\tsure=90\tseen=2\n", a);
		check(book.unit(0x60) == named(a, "bilevel1") && book.unit(0x70) == named(a, "Ago_LRC_Loco_F") && book.unit(0x80) < 0, "(the file read against the lists as they were: a line of a mod not installed is kept as a line)");
		// what the session learnt: a hash told by a composition fit, one refused
		book.entries[0x61].unit = named(a, "bicab1");
		book.entries[0x61].from = hash_from::composition;
		book.entries[0x61].sure = uint8_t(kHashSession);
		book.entries[0x62].unit = named(a, "mp40_bl");
		book.entries[0x62].from = hash_from::old_file;
		book.entries[0x62].sure = uint8_t(kHashHint);
		const uint64_t serial = book.serial;
		book.dirty = true;
		const int kept = book.restock(a, b, to_b);
		check(kept == 2 && book.unit(0x60) == named(b, "bilevel1") && book.find(0x60)->from == hash_from::cars && book.find(0x60)->seen == 6,
			"a verified hash stays its unit's, under the unit's number in the new lists");
		check(book.unit(0x80) == named(b, "tram") && book.sure(0x80) == kHashVerified, "a line kept for a mod that was not installed is a verified hash now that the mod is there");
		check(book.find(0x70) == nullptr && book.save_text(b).find("0000000000000070\t2489524731/Ago_LRC_Loco_F\tfrom=composition\tsure=90\tseen=3") != std::string::npos,
			"a verified hash of a unit that is gone is no car's now, and is written back to the file as it was");
		check(book.find(0x61) == nullptr && book.sure(0x62) == kHashHint && book.find(0x62)->unit == named(b, "mp40_bl"), "what a composition fit told this session is dropped (told again from the new lists); an old file's hint stays a hint");
		check(book.serial != serial && book.dirty, "the book's serial changes (the trains' patterns are tried again), and what was to be written still is");
		// and back: the mod returns
		const int kept_back = book.restock(b, a, units_now(b, a));
		check(kept_back == 2 && book.unit(0x60) == named(a, "bilevel1") && book.unit(0x70) == named(a, "Ago_LRC_Loco_F") && book.unit(0x80) < 0 &&
			book.save_text(a).find("0000000000000080\t1111/tram\tfrom=cars\tsure=90\tseen=2") != std::string::npos,
			"the mod subscribed to again: its hash is verified again, and the other mod's is kept for when it returns");
		// twenty changes back and forth: nothing piles up
		for (int k = 0; k < 20; ++k)
		{
			book.restock(a, b, units_now(a, b));
			book.restock(b, a, units_now(b, a));
		}
		const std::string text = book.save_text(a);
		size_t lines = 0;
		for (char c : text)
			lines += c == '\n' ? 1 : 0;
		check(book.entries.size() == 3 && lines == 3 + 1 + 3, "forty more changes of the lists: as many hashes and lines as before");
	}

	// ---- the mods as folders on the disk
	const fs::path work = fs::absolute(argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "n3d_test_reload");
	std::error_code ec;
	fs::remove_all(work, ec);
	const fs::path game = work / "steamapps" / "common" / "NIMBY Rails", shop = work / "steamapps" / "workshop" / "content" / "1134710", local = work / "local mods";
	const fs::path borrow = work / "nimby3d_vehicles.txt";
	printf("the mods on the disk (%s)\n", work.string().c_str());
	{
		const std::vector<uint8_t> g1 = small_gov(1.f), g2 = small_gov(1.5f, "paint of another name"), g3 = small_gov(2.f);
		write_file(game / "resources" / "trains" / "mod.txt", "[TrainUnit]\nid=waw\nlength=20\n");
		write_file(shop / "2388066983" / "mod.txt", "[TrainUnit]\nid=bilevel1\nlength=25.91\n");
		write_file(shop / "2388066983" / "nimby3d" / "bilevel1.gov", g1);
		MemPack m;
		m.manifest("2388066983", { { "bilevel1", "bilevel1.gov", sum_of(g1) } });
		write_file(shop / "2388066983" / "nimby3d" / "manifest.json", m.files["manifest.json"]);
		write_file(shop / "2489524731" / "mod.txt", "[TrainUnit]\nid=lrc\nlength=19.41\n");
		write_file(shop / "3000000001" / "readme.txt", "no list: tracks, not trains");
		write_file(local / "my pack" / "mod.txt", "[TrainUnit]\nid=mine\nlength=18\n");
		write_file(local / L"\u5217\u8f66" / "mod.txt", "[TrainUnit]\nid=cn\nlength=18\n");
		write_file(local / "2489524731" / "mod.txt", "[TrainUnit]\nid=copy\nlength=18\n"); // (a copy of a Workshop item, to be worked on)
		write_file(local / "notes" / "todo.txt", "not a mod");
		write_file(local / ".hidden" / "mod.txt", "[TrainUnit]\nid=h\nlength=18\n");

		const ModPlaces places = find_mods(game.wstring(), local.wstring());
		check(places.mods.size() == 6 && places.workshop == 3 && places.local == 2 && places.failed == 0 && places.mods[0].mod.empty() && places.mods[0].where == 0,
			"the game's own, each Workshop item, each local folder with a list");
		check(places.doubles == std::vector<std::string>{ "2489524731" }, "a local folder with the name of a Workshop item is not a mod of its own");
		const StockSeen s1 = look_at_mods(places, borrow.wstring());
		const ModSeen *go = seen_of(s1, "2388066983"), *lrc = seen_of(s1, "2489524731"), *none = seen_of(s1, "3000000001"), *mine = seen_of(s1, "my pack"), *cn = seen_of(s1, "\xE5\x88\x97\xE8\xBD\xA6");
		check(go != nullptr && go->list && go->manifest && go->pack_sig != 0 && lrc != nullptr && lrc->list && !lrc->manifest && lrc->pack_sig == 0 && none != nullptr && !none->list,
			"of each: whether it has a list, a manifest, and what its nimby3d folder looks like");
		check(mine != nullptr && mine->where == 2 && cn != nullptr && cn->list && s1.mods[0].list && s1.other_sig == 0, "(local mods by their folders' names, in UTF-8; no nimby3d_vehicles.txt yet)");
		const StockSeen s2 = look_at_mods(find_mods(game.wstring(), local.wstring()), borrow.wstring());
		check(s2.all() == s1.all() && !diff_seen(s1, s2).any(), "looked at again, nothing changed: the same number");

		// the train editor exports a model into a local mod: each .gov by a temporary file, the manifest last
		const fs::path pack = local / "my pack" / "nimby3d";
		write_file(pack / ".mine.gov.n3d-1-2.tmp", g1);
		const StockSeen s3 = look_at_mods(find_mods(game.wstring(), local.wstring()), borrow.wstring());
		SeenDiff d = diff_seen(s1, s3);
		check(s3.all() != s1.all() && d.packs == std::vector<std::string>{ "my pack" } && d.lists.empty() && d.added.empty() && !seen_of(s3, "my pack")->manifest, "a file being written into a nimby3d folder is seen");
		fs::rename(pack / ".mine.gov.n3d-1-2.tmp", pack / "mine.gov");
		MemPack mm;
		mm.manifest("my pack", { { "mine", "mine.gov", sum_of(g2) } }); // (it names the file as it will be)
		write_file(pack / "manifest.json", mm.files["manifest.json"]);
		const ModPlaces p4 = find_mods(game.wstring(), local.wstring());
		const StockSeen s4 = look_at_mods(p4, borrow.wstring());
		check(s4.all() != s3.all() && seen_of(s4, "my pack")->manifest, "its manifest written: seen, and it is a pack now");
		// read as it is now: the file is not the one the manifest names
		const auto sources = [&](const ModPlaces &pl, const StockSeen &seen) {
			std::vector<PackSource> out;
			for (size_t i = 0; i < pl.mods.size(); ++i)
				if (seen.mods[i].manifest)
					out.push_back(source_on_disk(pl.mods[i].mod, pl.mods[i].pack, seen.mods[i].pack_sig));
			return out;
		};
		const PacksRead r4 = read_packs(sources(p4, s4), PackCache());
		check(r4.packs_read == 2 && r4.models.size() == 1 && find_model(r4.models, "2388066983", "bilevel1") == 0 && has_issue(r4, "hash_mismatch", "mine"), "read part way through an export: the model whose file is not there yet is left out for now");
		// the file arrives
		write_file(pack / ".mine.gov.n3d-1-3.tmp", g2);
		fs::remove(pack / "mine.gov");
		fs::rename(pack / ".mine.gov.n3d-1-3.tmp", pack / "mine.gov");
		const ModPlaces p5 = find_mods(game.wstring(), local.wstring());
		const StockSeen s5 = look_at_mods(p5, borrow.wstring());
		d = diff_seen(s4, s5);
		check(s5.all() != s4.all() && d.packs == std::vector<std::string>{ "my pack" }, "the file replaced by one of another size: seen");
		const PacksRead r5 = read_packs(sources(p5, s5), r4.cache);
		check(r5.packs_read == 1 && r5.packs_as_were == 1 && r5.models.size() == 2 && r5.issues.empty() && r5.models[0] == r4.models[0] && find_model(r5.models, "my pack", "mine") == 1,
			"read again: the model is taken, and the other pack's model is the same one, its files not opened");

		// a file written over in place with one as large: told by the time it was written
		Sleep(60); // (the clock files are stamped by moves on some sixty times a second)
		write_file(shop / "2388066983" / "nimby3d" / "bilevel1.gov", g3);
		const StockSeen s5b = look_at_mods(find_mods(game.wstring(), local.wstring()), borrow.wstring());
		check(g3.size() == g1.size() && s5b.all() != s5.all() && diff_seen(s5, s5b).packs == std::vector<std::string>{ "2388066983" }, "a file written over with one of the same size: seen by the time it was written");
		write_file(shop / "2388066983" / "nimby3d" / "bilevel1.gov", g1);

		// a temporary file that comes and goes leaves the folder as it was
		const StockSeen before_temp = look_at_mods(find_mods(game.wstring(), local.wstring()), borrow.wstring());
		write_file(pack / "scratch.tmp", "x");
		const uint64_t with_temp = look_at_mods(find_mods(game.wstring(), local.wstring()), borrow.wstring()).all();
		fs::remove(pack / "scratch.tmp");
		const StockSeen s6 = look_at_mods(find_mods(game.wstring(), local.wstring()), borrow.wstring());
		check(with_temp != before_temp.all() && s6.all() == before_temp.all(), "a file that came and went: the folder is as it was");

		// a list edited, a mod unsubscribed, a mod made, the borrow list written
		write_file(shop / "2489524731" / "mod.txt", "[TrainUnit]\nid=lrc\nlength=19.41\n[TrainUnit]\nid=lrc2\nlength=20\n");
		fs::remove_all(shop / "2388066983");
		write_file(local / "new mod" / "mod.txt", "[TrainUnit]\nid=n\nlength=18\n");
		write_file(borrow, "game/waw = my pack/mine\n");
		const StockSeen s7 = look_at_mods(find_mods(game.wstring(), local.wstring()), borrow.wstring());
		d = diff_seen(s6, s7);
		check(d.lists == std::vector<std::string>{ "2489524731" } && d.removed == std::vector<std::string>{ "2388066983" } && d.added == std::vector<std::string>{ "new mod" } && d.other && d.packs.empty(),
			"a list edited, a mod unsubscribed, a mod made, nimby3d_vehicles.txt written: each seen for what it is");
		printf("    (%s)\n", d.text().c_str());
		// the manifest deleted: no pack, and that is a change of its models
		fs::remove(pack / "manifest.json");
		const StockSeen s8 = look_at_mods(find_mods(game.wstring(), local.wstring()), borrow.wstring());
		check(!seen_of(s8, "my pack")->manifest && in(diff_seen(s7, s8).packs, "my pack"), "a manifest deleted: the mod brings no models any more");
		// the local folder with a Workshop item's name, which is not read, goes: seen too (the log said it is not read)
		fs::remove_all(local / "2489524731");
		const ModPlaces p8b = find_mods(game.wstring(), local.wstring());
		const StockSeen s8b = look_at_mods(p8b, borrow.wstring());
		d = diff_seen(s8, s8b);
		check(p8b.doubles.empty() && s8.doubles_sig != 0 && s8b.doubles_sig == 0 && s8b.all() != s8.all() && d.doubles && d.any() && d.added.empty() && d.removed.empty() && d.lists.empty() && d.packs.empty() && !d.other,
			"a local folder with a Workshop item's name comes or goes: seen, though it is no mod");
		// no game folder at all, no local mods folder
		const ModPlaces nowhere = find_mods((work / "not there").wstring(), std::wstring());
		const StockSeen s9 = look_at_mods(nowhere, (work / "not there.txt").wstring());
		check(nowhere.mods.size() == 1 && s9.mods.size() == 1 && !s9.mods[0].list && s9.mods[0].pack_sig == 0, "no game where it is looked for: nothing found, nothing wrong");
	}

	printf("looking at hundreds of mods\n");
	{
		// 300 Workshop items, a list each; one in ten brings models (a manifest and six files)
		for (int k = 0; k < 300; ++k)
		{
			const fs::path item = shop / std::to_string(4000000000ll + k);
			write_file(item / "mod.txt", "[TrainUnit]\nid=u" + std::to_string(k) + "\nlength=20\n");
			if (k % 10 == 0)
			{
				write_file(item / "nimby3d" / "manifest.json", "{}");
				for (int f = 0; f < 6; ++f)
					write_file(item / "nimby3d" / ("car" + std::to_string(f) + ".gov"), std::string(1000 + f, 'x'));
			}
		}
		double best = 1e9;
		uint64_t first = 0;
		size_t mods = 0;
		for (int k = 0; k < 5; ++k)
		{
			const double t0 = now();
			const ModPlaces places = find_mods(game.wstring(), local.wstring());
			const StockSeen seen = look_at_mods(places, borrow.wstring());
			best = std::min(best, (now() - t0) * 1000.0);
			mods = seen.mods.size();
			if (k == 0)
				first = seen.all();
			else if (seen.all() != first)
				first = 0;
		}
		printf("    one look at %zu mods: %.1f ms (the best of five)\n", mods, best);
		check(mods > 300 && first != 0, "the same number every time");
		check(best < 250.0, "a look at three hundred mods takes a small part of the two seconds between looks");
	}
	fs::remove_all(work, ec);

	printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
	return failures ? 1 : 0;
}
