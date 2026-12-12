// Offline test of src/car_identity.h: what each of the game's unit hashes is (how sure, from where,
// revoked when contradicted, the file), which car of a frame was which car of the frame before, and
// what a car keeps of it. The cases the 3D view got wrong in the game: a VIA LRC train beside and
// across a GO train (their coaches equally long), only the middle cars of a train in view, a train
// that reverses, one running from the ground onto a viaduct, zooming in and out, and a restart with
// the file of hashes read back.
#include "../src/car_identity.h"

#include <cctype>
#include <clocale>
#include <cstdio>

using namespace n3d;

static int failures = 0;
static void check(bool ok, const char *what)
{
	printf("  %s: %s\n", ok ? "PASS" : "FAIL", what);
	failures += ok ? 0 : 1;
}

// the two mods, as their mod.txt have them (lengths, tags; the LRC's own composition has a locomotive at each end)
static void catalogue(RollingStock &rs)
{
	const char *go = "[TrainUnit]\nid=mp40_bl\nlength=20.73\ntags=locomotive,diesel\n"
					 "[TrainUnit]\nid=bilevel1\nlength=25.91\ntags=coach\n"
					 "[TrainUnit]\nid=bicab1\nlength=25.91\ntags=coach,end-of-train\n"
					 "[TrainMultipleUnit]\nid=go\ncomposition=go,GO,mp40_bl,bilevel1 1 6 10,bicab1\n";
	const char *lrc = "[TrainUnit]\nid=Ago_LRC_Loco_F\nlength=19.41\ntags=locomotive\n"
					  "[TrainUnit]\nid=Ago_LRC_Loco_R\nlength=19.41\ntags=locomotive\n"
					  "[TrainUnit]\nid=Ago_LRC_Car\nlength=25.91\ntags=coach\n"
					  "[TrainUnit]\nid=Ago_LRC_Car_R\nlength=25.91\ntags=coach\n"
					  "[TrainMultipleUnit]\nid=lrc\ncomposition=lrc,LRC,Ago_LRC_Loco_F,Ago_LRC_Car 1 5 8,Ago_LRC_Car_R,Ago_LRC_Loco_R\n";
	rs.add_text(go, strlen(go), "2388066983");
	rs.add_text(lrc, strlen(lrc), "2489524731");
	rs.finish();
}
static int32_t named(const RollingStock &rs, const char *id)
{
	for (size_t u = 0; u < rs.units.size(); ++u)
		if (rs.units[u].id == id)
			return int32_t(u);
	return -1;
}

// a car of a train running along x (or y), `k` cars from its head, `len` metres a car
static TrackedCar car_at(double x, double y, double len, bool along_x, uint32_t livery, uint16_t span, uint8_t group = 1)
{
	TrackedCar t;
	t.x = x; t.y = y;
	t.ax = float(along_x ? len * 0.5 : 0.0);
	t.ay = float(along_x ? 0.0 : len * 0.5);
	t.half_width = 1.6f;
	t.front_at_a = true;
	t.c1 = livery; t.c2 = livery ^ 0xFFFFFFu;
	t.span = span;
	t.group = group;
	return t;
}

