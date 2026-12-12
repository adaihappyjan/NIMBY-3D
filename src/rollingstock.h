// What kind of vehicle a car is, from the game's own list of trains. Every unit the game knows
// (resources/trains/mod.txt, and each Workshop mod's mod.txt) is a [TrainUnit] with its length,
// the width of its sprite's picture in metres (tex_m_width) and tags (electric, diesel,
// locomotive, coach...); the [TrainMultipleUnit] sections put units together into trains and tag
// those (tram, metro, high-speed, mu, third-rail...). The game draws a car's sprite with as much of
// its picture as the unit is long: the sprite's texture coordinates run over
// length / tex_m_width of the picture (16384 being all of it). That span tells which units a car
// can be; their tags say what it is: a tram, a metro car, a high-speed train, a locomotive, a
// hauled coach, or a multiple unit, electric or not.
//
// Several units can be of one length (a coach and its cab car; another mod's coach of the same
// length). Which one a car is, is then told by the train it is in: the units the other cars of
// the train are sure to be belong to one mod, and of that mod's units of this length the one with
// a cab stands at an end of the train, the others between. Once a car is sure, the picture its
// sprite shows (texture array and layer: one per unit) is remembered as that unit.
//
// Units of one length can also look alike (a mod's sleeping, dining and baggage cars drawn from
// one picture): the sprites cannot tell them apart at all. The game's memory tells which cars of a
// train are of one unit and which are not (trainmem.h: each car's unit, by a key of the game's
// own); the trains each mod puts together (their compositions: units in order, each so many times)
// tell which units those can be (units_by_pattern). Pure C++.
#pragma once

