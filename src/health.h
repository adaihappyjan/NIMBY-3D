// Health lines: what the add-on's log says of its own state in a form a program can read. The log
// (nimby3d_probe.log, written anew at every start of the game: one file, one session) is prose for
// people; the Nimby3D manager reads these lines out of it to tell the player what happened in the
// game. They are written through the same writer as every other line, so each has its time in front:
//
//     <HH:MM:SS.mmm> health: <name> key=value key=value ...
//
// The grammar (version 1):
//   - <name> and every key are of [a-z0-9_]+.
//   - A value is a bare token - a number or a word, of [A-Za-z0-9_.+-]+ - or a string in double
//     quotes, in which \ is written \\ and " is written \". Strings are UTF-8. No value holds a line
//     break: a control character is written as a blank, a byte that is no UTF-8 as '?', and a string
//     longer than kHealthTextBytes is cut (at a character) with "..." at its end.
//   - A reader skips names and keys it does not know, and takes a key that is not there as "not
//     known". For every name but `issue` the LAST line of that name in the file is the state now, so
//     a line is written when its state changes, never every picture.
//
// The names (the keys of each in the order written; a key is left out when it is not known):
//   addon      version="<VERSION>"            once, right after the log's first line
//   stock      state=reading|ready|failed|off gen in_use mods lists units compositions manifests
//              models refused own ms issues watch
//                the unit lists and model packs of the game and its mods (addon.cpp, read_rolling_stock;
//                read when trains are first to be drawn in 3D, not before).
//                reading: read `gen` has begun (state, gen, in_use and watch are written); ready: its
//                result is in use; failed: it could not be done (the memory ran out) - of a later
//                read nothing is in use, and what was in use before stays (gen, in_use, ms, issues
//                and watch are written); of the first, there are no lists; off: the trains are
//                switched off (trains=0), nothing of the mods is used (state, gen, in_use, watch).
//                gen: the reads counted from 1 (the first when trains are first drawn, one more for
//                  every time the mods are read again).
//                in_use: the read whose lists and models are in use (0: none yet). The issues that
//                  hold now are those of this gen.
//                mods: mod folders found (Workshop items, and local mods with a mod.txt; not the game).
//                lists: mod.txt files read into the lists (the game's own too).
//                units, compositions: the units and the compositions the lists hold now (what a
//                  limit left out is not among them).
//                manifests: nimby3d\manifest.json files found (the game's own pack too).
//                models: the models in use (each a unit's, with its levels of detail).
//                refused: models a manifest names that are not in use (each has an `issue` of kind
//                  model or limit that names its unit, or is a model_entry_incomplete). A model whose
//                  texture could not be used is not among them: it is in use, drawn with its plain
//                  colours where the texture would be, and its issue (a code that begins with
//                  texture_ or ends in _textures) names its unit all the same.
//                own: the units of the lists that have a model (their own, or one borrowed through
//                  nimby3d_vehicles.txt).
//                ms: how long the read took on its thread, milliseconds.
//                issues: all the issues of this read (those `issues_more` only counts too).
//                watch: 1 if the mods' files are watched and read again when they change, 0 if they
//                  are read once (reload_mods=0, or no thread to be had).
//   reload     gen ms swap_ms mods_added mods_removed lists_changed packs_changed other_changed
//              stock_changed packs_read packs_kept models_kept models_new models_gone card_kept
//              card_freed tex_kept tex_freed
//                one for each read after the first, when its result is in use (just before its
//                `stock` line). ms: the read, on its thread; swap_ms: taking it over between two
//                pictures, on the game's. What had changed on the disk: mod folders that appeared and
//                vanished, mods whose mod.txt and whose nimby3d folder changed, and other_changed (0
//                or 1): nimby3d_vehicles.txt, or a local folder that is not read for having the name
//                of a Workshop item came or went. stock_changed: the lists came out different (1)
//                or as they were (0). packs_read, packs_kept: packs read again, and taken as they
//                were last read. Of the models: the same ones as before, new or made from other
//                files, gone; of the models on the graphics card: how many stay there, how many
//                were let go; of the models' textures on the card (each file once, whichever models
//                are painted with it): how many stay there, how many were let go.
//   issue      gen kind=list|manifest|model|limit|gpu|other code mod="<folder>" unit="<unit id>"
//              file="<file name>" n detail="<an English sentence>"
//                one for each thing refused, skipped or cut by a limit in read `gen` (kind gpu, and
//                limit_frame_triangles: while its result was in use; once a gen each). mod: the mod's
//                folder (a Workshop item's number), "game" for the game's own trains; n: how many
//                things it is about, where the issue counts them. Written before their gen's `stock`
//                line (but for those raised while it is in use). No more than kHealthIssues a gen; then
//   issues_more gen n                          how many more there were (written again if it grows)
//   draw       cars own generic unassigned on_card card_mb textured tex tex_mb
//                the last picture drawn in 3D: cars drawn, of them with their unit's own model, with
//                the generic model, and (of all) those no unit is known for; the models on the
//                graphics card and the megabytes they take; of those models, the ones drawn with
//                their textures; the textures on the card and the megabytes those take (beside
//                card_mb). No more often than every 10 seconds, and only when a number changed.
//   gfx        own_models=0|1 why=ok|card|setting
//                whether vehicles' own models are drawn: card - the graphics card would not make
//                what they need; setting - switched off (vehicle_models=0).
//   view       state=open|closed opened          the 3D view (closed: no picture in 3D for a second);
//                opened: how many times it was opened so far
//
// The codes of `issue` are listed where they are raised: vehicle_models.h (the packs: kind manifest,
// model, and the limits of the packs), and addon.cpp beside StockIssue (the lists, nimby3d_vehicles.txt,
// the graphics card). A code stays what it is; the words of `detail` may change.
// Pure C++ (tests/test_reload.cpp).
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace n3d
{
constexpr size_t kHealthTextBytes = 240; // a quoted value's bytes, before it is cut
constexpr int kHealthIssues = 64;        // `issue` lines a gen; the rest are counted (issues_more)

// A line of the log is one line whatever is put into it. A name out of a mod's files - a unit's in a
// manifest, where a line break can be written - went into the log's prose as it was, and what came
// after the break stood there as a line of its own: a `health:` line, if the mod's author wished, as
// if the add-on had written it, and the manager would have told the player what it said. So every
// byte below a blank, and 0x7F, is written as a blank (none of them is part of a UTF-8 character):
// by the log's writer for every line there is (addon.cpp, logf), and where the packs' notes are made
// (vehicle_models.h), which are shown elsewhere too.
inline void one_line(char *text, size_t n)
{
	for (size_t i = 0; i < n; ++i)
		if (uint8_t(text[i]) < 0x20 || uint8_t(text[i]) == 0x7F)
			text[i] = ' ';
}
inline void one_line(std::string &text)
{
	one_line(text.data(), text.size());
}

// A string as a health line's quoted value holds it (without the quotes): what is no UTF-8 a '?',
// control characters blanks, cut at a character if longer than kHealthTextBytes, \ and " escaped.
inline std::string health_quoted(const std::string &s)
{
	std::string clean;
	clean.reserve(s.size());
	bool cut = false;
	for (size_t i = 0; i < s.size();)
	{
		const uint8_t c = uint8_t(s[i]);
		// how many bytes the character at i takes, 0 if it is not one (UTF-8 as RFC 3629 has it: no
		// overlong forms, no surrogates, nothing past U+10FFFF)
		size_t n = 0;
		if (c < 0x80)
			n = 1;
		else if (c >= 0xC2 && c <= 0xDF)
			n = 2;
		else if (c >= 0xE0 && c <= 0xEF)
			n = 3;
		else if (c >= 0xF0 && c <= 0xF4)
			n = 4;
		bool good = n != 0 && i + n <= s.size();
		for (size_t k = 1; good && k < n; ++k)
			good = (uint8_t(s[i + k]) & 0xC0) == 0x80;
		if (good && n == 3)
			good = !(c == 0xE0 && uint8_t(s[i + 1]) < 0xA0) && !(c == 0xED && uint8_t(s[i + 1]) >= 0xA0);
		if (good && n == 4)
			good = !(c == 0xF0 && uint8_t(s[i + 1]) < 0x90) && !(c == 0xF4 && uint8_t(s[i + 1]) >= 0x90);
		if (!good)
			n = 1;
		if (clean.size() + n > kHealthTextBytes)
		{
			cut = true;
			break;
		}
		if (!good)
			clean += '?';
		else if (n == 1)
			clean += (c < 0x20 || c == 0x7F) ? ' ' : char(c);
		else
			clean.append(s, i, n);
		i += n;
	}
	if (cut)
		clean += "...";
	std::string out;
	out.reserve(clean.size() + 8);
	for (char c : clean)
	{
		if (c == '\\' || c == '"')
			out += '\\';
		out += c;
	}
	return out;
}

// Whether a value can be written bare.
inline bool health_token(const std::string &s)
{
	if (s.empty())
		return false;
	for (char c : s)
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-' || c == '+'))
			return false;
	return true;
}

// One health line, put together key by key: HealthLine("stock").word("state", "ready").num("gen", 2).
// str() is the line from "health: " on (the log's writer puts the time in front).
class HealthLine
{
public:
	explicit HealthLine(const char *name) : line_(std::string("health: ") + name) {}
	// a word or a number given as text: bare if it can be, else quoted
	HealthLine &word(const char *key, const std::string &value)
	{
		if (health_token(value))
			line_ += std::string(" ") + key + "=" + value;
		else
			text(key, value);
		return *this;
	}
	HealthLine &num(const char *key, long long value)
	{
		line_ += std::string(" ") + key + "=" + std::to_string(value);
		return *this;
	}
	// a number with one decimal (a point, whatever the locale the game has set)
	HealthLine &tenths(const char *key, double value)
	{
		const long long t = static_cast<long long>(value * 10.0 + (value < 0 ? -0.5 : 0.5));
		char b[48];
		snprintf(b, sizeof(b), "%s%lld.%lld", t < 0 ? "-" : "", (t < 0 ? -t : t) / 10, (t < 0 ? -t : t) % 10);
		line_ += std::string(" ") + key + "=" + b;
		return *this;
	}
	// always in quotes
	HealthLine &text(const char *key, const std::string &value)
	{
		line_ += std::string(" ") + key + "=\"" + health_quoted(value) + "\"";
		return *this;
	}
	// ... and left out when there is nothing to say
	HealthLine &text_if(const char *key, const std::string &value)
	{
		return value.empty() ? *this : text(key, value);
	}
	const std::string &str() const { return line_; }

private:
	std::string line_;
};
} // namespace n3d
