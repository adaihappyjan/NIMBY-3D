// Reading the mods again while the game runs. The unit lists (mod.txt) and the model packs
// (nimby3d\manifest.json and the files it names) of the game, the Workshop's items and the player's
// own mods are read, when trains are first to be drawn, by a thread of their own (addon.cpp,
// stock_worker). It then stays and watches them: a model exported from the train editor, a pack unpacked, a
// list edited, a mod subscribed to or deleted is seen within seconds and read, and what was made is
// handed to the render thread between two pictures. This header holds what that takes and can be
// worked out without the game, the graphics card or the disk (tests/test_reload.cpp):
//
//   - what is watched (StockSeen: of each mod, its list's and its nimby3d folder's files by name,
//     size and time written, a number each) and what changed between two looks (diff_seen);
//   - when to read again (ReloadTimer): once nothing more has changed for a second - an export writes
//     several files, the manifest last -, no sooner than two seconds after the read before, and at the
//     latest a quarter of a minute after files began to change that never stop;
//   - the packs read again (read_packs): one whose folder is as it was is taken as it was last read,
//     without a file of it being opened; one that changed is read whole, and of its models those made
//     from the same files as before (VehicleModel::made_of) stay the models they were. Nothing is
//     turned down for longer than its files stay as they are: a model whose file is not yet the one
//     its manifest names is read again with the next change - and one whose file could not be opened
//     at all, where no change will ever tell that it now can, a few seconds later (ReloadTimer), and
//     at every read after that;
//   - which models of the table in use are in the new one (plan_carry: the very same model, by its
//     address), so that what the graphics card holds of them is kept (carry_levels) and what it holds
//     of the others is let go - on the render thread, between two pictures, when no draw names them;
//   - which unit of the lists as they were is which of the lists as they are (units_now).
// Pure C++.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "rollingstock.h"
#include "vehicle_models.h"

