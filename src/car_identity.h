// Which car is which: what each of the game's unit hashes is (UnitBook), which car of this frame
// was which car of the frame before (match_cars), what a car keeps of that (carry_units), and why a
// car has no model of its own (car_why). Pure C++ (tests/test_identity.cpp).
//
// The game's record of a train names each of its cars by a 64-bit hash of its unit (trainmem.h);
// a unit has one hash. A car of a train the game drew is bound to its record's car (the train's
// identity and the car's number in it), and through that car's hash to a unit: its Workshop item
// and its id. The length of a car's sprite only helps: several mods' units are of one length (a
// VIA LRC coach and a GO BiLevel coach are both 25.91 m, drawn from 30 m of their pictures).
//
// Which unit a hash is, is learnt three ways, each with how sure it is:
//   - a mod's compositions fitting the pattern of a train's hashes (rollingstock.h,
//     units_by_pattern). A pattern a player put together that only another mod's composition fits
//     is told wrong (an LRC train as a GO train); so such a fit is only the session's (60): given
//     to a car only where its length cannot be another mod's unit, or where its train is sure of
//     the unit's mod; never written to the file;
//   - the cars of a train the game drew, when its record's cars line up with them one by one (the
//     whole train in view, as many cars as its record has, or the car at the end counted from): a
//     car whose own picture or length is sure votes for its record car's hash (one vote a train
//     every few seconds); three votes with no rival make it the session's, six a verified one;
//   - seen so lined up: as long as its car, not of another mod than the drawn train is sure of, and
//     what the car's own picture says, twice with something that backs it (the picture, a length
//     only its mod has, the train's mods), and a hash is verified (90).
// Anything seen lined up that contradicts a hash (another length, a train sure to be another mod's,
// another picture) revokes it at once, and with it what the same fit told; the fit is not taken
// again. Two hashes claiming one unit are not both kept. Only verified hashes are written to
// nimby3d_units.txt, with where each was learnt from, how sure, and the format's version; what an
// older file holds is kept only as a hint (30), never given to a car, until a fit or the screen
// bears it out (the old file was taught by length, and taught wrong).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "rollingstock.h"
#include "trains.h"

namespace n3d
{
// ---------------------------------------------------------------- how sure, and from where
namespace hash_from
{
enum : uint8_t
{
	none = 0,
	composition = 1, // a mod's composition fitted the pattern of a train's hashes
	cars = 2,        // the cars of drawn trains lined up with their records' cars
	old_file = 3,    // nimby3d_units.txt of the first format (a hint)
};
inline const char *name(uint8_t f)
{
	return f == composition ? "composition" : f == cars ? "cars" : f == old_file ? "old-file" : "none";
}
inline uint8_t parse(const char *s)
{
	return strcmp(s, "composition") == 0 ? composition : strcmp(s, "cars") == 0 ? cars : strcmp(s, "old-file") == 0 ? old_file : none;
}
} // namespace hash_from
constexpr int kHashHint = 30;     // kept, not given to any car
constexpr int kHashSession = 60;  // given where it cannot be another mod's unit; not written down
constexpr int kHashVerified = 90; // given; written to the file
constexpr int kUnitsFileVersion = 2;

struct HashEntry
{
	int32_t unit = -1;
	uint8_t from = hash_from::none;
	uint8_t sure = 0;
	uint32_t fit = 0;    // the composition fit that told it (0: none): what one fit told is revoked together
	uint16_t seen = 0;   // sightings lined up that agreed (one a train every few seconds)
	uint16_t backed = 0; // ... of them with something that backs it
	struct Vote
	{
		int32_t unit = -1;
		uint16_t n = 0;
	};
	std::vector<Vote> votes; // what the cars' own sprites said it is
	uint64_t last_train = 0; // the last sighting: of which train, and when (seconds)
	double last_at = -1e9;
};

// ---- what the catalogue says of lengths and mods
inline bool unit_ok(const RollingStock &rs, int32_t u) { return u >= 0 && size_t(u) < rs.units.size(); }
inline std::string unit_name(const RollingStock &rs, int32_t u)
{
	if (!unit_ok(rs, u))
		return "(none)";
	const RollingUnit &r = rs.units[size_t(u)];
	return (r.mod.empty() ? std::string("game") : r.mod) + "/" + r.id;
}
// The mods a drawn train is sure to have cars of: of each car (its span), the mod every unit as long
// is of, where that is one mod.
inline std::vector<std::string> sure_mods(const RollingStock &rs, const std::vector<uint16_t> &spans)
{
	std::vector<std::string> out;
	for (uint16_t s : spans)
	{
		if (s == 0)
			continue;
		// (asked for every train of every picture: whether a length is of one mod is worked out once,
		// with the lists - rollingstock.h, finish())
		const std::vector<uint32_t> &c = rs.units_of_span(s);
		if (c.empty())
			continue;
		if (rs.span_of_one_mod(s) && std::find(out.begin(), out.end(), rs.units[c[0]].mod) == out.end())
			out.push_back(rs.units[c[0]].mod);
	}
	return out;
}
// Every unit of the length (`span`; 0: unit u's own) is of unit u's mod.
inline bool length_only_of_mod(const RollingStock &rs, int32_t u, uint16_t span = 0)
{
	if (!unit_ok(rs, u))
		return false;
	const uint16_t s = span != 0 ? span : rs.units[size_t(u)].span();
	const std::vector<uint32_t> &c = rs.units_of_span(s);
	return c.empty() || (rs.span_of_one_mod(s) && rs.units[c[0]].mod == rs.units[size_t(u)].mod);
}
// A car (`span`; 0: unit u's own length) of a train sure of `mods`, taken for unit u: u's mod is not
// one of them, while one of them has a unit as long. The train is that mod's; u is wrong.
inline bool other_mod(const RollingStock &rs, int32_t u, uint16_t span, const std::vector<std::string> &mods)
{
	if (!unit_ok(rs, u) || mods.empty())
		return false;
	const std::string &m = rs.units[size_t(u)].mod;
	if (std::find(mods.begin(), mods.end(), m) != mods.end())
		return false;
	// (which mods have a unit of a length is worked out once, with the lists - rollingstock.h, finish() -:
	// this is asked for every car of every picture)
	return rs.span_has_mod(span != 0 ? span : rs.units[size_t(u)].span(), mods);
}

// What a record's car was seen as, lined up with a car of the train the game drew.
struct Sighting
{
	uint64_t train = 0;       // the record's train
	double at = 0;            // seconds
	int32_t sprite_unit = -1; // what the car's own sprite is sure of (its picture, or a length no other unit has); -1 not sure
	uint16_t span = 0;        // the car's sprite's span
	const std::vector<std::string> *mods = nullptr; // the mods the drawn train is sure to have cars of
};

class UnitBook
{
public:
	std::unordered_map<uint64_t, HashEntry> entries;
	std::vector<std::string> notes; // what changed and why, for the log (the caller takes them)
	uint64_t serial = 1;            // changes with every change
	bool dirty = false;             // what the file is to hold has changed
	int revoked = 0, demoted = 0, promoted = 0, refused_fits = 0; // since the start