#include <algorithm>
#include <cctype>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace n3d
{
// How much of the lists is kept. The game's own and a Workshop full of trains are some hundreds of
// units, a train of two dozen parts at most. A list far past that is broken, or written to do harm:
// every composition is tried entry by entry against every train (one call deep an entry), and each
// picture a car is told among the units of its length. What is past a limit is left out and counted
// (RollingStock::left_out), never cut short: half a composition would be another train.
constexpr size_t kStockUnits = 20000;       // units, all lists together
constexpr size_t kListUnits = 4096;         // ... and of one list
constexpr size_t kStockTrains = 20000;      // trains, and as many compositions, all lists together
constexpr size_t kCompositionEntries = 128; // units in order in one composition
constexpr int kCompositionCount = 1000;     // how many of one unit an entry may ask for
constexpr size_t kUnitIdBytes = 256;        // a unit's id (the longest where this was written: 26)

// What kind of vehicle a car is (trains.h builds each its own way).
namespace car_class
{
enum : uint8_t
{
	unknown = 0, // not in the list: drawn as a multiple unit, as before
	emu = 1,     // a multiple unit: commuter, regional, intercity
	tram = 2,    // a tram or light rail car: short, a rounded front
	metro = 3,   // a metro or people mover: a flat front
	hsr = 4,     // a high-speed train: a long pointed nose
	loco = 5,    // a locomotive (or a high-speed power car without seats): no passenger windows
	coach = 6,   // a hauled coach: flat ends, nothing on the roof but its vents
};
}

struct RollingUnit
{
	std::string mod;    // the Workshop item it comes from (its folder's name); empty: the game's own
	std::string id;
	std::vector<std::string> tags;
	float length = 0, width = 0, tex_m_width = 30;
	uint8_t cls = car_class::unknown;
	bool electric = false, diesel = false, overhead = false; // overhead: draws its current from a wire (a pantograph)
	bool power = false; // a locomotive or a power car: no seats (tagged locomotive, not coach)
	bool cab = false;   // it has a driving cab: a locomotive, or a car tagged end-of-train or locomotive
	// (a unit many times as long as its picture is wide is no sprite's span: the largest there is, not
	// whatever a number too large for the conversion comes out as)
	uint16_t span() const
	{
		const double s = double(length) / double(tex_m_width > 0 ? tex_m_width : 30.f) * 16384.0;
		return s >= 65535.0 ? uint16_t(65535) : (s > 0 ? uint16_t(std::lround(s)) : uint16_t(0));
	}
};

// Which picture a car's sprite shows, as one number: its base (texture array << 16 | layer), or,
// where the sprite names its other two pictures too (units can share a base and differ only in
// those: trains.h, Car), a hash of all three with the top bit set. Expects array, layer, array1,
// layer1, array2, layer2 (trains.h, Car).
template <class CarT> uint32_t picture_of(const CarT &c)
{
	const uint32_t base = (uint32_t(c.array) << 16) | c.layer;
	if (c.layer1 == 0 && c.layer2 == 0 && c.array1 == 0 && c.array2 == 0)
		return base;
	uint32_t h = 2166136261u;
	for (uint32_t v : { uint32_t(c.array), uint32_t(c.layer), uint32_t(c.array1), uint32_t(c.layer1), uint32_t(c.array2), uint32_t(c.layer2) })
		for (int k = 0; k < 4; ++k)
			h = (h ^ ((v >> (8 * k)) & 0xFFu)) * 16777619u;
	return 0x80000000u | (h & 0x7FFFFFFFu);
}

// The kind of a car, by its sprite's span.
struct CarKind
{
	uint8_t cls = car_class::unknown;
	bool electric = true, diesel = false, overhead = true, power = false;
	bool known = false;
};

class RollingStock
{
public:
	std::vector<RollingUnit> units;
	// what the limits (kStockUnits and the others, above) left out, for the log
	struct LeftOut
	{
		size_t units = 0, trains = 0, compositions = 0;
	};
	LeftOut left_out;

	// Where the lists stand; rewind() drops what was added since (a list that could not be read
	// whole - the memory ran out part way - is left out whole).
	struct Mark
	{
		size_t units, trains, compositions;
	};
	Mark mark() const { return { units.size(), trains_.size(), raw_compositions_.size() }; }
	void rewind(const Mark &m)
	{
		if (m.units < units.size()) units.erase(units.begin() + ptrdiff_t(m.units), units.end());
		if (m.trains < trains_.size()) trains_.erase(trains_.begin() + ptrdiff_t(m.trains), trains_.end());
		if (m.compositions < raw_compositions_.size()) raw_compositions_.erase(raw_compositions_.begin() + ptrdiff_t(m.compositions), raw_compositions_.end());
	}

	// Reads one mod.txt (its text). Units and trains may come in any order and over several
	// files: call finish() when all are read.
	void add_text(const char *text, size_t n, const std::string &mod = std::string())
	{
		mod_ = mod;
		list_units_ = 0;
		std::string section;
		Section cur;
		size_t a = 0;
		while (a <= n)
		{
			size_t b = a;
			while (b < n && text[b] != '\n')
				++b;
			std::string line = trim(std::string(text + a, b - a));
			a = b + 1;
			if (line.empty() || line[0] == ';' || line[0] == '#')
			{
				if (b >= n)
					break;
				continue;
			}
			if (line[0] == '[')
			{
				flush(cur);
				cur = Section();
				const size_t e = line.find(']');
				cur.name = line.substr(1, e == std::string::npos ? std::string::npos : e - 1);
				if (b >= n)
					break;
				continue;
			}
			const size_t eq = line.find('=');
			if (eq != std::string::npos)
				cur.kv.emplace_back(trim(line.substr(0, eq)), trim(line.substr(eq + 1)));
			if (b >= n)
				break;
		}
		flush(cur);
	}

	// Works out each unit's kind from its own tags and those of the trains it is part of.
	void finish()
	{
		// The tags of every train a unit is in: of those asked for below (each must be in this list), which,
		// a bit each; and whether there is any at all. (Kept as text, every tag once for every part of a
		// composition, a train of some thousand parts and as many tags - a list of a few kilobytes -
		// took hundreds of megabytes, and ten times the parts a hundred times that.)
		static const char *const asked[] = { "diesel", "electric", "third-rail", "linear-induction", "tyres", "tram", "light-rail", "high-speed", "metro", "people-mover", "subway", "mu" };
		constexpr uint32_t any_tag = 0x80000000u;
		const auto bit_of = [](const std::string &tag) -> uint32_t {
			for (size_t k = 0; k < std::size(asked); ++k)
				if (tag == asked[k])
					return 1u << k;
			return 0;
		};
		std::unordered_map<std::string, uint32_t> train_tags; // mod / unit id -> the tags of every train it is in
		for (const Train &t : trains_)
		{
			uint32_t bits = t.tags.empty() ? 0 : any_tag;
			for (const std::string &tag : t.tags)
				bits |= bit_of(tag);
			for (const std::string &u : t.units)
				train_tags[t.mod + "/" + u] |= bits;
		}
		// the compositions, their units found: of the composition's own mod first, else of any
		// (a mod's train may be drawn by another mod's locomotive); one that names a unit no one
		// has is left out
		compositions.clear();
		std::unordered_map<std::string, int32_t> by_id, by_mod_id;
		for (size_t i = 0; i < units.size(); ++i)
		{
			auto [it, inserted] = by_id.emplace(units[i].id, int32_t(i));
			if (!inserted) it->second = -1; // no arbitrary winner across Workshop namespaces
			by_mod_id.emplace(units[i].mod + "/" + units[i].id, int32_t(i));
		}
		for (const RawComposition &rc : raw_compositions_)
		{
			Composition c;
			c.mod = rc.mod;
			c.id = rc.id;
			bool ok = !rc.entries.empty();
			for (const RawEntry &e : rc.entries)
			{
				const auto local = by_mod_id.find(rc.mod + "/" + e.unit);
				const auto external = by_id.find(e.unit);
				const int32_t resolved = local != by_mod_id.end() ? local->second :
					(external != by_id.end() ? external->second : -1);
				if (resolved < 0)
				{
					ok = false;
					break;
				}
				c.entries.push_back({ resolved, e.lo, e.hi });
			}
			if (ok)
				compositions.push_back(std::move(c));
		}
		by_span_.clear();
		near_span_.clear();
		for (RollingUnit &u : units)
		{
			const auto it = train_tags.find(u.mod + "/" + u.id);
			const uint32_t tt = it != train_tags.end() ? it->second : 0; // (0: in no train, or in trains without a tag)
			const auto own = [&](const char *t) { return std::find(u.tags.begin(), u.tags.end(), t) != u.tags.end(); };
			const auto has = [&](const char *t) { return own(t) || (tt & bit_of(t)) != 0; };
			u.diesel = has("diesel");
			u.electric = !u.diesel && has("electric");
			u.overhead = u.electric && !has("third-rail") && !has("linear-induction") && !has("tyres");
			u.power = own("locomotive") && !own("coach") && !own("sitting") && !own("standing");
			u.cab = own("locomotive") || own("end-of-train") || own("cab");
			if (has("tram") || has("light-rail") || (tt == 0 && u.length > 0 && u.length < 12.5f))
				u.cls = car_class::tram;
			else if (has("high-speed"))
				u.cls = car_class::hsr;
			else if (has("metro") || has("people-mover") || has("subway"))
				u.cls = car_class::metro;
			else if (own("locomotive") && !own("coach"))
				u.cls = car_class::loco;
			else if (has("mu"))
				u.cls = car_class::emu;
			else if (own("coach") || own("sleeper"))
				u.cls = car_class::coach;
			else
				u.cls = car_class::emu;
			SpanUnits &su = by_span_[u.span()];
			su.one_mod = su.one_mod && (su.units.empty() || units[su.units[0]].mod == u.mod);
			su.units.push_back(uint32_t(&u - units.data()));
			su.count(su.units.back(), u);
		}
		// a span no unit has, beside one that some have: the units one off either way (units_of_span),
		// put together once here
		for (const auto &kv : by_span_)
			for (int d : { -1, 1 })
			{
				// (one off, not round the end of the numbers: the largest span there is - span() gives it to a
				// unit too long to be any sprite's - is not beside no span at all)
				const int beside = int(kv.first) + d;
				if (beside < 0 || beside > 65535 || by_span_.count(uint16_t(beside)) || near_span_.count(uint16_t(beside)))
					continue;
				const uint16_t span = uint16_t(beside);
				SpanUnits su;
				for (int e : { -1, 1 })
				{
					const auto jt = int(span) + e < 0 || int(span) + e > 65535 ? by_span_.end() : by_span_.find(uint16_t(int(span) + e));
					if (jt != by_span_.end())
						su.units.insert(su.units.end(), jt->second.units.begin(), jt->second.units.end());
				}
				for (uint32_t i : su.units)
				{
					su.one_mod = su.one_mod && units[i].mod == units[su.units[0]].mod;
					su.count(i, units[i]);
				}
				near_span_.emplace(span, std::move(su));
			}
	}

	// The kind of a car whose sprite spans `span` of its picture (in 16384ths). Units of the same
	// length are told apart no further: of those, the kind most of them are.
	CarKind kind_of_span(uint16_t span) const
	{
		CarKind k;
		int votes[8] = {}, electric = 0, diesel = 0, overhead = 0, power = 0, n = 0;
		for (int d = -1; d <= 1; ++d)
		{
			const auto it = int(span) + d < 0 || int(span) + d > 65535 ? by_span_.end() : by_span_.find(uint16_t(int(span) + d));
			if (it == by_span_.end())
				continue;
			for (uint32_t i : it->second.units)
			{
				const RollingUnit &u = units[i];
				++votes[u.cls & 7];
				electric += u.electric ? 1 : 0;
				diesel += u.diesel ? 1 : 0;
				overhead += u.overhead ? 1 : 0;
				power += u.power ? 1 : 0;
				++n;
			}
		}
		if (n == 0)
			return k;
		int best = 0;
		for (int c = 1; c < 8; ++c)
			if (votes[c] > votes[best])
				best = c;
		k.cls = uint8_t(best);
		k.electric = electric * 2 >= n;
		k.diesel = diesel * 2 > n;
		k.overhead = overhead * 2 >= n && k.electric;
		k.power = power * 2 > n;
		k.known = true;
		return k;
	}

	size_t train_count() const { return trains_.size(); }

	// All that the lists came to (after finish()), as one number: the units in order with what was
	// worked out of each, and the compositions. Two reads of the same lists give the same; where it is
	// the same, a unit's number means the same unit, and nothing told of the cars need be told again
	// (stock_reload.h: the mods are read again while the game runs).
	uint64_t fingerprint() const
	{
		uint64_t h = 1469598103934665603ull;
		const auto bytes = [&h](const void *p, size_t n) {
			const uint8_t *b = static_cast<const uint8_t *>(p);
			for (size_t i = 0; i < n; ++i)
				h = (h ^ b[i]) * 1099511628211ull;
		};
		const auto text = [&](const std::string &s) {
			const uint64_t n = s.size();
			bytes(&n, sizeof(n));
			bytes(s.data(), s.size());
		};
		const auto number = [&](uint64_t v) { bytes(&v, sizeof(v)); };
		number(units.size());
		for (const RollingUnit &u : units)
		{
			text(u.mod);
			text(u.id);
			number(u.tags.size());
			for (const std::string &t : u.tags)
				text(t);
			bytes(&u.length, sizeof(u.length));
			bytes(&u.width, sizeof(u.width));
			bytes(&u.tex_m_width, sizeof(u.tex_m_width));
			number(uint64_t(u.cls) | (u.electric ? 256u : 0u) | (u.diesel ? 512u : 0u) | (u.overhead ? 1024u : 0u) | (u.power ? 2048u : 0u) | (u.cab ? 4096u : 0u));
		}
		number(compositions.size());
		for (const Composition &c : compositions)
		{
			text(c.mod);
			text(c.id);
			number(c.entries.size());
			for (const CompEntry &e : c.entries)
			{
				number(uint64_t(uint32_t(e.unit)));
				number(uint64_t(uint32_t(e.lo)) | (uint64_t(uint32_t(e.hi)) << 32));
			}
		}
		number(trains_.size());
		number(left_out.units);
		number(left_out.trains);
		number(left_out.compositions);
		return h;
	}

	// A train as its mod puts it together: units in order, each from `lo` to `hi` times.
	struct CompEntry { int32_t unit; int lo, hi; };
	struct Composition
	{
		std::string mod, id;
		std::vector<CompEntry> entries;
	};
	std::vector<Composition> compositions;

	// Which unit each car of a train is, from the pattern of its cars: cars with the same key are of
	// one unit, cars with different keys of different units (the keys: the game's own, trainmem.h).
	// Every composition is tried, either way round, with every number of each of its units its mod
	// allows: of all the ways that fit (and agree with `known`, keys already told), a key is told only
	// where they all agree. `out`: a unit per car, -1 not told. Returns how many ways fitted (0 also
	// when there were too many to try).
	int units_by_pattern(const std::vector<uint64_t> &keys, const std::unordered_map<uint64_t, int32_t> &known, std::vector<int32_t> &out) const
	{
		out.assign(keys.size(), -1);
		const int n = int(keys.size());
		if (n == 0)
			return 0;
		std::unordered_map<uint64_t, std::vector<int32_t>> seen; // key -> the units the ways that fit give it
		int ways = 0, steps = 0;
		std::unordered_map<uint64_t, int32_t> k2u;
		std::unordered_map<int32_t, uint64_t> u2k;
		std::vector<uint64_t> seq;
		for (const Composition &c : compositions)
		{
			const size_t ne = c.entries.size();
			// `go` below calls itself once an entry: with the entries of a list of some kilobytes it ran
			// off the end of the stack, and the game went down with it. The lists are read with no more
			// than this many (flush); one put together another way is not tried either.
			if (ne > kCompositionEntries)
				continue;
			// (sums too wide to overflow, whatever the counts)
			std::vector<long long> min_after(ne + 1, 0), max_after(ne + 1, 0);
			for (size_t e = ne; e-- > 0;)
			{
				min_after[e] = min_after[e + 1] + c.entries[e].lo;
				max_after[e] = max_after[e + 1] + c.entries[e].hi;
			}
			if (n < min_after[0] || n > max_after[0])
				continue;
			for (int way = 0; way < 2; ++way)
			{
				seq = keys;
				if (way == 1)
					std::reverse(seq.begin(), seq.end());
				k2u.clear();
				u2k.clear();
				// entry e takes cars from p on: as many of its unit as it may, each car's key bound to it
				std::function<void(size_t, int)> go = [&](size_t e, int p) {
					if (ways > 256 || ++steps > 200000)
						return;
					if (e == ne)
					{
						if (p != n)
							return;
						++ways;
						for (const auto &kv : k2u)
						{
							auto &v = seen[kv.first];
							if (std::find(v.begin(), v.end(), kv.second) == v.end())
								v.push_back(kv.second);
						}
						return;
					}
					const CompEntry &ce = c.entries[e];
					std::vector<uint64_t> bound; // keys this entry bound, to unbind on the way back
					int taken = 0;
					for (int cnt = 0; cnt <= ce.hi; ++cnt)
					{
						if (cnt > 0)
						{
							if (p + taken >= n)
								break;
							const uint64_t key = seq[size_t(p + taken)];
							const auto a = k2u.find(key);
							const auto b = u2k.find(ce.unit);
							const auto kn = known.find(key);
							if ((a != k2u.end() && a->second != ce.unit) || (b != u2k.end() && b->second != key) || (kn != known.end() && kn->second != ce.unit))
								break;
							if (a == k2u.end())
							{
								k2u[key] = ce.unit;
								u2k[ce.unit] = key;
								bound.push_back(key);
							}
							++taken;
						}
						const int left = n - (p + taken);
						if (cnt >= ce.lo && left >= min_after[e + 1] && left <= max_after[e + 1])
							go(e + 1, p + taken);
					}
					for (uint64_t k : bound)
					{
						u2k.erase(k2u[k]);
						k2u.erase(k);
					}
				};
				go(0, 0);
			}
		}
		if (ways == 0 || ways > 256 || steps > 200000)
			return 0;
		for (int i = 0; i < n; ++i)
		{
			const auto it = seen.find(keys[size_t(i)]);
			if (it != seen.end() && it->second.size() == 1)
				out[size_t(i)] = it->second[0];
		}
		return ways;
	}

	// The units of a span (exactly, else one off either way). The list finish() made, not a copy: it is
	// asked for every car of every picture, and where many units are of one length the copies were
	// most of the time that took.
	const std::vector<uint32_t> &units_of_span(uint16_t span) const { return span_units(span).units; }
	// Whether those units are all of one mod (so too where there are none).
	bool span_of_one_mod(uint16_t span) const { return span_units(span).one_mod; }
	// Whether one of them is of one of `mods`.
	bool span_has_mod(uint16_t span, const std::vector<std::string> &mods) const
	{
		const SpanUnits &su = span_units(span);
		for (const std::string &m : mods)
			if (su.by_mod.count(m) != 0)
				return true;
		return false;
	}
	// Whether unit u is one of them (without going through them).
	bool unit_of_span(uint32_t u, uint16_t span) const
	{
		if (u >= units.size())
			return false;
		const int own = units[u].span();
		return by_span_.count(span) != 0 ? own == int(span) : (std::abs(own - int(span)) == 1 && near_span_.count(span) != 0);
	}

	// Which unit each car of a frame is (its `unit`, -1 if it cannot be told). A car is
	// expected to have span, its pictures (picture_of), train, head and tail (trains.h, Car).
	// `pictures` remembers, from frame to frame, the picture of each car that was sure.
	template <class CarT> void identify(std::vector<CarT> &cars, std::unordered_map<uint32_t, int32_t> &pictures,
		std::unordered_map<uint32_t, int32_t> *guesses = nullptr,
		const std::unordered_set<uint32_t> *shared = nullptr) const
	{
		std::vector<uint8_t> sure(cars.size(), 0);
		static const std::vector<uint32_t> none;
		std::vector<const std::vector<uint32_t> *> cands(cars.size(), &none); // (the lists themselves: units_of_span)
		for (size_t i = 0; i < cars.size(); ++i)
		{
			CarT &c = cars[i];
			c.unit = -1;
			c.unit_src = 0;
			const uint32_t pic = picture_of(c);
			const bool ambiguous_picture = shared && shared->count(pic);
			if (ambiguous_picture) pictures.erase(pic);
			const auto known = pictures.find(pic);
			if (known != pictures.end() && known->second >= 0 && size_t(known->second) < units.size() &&
				std::abs(int(units[size_t(known->second)].span()) - int(c.span)) <= 1)
			{
				c.unit = known->second;
				c.unit_src = 1;
				sure[i] = 1;
				continue;
			}
			if (known != pictures.end()) pictures.erase(known);
			cands[i] = &units_of_span(c.span);
			if (cands[i]->size() == 1)
			{
				c.unit = int32_t((*cands[i])[0]);
				c.unit_src = 1;
				sure[i] = 1;
				if (!ambiguous_picture) pictures[pic] = c.unit;
			}
			else if (guesses && !ambiguous_picture)
			{
				const auto guessed = guesses->find(pic);
				if (guessed != guesses->end() && guessed->second >= 0 && unit_of_span(uint32_t(guessed->second), c.span))
				{
					c.unit = guessed->second;
					c.unit_src = 2; // a repeated guess must never become sprite evidence
				}
			}
		}
		// the cars that are not sure, by the trains they are in
		size_t a = 0;
		while (a < cars.size())
		{
			size_t b = a;
			while (b < cars.size() && cars[b].train == cars[a].train)
				++b;
			std::vector<std::string> mods;
			for (size_t i = a; i < b; ++i)
				if (sure[i] && cars[i].unit >= 0)
				{
					const std::string &m = units[size_t(cars[i].unit)].mod;
					if (std::find(mods.begin(), mods.end(), m) == mods.end())
						mods.push_back(m);
				}
			for (size_t i = a; i < b; ++i)
			{
				if (sure[i] || cands[i]->size() < 2)
					continue;
				const uint32_t pic = picture_of(cars[i]);
				if (shared && shared->count(pic)) continue;
				if (cars[i].unit_src == 2 && mods.empty()) continue; // clipped view: retain guess, not promote it
				// The units of this length of the mods the train is sure to be of; or, where the units of this
				// length all come from one mod, that mod's, whatever else is known. How many they are, and
				// how many of them have a cab, was counted with the lists (ModUnits): not sifted out of
				// the list again for every car.
				const SpanUnits &su = span_units(cars[i].span);
				const bool end = cars[i].head || cars[i].tail;
				uint32_t of_mod = 0, the_one = 0, placed = 0, the_placed = 0;
				const auto take = [&](const ModUnits &m) {
					if (of_mod == 0)
						the_one = m.first;
					of_mod += m.all;
					if (placed == 0)
						the_placed = end ? m.first_end : m.first_middle;
					placed += end ? m.ends : m.middles;
				};
				for (const std::string &m : mods)
				{
					const auto it = su.by_mod.find(m);
					if (it != su.by_mod.end())
						take(it->second);
				}
				if (of_mod == 0 && su.one_mod && !su.by_mod.empty())
					take(su.by_mod.begin()->second);
				if (of_mod == 1)
				{
					cars[i].unit = int32_t(the_one);
					cars[i].unit_src = 2;
					if (guesses) (*guesses)[pic] = cars[i].unit;
					continue;
				}
				if (of_mod == 0)
					continue; // (no mod to go by: nothing more can be told of it)
				// of one mod's units of this length: the one with a cab at an end of the train, the
				// others between. A car between two others is between them in its train too, and is
				// remembered; one at an end is not (an end of what is on screen need not be the train's).
				if (placed == 1)
				{
					cars[i].unit = int32_t(the_placed);
					cars[i].unit_src = 2;
					if (!end && guesses) (*guesses)[pic] = cars[i].unit;
				}
			}
			a = b;
		}
	}

private:
	struct Section
	{
		std::string name;
		std::vector<std::pair<std::string, std::string>> kv;
	};
	struct Train
	{
		std::string mod;
		std::vector<std::string> tags, units;
	};
	std::vector<Train> trains_;
	struct RawEntry { std::string unit; int lo = 1, hi = 1; };
	struct RawComposition
	{
		std::string mod, id;
		std::vector<RawEntry> entries;
	};
	std::vector<RawComposition> raw_compositions_;
	std::string mod_;
	size_t list_units_ = 0; // units kept of the list being read
	// Of a span's units, those of one mod: how many, and the first; of them, those with a cab (the ends
	// of a train) and those without (its middle), the same. Counted once, with the lists: identify()
	// asks it of every car of every picture, and sifting a list of thousands of units of one length for
	// each took most of a frame.
	struct ModUnits
	{
		uint32_t all = 0, first = 0;
		uint32_t ends = 0, first_end = 0;
		uint32_t middles = 0, first_middle = 0;
	};
	struct SpanUnits
	{
		std::vector<uint32_t> units;
		bool one_mod = true; // they are all of one mod
		std::unordered_map<std::string, ModUnits> by_mod;
		void count(uint32_t i, const RollingUnit &u) // (after finish() has worked out u.cab)
		{
			ModUnits &m = by_mod[u.mod];
			if (m.all++ == 0)
				m.first = i;
			if (u.cab)
			{
				if (m.ends++ == 0)
					m.first_end = i;
			}
			else if (m.middles++ == 0)
				m.first_middle = i;
		}
	};
	std::unordered_map<uint16_t, SpanUnits> by_span_; // the units of each span
	std::unordered_map<uint16_t, SpanUnits> near_span_; // of a span none has: those one off either way
	const SpanUnits &span_units(uint16_t span) const
	{
		static const SpanUnits none;
		const auto it = by_span_.find(span);
		if (it != by_span_.end())
			return it->second;
		const auto jt = near_span_.find(span);
		return jt != near_span_.end() ? jt->second : none;
	}

	// (Blanks as the "C" locale has them, whatever locale the game has set: under a Western European one
	// isspace takes the byte A0 for a blank, and an id that ends in "à" - C3 A0 in UTF-8 -, or in one
	// Chinese character in 64, lost its last byte and was no longer the id its manifest names.)
	static bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }
	static std::string trim(const std::string &s)
	{
		size_t a = 0, b = s.size();
		while (a < b && blank(s[a]))
			++a;
		while (b > a && blank(s[b - 1]))
			--b;
		return s.substr(a, b - a);
	}
	// A whole number of a mod.txt as atoi reads one (blanks, a sign, digits; 0 where there is none),
	// but one too large for an int is the largest int there is, which atoi does not promise.
	static int whole(const std::string &s)
	{
		const char *b = s.data(), *e = s.data() + s.size();
		while (b < e && blank(*b))
			++b;
		if (b < e && *b == '+' && e - b > 1 && b[1] >= '0' && b[1] <= '9')
			++b;
		int x = 0;
		const std::from_chars_result r = std::from_chars(b, e, x);
		if (r.ec == std::errc::result_out_of_range)
			return *b == '-' ? INT_MIN : INT_MAX;
		return r.ec == std::errc() ? x : 0;
	}
	// A number of a mod.txt, written with a '.' whatever the C runtime's locale (atof follows it: under
	// a German one "25.91" was read as 25); 0 where there is none, or one not finite or past a float's.
	static float number(const std::string &s)
	{
		const char *b = s.data(), *e = s.data() + s.size();
		while (b < e && (*b == ' ' || *b == '\t'))
			++b;
		if (b < e && *b == '+')
			++b;
		double x = 0;
		const std::from_chars_result r = std::from_chars(b, e, x);
		if (r.ec != std::errc() || !std::isfinite(x) || std::fabs(x) > 3.0e38)
			return 0.f;
		return float(x);
	}
	static std::vector<std::string> split(const std::string &s)
	{
		std::vector<std::string> out;
		size_t a = 0;
		while (a <= s.size())
		{
			size_t b = s.find(',', a);
			if (b == std::string::npos)
				b = s.size();
			std::string t = trim(s.substr(a, b - a));
			if (!t.empty())
				out.push_back(t);
			a = b + 1;
		}
		return out;
	}
	void flush(const Section &s)
	{
		if (s.name == "TrainUnit")
		{
			RollingUnit u;
			for (const auto &kv : s.kv)
			{
				if (kv.first == "id") u.id = kv.second;
				else if (kv.first == "tags") u.tags = split(kv.second);
				else if (kv.first == "length") u.length = number(kv.second);
				else if (kv.first == "width") u.width = number(kv.second);
				else if (kv.first == "tex_m_width") u.tex_m_width = number(kv.second);
			}
			u.mod = mod_;
			if (!u.id.empty() && u.length > 0)
			{
				if (u.id.size() <= kUnitIdBytes && units.size() < kStockUnits && list_units_ < kListUnits)
				{
					units.push_back(u);
					++list_units_;
				}
				else
					++left_out.units;
			}
		}
		else if (s.name == "TrainMultipleUnit" || s.name == "Train")
		{
			Train t;
			t.mod = mod_;
			for (const auto &kv : s.kv)
			{
				if (kv.first == "tags")
					t.tags = split(kv.second);
				else if (kv.first.compare(0, 11, "composition") == 0)
				{
					// "id,name,unit [least usual most],unit flip,...": each part's first word may be a unit
					const std::vector<std::string> parts = split(kv.second);
					RawComposition rc;
					rc.mod = mod_;
					// (more units in order than any train has, or more of one than any train has cars: not
					// a train; left out whole - see kCompositionEntries)
					bool sound = parts.size() <= kCompositionEntries + 2;
					for (size_t k = 0; k < parts.size(); ++k)
					{
						const std::string &part = parts[k];
						const size_t sp = part.find(' ');
						const std::string unit = sp == std::string::npos ? part : part.substr(0, sp);
						t.units.push_back(unit);
						if (k == 0)
							rc.id = unit;
						if (k < 2 || !sound)
							continue; // its id and its name (or nothing of it is kept)
						RawEntry e;
						e.unit = unit;
						// its least and its most: the first and the last of the numbers after its name
						bool counted = false;
						size_t at = sp;
						while (at != std::string::npos && at < part.size())
						{
							while (at < part.size() && part[at] == ' ')
								++at;
							const size_t end = part.find(' ', at);
							const std::string w = part.substr(at, end == std::string::npos ? std::string::npos : end - at);
							if (!w.empty() && w[0] >= '0' && w[0] <= '9')
							{
								e.hi = whole(w);
								if (!counted)
									e.lo = e.hi;
								counted = true;
							}
							at = end;
						}
						if (e.hi < e.lo || e.hi > 64)
							e.hi = e.lo;
						sound = sound && e.lo <= kCompositionCount;
						rc.entries.push_back(e);
					}
					if (sound && raw_compositions_.size() < kStockTrains)
						raw_compositions_.push_back(std::move(rc));
					else
						++left_out.compositions;
				}
			}
			// the older way of putting a train together: a head, so many of one car, a tail
			// ("min_cars", "max_cars": counted with or without the two ends, it is not said)
			std::string head, car, tail, id;
			int least = 0, most = 0;
			for (const auto &kv : s.kv)
			{
				if (kv.first == "head_id") head = trim(kv.second);
				else if (kv.first == "car_id") car = trim(kv.second);
				else if (kv.first == "tail_id") tail = trim(kv.second);
				else if (kv.first == "id") id = trim(kv.second);
				else if (kv.first == "min_cars") least = whole(kv.second);
				else if (kv.first == "max_cars") most = whole(kv.second);
			}
			if (!car.empty() && most > 0 && most <= 64)
			{
				RawComposition rc;
				rc.mod = mod_;
				rc.id = id.empty() ? car : id;
				if (!head.empty())
					rc.entries.push_back({ head, 1, 1 });
				// (two fewer than the least of the two, and no fewer than none; written so that no least
				// there can be runs past an int's end)
				rc.entries.push_back({ car, std::max(2, std::min(least, most)) - 2, most });
				if (!tail.empty())
					rc.entries.push_back({ tail, 1, 1 });
				for (const RawEntry &e : rc.entries)
					t.units.push_back(e.unit);
				if (raw_compositions_.size() < kStockTrains)
					raw_compositions_.push_back(std::move(rc));
				else
					++left_out.compositions;
			}
			if (trains_.size() < kStockTrains)
				trains_.push_back(t);
			else
				++left_out.trains;
		}
	}
};
} // namespace n3d