namespace n3d
{
constexpr int64_t kReloadPollMs = 2000;       // how often the mods' files are looked at
constexpr int64_t kReloadSettlePollMs = 500;  // ... while something of them is changing
constexpr int64_t kReloadSettleMs = 1000;     // a change is read once nothing more has changed for this long
constexpr int64_t kReloadRestMs = 2000;       // ... and no sooner after the read before it was done
constexpr int64_t kReloadOverdueMs = 15000;   // files that never stop changing are read all the same, this long after they began to

// ---------------------------------------------------------------- what is watched
// (the numbers are put together the same way wherever they are made: FNV-1a over the parts)
inline uint64_t seen_mix(uint64_t h, uint64_t v)
{
	for (int k = 0; k < 8; ++k)
		h = (h ^ ((v >> (8 * k)) & 0xFFu)) * 1099511628211ull;
	return h;
}
inline uint64_t seen_mix(uint64_t h, const std::string &s)
{
	h = seen_mix(h, uint64_t(s.size()));
	for (char c : s)
		h = (h ^ uint8_t(c)) * 1099511628211ull;
	return h;
}
constexpr uint64_t kSeenStart = 1469598103934665603ull;

struct ModSeen
{
	std::string mod;         // its folder's name (a Workshop item's number); empty: the game's own
	uint8_t where = 0;       // 0 the game, 1 the Workshop, 2 the player's own (local) mods
	bool list = false;       // it has a mod.txt
	uint64_t list_bytes = 0; // ... of this size
	uint64_t list_sig = 0;   // ... its size and when it was written, as one number (0: none)
	bool manifest = false;   // its nimby3d folder has a manifest.json
	uint64_t pack_sig = 0;   // the files of its nimby3d folder: names, sizes, when written (0: no folder, or an empty one)
};
struct StockSeen
{
	std::vector<ModSeen> mods; // in the order they are read
	uint64_t other_sig = 0;    // nimby3d_vehicles.txt (which units borrow another unit's model)
	uint64_t doubles_sig = 0;  // the local folders not read for having the name of a Workshop item: their names (0: none)
	// everything as one number: the same as long as nothing that is read has changed
	uint64_t all() const
	{
		uint64_t h = seen_mix(seen_mix(kSeenStart, other_sig), doubles_sig);
		for (const ModSeen &m : mods)
		{
			h = seen_mix(h, m.mod);
			h = seen_mix(h, uint64_t(m.where) | (m.list ? 256u : 0u) | (m.manifest ? 512u : 0u));
			h = seen_mix(h, m.list_sig);
			h = seen_mix(h, m.pack_sig);
		}
		return h;
	}
};

// What changed between two looks: the mods by name ("game": the game's own).
struct SeenDiff
{
	std::vector<std::string> added, removed; // mod folders that appeared, that vanished
	std::vector<std::string> lists, packs;   // mods whose mod.txt, whose nimby3d folder changed (appeared and vanished too)
	bool other = false;                      // nimby3d_vehicles.txt
	bool doubles = false;                    // a local folder with the name of a Workshop item came or went (it is not read; the log says so)
	bool again = false;                      // nothing of the above: the read before could not open a file, and this is another try (ReloadTimer)
	bool any() const { return other || doubles || !added.empty() || !removed.empty() || !lists.empty() || !packs.empty(); }
	// in words, for the log: "the models of 2388066983 changed; the mod my_trains appeared"
	std::string text() const
	{
		const auto names = [](const std::vector<std::string> &v) {
			std::string s;
			for (size_t i = 0; i < v.size() && i < 3; ++i)
				s += (i ? ", " : "") + v[i];
			if (v.size() > 3)
				s += " and " + std::to_string(v.size() - 3) + " more";
			return s;
		};
		std::string s;
		const auto say = [&s](const std::string &part) { s += (s.empty() ? "" : "; ") + part; };
		if (!packs.empty())
			say("the models (nimby3d folder) of " + names(packs) + " changed");
		if (!lists.empty())
			say("the list (mod.txt) of " + names(lists) + " changed");
		if (!added.empty())
			say((added.size() == 1 ? "the mod " : "the mods ") + names(added) + " appeared");
		if (!removed.empty())
			say((removed.size() == 1 ? "the mod " : "the mods ") + names(removed) + " vanished");
		if (other)
			say("nimby3d_vehicles.txt changed");
		if (doubles)
			say("a local folder with the name of a Workshop item came or went");
		if (s.empty() && again)
			return "the read before could not open a file, and it may be there now";
		return s.empty() ? std::string("nothing that is read changed") : s;
	}
};
inline SeenDiff diff_seen(const StockSeen &was, const StockSeen &now)
{
	SeenDiff d;
	d.other = was.other_sig != now.other_sig;
	d.doubles = was.doubles_sig != now.doubles_sig;
	const auto key = [](const ModSeen &m) { return std::string(1, char('0' + m.where)) + m.mod; };
	const auto name = [](const ModSeen &m) { return m.mod.empty() ? std::string("game") : m.mod; };
	std::unordered_map<std::string, const ModSeen *> before;
	for (const ModSeen &m : was.mods)
		before.emplace(key(m), &m);
	std::unordered_map<std::string, bool> still;
	for (const ModSeen &m : now.mods)
	{
		const auto it = before.find(key(m));
		still[key(m)] = true;
		if (it == before.end())
		{
			// (the game's own is always there: what appears of it is its list or its pack)
			if (m.where != 0)
				d.added.push_back(name(m));
			else
			{
				if (m.list)
					d.lists.push_back(name(m));
				if (m.pack_sig != 0)
					d.packs.push_back(name(m));
			}
			continue;
		}
		if (it->second->list != m.list || it->second->list_sig != m.list_sig)
			d.lists.push_back(name(m));
		if (it->second->manifest != m.manifest || it->second->pack_sig != m.pack_sig)
			d.packs.push_back(name(m));
	}
	for (const ModSeen &m : was.mods)
		if (!still.count(key(m)))
			d.removed.push_back(name(m));
	return d;
}

// ---------------------------------------------------------------- when to read again
// The watching thread looks every so often (wait()) and says what it saw (look()): true when the mods
// are to be read again now. Times in milliseconds, from any start.
//
// A read that could not open a file is made again though nothing changed: 3, then 10, then 30 seconds
// after (kReloadAgainMs). The file may have been held by another program for the moment it was asked
// for - Steam still writing an item, a virus scanner looking at it -, and when it is let go nothing of
// its name, size or time is any different: nothing would ever say "read me again". No more than
// those few times, though: a file that is truly not to be had - deleted, or kept from this program for
// good - must not have the mods read for ever. A change of the files begins the count anew.
constexpr int64_t kReloadAgainMs[] = { 3000, 10000, 30000 };
constexpr int kReloadAgain = int(sizeof(kReloadAgainMs) / sizeof(kReloadAgainMs[0]));
struct ReloadTimer
{
	uint64_t in_use = 0;      // what the last read was made from (as it was seen before that read began)
	uint64_t seen = 0;        // what the last look saw
	int64_t seen_since = 0;   // ... and since when
	int64_t differs_since = -1; // since when what is seen is not what is in use (-1: it is)
	int64_t rested_from = 0;  // when the last read was done
	int again = 0;            // the reads made again for a file that could not be opened, since the files last changed
	int64_t again_at = -1;    // when the next of them is due (-1: none is)
	bool again_now = false;   // the read look() last asked for is one of them