	const HashEntry *find(uint64_t h) const
	{
		const auto it = entries.find(h);
		return it == entries.end() ? nullptr : &it->second;
	}
	// the unit, if at least this sure
	int32_t unit(uint64_t h, int least = kHashSession) const
	{
		const HashEntry *e = find(h);
		return e != nullptr && e->sure >= least ? e->unit : -1;
	}
	int sure(uint64_t h) const
	{
		const HashEntry *e = find(h);
		return e != nullptr ? e->sure : 0;
	}
	size_t count(int least) const
	{
		size_t n = 0;
		for (const auto &kv : entries)
			n += kv.second.unit >= 0 && kv.second.sure >= least ? 1 : 0;
		return n;
	}
	// the hashes sure enough to be taken as known by units_by_pattern
	std::unordered_map<uint64_t, int32_t> settled() const
	{
		std::unordered_map<uint64_t, int32_t> out;
		for (const auto &kv : entries)
			if (kv.second.unit >= 0 && kv.second.sure >= kHashSession)
				out[kv.first] = kv.second.unit;
		return out;
	}

	// What one composition fit told (units_by_pattern, given settled()): a unit per key, -1 not told.
	// Returns how many hashes it told that were not told before.
	int told_by_fit(const std::vector<uint64_t> &keys, const std::vector<int32_t> &told, const RollingStock &rs)
	{
		const uint32_t fit = ++fits_;
		int fresh = 0;
		std::unordered_set<uint64_t> done;
		for (size_t k = 0; k < keys.size() && k < told.size(); ++k)
		{
			const uint64_t h = keys[k];
			const int32_t u = told[k];
			if (u < 0 || !unit_ok(rs, u) || !done.insert(h).second)
				continue;
			const auto r = refused_.find(h);
			if (r != refused_.end() && r->second.count(u))
			{
				++refused_fits;
				continue; // (told so before, and seen to be wrong)
			}
			if (verified_elsewhere(h, u))
				continue; // (another hash is verified as that unit: this one would be put back to a hint at once)
			HashEntry &e = entries[h];
			if (e.unit >= 0 && e.sure >= kHashSession)
				continue; // (given as known: the fit agrees)
			if (e.unit >= 0 && e.unit != u)
				note("hash " + hex(h) + ": a composition fit says " + unit_name(rs, u) + ", not " + unit_name(rs, e.unit) + " (" + hash_from::name(e.from) + ", a hint)");
			if (e.unit != u)
			{
				e.seen = e.backed = 0;
				e.votes.clear();
			}
			e.unit = u;
			e.from = hash_from::composition;
			e.sure = uint8_t(kHashSession);
			e.fit = fit;
			++fresh;
			claim(h, rs);
		}
		if (fresh > 0)
			++serial;
		return fresh;
	}