int main()
{
	RollingStock rs;
	catalogue(rs);
	const int32_t mp40 = named(rs, "mp40_bl"), bilevel = named(rs, "bilevel1"), bicab = named(rs, "bicab1");
	const int32_t loco_f = named(rs, "Ago_LRC_Loco_F"), lrc_car = named(rs, "Ago_LRC_Car"), lrc_car_r = named(rs, "Ago_LRC_Car_R");
	const uint16_t coach_span = rs.units[size_t(bilevel)].span(), loco_span = rs.units[size_t(loco_f)].span(), mp40_span = rs.units[size_t(mp40)].span();

	printf("the catalogue\n");
	check(rs.units[size_t(lrc_car)].span() == coach_span && rs.units_of_span(coach_span).size() == 4,
		"an LRC coach and a GO BiLevel coach are of one span: their length cannot tell them apart");
	check(sure_mods(rs, { loco_span, coach_span, coach_span }) == std::vector<std::string>{ "2489524731" },
		"an LRC train in view: sure to be the LRC mod's by its locomotive's length (its coaches' could be either)");
	check(other_mod(rs, bilevel, coach_span, { "2489524731" }) && !other_mod(rs, lrc_car, coach_span, { "2489524731" }),
		"a coach of a train sure to be the LRC's is not a BiLevel");

	printf("a player's LRC train that only the GO composition fits\n");
	{
		UnitBook book;
		// Loco_F, Car x3, Car_R: the LRC's own composition wants a locomotive at each end; GO's fits,
		// either way round (so its ends are not told, its coaches are)
		const std::vector<uint64_t> keys = { 0xA1, 0xB2, 0xB2, 0xB2, 0xC3 };
		std::vector<int32_t> told;
		const int ways = rs.units_by_pattern(keys, book.settled(), told);
		check(ways > 0 && told[1] == bilevel && told[0] < 0 && told[4] < 0, "the pattern alone tells its coaches GO BiLevels (as the game's file had it)");
		book.told_by_fit(keys, told, rs);
		check(book.sure(0xB2) == kHashSession && book.unit(0xB2, kHashVerified) < 0, "a fit is only for this session");
		const std::vector<std::string> none;
		check(!may_apply(*book.find(0xB2), rs, coach_span, none),
			"only middle coaches in view: the fit's BiLevel is not given (the length could be an LRC's, nothing backs GO)");
		const std::vector<std::string> lrc_mods = sure_mods(rs, { loco_span, coach_span, coach_span, coach_span, coach_span });
		check(!may_apply(*book.find(0xB2), rs, coach_span, lrc_mods), "the train's locomotive in view, sure to be the LRC's: not given either");
		// seen lined up in a train sure to be the LRC's: revoked at once
		Sighting s;
		s.train = 1; s.at = 10.0; s.span = coach_span; s.mods = &lrc_mods;
		book.sighted(0xB2, s, rs);
		check(book.find(0xB2) == nullptr && book.revoked == 1, "seen lined up in a train sure to be the LRC's: the BiLevel hash revoked");
		std::vector<int32_t> again;
		rs.units_by_pattern(keys, book.settled(), again);
		book.told_by_fit(keys, again, rs);
		check(book.find(0xB2) == nullptr && book.refused_fits == 1, "the same fit is not taken again");
		// the old file's line for it
		UnitBook old;
		old.load_text("0000000000000b2b 2388066983/bilevel1 composition\n", rs);
		check(old.sure(0xB2B) == kHashHint && old.unit(0xB2B) < 0, "the old file's 'composition' line: a hint, not given to any car");
		old.sighted(0xB2B, s, rs);
		check(old.find(0xB2B) == nullptr, "seen in a train sure to be the LRC's: that hint is revoked, not borne out");
	}

	printf("a GO train: its locomotive by its sprite, its coaches by the fit, borne out on screen\n");
	{
		UnitBook book;
		Sighting s;
		s.train = 5; s.span = mp40_span; s.sprite_unit = mp40; // (no other unit is as long: its sprite is sure)
		const std::vector<std::string> mods = sure_mods(rs, { mp40_span, coach_span, coach_span, coach_span, coach_span });
		s.mods = &mods;
		s.at = 1.0; book.sighted(0x60, s, rs);
		s.at = 2.0; book.sighted(0x60, s, rs);
		check(book.find(0x60) != nullptr && book.find(0x60)->votes.size() == 1 && book.find(0x60)->votes[0].n == 1, "two sightings of one train within three seconds are one");
		for (int k = 1; k < 6; ++k)
		{
			s.at = 1.0 + 4.0 * k;
			book.sighted(0x60, s, rs);
		}
		check(book.sure(0x60) == kHashVerified && book.dirty, "six sightings by its own sprite: the locomotive's hash verified (and to be written down)");
		const std::vector<uint64_t> keys = { 0x60, 0x61, 0x61, 0x61, 0x62 };
		std::vector<int32_t> told;
		rs.units_by_pattern(keys, book.settled(), told);
		check(told[1] == bilevel && told[4] == bicab, "its locomotive known, the fit tells its coaches and its cab car");
		book.told_by_fit(keys, told, rs);
		const std::vector<std::string> record_mods = { rs.units[size_t(book.unit(0x60))].mod };
		check(may_apply(*book.find(0x61), rs, coach_span, record_mods), "only middle coaches in view: given, its record's verified locomotive being GO's");
		check(!may_apply(*book.find(0x61), rs, coach_span, { "2489524731" }), "...but not to a train sure to be the LRC's");
		HashEntry verified = *book.find(0x61);
		verified.sure = uint8_t(kHashVerified);
		check(may_apply(verified, rs, coach_span, { "2489524731" }), "a verified hash is given whatever the train's lengths suggest (one mod's locomotive may haul another's coaches)");
		Sighting c;
		c.train = 5; c.span = coach_span; c.mods = &mods;
		c.at = 30.0; book.sighted(0x61, c, rs);
		c.at = 40.0; book.sighted(0x61, c, rs);
		check(book.sure(0x61) == kHashVerified, "the coaches' hash seen twice in a train sure to be GO's: verified");
		// the cab car's hash seen against a car of another length: revoked, and what its fit told with it
		const int before = book.revoked;
		c.span = loco_span; c.mods = nullptr; c.at = 50.0;
		book.sighted(0x62, c, rs);
		check(book.find(0x62) == nullptr && book.revoked == before + 1 && book.sure(0x61) == kHashVerified,
			"the cab car's hash against a car of another length: revoked (what is verified on its own stays)");
	}

	printf("the cars' own sprites, and one unit one hash\n");
	{
		UnitBook book;
		Sighting s;
		s.span = mp40_span;
		s.sprite_unit = mp40;
		// a hash voted the locomotive three times by a train counted one car off (twice), and the
		// right one six times: the right one verified, the other back to a hint
		for (int k = 0; k < 3; ++k)
		{
			s.train = 100 + uint64_t(k); s.at = 10.0 * k;
			book.sighted(0x77, s, rs);
		}
		check(book.unit(0x77) == mp40 && book.find(0x77)->from == hash_from::cars, "three sightings by the sprite: the session's");
		for (int k = 0; k < 6; ++k)
		{
			s.train = 200 + uint64_t(k); s.at = 100.0 + 10.0 * k;
			book.sighted(0x78, s, rs);
		}
		check(book.sure(0x78) == kHashVerified && book.sure(0x77) == kHashHint, "six: verified; the other hash claiming that unit (only the session's) back to a hint");
		check(book.unit(0x77) < 0 && book.demoted >= 1, "the hint is not given");
		// the sprite says one thing, the hash another: revoked
		s.sprite_unit = bicab; s.span = coach_span; s.train = 300; s.at = 500;
		UnitBook b2;
		b2.load_text("n3d-units 2\n0000000000000099 2388066983/bilevel1 from=composition sure=90 seen=3\n", rs);
		b2.sighted(0x99, s, rs);
		check(b2.find(0x99) == nullptr || b2.find(0x99)->unit != bilevel, "a verified hash its car's own picture contradicts is revoked");
		// two hashes of one sureness claiming one unit: both kept (a polluted one cannot push out the right one)
		UnitBook b3;
		const std::vector<uint64_t> lrc_keys = { 0xA1, 0xB2, 0xB2, 0xB2, 0xC3 }, go_keys = { 0xD1, 0xE2, 0xE2, 0xE2, 0xF3 };
		std::vector<int32_t> t1, t2;
		rs.units_by_pattern(lrc_keys, b3.settled(), t1);
		b3.told_by_fit(lrc_keys, t1, rs);
		rs.units_by_pattern(go_keys, b3.settled(), t2);
		b3.told_by_fit(go_keys, t2, rs);
		check(b3.unit(0xB2) == bilevel && b3.unit(0xE2) == bilevel && b3.demoted == 0, "two fits' hashes of one sureness for one unit: both kept for this session");
	}

	printf("the file\n");
	{
		UnitBook book;
		const UnitBook::LoadReport old = book.load_text(
			"# which unit each of the game's unit hashes is\n"
			"8e228e0ac9a8746f 2388066983/bilevel1\n"
			"8bc62facccf3b8ae 2388066983/bilevel1\n"
			"ab498de77771b152 2388066983/bilevel1 composition\n"
			"0123456789abcdef 9999/gone composition\n", rs);
		check(old.version == 1 && old.dropped_guesses == 2 && old.hints == 1 && old.unknown_units == 1 && book.dirty,
			"the first format: the guesses learnt by length dropped, 'composition' kept as a hint, a unit no longer installed left out");
		check(book.unit(0x8e228e0ac9a8746full) < 0 && book.unit(0xab498de77771b152ull) < 0, "nothing of it is given to a car until borne out");
		// verified, written, read back after a restart
		book.entries[0x60] = HashEntry();
		book.entries[0x60].unit = mp40; book.entries[0x60].from = hash_from::composition; book.entries[0x60].sure = kHashVerified; book.entries[0x60].seen = 4;
		book.entries[0x61] = HashEntry();
		book.entries[0x61].unit = bilevel; book.entries[0x61].from = hash_from::composition; book.entries[0x61].sure = kHashSession;
		const std::string text = book.save_text(rs);
		check(text.find("n3d-units 2") != std::string::npos && text.find("0000000000000060\t2388066983/mp40_bl\tfrom=composition\tsure=90\tseen=4\n") != std::string::npos,
			"written: the format's version, each hash's unit, where it was learnt, how sure, how often seen");
		check(text.find("0000000000000061") == std::string::npos && text.find("ab498de77771b152") == std::string::npos, "the session's and the hints are not written");
		UnitBook again;
		const UnitBook::LoadReport rep = again.load_text(text, rs);
		check(rep.version == 2 && rep.verified == 1 && again.unit(0x60) == mp40 && again.find(0x60)->from == hash_from::composition && !again.dirty,
			"read back after a restart: verified, given, with where it came from");
	}

	printf("a mod not installed for a while\n");
	{
		// the file has a verified hash of a unit of a mod the player has unsubscribed from for now, and a
		// line this version does not understand: both kept, and written back as they were
		const std::string gone = "00000000000000aa 9999/gone_unit from=cars sure=90 seen=7";
		const std::string odd = "00000000000000ab";
		UnitBook book;
		const UnitBook::LoadReport rep = book.load_text("n3d-units 2\n0000000000000060 2388066983/mp40_bl from=composition sure=90 seen=4\n" + gone + "\r\n" + odd + "\n", rs);
		check(rep.unknown_units == 1 && rep.bad_lines == 1 && rep.kept == 2 && book.unit(0x60) == mp40 && book.find(0xaa) == nullptr,
			"a unit not installed: not given to any car, its line kept (and a line not understood too)");
		book.entries[0x61] = HashEntry();
		book.entries[0x61].unit = bilevel; book.entries[0x61].from = hash_from::cars; book.entries[0x61].sure = kHashVerified; book.entries[0x61].seen = 6;
		const std::string text = book.save_text(rs);
		check(text.find(gone + "\n") != std::string::npos && text.find(odd + "\n") != std::string::npos && text.find("0000000000000061\t2388066983/bilevel1\tfrom=cars\t") != std::string::npos,
			"written again: the kept lines as they were, beside what is verified now");
		UnitBook again;
		again.load_text(text, rs);
		check(again.save_text(rs) == text, "read and written once more: the same file (nothing lost, nothing doubled)");
		// the same hash learnt anew this session as an installed unit: one line for it
		book.entries[0xaa] = HashEntry();
		book.entries[0xaa].unit = bicab; book.entries[0xaa].from = hash_from::cars; book.entries[0xaa].sure = kHashVerified;
		const std::string relearnt = book.save_text(rs);
		check(relearnt.find("00000000000000aa") == relearnt.rfind("00000000000000aa") && relearnt.find("00000000000000aa\t2388066983/bicab1\t") != std::string::npos,
			"a kept hash learnt anew as an installed unit: written once, as what it is now");
		// the first format's lines of a unit not installed are not carried into the new format
		UnitBook v1;
		v1.load_text("0123456789abcdef 9999/gone composition\n", rs);
		check(v1.save_text(rs).find("0123456789abcdef") == std::string::npos, "the first format's lines are not kept");
	}

	printf("a hint of a unit another hash is verified as\n");
	{
		// 0x60 verified as the MP40; 0x70 a hint for it too (an old fit). Seen lined up again and again,
		// with what backs it: it stays a hint, and nothing changes (no new round of patterns every few seconds)
		UnitBook book;
		book.load_text("n3d-units 2\n0000000000000060 2388066983/mp40_bl from=cars sure=90 seen=6\n0000000000000070 2388066983/mp40_bl from=composition sure=30 seen=0\n", rs);
		check(book.sure(0x60) == kHashVerified && book.sure(0x70) == kHashHint, "one verified, one a hint");
		const uint64_t serial0 = book.serial;
		const int demoted0 = book.demoted, promoted0 = book.promoted;
		const std::vector<std::string> mods = sure_mods(rs, { mp40_span, coach_span });
		Sighting s;
		s.span = mp40_span; s.mods = &mods;
		for (int k = 0; k < 6; ++k)
		{
			s.train = 400 + uint64_t(k); s.at = 10.0 * k;
			book.sighted(0x70, s, rs);
		}
		check(book.sure(0x70) == kHashHint && book.serial == serial0 && book.demoted == demoted0 && book.promoted == promoted0,
			"borne out on screen: not made the session's only to be put back at once; serial unchanged");
		const int fresh = book.told_by_fit({ 0x70 }, { mp40 }, rs);
		check(fresh == 0 && book.serial == serial0 && book.sure(0x70) == kHashHint, "a fit telling it the same: not taken, serial unchanged");
		// the cars' own sprites voting for it: the same
		Sighting v;
		v.span = mp40_span; v.sprite_unit = mp40;
		for (int k = 0; k < 4; ++k)
		{
			v.train = 500 + uint64_t(k); v.at = 100.0 + 10.0 * k;
			book.sighted(0x71, v, rs);
		}
		check(book.sure(0x71) < kHashSession && book.serial == serial0 && book.demoted == demoted0, "sprites voting a fresh hash the verified unit: not taken, serial unchanged");
	}

	printf("the same car, frame to frame\n");
	{
		const double ls = 1.43; // Montreal: Mercator metres a metre
		const uint32_t go_green = 0xFF2E7D32u, via_yellow = 0xFF00C8FFu;
		// an LRC train on y = 0 and a GO train beside it (4.5 m), both running east; the LRC runs
		// 5 m a frame (a low frame rate), so a GO car of the frame before is nearer than its own
		std::vector<TrackedCar> before, now;
		for (int k = 0; k < 5; ++k)
		{
			before.push_back(car_at((100.0 - 26.0 * k) * ls, 0.0, 26.0 * ls, true, via_yellow, coach_span));
			before.push_back(car_at((105.0 - 26.0 * k) * ls, 4.5 * ls, 26.0 * ls, true, go_green, coach_span));
		}
		for (int k = 0; k < 5; ++k)
		{
			now.push_back(car_at((105.0 - 26.0 * k) * ls, 0.0, 26.0 * ls, true, via_yellow, coach_span));
			now.push_back(car_at((106.0 - 26.0 * k) * ls, 4.5 * ls, 26.0 * ls, true, go_green, coach_span));
		}
		MatchStats st;
		std::vector<int32_t> prev = match_cars(before, now, ls, &st);
		bool own = true;
		for (size_t i = 0; i < now.size(); ++i)
			own = own && prev[i] == int32_t(i);
		check(own, "LRC and GO side by side: each car is its own of the frame before, not the nearer car of the other train");
		// two trains of one livery side by side: the track they are on alone keeps them apart
		std::vector<TrackedCar> same_before = before, same_now = now;
		for (TrackedCar &c : same_before) { c.c1 = go_green; c.c2 = go_green ^ 0xFFFFFFu; }
		for (TrackedCar &c : same_now) { c.c1 = go_green; c.c2 = go_green ^ 0xFFFFFFu; }
		prev = match_cars(same_before, same_now, ls, &st);
		own = st.beside > 0;
		for (size_t i = 0; i < same_now.size(); ++i)
			own = own && prev[i] == int32_t(i);
		check(own, "two trains of one livery side by side: each car its own (the other track is 4.5 m beside its line)");
		// the livery alone, the trains on one line (a GO car where an LRC car was)
		now[0].y = 0.0;
		std::vector<TrackedCar> swapped = { car_at(105.0 * ls, 0.0, 26.0 * ls, true, go_green, coach_span) };
		check(match_cars({ before[0] }, swapped, ls)[0] < 0, "another livery is another car");
		// crossing: a GO car across where an LRC car was
		std::vector<TrackedCar> across = { car_at(100.0 * ls, 2.0 * ls, 26.0 * ls, false, via_yellow, coach_span) };
		check(match_cars({ before[0] }, across, ls, &st)[0] < 0 && st.across == 1, "a car lying across is not the car that was there");
		// reversing: the train runs west now; its cars face as they did
		std::vector<TrackedCar> back = { car_at(98.0 * ls, 0.0, 26.0 * ls, true, via_yellow, coach_span) };
		check(match_cars({ before[0] }, back, ls)[0] == 0, "a train that reverses: its cars are still theirs");
		TrackedCar turned = back[0];
		turned.front_at_a = false;
		check(match_cars({ before[0] }, { turned }, ls)[0] < 0, "a car facing the other way is another car");
		// onto a viaduct: the level changes while the train is on two
		TrackedCar up = car_at(101.0 * ls, 0.0, 26.0 * ls, true, via_yellow, coach_span, 2);
		check(match_cars({ before[0] }, { up }, ls)[0] < 0, "another level, the train not on two: another car (a viaduct over a line)");
		up.mixed = true;
		check(match_cars({ before[0] }, { up }, ls)[0] == 0, "ground to viaduct, the train on both levels: the same car");
		// another run of track (not near an end of either): another car
		TrackedCar other_run = car_at(101.0 * ls, 0.4 * ls, 26.0 * ls, true, via_yellow, coach_span);
		TrackedCar was = before[0];
		was.run = 4; other_run.run = 9;
		check(match_cars({ was }, { other_run }, ls, &st)[0] < 0 && st.track == 1, "on another run of track: another car");
		other_run.run_end = true;
		check(match_cars({ was }, { other_run }, ls)[0] == 0, "...unless where one run meets another");
		// zooming: the cars jitter a little, some leave the view; none is taken twice
		std::vector<TrackedCar> zoomed;
		for (int k = 1; k < 4; ++k)
		{
			TrackedCar c = before[size_t(k) * 2];
			c.x += (k % 2 ? 0.3 : -0.3) * ls;
			c.y += 0.2 * ls;
			zoomed.push_back(c);
			zoomed.push_back(c); // (a car drawn twice: at most one of the two is it)
		}
		prev = match_cars(before, zoomed, ls);
		std::vector<int> times(before.size(), 0);
		bool right = true;
		for (size_t i = 0; i < zoomed.size(); ++i)
		{
			if (prev[i] >= 0)
				++times[size_t(prev[i])];
			if (i % 2 == 0)
				right = right && prev[i] == int32_t((i / 2 + 1) * 2);
		}
		check(right && *std::max_element(times.begin(), times.end()) == 1, "zooming in and out: each car its own, each car of the frame before taken once");
	}

	printf("what a car keeps\n");
	{
		// frame 1: an LRC train's five cars bound to record 7 by its record (an end in view)
		std::vector<CarMemory> was(5);
		for (int k = 0; k < 5; ++k)
		{
			was[size_t(k)].unit = k == 0 ? loco_f : (k == 4 ? lrc_car_r : lrc_car);
			was[size_t(k)].src = unit_from::record;
			was[size_t(k)].bind_train = 7;
			was[size_t(k)].bind_index = uint16_t(k);
		}
		const auto fits = [&](const Car &c, int32_t u, bool) { return unit_ok(rs, u) && std::abs(int(rs.units[size_t(u)].span()) - int(c.span)) <= 3; };
		int32_t revoked_unit_of = -1;
		const auto record_unit = [&](uint32_t t, uint16_t k, int32_t &u, bool &verified) {
			if (t != 7)
				return false;
			u = int(k) == revoked_unit_of ? -1 : was[k].unit;
			verified = true;
			return true;
		};
		const auto record_cars = [](uint32_t t) { return t == 7 ? 5 : (t == 9 ? 6 : 0); };
		// frame 2: only the three middle cars in view; nothing tells them but the frame before
		std::vector<Car> cars(3);
		for (int k = 0; k < 3; ++k)
		{
			cars[size_t(k)].span = coach_span;
			cars[size_t(k)].train = 0;
			cars[size_t(k)].prev = k + 1;
		}
		CarryStats st = carry_units(cars, was, record_unit, record_cars, fits);
		check(st.kept_bound == 3 && cars[1].unit == lrc_car && cars[1].unit_src == unit_from::kept_bound && cars[1].bind_index == 2,
			"only the middle cars in view: still bound to their record's cars, LRC coaches");
		// the record's hash of its second car revoked meanwhile: that binding undone at once
		revoked_unit_of = 2;
		for (Car &c : cars) { c.unit = -1; c.unit_src = 0; }
		st = carry_units(cars, was, record_unit, record_cars, fits);
		check(cars[1].unit < 0 && cars[1].why == car_why::revoked && st.undone == 1 && cars[0].unit == lrc_car, "its record's hash revoked: that car's binding undone, the others kept");
		revoked_unit_of = -1;
		// the drawn train is bound to record 9 (a GO train of six) this frame: not record 7's cars
		std::vector<Car> go(3);
		for (int k = 0; k < 3; ++k)
		{
			go[size_t(k)].span = coach_span;
			go[size_t(k)].train = 3;
			go[size_t(k)].prev = k + 1;
		}
		go[0].unit = bilevel; go[0].unit_src = unit_from::record; go[0].bind_train = 9; go[0].bind_index = 1; go[0].prev = -1;
		st = carry_units(go, was, record_unit, record_cars, fits);
		check(st.other_record == 2 && go[1].unit < 0 && go[2].unit < 0, "its drawn train is another record's this frame: the old binding undone");
		// two trains standing nose to tail drawn as one (more cars than that record has): kept
		std::vector<Car> queue(8);
		for (int k = 0; k < 8; ++k)
		{
			queue[size_t(k)].span = coach_span;
			queue[size_t(k)].train = 4;
		}
		queue[0].unit = bilevel; queue[0].unit_src = unit_from::record; queue[0].bind_train = 9; queue[0].bind_index = 0;
		queue[7].prev = 2;
		st = carry_units(queue, was, record_unit, record_cars, fits);
		check(st.other_record == 0 && queue[7].unit == lrc_car, "two trains nose to tail, drawn as one: the other's binding is kept");
		// one record car, two cars: the second claiming it loses it
		std::vector<Car> two(2);
		two[0].span = two[1].span = coach_span;
		two[0].unit = lrc_car; two[0].unit_src = unit_from::record; two[0].bind_train = 7; two[0].bind_index = 2;
		two[1].prev = 2;
		st = carry_units(two, was, record_unit, record_cars, fits);
		check(st.claimed == 1 && two[1].unit < 0, "a record's car is one car's: another that had it loses it");
		// the unit no longer fits (the car is of another length): undone
		std::vector<Car> other(1);
		other[0].span = mp40_span;
		other[0].prev = 1;
		st = carry_units(other, was, record_unit, record_cars, fits);
		check(st.misfit == 1 && other[0].unit < 0, "a unit that does not fit the car is not kept");
	}

	printf("the sprite's picture\n");
	{
		Car a, b, c;
		a.array = b.array = c.array = 3;
		a.layer = b.layer = c.layer = 119; // one base
		a.layer1 = 107; b.layer1 = 111;    // their own pictures
		check(picture_of(a) != picture_of(b), "two units of one base are two pictures");
		c.layer1 = 0;
		check(picture_of(c) == ((3u << 16) | 119u), "a sprite naming only its base: as before");
	}

	printf("the file: names with blanks in them, long ones, and the first release's lines\n");
	{
		// A local mod is known by its folder's name, and a folder may be "My Train Pack"; a unit's id may
		// have blanks too. The first release wrote blanks between a line's fields and read a name back
		// only up to its first blank: what was verified of such a mod was learnt anew every session.
		RollingStock own;
		const std::string long_mod(300, 'm'), long_id(250, 'u');
		const char *pack = "[TrainUnit]\nid=loco\nlength=19.0\ntags=locomotive\n[TrainUnit]\nid=coach a\nlength=22.0\ntags=coach\n"
						   "[TrainUnit]\nid=odd\tid\nlength=23.0\ntags=coach\n";
		const std::string wide = "[TrainUnit]\nid=" + long_id + "\nlength=24.0\ntags=coach\n";
		own.add_text(pack, strlen(pack), "My Train Pack");
		own.add_text(wide.data(), wide.size(), long_mod);
		own.finish();
		const int32_t loco = named(own, "loco"), coach_a = named(own, "coach a"), odd = named(own, "odd\tid"), longest = named(own, long_id.c_str());
		check(loco >= 0 && coach_a >= 0 && odd >= 0 && longest >= 0, "a mod in a folder with blanks in its name, a unit with one, one with a tab, and names of 551 bytes together");
		UnitBook book;
		const auto verified = [&](uint64_t h, int32_t u, uint16_t seen) {
			book.entries[h] = HashEntry();
			book.entries[h].unit = u; book.entries[h].from = hash_from::cars; book.entries[h].sure = kHashVerified; book.entries[h].seen = seen;
		};
		verified(0xC1, loco, 5);
		verified(0xC2, coach_a, 6);
		verified(0xC3, longest, 7);
		verified(0xC4, odd, 8);
		verified(0xC5, loco, 9);
		const std::string text = book.save_text(own);
		check(text.find("00000000000000c1\tMy Train Pack/loco\tfrom=cars\tsure=90\tseen=5\n") != std::string::npos &&
			  text.find("00000000000000c2\tMy Train Pack/coach a\tfrom=cars\tsure=90\tseen=6\n") != std::string::npos,
			"written with a tab between the fields: the names whole, blanks and all");
		check(text.find("00000000000000c3\t" + long_mod + "/" + long_id + "\tfrom=cars\tsure=90\tseen=7\n00000000000000c5\t") != std::string::npos,
			"a name longer than the old line's 512 bytes: whole, and the line after it its own");
		check(text.find("00000000000000c4") == std::string::npos, "a name with a tab in it cannot be a field: not written (learnt again), and nothing else spoilt");
		UnitBook again;
		const UnitBook::LoadReport rep = again.load_text(text, own);
		check(rep.version == 2 && rep.verified == 4 && rep.bad_lines == 0 && rep.unknown_units == 0 && rep.kept == 0 &&
			  again.unit(0xC1) == loco && again.unit(0xC2) == coach_a && again.unit(0xC3) == longest && again.find(0xC5) != nullptr && again.find(0xC5)->seen == 9,
			"read back: every one verified, as the unit it was");
		check(again.save_text(own) == text, "and written once more: the same file");
		// the first release's own lines (blanks between the fields): still read, and a name with blanks
		// in it - which that release could not read back - is now read whole
		UnitBook first;
		const UnitBook::LoadReport r1 = first.load_text(
			"# nimby3d: which unit each of the game's unit hashes is.\n"
			"n3d-units 2\n"
			"00000000000000d1 My Train Pack/loco from=cars sure=90 seen=5\r\n"
			"00000000000000d2 My Train Pack/coach a from=composition sure=90 seen=2\n"
			"00000000000000d3 My Train Pack/coach a from=cars sure=30 seen=0\n"
			"00000000000000d4 My Train Pack/gone unit from=cars sure=90 seen=1\n"
			"00000000000000d5 from=cars sure=90 seen=1\n"
			"not a line of this file\n", own);
		check(r1.version == 2 && r1.verified == 2 && r1.hints == 1 && first.unit(0xD1) == loco && first.unit(0xD2) == coach_a && first.find(0xD2)->from == hash_from::composition &&
			  first.find(0xD2)->seen == 2 && first.sure(0xD3) == kHashHint,
			"the first release's lines, blanks between the fields: read, the name all that stands before from=, sure= and seen=");
		check(r1.unknown_units == 1 && r1.bad_lines == 2 && r1.kept == 3 && first.find(0xD4) == nullptr && first.find(0xD5) == nullptr,
			"of those, a unit not installed and lines without a name or a hash: kept as they are, given to no car");
		const std::string rewritten = first.save_text(own);
		check(rewritten.find("00000000000000d1\tMy Train Pack/loco\tfrom=cars\tsure=90\tseen=5\n") != std::string::npos &&
			  rewritten.find("00000000000000d4 My Train Pack/gone unit from=cars sure=90 seen=1\n") != std::string::npos && rewritten.find("not a line of this file\n") != std::string::npos,
			"written again in the new form; the kept lines as they were");
		// numbers no line should have: not past the ends of what holds them
		UnitBook big;
		big.load_text("n3d-units 2\n00000000000000e1\tMy Train Pack/loco\tfrom=cars\tsure=99999999999999999999\tseen=99999999999999999999\n"
					  "00000000000000000000000e2\tMy Train Pack/loco\tfrom=cars\tsure=90\tseen=1\n", own);
		check(big.sure(0xE1) == kHashVerified && big.find(0xE1)->seen == 60000 && big.find(0xE2) == nullptr,
			"numbers too large for a line: held to the most there may be; a hash of more than sixteen digits is none");
	}

	printf("the game's locale\n");
	{
		// The game sets the player's locale. In a Western European one the byte A0 is a blank to isspace
		// and to sscanf's %s, and A0 ends "a grave" (C3 A0) and one Chinese character in 64 (E4 B8 A0) in
		// UTF-8: an id ending so lost its last byte in the lists, and a name was cut there in the file.
		const char *was = setlocale(LC_ALL, nullptr);
		const std::string before = was ? was : "C";
		const char *set = setlocale(LC_ALL, "English_United States.1252");
		if (set == nullptr)
			set = setlocale(LC_ALL, ".1252");
		const bool blank_a0 = set != nullptr && isspace(0xA0) != 0;
		printf("  (locale %s: the byte A0 is %s to isspace)\n", set ? set : "not to be had here", blank_a0 ? "a blank" : "no blank");
		RollingStock rs2;
		const std::string txt = "[TrainUnit]\nid=caf\xC3\xA0\nlength=20\ntags=coach\n[TrainUnit]\nid=\xE5\x88\x97\xE8\xBD\xA6\xE4\xB8\xA0\nlength=21\ntags=coach\n";
		rs2.add_text(txt.data(), txt.size(), "m \xC3\xA0 x");
		rs2.finish();
		check(rs2.units.size() == 2 && rs2.units[0].id == "caf\xC3\xA0" && rs2.units[1].id == "\xE5\x88\x97\xE8\xBD\xA6\xE4\xB8\xA0",
			"the lists: an id ending in the byte A0 is read whole, whatever the locale");
		UnitBook book;
		book.entries[0xF1] = HashEntry();
		book.entries[0xF1].unit = 0; book.entries[0xF1].from = hash_from::cars; book.entries[0xF1].sure = kHashVerified; book.entries[0xF1].seen = 3;
		book.entries[0xF2] = HashEntry();
		book.entries[0xF2].unit = 1; book.entries[0xF2].from = hash_from::cars; book.entries[0xF2].sure = kHashVerified; book.entries[0xF2].seen = 4;
		const std::string text = book.save_text(rs2);
		UnitBook again;
		const UnitBook::LoadReport rep = again.load_text(text, rs2);
		check(rep.verified == 2 && rep.unknown_units == 0 && again.unit(0xF1) == 0 && again.unit(0xF2) == 1, "the file: such names written and read back whole");
		UnitBook first;
		const UnitBook::LoadReport r1 = first.load_text("n3d-units 2\n00000000000000f3 m \xC3\xA0 x/caf\xC3\xA0 from=cars sure=90 seen=3\n", rs2);
		check(r1.verified == 1 && first.unit(0xF3) == 0, "and the first release's line of one, blanks between the fields");
		setlocale(LC_ALL, before.c_str());
	}

	printf("%s (%d failed)\n", failures == 0 ? "all passed" : "FAILED", failures);
	return failures == 0 ? 0 : 1;
}
