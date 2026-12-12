// Offline test of the station boards with icons: the icon section of the track file
// (TrackGraph::read_station_icons, src/tracks.h) fed files no exporter writes, the lines a long
// name is put on, and the picture of boards both renderers take (src/station_board.h). No game and
// no graphics card: the files are made here, in the folder given, and the picture is drawn by the
// system's text drawing into memory.
// Usage: test_station_board [<a folder to make the files in>]
#include "../src/tracks.h"
#include "../src/station_board.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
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

// ---- a track file, as tools/export_data.py writes it
template <typename T>
static void put(std::string &s, T v)
{
	s.append(reinterpret_cast<const char *>(&v), sizeof(v));
}
static std::string picture(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
	std::string s;
	for (int i = 0; i < StationIcon::side * StationIcon::side; ++i)
		s.append({ char(r), char(g), char(b), char(a) });
	return s;
}
struct Link
{
	uint32_t station;
	std::vector<uint16_t> pictures;
};
static std::string icons(const std::vector<std::string> &pictures, const std::vector<Link> &links, uint32_t said_pictures = ~0u, uint32_t said_links = ~0u)
{
	std::string s = "SIC1";
	put(s, said_pictures == ~0u ? uint32_t(pictures.size()) : said_pictures);
	for (const std::string &p : pictures)
		s += p;
	put(s, said_links == ~0u ? uint32_t(links.size()) : said_links);
	for (const Link &l : links)
	{
		put(s, l.station);
		put(s, uint8_t(l.pictures.size()));
		for (uint16_t p : l.pictures)
			put(s, p);
	}
	return s;
}
static std::string track_file(const std::vector<std::string> &names, const std::string &tail)
{
	std::string s = "N3DT";
	put(s, uint32_t(2));
	for (int i = 0; i < 2; ++i)
	{
		put(s, double(1000.0 + 50.0 * i));
		put(s, double(2000.0));
		put(s, int32_t(i == 0 ? -1 : 0));
		put(s, int32_t(i == 0 ? 1 : -1));
		put(s, uint32_t(0)); // level, variant, two unused
	}
	s += "STAT";
	put(s, uint32_t(names.size()));
	for (size_t i = 0; i < names.size(); ++i)
	{
		put(s, double(1000.0 + double(i)));
		put(s, double(2000.0));
		put(s, uint16_t(names[i].size()));
		s += names[i];
	}
	s += "NIDS";
	put(s, uint32_t(2));
	put(s, uint32_t(7));
	put(s, uint32_t(8));
	return s + tail;
}
static bool load(const fs::path &dir, const std::string &bytes, TrackGraph &g)
{
	const fs::path p = dir / "tracks.bin";
	FILE *f = _wfopen(p.c_str(), L"wb");
	if (f == nullptr)
		return false;
	fwrite(bytes.data(), 1, bytes.size(), f);
	fclose(f);
	f = _wfopen(p.c_str(), L"rb");
	if (f == nullptr)
		return false;
	const bool ok = g.load(f);
	fclose(f);
	return ok;
}
static size_t with_badges(const TrackGraph &g)
{
	size_t n = 0;
	for (const TrackStation &s : g.stations)
		n += s.badges.empty() ? 0 : 1;
	return n;
}