	// A record's car `h` seen lined up with a drawn car. What contradicts the hash revokes it; the
	// car's own sprite votes; what agrees counts towards its being verified.
	void sighted(uint64_t h, const Sighting &s, const RollingStock &rs)
	{
		auto it = entries.find(h);
		if (it != entries.end() && it->second.unit >= 0 && it->second.sure >= kHashHint)
		{
			const HashEntry &e = it->second;
			const RollingUnit &u = rs.units[size_t(e.unit)];
			std::string why;
			if (s.span != 0 && std::abs(int(u.span()) - int(s.span)) > 3)
				why = "its car is of another length (span " + std::to_string(s.span) + ", the unit's " + std::to_string(u.span()) + ")";
			else if (s.sprite_unit >= 0 && s.sprite_unit != e.unit)
				why = "its car's own picture is " + unit_name(rs, s.sprite_unit);
			else if (e.sure < kHashVerified && s.mods != nullptr && other_mod(rs, e.unit, s.span, *s.mods))
				why = "its train is sure to be of " + join(*s.mods) + ", which has a unit as long"; // (not a verified one: a locomotive of one mod may haul another's coaches)
			if (!why.empty())
			{
				revoke(h, why, rs);
				it = entries.end();
			}
		}
		const bool fresh_sight = it == entries.end() || it->second.last_train != s.train || s.at - it->second.last_at >= 3.0;
		if (!fresh_sight)
			return;
		// the car's own sprite: a vote
		if (s.sprite_unit >= 0 && unit_ok(rs, s.sprite_unit))
		{
			HashEntry &e = entries[h];
			it = entries.find(h);
			bool found = false;
			for (HashEntry::Vote &v : e.votes)
				if (v.unit == s.sprite_unit)
				{
					v.n = uint16_t(std::min(60000, v.n + 1));
					found = true;
				}
			if (!found)
				e.votes.push_back({ s.sprite_unit, 1 });
			int lead = -1, best = 0, rival = 0;
			for (const HashEntry::Vote &v : e.votes)
				if (v.n > best)
				{
					rival = std::max(rival, best);
					best = v.n;
					lead = v.unit;
				}
				else
					rival = std::max(rival, int(v.n));
			if ((e.unit < 0 || e.sure < kHashSession) && best >= 3 && rival * 4 <= best && !verified_elsewhere(h, lead))
			{
				if (e.unit != lead)
					e.seen = e.backed = 0;
				e.unit = lead;
				e.from = hash_from::cars;
				e.sure = uint8_t(kHashSession);
				e.fit = 0;
				note("hash " + hex(h) + ": " + unit_name(rs, lead) + " for this session (" + std::to_string(best) + " sightings by the cars' own sprites)");
				++serial;
				claim(h, rs);
			}
			else if (e.unit == lead && e.sure < kHashVerified && best >= 6 && rival == 0)
			{
				e.sure = uint8_t(kHashVerified);
				++promoted;
				dirty = true;
				++serial;
				note("hash " + hex(h) + ": " + unit_name(rs, lead) + " verified (" + std::to_string(best) + " sightings by the cars' own sprites)");
				claim(h, rs);
			}
		}
		// what agrees
		it = entries.find(h);
		if (it == entries.end())
			return;
		HashEntry &e = it->second;
		e.last_train = s.train;
		e.last_at = s.at;
		if (e.unit < 0)
			return;
		// (what the cars' sprites taught it, their sprites do not back again: those are its votes)
		const bool backing = (s.sprite_unit == e.unit && e.from != hash_from::cars) || (s.span != 0 && length_only_of_mod(rs, e.unit, s.span)) ||
			(s.mods != nullptr && std::find(s.mods->begin(), s.mods->end(), rs.units[size_t(e.unit)].mod) != s.mods->end());
		e.seen = uint16_t(std::min(60000, e.seen + 1));
		if (backing)
			e.backed = uint16_t(std::min(60000, e.backed + 1));
		// (not while another hash is verified as its unit: claim would put it back to a hint at once,
		// and the round, every few seconds, changed `serial` each time and had every pattern tried again)
		if (e.sure < kHashSession && backing && !verified_elsewhere(h, e.unit))
		{
			e.sure = uint8_t(kHashSession);
			++serial;
			note("hash " + hex(h) + ": " + unit_name(rs, e.unit) + " (" + hash_from::name(e.from) + ") borne out on screen: for this session");
			claim(h, rs);
		}
		if (e.sure >= kHashSession && e.sure < kHashVerified && e.backed >= 2)
		{
			e.sure = uint8_t(kHashVerified);
			++promoted;
			dirty = true;
			++serial;
			note("hash " + hex(h) + ": " + unit_name(rs, e.unit) + " (" + hash_from::name(e.from) + ") verified on screen");
			claim(h, rs);
		}
	}

	// Takes a hash back, and what the same fit told with it (but what is verified on its own).
	void revoke(uint64_t h, const std::string &why, const RollingStock &rs)
	{
		const auto it = entries.find(h);
		if (it == entries.end())
			return;
		const HashEntry e = it->second;
		entries.erase(it);
		++revoked;
		++serial;
		dirty = dirty || e.sure >= kHashVerified;
		if (e.unit >= 0 && (e.from == hash_from::composition || e.from == hash_from::old_file))
			refused_[h].insert(e.unit);
		int more = 0;
		if (e.fit != 0)
		{
			for (auto j = entries.begin(); j != entries.end();)
			{
				if (j->second.fit == e.fit && j->second.sure < kHashVerified)
				{
					if (j->second.unit >= 0)
						refused_[j->first].insert(j->second.unit);
					j = entries.erase(j);
					++more;
				}
				else
					++j;
			}
		}
		revoked += more;
		note("hash " + hex(h) + ": " + unit_name(rs, e.unit) + " (" + hash_from::name(e.from) + ", sure " + std::to_string(e.sure) + ") revoked: " + why +
			(more > 0 ? "; with it " + std::to_string(more) + " more the same composition fit told" : ""));
	}

