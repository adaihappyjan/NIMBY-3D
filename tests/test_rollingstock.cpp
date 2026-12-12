// Offline test of what src/rollingstock.h does with lists no mod should have. A mod.txt comes from the
// Workshop, written by anyone: whatever it says, the game the add-on runs in must not go down over it,
// stand still for it, or take the machine's memory. Each case here did one of those before the limits
// (kStockUnits and those beside it) were there; the lists of the mods there are must read as before,
// which tests/test_vehicles.cpp and tests/test_identity.cpp show.
// Usage: test_rollingstock
#include "../src/rollingstock.h"
#include "../src/trains.h"

#include <windows.h>

#include <cctype>
#include <chrono>
#include <clocale>
#include <cstdio>
#include <cstring>
#include <string>

using namespace n3d;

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
static void read(RollingStock &rs, const std::string &text, const char *mod)
{
	rs.add_text(text.data(), text.size(), mod);
}
static int32_t named(const RollingStock &rs, const char *id)
{
	for (size_t u = 0; u < rs.units.size(); ++u)
		if (rs.units[u].id == id)
			return int32_t(u);
	return -1;
}

// A train's pattern tried against the compositions on a thread with a stack of `stack_kb`: the game's
// render thread has what stack the game gave it, and the matcher calls itself once an entry.
struct Fit
{
	const RollingStock *rs = nullptr;
	std::vector<uint64_t> keys;
	std::vector<int32_t> told;
	int ways = -1;
};
static DWORD WINAPI fit_thread(void *p)
{
	Fit &f = *static_cast<Fit *>(p);
	const std::unordered_map<uint64_t, int32_t> known;
	f.ways = f.rs->units_by_pattern(f.keys, known, f.told);
	return 0;
}
// false: the thread did not come back as a thread does (it ran off its stack)
static bool fit_on_small_stack(Fit &f, size_t stack_kb)
{
	HANDLE h = CreateThread(nullptr, stack_kb * 1024, fit_thread, &f, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
	if (h == nullptr)
		return false;
	WaitForSingleObject(h, INFINITE);
	DWORD code = 1;
	GetExitCodeThread(h, &code);
	CloseHandle(h);
	return code == 0;
}

int main()
{
	setvbuf(stdout, nullptr, _IONBF, 0);

	printf("a composition of thousands of units in order\n");
	{
		// 40000 units in order, each there or not: 320 KB of a list. The matcher went one call deeper for
		// each and ran off the end of the stack - the game went down, no exception to catch - with some
		// 5000 of them on a stack of 1 MB.
		std::string txt = "[TrainUnit]\nid=u\nlength=20\n[TrainUnit]\nid=v\nlength=21\n[Train]\nid=t\ncomposition_1=c1,name";
		for (int i = 0; i < 40000; ++i)
			txt += ",u 0 1";
		txt += "\ncomposition_2=c2,name,u,v 1 2 4\n";
		RollingStock rs;
		read(rs, txt, "hostile");
		rs.finish();
		check(rs.left_out.compositions == 1 && rs.compositions.size() == 1 && rs.compositions[0].id == "c2" && rs.compositions[0].entries.size() == 2,
			"left out whole and counted; the composition beside it is kept");
		Fit f;
		f.rs = &rs;
		f.keys = { 11, 22, 22 };
		check(fit_on_small_stack(f, 256) && f.ways == 1 && f.told.size() == 3 && f.told[0] == named(rs, "u") && f.told[1] == named(rs, "v") && f.told[2] == f.told[1],
			"a train's cars are still told by the composition that is kept");
		// as many as a composition may have: kept, and tried without running out of a small stack
		std::string most = "[Train]\nid=t2\ncomposition_1=c3,name";
		for (size_t i = 0; i < kCompositionEntries; ++i)
			most += ",u 0 1";
		most += "\n";
		read(rs, most, "hostile");
		rs.finish();
		check(rs.left_out.compositions == 1 && rs.compositions.size() == 2 && rs.compositions[1].entries.size() == kCompositionEntries, "one of as many units as a composition may have is kept");
		Fit deep;
		deep.rs = &rs;
		deep.keys = { 11, 22, 33, 44 };
		check(fit_on_small_stack(deep, 256) && deep.ways == 0, "and tried, every entry deep, on a stack of 256 KB: it comes back (and fits nothing)");
		// compositions put together another way than by reading a list: the matcher itself does not try
		// one of more entries than that, whatever the reader let through
		RollingStock::Composition big;
		big.mod = "hostile";
		big.id = "big";
		big.entries.assign(40000, RollingStock::CompEntry{ 0, 0, 1 });
		rs.compositions.push_back(big);
		Fit past;
		past.rs = &rs;
		past.keys = { 11, 22, 33, 44 };
		check(fit_on_small_stack(past, 256) && past.ways == 0, "a composition of 40000 entries put straight among the others is not tried: no call 40000 deep");
		Fit same;
		same.rs = &rs;
		same.keys.assign(40, 7);
		const double t0 = now();
		const bool back = fit_on_small_stack(same, 256);
		check(back && now() - t0 < 10.0, "forty cars of one unit against them all: an answer (too many ways to tell is none), not a wait");
	}

	printf("counts no train has\n");
	{
		// (the first of these were read with atoi, whose answer past an int's end is anyone's; the sums of
		// them ran past an int's end as well)
		const char *txt = "[TrainUnit]\nid=u\nlength=20\n"
						  "[Train]\nid=t\n"
						  "composition_1=c1,name,u 1 5 999999999999999999999\n"
						  "composition_2=c2,name,u 2000000000 2000000000 2000000000,u 2000000000\n"
						  "composition_3=c3,name,u 5000\n"
						  "composition_4=c4,name,u 3 2 1\n"
						  "car_id=u\nmin_cars=-2147483648\nmax_cars=64\n";
		RollingStock rs;
		read(rs, txt, "hostile");
		rs.finish();
		check(rs.left_out.compositions == 2 && rs.compositions.size() == 3, "an entry asking for more of a unit than any train has cars: its composition left out and counted");
		check(rs.compositions.size() == 3 && rs.compositions[0].entries[0].lo == 1 && rs.compositions[0].entries[0].hi == 1 &&
			  rs.compositions[1].entries[0].lo == 3 && rs.compositions[1].entries[0].hi == 3 &&
			  rs.compositions[2].entries[0].lo == 0 && rs.compositions[2].entries[0].hi == 64,
			"a most past all sense, or under its least, is the least; the older form's least, as low as a number goes, is none");
		std::vector<int32_t> told;
		const std::unordered_map<uint64_t, int32_t> known;
		check(rs.units_by_pattern({ 7, 7, 7 }, known, told) > 0 && told[0] == 0 && told[2] == 0, "three cars of the unit are told by what is kept");
	}

	printf("a unit longer than a sprite can say\n");
	{
		// A sprite's span is a unit's length over its picture's width in 16384ths, in sixteen bits: four
		// times the width and more does not fit. Converted as it was, 130 m came out as the span of a
		// unit of 10 m (70997 - 65536), and the two were taken for each other.
		const char *txt = "[TrainUnit]\nid=short\nlength=10\ntags=coach\n[TrainUnit]\nid=long\nlength=130\ntags=locomotive\n"
						  "[TrainUnit]\nid=endless\nlength=3e38\ntex_m_width=0.001\n";
		RollingStock rs;
		read(rs, txt, "m");
		rs.finish();
		const int32_t s = named(rs, "short"), l = named(rs, "long"), e = named(rs, "endless");
		check(s >= 0 && l >= 0 && e >= 0 && rs.units[size_t(s)].span() == 5461 && rs.units[size_t(l)].span() == 65535 && rs.units[size_t(e)].span() == 65535,
			"its span is the largest there is, not what is left of it after sixteen bits");
		check(rs.units_of_span(5461).size() == 1 && rs.units_of_span(5461)[0] == uint32_t(s) && !rs.kind_of_span(5461).power,
			"a car of 10 m is the unit of 10 m, not one of the two with the locomotive of 130 m");
		check(rs.units_of_span(65535).size() == 2 && rs.units_of_span(65534).size() == 2 && rs.units_of_span(0).empty() && !rs.kind_of_span(0).known,
			"the largest span is beside the one under it, and not, round the end of the numbers, beside none at all");
	}

	printf("a train of many parts and many tags\n");
	{
		// Each unit of a train takes the train's tags. Kept as text, every tag once for every part, 20000
		// parts and 2000 tags - a list of 150 KB - were forty million strings: gigabytes, and the game
		// stood still while they were made.
		std::string txt = "[TrainUnit]\nid=in\nlength=20\n[TrainUnit]\nid=out\nlength=20\n[Train]\nid=t\ntags=";
		for (int i = 0; i < 2000; ++i)
			txt += "tag" + std::to_string(i) + ",";
		txt += "metro,third-rail,electric\ncomposition_1=c1,name,in";
		for (int i = 0; i < 20000; ++i)
			txt += ",p" + std::to_string(i);
		txt += "\n";
		RollingStock rs;
		const double t0 = now();
		read(rs, txt, "m");
		rs.finish();
		const double took = now() - t0;
		printf("  (read and worked out in %.0f ms)\n", took * 1000.0);
		const int32_t in = named(rs, "in"), out = named(rs, "out");
		check(took < 10.0, "read and worked out without a wait");
		check(in >= 0 && rs.units[size_t(in)].cls == car_class::metro && rs.units[size_t(in)].electric && !rs.units[size_t(in)].overhead,
			"a unit of the train is what the train's tags say: a metro, electric, from a third rail");
		check(out >= 0 && rs.units[size_t(out)].cls == car_class::emu && !rs.units[size_t(out)].electric, "a unit of no train takes none of them");
	}

	printf("more units, trains and compositions than the lists may hold\n");
	{
		RollingStock rs;
		const auto list_of = [](const char *prefix, size_t count) {
			std::string t;
			for (size_t i = 0; i < count; ++i)
				t += std::string("[TrainUnit]\nid=") + prefix + std::to_string(i) + "\nlength=20\n";
			return t;
		};
		read(rs, list_of("a", kListUnits + 904), "one");
		check(rs.units.size() == kListUnits && rs.left_out.units == 904, "one list: no more than a list may hold, the rest counted");
		check(rs.units_of_span(0).empty(), "(before finish() nothing is of any span)");
		size_t lists = 1;
		while (rs.units.size() < kStockUnits && lists < 100)
			read(rs, list_of("b", kListUnits), ("more" + std::to_string(lists++)).c_str());
		const size_t asked = kListUnits + 904 + (lists - 1) * kListUnits;
		read(rs, list_of("c", 10), "last");
		read(rs, "[TrainUnit]\nid=" + std::string(kUnitIdBytes + 1, 'x') + "\nlength=20\n", "last");
		check(rs.units.size() == kStockUnits && rs.left_out.units == asked + 11 - kStockUnits, "all lists together: no more than they may hold, and no id longer than one may be");
		// trains and compositions
		std::string trains;
		for (size_t i = 0; i < kStockTrains + 100; ++i)
			trains += "[Train]\nid=t" + std::to_string(i) + "\ncomposition_1=c" + std::to_string(i) + ",name,a0\n";
		read(rs, trains, "one");
		const double t0 = now();
		rs.finish();
		const double took = now() - t0;
		printf("  (%zu units, %zu trains, %zu compositions worked out in %.0f ms)\n", rs.units.size(), rs.train_count(), rs.compositions.size(), took * 1000.0);
		check(rs.train_count() == kStockTrains && rs.left_out.trains == 100 && rs.compositions.size() == kStockTrains && rs.left_out.compositions == 100,
			"trains and compositions: as many as there may be, the rest counted");
		// every one of them of one length: asked for every car of every picture
		const uint16_t span = rs.units[0].span();
		const std::vector<uint32_t> &first = rs.units_of_span(span), &again = rs.units_of_span(span);
		check(first.size() == kStockUnits && &first == &again && !rs.span_of_one_mod(span), "the units of a span are the list made once, not a copy of twenty thousand for every car");
		const double t1 = now();
		size_t seen = 0;
		for (int car = 0; car < 400 * 60; ++car)
			seen += rs.units_of_span(span).size() + (rs.span_of_one_mod(uint16_t(span + 1)) ? 1 : 0);
		check(seen >= size_t(400) * 60 * kStockUnits && now() - t1 < 1.0, "asked for four hundred cars, sixty pictures: no time to speak of");
		check(rs.units_of_span(uint16_t(span + 1)).size() == kStockUnits && rs.units_of_span(uint16_t(span + 2)).empty(), "a span one off has them too; two off, none");
	}

	printf("a screen full of cars among twenty thousand units of their length\n");
	{
		// Five mods of 3990 coaches of 20 m each, and a locomotive each of a length no other has. Fifty
		// trains on screen, each mod0's locomotive, six coaches and a cab car: the train is sure to be
		// mod0's by its locomotive, so each coach is one of mod0's 3991 units of 20 m. Sifted out of the
		// twenty thousand for every car, that took 64 ms a picture (measured); it is counted with the lists.
		RollingStock rs;
		for (int m = 0; m < 5; ++m)
		{
			std::string t = "[TrainUnit]\nid=loco\nlength=" + std::to_string(15 + m) + "\ntags=locomotive\n";
			if (m == 0)
				t += "[TrainUnit]\nid=cab_car\nlength=20\ntags=coach,end-of-train\n";
			for (int i = 0; i < 3990; ++i)
				t += "[TrainUnit]\nid=u" + std::to_string(i) + "\nlength=20\ntags=coach\n";
			read(rs, t, ("mod" + std::to_string(m)).c_str());
		}
		rs.finish();
		const int32_t loco = 0, cab_car = 1;
		const uint16_t coach = rs.units[2].span();
		std::vector<Car> cars(400);
		for (size_t k = 0; k < cars.size(); ++k)
		{
			cars[k].span = k % 8 == 0 ? rs.units[size_t(loco)].span() : coach;
			cars[k].layer = uint16_t(1 + k % 8); // (a picture for each place in the train)
			cars[k].train = uint16_t(k / 8);
			cars[k].head = k % 8 == 0;
			cars[k].tail = k % 8 == 7;
		}
		std::unordered_map<uint32_t, int32_t> pictures, guesses;
		const double t0 = now();
		for (int picture = 0; picture < 60; ++picture)
			rs.identify(cars, pictures, &guesses);
		const double took = now() - t0;
		printf("  (%zu units, %zu of the coaches' length; sixty pictures of 400 cars told in %.1f ms)\n", rs.units.size(), rs.units_of_span(coach).size(), took * 1000.0);
		bool heads = true, tails = true, middles = true;
		for (size_t k = 0; k < cars.size(); ++k)
			if (k % 8 == 0)
				heads = heads && cars[k].unit == loco;
			else if (k % 8 == 7)
				tails = tails && cars[k].unit == cab_car;
			else
				middles = middles && cars[k].unit < 0;
		check(rs.units_of_span(coach).size() == 5 * 3990 + 1 && rs.left_out.units == 0 && took < 1.0, "sixty pictures of four hundred such cars: no time to speak of");
		check(heads && tails && middles, "each train's locomotive is told by its length, its last car is the one unit of that length with a cab, its coaches could be any of 3990");
		check(rs.unit_of_span(uint32_t(cab_car), coach) && rs.unit_of_span(uint32_t(cab_car), uint16_t(coach + 1)) && !rs.unit_of_span(uint32_t(loco), coach) && !rs.unit_of_span(99999u, coach) &&
			  rs.span_has_mod(coach, { "nobody", "mod3" }) && !rs.span_has_mod(rs.units[size_t(loco)].span(), { "mod3" }),
			"whether a unit is of a length, and whether a mod has a unit of it, are asked without going through them");
	}

	printf("a list that cannot be read through\n");
	{
		// (the add-on reads each list in a try block: what one had added when the memory ran out is taken back)
		RollingStock rs;
		read(rs, "[TrainUnit]\nid=a\nlength=20\n[TrainUnit]\nid=b\nlength=25\n[Train]\nid=t\ncomposition_1=c,name,a,b 1 4\n", "good");
		const RollingStock::Mark mark = rs.mark();
		read(rs, "[TrainUnit]\nid=x\nlength=20\n[TrainUnit]\nid=y\nlength=25\n[TrainUnit]\nid=z\nlength=26\n[Train]\nid=t\ncomposition_1=c,name,x,y 1 4\n", "half");
		check(rs.units.size() == 5 && rs.train_count() == 2, "(two lists read)");
		rs.rewind(mark);
		rs.finish();
		check(rs.units.size() == 2 && rs.train_count() == 1 && rs.compositions.size() == 1 && named(rs, "x") < 0 && rs.units_of_span(rs.units[0].span()).size() == 1,
			"taken back to where it stood before the second: the first list as if it were the only one");
	}

	printf("the game's locale\n");
	{
		// The game sets the player's locale; isspace and isdigit follow it. In a Western European one the
		// byte A0 is a blank and B2 a digit: A0 ends "a grave" and one Chinese character in 64 in UTF-8.
		const char *set = setlocale(LC_ALL, "English_United States.1252");
		if (set == nullptr)
			set = setlocale(LC_ALL, ".1252");
		if (set == nullptr || isspace(0xA0) == 0)
			printf("    (no locale here in which the byte A0 is a blank: the same checks, in the C locale)\n");
		const char *txt = "[TrainUnit]\nid=caf\xC3\xA0\nlength=20\ntags=coach\xC3\xA0 ,  metro\n[TrainUnit]\nid=\xE5\x88\x97\xE8\xBD\xA6\xE4\xB8\xA0\nlength=21\n"
						  "[Train]\nid=t\ncomposition_1=c,name,caf\xC3\xA0 \xB2 3\n";
		RollingStock rs;
		read(rs, txt, "m");
		rs.finish();
		check(rs.units.size() == 2 && rs.units[0].id == "caf\xC3\xA0" && rs.units[1].id == "\xE5\x88\x97\xE8\xBD\xA6\xE4\xB8\xA0",
			"an id ending in the byte A0 is read whole");
		check(rs.units[0].tags.size() == 2 && rs.units[0].tags[0] == "coach\xC3\xA0" && rs.units[0].tags[1] == "metro" && rs.units[0].cls == car_class::metro, "and so is a tag");
		check(rs.compositions.size() == 1 && rs.compositions[0].entries.size() == 1 && rs.compositions[0].entries[0].lo == 3 && rs.compositions[0].entries[0].hi == 3,
			"a composition names it, and the byte B2 after it is no number");
		setlocale(LC_ALL, "C");
	}

	printf("%s (%d failed)\n", failures == 0 ? "all passed" : "FAILED", failures);
	return failures == 0 ? 0 : 1;
}