static void test_file(const fs::path &dir)
{
	printf("the icon section of the track file\n");
	const std::vector<std::string> names = { "Alpha", "Beta", "Gamma", "Delta" };
	const std::vector<std::string> pics = { picture(250, 250, 250, 255), picture(10, 10, 10, 255), picture(200, 30, 30, 128) };
	{
		TrackGraph g;
		check(load(dir, track_file(names, ""), g) && g.stations.size() == 4 && g.station_icons.empty() && with_badges(g) == 0, "a file without the section loads as before");
	}
	{
		TrackGraph g;
		const bool ok = load(dir, track_file(names, icons(pics, { { 0, { 2 } }, { 2, { 0, 1, 2 } }, { 3, { 1, 1, 1, 1, 1, 1, 1, 1, 1 } } })), g);
		check(ok && g.station_icons.size() == 3 && with_badges(g) == 3, "pictures and links are taken");
		check(ok && g.stations[0].badges == std::vector<uint16_t>{ 2 } && g.stations[1].badges.empty() && g.stations[2].badges == std::vector<uint16_t>({ 0, 1, 2 }) && g.stations[3].badges.size() == 9, "each station has its own, in order, up to nine");
		check(ok && g.station_icons[2].rgba[0] == 200 && g.station_icons[2].rgba[3] == 128 && g.station_icons[0].rgba[StationIcon::side * StationIcon::side * 4 - 1] == 255, "the pictures are the file's");
		check(ok && g.game_index.size() == 2 && g.game_index[1] == 8 && g.stations[3].name == "Delta", "what stands before the section is read as before");
	}
	// what no exporter writes: the names stay, the icons are left out as a whole
	struct Bad
	{
		const char *what;
		std::string tail;
	};
	const std::string good = icons(pics, { { 0, { 2 } }, { 2, { 0, 1 } } });
	const std::vector<Bad> bad = {
		{ "a link to a station the file does not have", icons(pics, { { 4, { 0 } } }) },
		{ "links out of order", icons(pics, { { 2, { 0 } }, { 1, { 1 } } }) },
		{ "the same station twice", icons(pics, { { 1, { 0 } }, { 1, { 1 } } }) },
		{ "a picture the file does not have", icons(pics, { { 0, { 0 } }, { 1, { 3 } } }) },
		{ "a station with no pictures", icons(pics, { { 0, {} } }) },
		{ "a station with ten pictures", icons(pics, { { 0, { 0, 1, 2, 0, 1, 2, 0, 1, 2, 0 } } }) },
		{ "more links than stations", icons(pics, { { 0, { 0 } } }, ~0u, 5) },
		{ "more pictures said than the file holds", icons(pics, { { 0, { 0 } } }, 400) },
		{ "more pictures said than there may be", icons(pics, { { 0, { 0 } } }, 513) },
		{ "no pictures", icons({}, {}) },
		{ "a file cut short in its pictures", good.substr(0, 8 + 2 * 16384 + 100) },
		{ "a file cut short in its links", good.substr(0, good.size() - 3) },
		{ "a file cut short before its links", good.substr(0, 8 + 3 * 16384 + 2) },
	};
	for (const Bad &b : bad)
	{
		TrackGraph g;
		const bool ok = load(dir, track_file(names, b.tail), g);
		check(ok && g.stations.size() == 4 && g.stations[1].name == "Beta" && g.station_icons.empty() && with_badges(g) == 0 && g.game_index.size() == 2, b.what);
	}
	{
		TrackGraph g;
		check(load(dir, track_file({}, icons(pics, {})), g) && g.station_icons.empty(), "icons without stations are not kept");
	}
	{
		// a file that loaded with icons, then one without: nothing of the old icons is left
		TrackGraph g;
		const bool a = load(dir, track_file(names, good), g);
		const bool b = load(dir, track_file(names, ""), g);
		check(a && b && g.station_icons.empty() && with_badges(g) == 0, "a file without icons after one with them leaves none");
	}
}