	// A read is done (or given up): `was_seen` is what it was made from - what was seen before it began,
	// so that a file changed while it was being read is seen as a change at the next look. `not_opened`:
	// a file of the mods could not be opened by it.
	void read_done(int64_t now, uint64_t was_seen, bool not_opened = false)
	{
		if (!again_now)
			again = 0; // (a read for a change, or the first: counted anew)
		again_now = false;
		again_at = not_opened && again < kReloadAgain ? now + kReloadAgainMs[again] : -1;
		in_use = seen = was_seen;
		seen_since = rested_from = now;
		differs_since = -1;
	}
	bool look(int64_t now, uint64_t sees)
	{
		if (sees != seen)
		{
			seen = sees;
			seen_since = now;
		}
		if (sees == in_use)
		{
			// (as it was: a file that came and went while another was written is no change)
			differs_since = -1;
			if (again_at < 0 || now < again_at)
				return false;
			// ... but a file could not be opened the last time: once more
			again_at = -1;
			++again;
			again_now = true;
			return true;
		}
		if (differs_since < 0)
			differs_since = now;
		const bool settled = now - seen_since >= kReloadSettleMs;
		const bool overdue = now - differs_since >= kReloadOverdueMs;
		if (!((settled || overdue) && now - rested_from >= kReloadRestMs))
			return false;
		again_now = false;
		return true;
	}
	// how long to wait before the next look
	int64_t wait() const { return differs_since >= 0 || again_at >= 0 ? kReloadSettlePollMs : kReloadPollMs; }
};

// ---------------------------------------------------------------- the packs, read again
using ModelPtr = std::shared_ptr<const VehicleModel>;

// One pack as it was last read.
struct PackRead
{
	uint64_t sig = 0;                 // its nimby3d folder then (ModSeen::pack_sig, seen before it was read)
	std::vector<ModelPtr> models;
	std::vector<VehicleIssue> issues; // what of it was not used
	size_t issues_left_out = 0;
	uint64_t read_bytes = 0;          // what its files came to (towards kLibraryReadBytes)
	uint64_t kept_bytes = 0;          // what its models take (towards kLibraryKeptBytes)
	uint64_t texture_bytes = 0;       // what the texture files its models name take (towards kLibraryTextureBytes)
	// It was read through, nothing of it was turned down by what all the packs together may take, and
	// every file it names could be opened: read again from the same files, with room for it, it comes
	// out the same.
	bool whole = false;
};
using PackCache = std::unordered_map<std::string, PackRead>; // by mod (empty: the game's own)

// What the packs read so far have come to (the limits of vehicle_models.h are for all of them together).
struct PackTotals
{
	size_t models = 0;
	uint64_t read_bytes = 0, kept_bytes = 0, texture_bytes = 0;
};
// Whether a pack can be taken as it was last read: its folder as it was then, and room for it as
// there was. (Only then does reading it again give the same: what a limit turned down may fit now.)
inline bool pack_as_it_was(const PackRead &was, uint64_t sig_now, const PackTotals &so_far)
{
	return was.whole && was.sig == sig_now && so_far.models + was.models.size() <= kLibraryModels &&
		so_far.read_bytes + was.read_bytes < kLibraryReadBytes && so_far.kept_bytes + was.kept_bytes <= kLibraryKeptBytes &&
		so_far.texture_bytes + was.texture_bytes <= kLibraryTextureBytes;
}

struct PackSource
{
	std::string mod; // (empty: the game's own)
	uint64_t sig = 0;
	std::function<bool(const std::string &, std::vector<uint8_t> &)> read; // a file of its nimby3d folder by its plain name
};
struct PacksRead
{
	std::vector<ModelPtr> models;     // of all the packs, in their order
	std::vector<std::string> notes;   // what the log is told of the packs read now (those taken as they were said theirs when they were read)
	size_t notes_left_out = 0;
	std::vector<VehicleIssue> issues; // what is not used, of all the packs (as things are now)
	size_t issues_left_out = 0;
	uint64_t read_bytes = 0;          // files read now
	uint64_t kept_bytes = 0;          // what the models take, all of them
	uint64_t texture_bytes = 0;       // what their texture files take, all of them
	int packs_read = 0, packs_as_were = 0;
	int models_as_were = 0, models_new = 0; // the same models as before; new ones, or made from other files
	int not_opened = 0;               // files that could not be opened (issue_of_a_file_not_opened): worth another read soon (ReloadTimer)
	PackCache cache;                  // each pack as it is now, for the next time
};
// Reads the packs of `sources` in order. `before`: each as it was last read (empty: the first time).
inline PacksRead read_packs(const std::vector<PackSource> &sources, const PackCache &before)
{
	PacksRead out;
	PackTotals so_far;
	// The textures found good so far, by their hash: those of the packs as they were, and of the packs
	// taken or read before the one being read. A texture file that is still the same bytes - of a model
	// that changed, or of another mod - is not decoded again to be checked, and stays one texture.
	std::unordered_map<std::string, TexturePtr> textures;
	const auto textures_of = [&textures](const PackRead &pack) {
		for (const ModelPtr &m : pack.models)
			for (const TexturePtr &t : m->textures)
				textures.emplace(t->sha, t);
	};
	for (const auto &was : before)
		textures_of(was.second);
	for (const PackSource &src : sources)
	{
		const auto was = before.find(src.mod);
		PackRead now;
		if (was != before.end() && pack_as_it_was(was->second, src.sig, so_far))
		{
			now = was->second;
			++out.packs_as_were;
			out.models_as_were += int(now.models.size());
		}
		else
		{
			// a library of its own, begun where the packs before it left off
			VehicleLibrary lib;
			lib.models_before = so_far.models;
			lib.read_bytes = so_far.read_bytes;
			lib.kept_bytes = so_far.kept_bytes;
			lib.texture_bytes = so_far.texture_bytes;
			lib.known_textures = &textures;
			lib.add_mod(src.mod, src.read);
			now.sig = src.sig;
			now.read_bytes = lib.read_bytes - so_far.read_bytes;
			now.kept_bytes = lib.kept_bytes - so_far.kept_bytes;
			now.texture_bytes = lib.texture_bytes - so_far.texture_bytes;
			now.issues = std::move(lib.issues);
			now.issues_left_out = lib.issues_left_out;
			now.whole = now.issues_left_out == 0;
			for (const VehicleIssue &i : now.issues)
			{
				// (nor one a file of which could not be opened: the file may be there, whole, a moment later,
				// with nothing of the folder looking any different - taken as it was, the pack would stay
				// without its models until something else of the folder changed)
				now.whole = now.whole && !issue_of_all_packs(i) && strcmp(i.code, "pack_read_failed") != 0 && !issue_of_a_file_not_opened(i);
				out.not_opened += issue_of_a_file_not_opened(i) ? 1 : 0;
			}
			// a model made from the same files as the one there was for its unit is that model still
			std::unordered_map<std::string, const ModelPtr *> had;
			if (was != before.end())
				for (const ModelPtr &m : was->second.models)
					had.emplace(m->unit, &m);
			for (VehicleModel &vm : lib.models)
			{
				const auto old = had.find(vm.unit);
				if (old != had.end() && !vm.made_of.empty() && (*old->second)->made_of == vm.made_of)
				{
					now.models.push_back(*old->second);
					++out.models_as_were;
				}
				else
				{
					now.models.push_back(std::make_shared<const VehicleModel>(std::move(vm)));
					++out.models_new;
				}
			}
			for (std::string &n : lib.notes)
			{
				if (out.notes.size() < kLibraryNotes)
					out.notes.push_back(std::move(n));
				else
					++out.notes_left_out;
			}
			out.notes_left_out += lib.notes_left_out;
			out.read_bytes += now.read_bytes;
			++out.packs_read;
			textures_of(now);
		}
		so_far.models += now.models.size();
		so_far.read_bytes += now.read_bytes;
		so_far.kept_bytes += now.kept_bytes;
		so_far.texture_bytes += now.texture_bytes;
		out.models.insert(out.models.end(), now.models.begin(), now.models.end());
		for (const VehicleIssue &i : now.issues)
		{
			if (out.issues.size() < kLibraryNotes)
				out.issues.push_back(i);
			else
				++out.issues_left_out;
		}
		out.issues_left_out += now.issues_left_out;
		out.cache[src.mod] = std::move(now);
	}
	out.kept_bytes = so_far.kept_bytes;
	out.texture_bytes = so_far.texture_bytes;
	return out;
}

// the model for a unit of a mod in a table of models, -1 if there is none (the first of a name)
inline int32_t find_model(const std::vector<ModelPtr> &models, const std::string &mod, const std::string &unit)
{
	for (size_t i = 0; i < models.size(); ++i)
		if (models[i]->mod == mod && models[i]->unit == unit)
			return int32_t(i);
	return -1;
}

// ---------------------------------------------------------------- what the graphics card holds of them
// A new table of models takes the place of the one in use. `from`: for each model of the new one,
// where the very same model was in the old one (-1: it was not there: it is new, or made from other
// files); `gone`: how many models of the old table are not in the new one.
struct CarryPlan
{
	std::vector<int32_t> from;
	size_t kept = 0, gone = 0;
};
template <class Ptr> CarryPlan plan_carry(const std::vector<Ptr> &was, const std::vector<Ptr> &now)
{
	CarryPlan plan;
	plan.from.assign(now.size(), -1);
	std::unordered_map<const void *, int32_t> where;
	for (size_t i = 0; i < was.size(); ++i)
		if (was[i])
			where.emplace(static_cast<const void *>(&*was[i]), int32_t(i));
	for (size_t i = 0; i < now.size(); ++i)
	{
		const auto it = now[i] ? where.find(static_cast<const void *>(&*now[i])) : where.end();
		if (it == where.end())
			continue;
		plan.from[i] = it->second;
		where.erase(it); // (each model of the old table once)
		++plan.kept;
	}
	plan.gone = was.size() - plan.kept;
	return plan;
}
// What is held for each model's three levels of detail (`levels`: model * 3 + level; `sent`: per
// model, whether it was sent to the card or tried) laid out for the new table: a kept model's levels
// move to its new place, everything else of the old table is let go (`let_go(level)`, which must take
// an empty one). A kept model that was sent stays so only if the card holds a level of it
// (`on_card(level)`): one that could not be sent - the card full, or unwilling - is tried again,
// now that there may be room.
template <class Level, class LetGo, class OnCard>
void carry_levels(const CarryPlan &plan, std::vector<Level> &levels, std::vector<uint8_t> &sent, LetGo let_go, OnCard on_card)
{
	std::vector<Level> next(plan.from.size() * 3);
	std::vector<uint8_t> next_sent(plan.from.size(), 0);
	for (size_t i = 0; i < plan.from.size(); ++i)
	{
		const int32_t j = plan.from[i];
		if (j < 0 || size_t(j) * 3 + 2 >= levels.size())
			continue;
		bool held = false;
		for (size_t l = 0; l < 3; ++l)
		{
			next[i * 3 + l] = levels[size_t(j) * 3 + l];
			levels[size_t(j) * 3 + l] = Level();
			held = held || on_card(next[i * 3 + l]);
		}
		next_sent[i] = size_t(j) < sent.size() && sent[size_t(j)] != 0 && held ? 1 : 0;
	}
	for (Level &l : levels)
		let_go(l);
	levels.swap(next);
	sent.swap(next_sent);
}
// What is held for each model as a whole (`held`: one a model) laid out for the new table: a kept
// model's moves to its new place, everything else of the old table is let go (`let_go(item)`, which
// must take an empty one).
template <class Held, class LetGo>
void carry_models(const CarryPlan &plan, std::vector<Held> &held, LetGo let_go)
{
	std::vector<Held> next(plan.from.size());
	for (size_t i = 0; i < plan.from.size(); ++i)
	{
		const int32_t j = plan.from[i];
		if (j < 0 || size_t(j) >= held.size())
			continue;
		next[i] = std::move(held[size_t(j)]);
		held[size_t(j)] = Held();
	}
	for (Held &h : held)
		let_go(h);
	held.swap(next);
}

// ---------------------------------------------------------------- the models' textures on the card
// What the card holds of the models' textures (model_textures.h): each texture once, by its hash,
// however many models are painted with it - the cars of a train, the same file in two mods -, with
// how many models hold it. A model takes its textures when it is first drawn and gives them back when
// it leaves the table (the mods were read again and it is gone, or made from other files); a texture
// no model holds, nor any model of the new table names, is let go then (sweep), and its room is there
// for the textures to come. So a texture of models that stay stays on the card, and one exported again
// and again leaves nothing behind but its latest.
template <class Handle> struct TextureCard
{
	struct Entry
	{
		Handle handle = Handle();
		uint64_t bytes = 0;
		uint32_t users = 0;
	};
	std::unordered_map<std::string, Entry> held;
	uint64_t bytes = 0; // what they take, all of them

	// the texture of that hash for one more model; null if the card has it not
	const Handle *take(const std::string &sha)
	{
		const auto it = held.find(sha);
		if (it == held.end())
			return nullptr;
		++it->second.users;
		return &it->second.handle;
	}
	// a texture new on the card, for the model that asked for it (one of a hash the card has is not put again)
	bool put(const std::string &sha, Handle handle, uint64_t takes)
	{
		if (held.count(sha) != 0)
			return false;
		Entry &e = held[sha];
		e.handle = handle;
		e.bytes = takes;
		e.users = 1;
		bytes += takes;
		return true;
	}
	// a model gives one back
	void give_back(const std::string &sha)
	{
		const auto it = held.find(sha);
		if (it != held.end() && it->second.users > 0)
			--it->second.users;
	}
	// Those no model holds, and no model of the table names (`named(sha)`), are let go (`let_go(handle)`);
	// returns how many they were. (One a model of the table names stays though none holds it: a model made
	// anew from a file or two that changed takes its other textures again when it is first drawn, and they
	// are then still there.)
	template <class Named, class LetGo> size_t sweep(Named named, LetGo let_go)
	{
		size_t gone = 0;
		for (auto it = held.begin(); it != held.end();)
		{
			if (it->second.users != 0 || named(it->first))
			{
				++it;
				continue;
			}
			let_go(it->second.handle);
			bytes -= std::min(bytes, it->second.bytes);
			it = held.erase(it);
			++gone;
		}
		return gone;
	}
	// all of them, whoever holds them (the device is gone)
	template <class LetGo> void clear(LetGo let_go)
	{
		for (auto &e : held)
			let_go(e.second.handle);
		held.clear();
		bytes = 0;
	}
};

// ---------------------------------------------------------------- the units, from the old lists to the new
// For each unit of the lists as they were, its number in the lists as they are (the first of its mod
// and id there, as everything that looks a unit up by its name finds it), -1 if it is gone.
inline std::vector<int32_t> units_now(const RollingStock &was, const RollingStock &now)
{
	std::unordered_map<std::string, int32_t> by_name;
	by_name.reserve(now.units.size());
	for (size_t u = 0; u < now.units.size(); ++u)
		by_name.emplace(now.units[u].mod + "/" + now.units[u].id, int32_t(u));
	std::vector<int32_t> out(was.units.size(), -1);
	for (size_t u = 0; u < was.units.size(); ++u)
	{
		const auto it = by_name.find(was.units[u].mod + "/" + was.units[u].id);
		if (it != by_name.end())
			out[u] = it->second;
	}
	return out;
}
} // namespace n3d