	// nimby3d_units.txt: what is verified, with where it was learnt from and how sure
	std::string save_text(const RollingStock &rs) const
	{
		// A tab between a line's fields: a mod's folder, or a unit, may have blanks in its name, and the
		// first release (0.1.0), which put blanks between the fields, read such a name back only up to
		// its first blank - what was verified of a mod in a folder like "My Trains" was learnt anew
		// every session. (That release still reads these lines, where the name has no blank: a tab is
		// a blank to it. The format's number stays.) A line is as long as its name: put together in a
		// buffer of 512 bytes, a long one lost its end and ran into the next.
		std::string s = "# nimby3d: which unit each of the game's unit hashes is. Only what was verified (the trains on screen bore it out) is kept here;\n"
						"# what a fit of the mods' compositions or the cars suggested is not, until verified. Delete this file to start again.\n"
						"# <hash> <Workshop item>/<unit> from=<composition|cars> sure=<0..100> seen=<sightings>, a tab between each two (a name may have blanks)\n";
		s += "n3d-units " + std::to_string(kUnitsFileVersion) + "\n";
		std::vector<std::pair<uint64_t, const HashEntry *>> list;
		std::unordered_set<uint64_t> written;
		for (const auto &kv : entries)
			if (kv.second.sure >= kHashVerified && unit_ok(rs, kv.second.unit) && can_be_written(unit_name(rs, kv.second.unit)))
			{
				list.push_back({ kv.first, &kv.second });
				written.insert(kv.first);
			}
		std::sort(list.begin(), list.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
		for (const auto &kv : list)
			s += file_line(kv.first, *kv.second, unit_name(rs, kv.second->unit)) + "\n";
		// the lines of the file read that were not understood now, as they were (a hash written
		// above again, learnt anew this session, is not written twice)
		for (const KeptLine &k : kept_)
			if (!(k.has_hash && written.count(k.hash)))
				s += k.text + "\n";
		return s;
	}
	struct LoadReport
	{
		int version = 1;
		int verified = 0, hints = 0, dropped_guesses = 0, unknown_units = 0, bad_lines = 0;
		int kept = 0; // lines kept as they are, to be written back (units not installed now, lines not understood)
	};
	// Reads nimby3d_units.txt (what was there before is kept where the file does not say otherwise).
	// A line of the file's own format that is not understood now, above all one of a unit that is not
	// installed (its mod unsubscribed for a while), is kept as it is and written back by save_text:
	// what was verified of it is not lost.
	LoadReport load_text(const std::string &text, const RollingStock &rs)
	{
		LoadReport rep;
		kept_.clear();
		size_t a = 0;
		bool first = true;
		while (a < text.size())
		{
			size_t b = text.find('\n', a);
			if (b == std::string::npos)
				b = text.size();
			std::string line = text.substr(a, b - a);
			a = b + 1;
			while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
				line.pop_back();
			if (line.empty() || line[0] == '#')
				continue;
			if (first)
			{
				first = false;
				if (line.compare(0, 10, "n3d-units ") == 0 && line.size() > 10 && line[10] >= '0' && line[10] <= '9')
				{
					rep.version = int(count_of(line, 10));
					continue;
				}
			}
			const FileLine line_ = split_line(line, rep.version >= 2);
			const uint64_t h = line_.hash;
			// (the first format's lines are not kept: its file is moved aside, and what it held was
			// only ever a hint)
			const bool keep = rep.version >= 2 && kept_.size() < 100000;
			if (line_.name.empty())
			{
				++rep.bad_lines;
				if (keep)
					kept_.push_back({ line_.has_hash, h, line });
				continue;
			}
			const int32_t u = find_unit(rs, line_.name);
			if (u < 0)
			{
				++rep.unknown_units;
				if (keep)
					kept_.push_back({ true, h, line });
				continue;
			}
			HashEntry e;
			e.unit = u;
			if (rep.version >= 2)
			{
				unsigned sure = 0, seen = 0;
				std::string from;
				for (const std::string &w : line_.words)
				{
					if (w.compare(0, 5, "from=") == 0)
						from = w.substr(5);
					else if (w.compare(0, 5, "sure=") == 0)
						sure = count_of(w, 5);
					else if (w.compare(0, 5, "seen=") == 0)
						seen = count_of(w, 5);
				}
				e.from = hash_from::parse(from.c_str());
				e.sure = uint8_t(sure >= unsigned(kHashVerified) ? kHashVerified : kHashHint);
				e.seen = uint16_t(std::min(60000u, seen));
				e.backed = e.sure >= kHashVerified ? 2 : 0;
				(e.sure >= kHashVerified ? rep.verified : rep.hints) += 1;
			}
			else if (!line_.words.empty() && line_.words[0] == "composition")
			{
				e.from = hash_from::old_file;
				e.sure = uint8_t(kHashHint);
				++rep.hints;
			}
			else
			{
				++rep.dropped_guesses; // (learnt from the sprites' lengths alone: not kept)
				continue;
			}
			entries[uint64_t(h)] = e;
		}
		for (const auto &kv : entries)
			if (kv.second.sure >= kHashVerified)
				claim(kv.first, rs);
		++serial;
		dirty = rep.version < kUnitsFileVersion && (rep.hints + rep.dropped_guesses) > 0;
		rep.kept = int(kept_.size());
		return rep;
	}

	// The lists were read again while the game runs and came out different (stock_reload.h): unit u of
	// the lists as they were (`was`) is unit now_of_was[u] of those there are now (`now`), -1 if it is
	// gone. What is verified stays, as the file would have kept it over a restart of the game: of a unit
	// still there under its number now; of a unit that is gone as a line of the file, written back as it
	// is (its mod may come back); and a line kept so before, whose unit is there now, is a verified hash
	// again. What was only the session's - told by the compositions and the lengths of the lists as they
	// were - is dropped with what was refused, and learnt anew from the lists as they are. (An older
	// file's hints, never given to a car, stay hints where their unit is still there.)
	// Returns how many verified hashes are kept for units of `now`.
	int restock(const RollingStock &was, const RollingStock &now, const std::vector<int32_t> &now_of_was)
	{
		std::unordered_map<uint64_t, HashEntry> stay;
		std::unordered_set<uint64_t> told;
		std::string text = "n3d-units " + std::to_string(kUnitsFileVersion) + "\n";
		for (const auto &kv : entries)
		{
			const HashEntry &e = kv.second;
			if (!unit_ok(was, e.unit))
				continue;
			const int32_t u = size_t(e.unit) < now_of_was.size() ? now_of_was[size_t(e.unit)] : -1;
			if (e.sure < kHashVerified)
			{
				if (e.from == hash_from::old_file && unit_ok(now, u))
				{
					HashEntry k;
					k.unit = u;
					k.from = hash_from::old_file;
					k.sure = uint8_t(kHashHint);
					stay.emplace(kv.first, std::move(k));
				}
				continue;
			}
			told.insert(kv.first);
			if (unit_ok(now, u))
			{
				HashEntry k = e;
				k.unit = u;
				k.fit = 0;
				k.votes.clear();
				stay.emplace(kv.first, std::move(k));
			}
			else if (can_be_written(unit_name(was, e.unit)))
				text += file_line(kv.first, e, unit_name(was, e.unit)) + "\n";
		}
		for (const KeptLine &k : kept_)
			if (!(k.has_hash && told.count(k.hash)))
				text += k.text + "\n";
		const bool was_dirty = dirty;
		entries = std::move(stay);
		refused_.clear();
		load_text(text, now); // (the lines: kept again, or of a unit that is there now; every verified hash claims its unit)
		dirty = was_dirty;
		return int(count(kHashVerified));
	}

private:
	uint32_t fits_ = 0;
	std::unordered_map<uint64_t, std::unordered_set<int32_t>> refused_; // hash -> units it was revoked as (not told so again)
	struct KeptLine
	{
		bool has_hash = false;
		uint64_t hash = 0;
		std::string text;
	};
	std::vector<KeptLine> kept_; // lines of the file read not understood now, written back as they were

	// (a name with a tab or another control character in it cannot be a field of a line: not written,
	// and learnt again next time)
	static bool can_be_written(const std::string &name)
	{
		for (char c : name)
			if (uint8_t(c) < 32 || c == 127)
				return false;
		return true;
	}
	// A verified hash as a line of the file (without its end): the unit by its name.
	static std::string file_line(uint64_t h, const HashEntry &e, const std::string &name)
	{
		char rest[96];
		snprintf(rest, sizeof(rest), "\tfrom=%s\tsure=%d\tseen=%u", hash_from::name(e.from), int(e.sure), unsigned(e.seen));
		return hex(h) + "\t" + name + rest;
	}

	// A line of the file: its hash, the unit's name, and the words after it.
	struct FileLine
	{
		bool has_hash = false;
		uint64_t hash = 0;
		std::string name;               // empty: the line has none
		std::vector<std::string> words; // from=..., sure=..., seen=... (the first format: where it was learnt from)
	};
	// A line as save_text writes it now has a tab between its fields. One without a tab is the first
	// release's, or the first format's, with blanks between them. There (`fields`: the second format)
	// the words from=, sure= and seen= at its end are the fields and all between the hash and them is
	// the name, blanks and all; in the first format the name is one word, and the next where it was
	// learnt from. Blanks are the space and the tab, whatever the game's locale is: sscanf's %s
	// follows it, and under a Western European one cut a name at the byte A0 (the end of "à" and of
	// one Chinese character in 64 in UTF-8).
	static FileLine split_line(const std::string &line, bool fields)
	{
		FileLine out;
		size_t at = 0;
		while (at < line.size() && (line[at] == ' ' || line[at] == '\t'))
			++at;
		size_t digits = 0;
		for (; at < line.size() && digits <= 16; ++at, ++digits)
		{
			const char c = line[at];
			const int v = c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : (c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1));
			if (v < 0)
				break;
			out.hash = (out.hash << 4) | uint64_t(v);
		}
		if (digits == 0 || digits > 16 || (at < line.size() && line[at] != ' ' && line[at] != '\t'))
			return out; // (no hash: not a line of this file)
		out.has_hash = true;
		if (line.find('\t', at) != std::string::npos)
		{
			// tabs: the name, then the words
			bool named = false;
			while (at < line.size())
			{
				const size_t end = std::min(line.find('\t', at), line.size());
				if (end > at)
				{
					if (!named)
						out.name = line.substr(at, end - at);
					else
						out.words.push_back(line.substr(at, end - at));
					named = true;
				}
				at = end + 1;
			}
			return out;
		}
		// blanks: every word, and where each begins
		std::vector<std::pair<size_t, size_t>> word;
		while (at < line.size())
		{
			while (at < line.size() && line[at] == ' ')
				++at;
			const size_t end = std::min(line.find(' ', at), line.size());
			if (end > at)
				word.push_back({ at, end });
			at = end;
		}
		if (word.empty())
			return out;
		size_t name_words = 1;
		if (fields)
		{
			name_words = word.size();
			while (name_words > 0)
			{
				const size_t a = word[name_words - 1].first;
				if (line.compare(a, 5, "from=") != 0 && line.compare(a, 5, "sure=") != 0 && line.compare(a, 5, "seen=") != 0)
					break;
				--name_words;
			}
			if (name_words == 0)
				return out; // (fields and no name)
		}
		out.name = line.substr(word[0].first, word[name_words - 1].second - word[0].first);
		for (size_t k = name_words; k < word.size(); ++k)
			out.words.push_back(line.substr(word[k].first, word[k].second - word[k].first));
		return out;
	}
	// the number written at `at` in `s` (digits; none: 0; no more than a thousand million)
	static unsigned count_of(const std::string &s, size_t at)
	{
		unsigned v = 0;
		for (; at < s.size() && s[at] >= '0' && s[at] <= '9'; ++at)
			v = std::min(100000000u, v) * 10u + unsigned(s[at] - '0');
		return v;
	}