// ---- the lines of a long name
static std::vector<std::wstring> lines(const std::wstring &text, int room)
{
	// (every letter ten wide: what is tested is where the lines break, not a font)
	const auto wide = [](const wchar_t *, int n) { return n * 10; };
	std::vector<std::wstring> out;
	for (const board::Line &l : board::lines_of(text.c_str(), int(text.size()), room, wide))
		out.push_back(text.substr(size_t(l.from), size_t(l.n)));
	return out;
}
static void test_lines()
{
	printf("the lines of a long name\n");
	using V = std::vector<std::wstring>;
	check(lines(L"Vaughan Metropolitan Centre", 200) == V({ L"Vaughan Metropolitan", L"Centre" }), "broken at spaces, which are not drawn");
	check(lines(L"Saint-L\x00E9onard\x2013Montr\x00E9" L"al-Nord", 240) == V({ L"Saint-L\x00E9onard\x2013Montr\x00E9" L"al-", L"Nord" }), "after a hyphen or a dash, never inside a word with an accent");
	check(lines(L"Longueuil\x2013Universit\x00E9-de-Sherbrooke", 250) == V({ L"Longueuil\x2013Universit\x00E9-de-", L"Sherbrooke" }), "as much on a line as fits");
	check(lines(L"Anse-\x00E0-l\x2019Orme", 50) == V({ L"Anse-", L"\x00E0-", L"l\x2019Orme" }), "what cannot be broken is a line of its own, too wide");
	check(lines(L"\x5317\x4EAC\x5927\x5174\x56FD\x9645\x673A\x573A\x7AD9", 50) == V({ L"\x5317\x4EAC\x5927\x5174\x56FD", L"\x9645\x673A\x573A\x7AD9" }), "between ideographs");
	check(lines(L"\x673A\x573A\xFF08T3\xFF09\x7AD9", 30) == V({ L"\x673A\x573A", L"\xFF08T3\xFF09", L"\x7AD9" }), "not after a bracket that opens nor before one that closes");
	check(lines(L"  Union   Station  ", 60) == V({ L"Union", L"Station" }), "spaces at the ends of lines are left out");
	check(lines(L"Union", 200) == V({ L"Union" }) && lines(L"", 200).empty() && lines(L"   ", 200).empty(), "a short name is one line, an empty one none");
	// nothing of a name is lost, whatever the room
	bool whole = true;
	const std::wstring name = L"ION Operations, Maintenance and Storage Facility \x2013 Waterloo/Kitchener (East-West)";
	for (int room = 10; room <= 900; room += 10)
	{
		std::wstring joined, plain;
		for (const std::wstring &l : lines(name, room))
			joined += l;
		for (wchar_t c : name)
			if (c != L' ')
				plain += c;
		std::wstring got;
		for (wchar_t c : joined)
			if (c != L' ')
				got += c;
		whole = whole && got == plain;
	}
	check(whole, "every letter of a name is on some line, whatever the room");
}

// ---- the picture of boards
static void test_picture()
{
	printf("the picture of boards\n");
	TrackGraph g;
	for (int i = 0; i < 70; ++i)
	{
		TrackStation s;
		s.name = i == 3 ? "" : (i % 5 == 0 ? "Saint-L\xC3\xA9onard\xE2\x80\x93Montr\xC3\xA9" "al-Nord Maintenance and Storage Facility" : "Station " + std::to_string(i));
		g.stations.push_back(s);
	}
	g.station_icons.resize(3);
	for (int k = 0; k < 3; ++k)
		for (int i = 0; i < StationIcon::side * StationIcon::side; ++i)
		{
			uint8_t *p = g.station_icons[size_t(k)].rgba + i * 4;
			p[0] = k == 0 ? 255 : 0; p[1] = k == 1 ? 255 : 0; p[2] = k == 2 ? 255 : 0; p[3] = k == 2 ? 0 : 255; // red, green, and one wholly clear
		}
	g.stations[0].badges = { 0 };
	g.stations[1].badges = { 0, 1 };
	g.stations[2].badges = { 0, 1, 0, 1, 0, 1, 0, 1, 0 };
	g.stations[3].badges = { 1 };       // an icon and no name
	g.stations[4].badges = { 7 };       // a picture the graph does not have
	const auto level0 = [](int rows) { return size_t(board::stride) * board::height * size_t(rows) * 4; };
	const auto cell = [](const board::Atlas &a, int slot) { return a.pixels.data() + (size_t(slot / board::cols) * board::height * board::stride + size_t(slot % board::cols) * board::width) * 4; };
	const auto has = [&](const uint8_t *c, int x0, int x1, bool (*is)(const uint8_t *)) {
		for (int y = 8; y < board::height - 8; ++y) // (inside the rim)
			for (int x = x0; x < x1; ++x)
				if (is(c + (size_t(y) * board::stride + size_t(x)) * 4))
					return true;
		return false;
	};
	const auto red = [](const uint8_t *p) { return p[0] > 200 && p[1] < 60 && p[2] < 60; };
	const auto green = [](const uint8_t *p) { return p[0] < 60 && p[1] > 200 && p[2] < 60; };
	const auto ink = [](const uint8_t *p) { return p[0] > 200 && p[1] > 200 && p[2] > 200; };
	{
		board::Atlas a;
		board::render(g, {}, a);
		check(a.rows == 0 && a.pixels.empty() && a.pack.empty(), "no stations, no picture");
	}
	const int counts[] = { 1, 4, 5, 8, 9, 33, 64 }, rows_for[] = { 1, 1, 2, 2, 4, 16, 16 };
	bool sizes = true, levels = true, opaque = true;
	for (int k = 0; k < 7; ++k)
	{
		std::vector<int32_t> ids;
		for (int i = 0; i < counts[k]; ++i)
			ids.push_back(i);
		board::Atlas a;
		board::render(g, ids, a);
		sizes = sizes && a.rows == rows_for[k] && a.pixels.size() >= level0(a.rows) && a.pack.size() == size_t(1024) * 32 * size_t(a.rows) * 4 && a.pack.size() <= size_t(1024) * 512 * 4;
		// every level is whole, down to boards eight pixels wide: what the add-on hands the card (take_names)
		size_t at = 0;
		int n = 0;
		for (int w = board::stride, h = board::height * a.rows; h > 0 && at + size_t(w) * size_t(h) * 4 <= a.pixels.size(); w /= 2, h /= 2, ++n)
			at += size_t(w) * size_t(h) * 4;
		levels = levels && at == a.pixels.size() && n == 7;
		for (int i = 0; i < counts[k] && opaque; ++i)
			for (int y = 0; y < board::height && opaque; y += 9)
				for (int x = 0; x < board::width; x += 7)
					opaque = opaque && cell(a, i)[(size_t(y) * board::stride + size_t(x)) * 4 + 3] == 255;
	}
	check(sizes, "as many rows as the stations need, and the shader pack's copy a quarter as wide and tall");
	check(levels, "seven levels, each whole");
	check(opaque, "every board in use is opaque");
	{
		std::vector<int32_t> ids = { 0, 1, 2, 3, 4, 5, 6, -1, 700 };
		board::Atlas a;
		board::render(g, ids, a);
		check(a.rows == 4, "nine boards, four rows");
		check(has(cell(a, 0), 0, 110, red) && !has(cell(a, 0), 110, board::width, red) && has(cell(a, 0), 110, board::width, ink), "one icon at the left, the name beside it");
		check(has(cell(a, 1), 0, 90, red) && has(cell(a, 1), 90, 170, green) && has(cell(a, 1), 170, board::width, ink), "two icons, then the name");
		check(has(cell(a, 2), 20, board::width - 20, red) && has(cell(a, 2), 20, board::width - 20, green), "nine icons in a row under the name");
		check(has(cell(a, 3), 0, 110, green) && !has(cell(a, 3), 110, board::width - 8, ink), "an icon without a name is drawn alone");
		check(!has(cell(a, 4), 8, 100, red) && !has(cell(a, 4), 8, 100, green) && has(cell(a, 4), 110, board::width, ink), "a picture the file does not have is left out, the name stays");
		check(has(cell(a, 5), 20, board::width - 20, ink), "a long name is drawn");
		check(cell(a, 7)[3] == 0 && cell(a, 8)[3] == 0, "a board for no station stays clear (the shader shows it plain)");
		// the pack's copy is the same boards: red where the icon of the first is
		bool pack_red = false;
		for (int y = 4; y < 28; ++y)
			for (int x = 4; x < 55; ++x)
				pack_red = pack_red || red(a.pack.data() + (size_t(y) * 1024 + size_t(x)) * 4);
		check(pack_red, "the shader pack's copy carries the icons");
	}
	{
		// more stations than boards: the first sixty-four are drawn
		std::vector<int32_t> ids;
		for (int i = 0; i < 70; ++i)
			ids.push_back(i);
		board::Atlas a;
		board::render(g, ids, a);
		check(a.rows == 16 && a.pixels.size() >= level0(16) && cell(a, 63)[3] == 255, "never more than sixty-four boards");
	}
}

int main(int argc, char **argv)
{
	std::error_code ec;
	const fs::path dir = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path(ec) / "n3d_station_board_test";
	fs::create_directories(dir, ec);
	test_file(dir);
	test_lines();
	test_picture();
	fs::remove(dir / "tracks.bin", ec);
	printf("%s (%d failed)\n", failures == 0 ? "all passed" : "FAILED", failures);
	return failures == 0 ? 0 : 1;
}