	// Another hash than `h` is verified as unit `u`. (One unit, one hash: `h` taken for it would be
	// put back to a hint at once by claim.)
	bool verified_elsewhere(uint64_t h, int32_t u) const
	{
		if (u < 0)
			return false;
		for (const auto &kv : entries)
			if (kv.first != h && kv.second.unit == u && kv.second.sure >= kHashVerified)
				return true;
		return false;
	}

	static std::string hex(uint64_t h)
	{
		char b[24];
		snprintf(b, sizeof(b), "%016llx", (unsigned long long)h);
		return b;
	}
	static std::string join(const std::vector<std::string> &v)
	{
		std::string s;
		for (const std::string &m : v)
			s += (s.empty() ? "" : ", ") + (m.empty() ? std::string("game") : m);
		return s;
	}
	static int32_t find_unit(const RollingStock &rs, const std::string &name)
	{
		const size_t sl = name.find('/');
		if (sl == std::string::npos)
			return -1;
		std::string mod = name.substr(0, sl);
		const std::string id = name.substr(sl + 1);
		if (mod == "game")
			mod.clear();
		for (size_t u = 0; u < rs.units.size(); ++u)
			if (rs.units[u].mod == mod && rs.units[u].id == id)
				return int32_t(u);
		return -1;
	}
	void note(const std::string &s)
	{
		if (notes.size() < 400)
			notes.push_back(s);
	}
	// One unit, one hash: a verified hash takes its unit from a hash only the session's (back to a
	// hint); two of one sureness are both kept (neither is given where it could be wrong: may_apply).
	void claim(uint64_t h, const RollingStock &rs)
	{
		auto me = entries.find(h);
		if (me == entries.end() || me->second.sure < kHashSession || me->second.unit < 0)
			return;
		for (auto &kv : entries)
		{
			if (kv.first == h || kv.second.unit != me->second.unit || kv.second.sure < kHashSession || kv.second.sure == me->second.sure)
				continue;
			const bool mine = me->second.sure > kv.second.sure;
			HashEntry &loser = mine ? kv.second : me->second;
			const uint64_t lost = mine ? kv.first : h, won = mine ? h : kv.first;
			loser.sure = uint8_t(kHashHint);
			++demoted;
			++serial;
			note("hash " + hex(lost) + ": back to a hint (" + unit_name(rs, loser.unit) + "): hash " + hex(won) + " is verified as that unit");
			if (!mine)
				return;
		}
	}
};

// Whether hash entry `e` may be given to a car: verified; or the session's, the car's train not sure
// to be another mod's, and either the train sure of the unit's mod or a length (the car's `span`; 0,
// a car laid from its record: the unit's own) no other mod's unit has.
// `mods`: the mods the drawn train is sure of, and those of its record's verified hashes.
inline bool may_apply(const HashEntry &e, const RollingStock &rs, uint16_t span, const std::vector<std::string> &mods)
{
	if (!unit_ok(rs, e.unit) || e.sure < kHashSession)
		return false;
	if (e.sure >= kHashVerified)
		return true; // (what the trains' lengths suggest does not undo it: one mod's locomotive may haul another's coaches)
	if (other_mod(rs, e.unit, span, mods))
		return false;
	if (std::find(mods.begin(), mods.end(), rs.units[size_t(e.unit)].mod) != mods.end())
		return true;
	return length_only_of_mod(rs, e.unit, span);
}

// ---------------------------------------------------------------- the same car, frame to frame
struct TrackedCar
{
	double x = 0, y = 0;     // its middle, Mercator metres
	float ax = 0, ay = 0;    // half its length, along it
	float half_width = 0;
	bool front_at_a = false;
	bool drawn = true;       // drawn by the game: its facing, livery and span are its sprite's
	uint8_t group = 255;     // the level it was drawn with (Car::group)
	bool mixed = false;      // its train has cars on two levels (running onto a viaduct, into a tunnel)
	uint32_t c1 = 0, c2 = 0; // its livery
	uint16_t span = 0;
	int64_t run = -1;        // the run of track under it (-1: not known)
	bool run_end = false;    // ... near an end of it (where it may run onto another)
};
struct MatchStats
{
	int matched = 0;
	// pairs close enough to be the same car, not taken because: lying across, beside it (another
	// track), facing the other way, another livery, another length, another level, another run of track
	int across = 0, beside = 0, facing = 0, livery = 0, length = 0, level = 0, track = 0;
};
// For each car of `now`, the car of `before` it is (-1: none). Pairs nearest along the line first,
// each car of `before` taken once. Not the same car: lying across it; more than 1.5 m beside its line
// (another track: neighbouring tracks are some 4 m apart); further along than it could have run
// (some 0.45 of its length); facing the other way, in another livery, of another length (both drawn
// by the game); on another level (unless its train is between two); on another run of track (unless
// near an end of one). Distances in Mercator metres (`lat_scale` of them a metre).
inline std::vector<int32_t> match_cars(const std::vector<TrackedCar> &before, const std::vector<TrackedCar> &now, double lat_scale, MatchStats *stats = nullptr)
{
	std::vector<int32_t> prev(now.size(), -1);
	if (before.empty() || now.empty())
		return prev;
	const double cell = 24.0 * lat_scale;
	const auto key = [](int64_t x, int64_t y) { return (uint64_t(uint32_t(x)) << 32) | uint32_t(y); };
	std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
	for (size_t j = 0; j < before.size(); ++j)
		cells[key(int64_t(std::floor(before[j].x / cell)), int64_t(std::floor(before[j].y / cell)))].push_back(uint32_t(j));
	struct Pair { double cost; uint32_t i, j; };
	std::vector<Pair> pairs;
	MatchStats st;
	for (size_t i = 0; i < now.size(); ++i)
	{
		const TrackedCar &n = now[i];
		const double ln = std::hypot(double(n.ax), double(n.ay));
		if (ln < 1e-3)
			continue;
		const int64_t gx = int64_t(std::floor(n.x / cell)), gy = int64_t(std::floor(n.y / cell));
		for (int64_t oy = -1; oy <= 1; ++oy)
			for (int64_t ox = -1; ox <= 1; ++ox)
			{
				const auto it = cells.find(key(gx + ox, gy + oy));
				if (it == cells.end())
					continue;
				for (uint32_t j : it->second)
				{
					const TrackedCar &b = before[j];
					const double lb = std::hypot(double(b.ax), double(b.ay));
					if (lb < 1e-3)
						continue;
					const double ux = b.ax / lb, uy = b.ay / lb, dx = n.x - b.x, dy = n.y - b.y;
					const double along = std::fabs(dx * ux + dy * uy), side = std::fabs(dx * uy - dy * ux);
					if (along > std::max(3.0 * lat_scale, 0.45 * 2.0 * lb) || side > std::max(4.5 * lat_scale, double(b.half_width)))
						continue; // (not near enough to be the same car: not counted)
					const double cosang = (double(n.ax) * ux + double(n.ay) * uy) / ln;
					if (std::fabs(cosang) < 0.94) { ++st.across; continue; }
					if (side > std::max(1.5 * lat_scale, 0.5 * double(b.half_width))) { ++st.beside; continue; }
					if (b.drawn && n.drawn)
					{
						if ((cosang > 0) != (b.front_at_a == n.front_at_a)) { ++st.facing; continue; }
						if (b.c1 != n.c1 || b.c2 != n.c2) { ++st.livery; continue; }
						if (std::abs(int(b.span) - int(n.span)) > 3) { ++st.length; continue; }
					}
					if (b.group != 255 && n.group != 255 && b.group != n.group && !b.mixed && !n.mixed) { ++st.level; continue; }
					if (b.run >= 0 && n.run >= 0 && b.run != n.run && !b.run_end && !n.run_end) { ++st.track; continue; }
					pairs.push_back({ along * along + 4.0 * side * side, uint32_t(i), j });
				}
			}
	}
	std::sort(pairs.begin(), pairs.end(), [](const Pair &p, const Pair &q) { return p.cost < q.cost || (p.cost == q.cost && (p.i < q.i || (p.i == q.i && p.j < q.j))); });
	std::vector<uint8_t> taken(before.size(), 0);
	for (const Pair &p : pairs)
		if (prev[p.i] < 0 && !taken[p.j])
		{
			prev[p.i] = int32_t(p.j);
			taken[p.j] = 1;
			++st.matched;
		}
	if (stats != nullptr)
		*stats = st;
	return prev;
}

// ---------------------------------------------------------------- what a car keeps of the frame before
// What a car was told it is, and how (trains.h unit_from), and its record's car if bound to one.
struct CarMemory
{
	int32_t unit = -1;
	uint8_t src = unit_from::none;
	uint32_t bind_train = 0;
	uint16_t bind_index = 0xFFFF;
};
struct CarryStats
{
	int kept = 0, kept_bound = 0;
	// bindings undone: the drawn train is another record's this frame; the record's car is another
	// car's; the record's hash is no longer known (revoked); the unit does not fit the car (its
	// length, or a train sure to be another mod's)
	int other_record = 0, claimed = 0, undone = 0, misfit = 0;
	int revoked() const { return other_record + claimed + undone + misfit; }
};
// Why a car has no model of its own (for the log, car by car).
namespace car_why
{
enum : uint8_t
{
	modelled = 0,
	// its identity is not known
	no_unit_of_length, // no unit in the game's lists is as long
	length_shared,     // several units are as long; nothing told which
	hash_unknown,      // its record's car: what its hash is, is not known yet
	hash_unsure,       // ... known only for this session, and the length could be another mod's unit
	revoked,           // what it was taken for was undone this frame (conflicting evidence)
	// its identity is known
	no_model,          // its mod brings no model for its unit
	not_on_card,       // the model is there; not on the graphics card (its upload failed)
	not_drawn,         // in a tunnel, more cars than are modelled in a frame, or not placed on the track
	truncated,         // the shader pack's capture buffer had no room for it
	kinds
};
inline const char *name(uint8_t w)
{
	static const char *const n[kinds] = { "modelled", "identity unresolved: no unit as long", "identity unresolved: length shared by several units",
		"identity unresolved: its record's hash not learnt", "identity unresolved: its hash only for this session and the length could be another mod's",
		"identity revoked this frame (conflicting evidence)", "asset missing: no model for its unit", "upload failed: model not on the card",
		"visibility: not drawn (tunnel, too many cars, not placed)", "capture truncated: no room in the shader pack's buffer" };
	return w < kinds ? n[w] : "?";
}
} // namespace car_why

// Carries what each car of `cars` was in the frame before (`was`, through each car's `prev` from
// match_cars) to those nothing surer told this frame (its record, counted from an end; its own
// picture). A car bound to its record's car stays bound (its unit what `record_unit` says that car is
// now) unless: its drawn train is bound to another record this frame (and is no longer than that
// record's train: two trains standing nose to tail are drawn as one), its record's car is another
// car's (by its record, or a car before it in `cars` that kept it), the record's hash is no longer
// known, or `fits` refuses the unit for it. Any other car keeps the unit it had if it has none (or
// only one told by place), and `fits` takes it. A car whose binding was undone and that has no unit
// is marked car_why::revoked.
// `record_unit(train, index, unit, verified)`: false if the record was not read this frame; else true,
// the unit (-1: not known) and whether its hash is verified. `record_cars(train)`: how many cars its
// record has (0: not known). `fits(car, unit, verified)`: the unit may be the car's.
template <class RecordUnit, class RecordCars, class Fits>
CarryStats carry_units(std::vector<Car> &cars, const std::vector<CarMemory> &was, RecordUnit record_unit, RecordCars record_cars, Fits fits)
{
	CarryStats st;
	const auto key = [](uint32_t t, uint16_t k) { return (uint64_t(t) << 16) | k; };
	std::unordered_map<uint64_t, size_t> claimed;
	std::unordered_map<uint16_t, uint32_t> train_record; // drawn train -> the record bound to it
	std::unordered_map<uint16_t, int> drawn_cars;
	for (size_t i = 0; i < cars.size(); ++i)
	{
		++drawn_cars[cars[i].train];
		if (cars[i].unit_src == unit_from::record && cars[i].bind_index != 0xFFFF)
		{
			claimed.emplace(key(cars[i].bind_train, cars[i].bind_index), i);
			train_record.emplace(cars[i].train, cars[i].bind_train);
		}
	}
	for (size_t i = 0; i < cars.size(); ++i)
	{
		Car &c = cars[i];
		if (c.unit_src == unit_from::record || (c.unit_src == unit_from::sprite && c.unit >= 0))
			continue;
		const int32_t j = c.prev;
		if (j < 0 || size_t(j) >= was.size())
			continue;
		const CarMemory &p = was[size_t(j)];
		if (p.src == unit_from::record || p.src == unit_from::kept_bound)
		{
			int32_t u = p.unit;
			int *undo = nullptr;
			const auto tr = train_record.find(c.train);
			const int rc = tr != train_record.end() ? record_cars(tr->second) : 0;
			if (tr != train_record.end() && tr->second != p.bind_train && rc > 0 && drawn_cars[c.train] <= rc)
				undo = &st.other_record;
			else if (claimed.count(key(p.bind_train, p.bind_index)))
				undo = &st.claimed;
			else
			{
				int32_t now = -1;
				bool verified = false;
				if (record_unit(p.bind_train, p.bind_index, now, verified))
				{
					if (now < 0)
						undo = &st.undone;
					else
						u = now;
				}
				if (undo == nullptr && !fits(c, u, verified))
					undo = &st.misfit;
			}
			if (undo != nullptr)
			{
				++*undo;
				if (c.unit < 0)
					c.why = car_why::revoked;
				continue;
			}
			c.unit = u;
			c.unit_src = unit_from::kept_bound;
			c.bind_train = p.bind_train;
			c.bind_index = p.bind_index;
			claimed.emplace(key(p.bind_train, p.bind_index), i);
			++st.kept_bound;
		}
		else if (p.unit >= 0 && (c.unit < 0 || (c.unit_src == unit_from::placed && (p.src == unit_from::placed || p.src == unit_from::kept))))
		{
			// (a car told only by place keeps what it was told first, rather than change to another
			// guess as the train runs on)
			if (!fits(c, p.unit, false))
			{
				++st.misfit;
				continue;
			}
			c.unit = p.unit;
			c.unit_src = unit_from::kept;
			++st.kept;
		}
	}
	return st;
}
} // namespace n3d
