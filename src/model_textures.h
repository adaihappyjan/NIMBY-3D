// The textures a vehicle's own model is painted with: the base colour texture of a material, a PNG
// file beside the model's files in the mod's nimby3d folder (vehicle_models.h reads which material of
// which level takes which file from the manifest). The train editor writes them: 8 bits a channel, RGB
// or RGBA, not interlaced, 2048 pixels a side at most, whatever the texture in the .glb was. Nothing
// else is read: a texture of another kind is turned down with its reason, and the material it was for
// keeps its plain colour (the model is drawn all the same).
//
// A texture is checked in full when its pack is read - it is decoded once, so that what is wrong with
// it is known then and not when its train first drives into view - but what is kept of it is the file
// as it is: decoded, with its smaller copies, it takes many times as much, and most of the textures of
// the mods a player has are of trains that are not in the save. It is decoded again when a car is first
// drawn with it, by a thread of addon.cpp's: what that thread is asked and in which order it works is
// at the end of this file (TextureQueue). Pure C++ but for the decoder of tiles.h.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "tiles.h" // inflate_any

namespace n3d
{
// How much of them is read, kept and drawn. A texture of 2048 pixels a side takes 22 MB on the card
// with its smaller copies, and a metre of a car's side is then some 100 pixels of it: more is not seen
// from where a train is looked at. A file of such a texture is never larger than 17 MB (its pixels as
// they are, packed not at all).
constexpr uint32_t kTextureSide = 2048;                      // pixels a side
constexpr size_t kTextureFileBytes = size_t(24) << 20;       // a texture's file
constexpr size_t kModelTextures = 16;                        // the texture files one model may name (its three levels together)
constexpr size_t kVariantTextures = 256;                     // the entries of one level's list (a level has no more materials)
constexpr uint64_t kLibraryTextureBytes = uint64_t(512) << 20; // the files kept, all packs together

// how a texture goes on past its edges (glTF's sampler wrap modes)
namespace texture_wrap
{
enum : uint8_t { repeat = 0, clamp = 1, mirror = 2, kinds = 3 };
// -1: no such word
inline int of(const std::string &word)
{
	return word == "repeat" ? repeat : (word == "clamp" ? clamp : (word == "mirror" ? mirror : -1));
}
} // namespace texture_wrap

// A texture decoded: rows from the top, four bytes a pixel (red, green, blue as the screen shows them,
// and how opaque it is).
struct TexturePixels
{
	uint32_t w = 0, h = 0;
	bool alpha = false; // whether any pixel is less than opaque
	std::vector<uint8_t> rgba;
};

// Reads a PNG of the kind the train editor writes. False, with the reason, on anything else: `why` in
// words for the log (what the file is: "not a PNG file"), `code` the same as a name that stays as it is (the health lines' issue codes,
// health.h). Its chunks' checksums are not looked at: the file is the one the manifest names by its
// hash, or it is not read at all.
inline bool texture_decode(const uint8_t *d, size_t n, TexturePixels &out, std::string &why, const char *&code)
{
	out = TexturePixels();
	const auto fail = [&](const char *c, const char *w) { out = TexturePixels(); code = c; why = w; return false; };
	static const uint8_t signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
	if (n > kTextureFileBytes)
		return fail("texture_too_large", "larger than a texture's file may be (24 MB)");
	if (n < 8 || memcmp(d, signature, 8) != 0)
		return fail("texture_not_png", "not a PNG file");
	const auto be32 = [d](size_t at) { return (uint32_t(d[at]) << 24) | (uint32_t(d[at + 1]) << 16) | (uint32_t(d[at + 2]) << 8) | uint32_t(d[at + 3]); };
	size_t at = 8;
	uint32_t w = 0, h = 0;
	size_t channels = 0;
	bool header = false, end = false;
	std::vector<uint8_t> packed;
	while (!end)
	{
		// (a chunk: its length, its name, its bytes and a checksum)
		if (n - at < 12)
			return fail("texture_broken", "a PNG file that ends too early");
		const uint32_t len = be32(at);
		if (len > n - at - 12)
			return fail("texture_broken", "a PNG file that ends too early");
		const uint8_t *name = d + at + 4, *body = d + at + 8;
		if (!header)
		{
			if (memcmp(name, "IHDR", 4) != 0 || len != 13)
				return fail("texture_broken", "a PNG file that does not begin with its header");
			w = be32(at + 8);
			h = be32(at + 12);
			if (w == 0 || h == 0)
				return fail("texture_broken", "a texture of no size");
			if (w > kTextureSide || h > kTextureSide)
				return fail("texture_size", "more than 2048 pixels a side");
			// 8 bits a channel; colour type 2 is RGB, 6 RGBA; the one way of packing and of filtering there is; not interlaced
			if (body[8] != 8 || (body[9] != 2 && body[9] != 6) || body[10] != 0 || body[11] != 0 || body[12] != 0)
				return fail("texture_format", "not a PNG of 8 bits a channel, RGB or RGBA, without interlacing");
			channels = body[9] == 6 ? 4 : 3;
			header = true;
		}
		else if (memcmp(name, "IDAT", 4) == 0)
			packed.insert(packed.end(), body, body + len);
		else if (memcmp(name, "IEND", 4) == 0)
			end = true;
		// (every other chunk says how the texture is meant - its gamma, its profile, when it was made - and is passed over)
		at += 12 + size_t(len);
	}
	// each row: a byte that says how it is filtered, then its pixels
	const size_t row = size_t(w) * channels, need = (row + 1) * size_t(h);
	std::vector<uint8_t> raw;
	if (packed.empty() || !inflate_any(packed.data(), packed.size(), raw, need) || raw.size() != need)
		return fail("texture_broken", "a PNG file whose pixels cannot be unpacked, or are not as many as its size says");
	out.rgba.resize(size_t(w) * h * 4);
	uint8_t all = 255;
	for (size_t y = 0; y < h; ++y)
	{
		uint8_t *cur = raw.data() + y * (row + 1) + 1;
		const uint8_t *up = y > 0 ? cur - (row + 1) : nullptr;
		const uint8_t filter = cur[-1];
		if (filter > 4)
			return fail("texture_broken", "a PNG file with a row filtered in no known way");
		for (size_t x = 0; x < row && filter != 0; ++x)
		{
			const int a = x >= channels ? cur[x - channels] : 0, b = up != nullptr ? up[x] : 0, c = x >= channels && up != nullptr ? up[x - channels] : 0;
			int add = 0;
			if (filter == 1) add = a;
			else if (filter == 2) add = b;
			else if (filter == 3) add = (a + b) >> 1;
			else
			{
				const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
				add = pa <= pb && pa <= pc ? a : (pb <= pc ? b : c);
			}
			cur[x] = uint8_t(cur[x] + add);
		}
		uint8_t *o = out.rgba.data() + y * size_t(w) * 4;
		for (size_t x = 0; x < w; ++x)
		{
			o[x * 4] = cur[x * channels];
			o[x * 4 + 1] = cur[x * channels + 1];
			o[x * 4 + 2] = cur[x * channels + 2];
			o[x * 4 + 3] = channels == 4 ? cur[x * 4 + 3] : uint8_t(255);
			all &= o[x * 4 + 3];
		}
	}
	out.w = w;
	out.h = h;
	out.alpha = all != 255;
	return true;
}

// ---------------------------------------------------------------- the smaller copies
// A texture with its smaller copies, each half the one before in width and height down to one pixel,
// as the card takes them: level after level, rows from the top.
struct TextureMips
{
	uint32_t w = 0, h = 0, levels = 0;
	std::vector<uint8_t> px;
};
inline uint32_t texture_levels(uint32_t w, uint32_t h)
{
	uint32_t n = 1;
	while ((w >> n) > 0 || (h >> n) > 0)
		++n;
	return n;
}
// what a texture of that size takes on the card with all its smaller copies
inline uint64_t texture_card_bytes(uint32_t w, uint32_t h)
{
	uint64_t bytes = 0;
	for (uint32_t l = 0, n = texture_levels(w, h); l < n; ++l)
		bytes += uint64_t(std::max<uint32_t>(1, w >> l)) * std::max<uint32_t>(1, h >> l) * 4;
	return bytes;
}

namespace detail
{
// The colours of a texture are as the screen shows them; the light of four pixels is added up as
// light. Both ways as tables of whole numbers: a colour's light in 16 bits, and the colour of each
// such light. Sixteen bits tell every colour's light from its neighbours' (the darkest two are twenty
// apart), so a colour comes back from its light as itself.
struct LightTables
{
	uint16_t light[256];
	std::vector<uint8_t> colour;
	LightTables() : colour(65536)
	{
		for (int v = 0; v < 256; ++v)
		{
			const double c = v / 255.0;
			light[v] = uint16_t(std::lround((c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4)) * 65535.0));
		}
		for (int l = 0; l < 65536; ++l)
		{
			const double c = l / 65535.0;
			colour[size_t(l)] = uint8_t(std::lround((c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055) * 255.0));
		}
	}
};
inline const LightTables &light_tables()
{
	static const LightTables t;
	return t;
}
} // namespace detail

// The texture's smaller copies: each pixel the light of the four under it, those that are see-through
// counting for as much as they are opaque (a clear pixel's colour is whatever the painter left there,
// and would darken the edge of what is painted). Four pixels of one colour give that colour exactly: a
// texture of one colour is that colour at every size.
inline void texture_mips(const TexturePixels &src, TextureMips &out)
{
	out = TextureMips();
	if (src.w == 0 || src.h == 0 || src.rgba.size() != size_t(src.w) * src.h * 4)
		return;
	const detail::LightTables &t = detail::light_tables();
	out.w = src.w;
	out.h = src.h;
	out.levels = texture_levels(src.w, src.h);
	out.px.resize(size_t(texture_card_bytes(src.w, src.h)));
	memcpy(out.px.data(), src.rgba.data(), src.rgba.size());
	size_t from = 0;
	uint32_t w0 = src.w, h0 = src.h;
	for (uint32_t l = 1; l < out.levels; ++l)
	{
		const uint32_t w1 = std::max<uint32_t>(1, w0 >> 1), h1 = std::max<uint32_t>(1, h0 >> 1);
		const size_t to = from + size_t(w0) * h0 * 4;
		const uint8_t *s = out.px.data() + from;
		uint8_t *d = out.px.data() + to;
		for (uint32_t y = 0; y < h1; ++y)
		{
			const uint32_t ya = std::min(y * 2, h0 - 1), yb = std::min(y * 2 + 1, h0 - 1);
			for (uint32_t x = 0; x < w1; ++x)
			{
				const uint32_t xa = std::min(x * 2, w0 - 1), xb = std::min(x * 2 + 1, w0 - 1);
				const uint8_t *p[4] = { s + (size_t(ya) * w0 + xa) * 4, s + (size_t(ya) * w0 + xb) * 4, s + (size_t(yb) * w0 + xa) * 4, s + (size_t(yb) * w0 + xb) * 4 };
				uint8_t *o = d + (size_t(y) * w1 + x) * 4;
				if (memcmp(p[0], p[1], 4) == 0 && memcmp(p[0], p[2], 4) == 0 && memcmp(p[0], p[3], 4) == 0)
				{
					memcpy(o, p[0], 4);
					continue;
				}
				const uint32_t opaque = uint32_t(p[0][3]) + p[1][3] + p[2][3] + p[3][3];
				for (int c = 0; c < 3; ++c)
				{
					uint64_t sum = 0;
					for (int k = 0; k < 4; ++k)
						sum += uint64_t(t.light[p[k][c]]) * (opaque > 0 ? p[k][3] : 1u);
					const uint32_t by = opaque > 0 ? opaque : 4u;
					o[c] = t.colour[size_t((sum + by / 2) / by)];
				}
				o[3] = uint8_t((opaque + 2) / 4);
			}
		}
		from = to;
		w0 = w1;
		h0 = h1;
	}
}

// ---------------------------------------------------------------- a texture of a pack
// What is kept of one: the file as it is, known by its hash - two files of the same bytes are one
// texture, whichever models, levels or mods name them - and what its header says.
struct ModelTexture
{
	std::string sha;
	uint32_t w = 0, h = 0;
	bool alpha = false;
	std::vector<uint8_t> png;
};
using TexturePtr = std::shared_ptr<const ModelTexture>;

// ---------------------------------------------------------------- textures on their way to the card
// A texture goes to the card when a car is first to be drawn with a model painted with it. Its file is
// unpacked, and its smaller copies are made, by a thread of its own (addon.cpp), and a model in view
// asks for each of its textures picture after picture until the card has them. Who is asked what, in
// which order it is unpacked, and what becomes of a texture nobody asks for any more is worked out
// here, without the thread, its lock or the card (tests/test_model_textures.cpp):
//
//   - a model asks for a texture in every picture it is in view without it (ask). That is all the
//     queue is told, and all it needs: a model whose train left the view, whose cars are drawn
//     otherwise now, or which gave its textures up, simply asks no more;
//   - the thread unpacks what was asked for in the last few pictures, the latest asked first, and of
//     those the first asked (next): the trains in view, not those that were;
//   - no more than kTextureReadyBytes lie unpacked, waiting for the card: above that the thread
//     rests. What lies there for models that ask no more makes room for what is wanted now
//     (begin_picture). It used to lie there until the mods were read again, and once that was as
//     much as may lie there nothing was unpacked any more: every textured model that came into view
//     after kept the generic model, without a word;
//   - a texture nobody has asked for in kTextureAskedPictures pictures is forgotten wherever it is:
//     waiting, being unpacked (what the thread then makes of it is dropped: done), or unpacked;
//   - when no picture was drawn for kTextureIdleMs - the 3D view is closed, the game stands behind
//     another window - they all are (idle), and are asked for again when pictures come back.
constexpr uint64_t kTextureReadyBytes = uint64_t(64) << 20; // what may lie unpacked, waiting for the card
constexpr uint64_t kTextureWantedPictures = 3;              // asked for no longer ago than this: wanted now (a model in view asks in every picture)
constexpr uint64_t kTextureAskedPictures = 300;             // not asked for in this many pictures: forgotten
constexpr int64_t kTextureIdleMs = 10000;                   // no picture for this long: nothing is wanted

// `Item`: what a texture is unpacked from (its file, shared). `Made`: what is made of it for the card
// (owned; one that is empty - `!made` - could not be made). Every call under the one lock of the
// thread and the render thread; only ask may throw (the memory ran out: nothing is changed).
template <class Item, class Made> struct TextureQueue
{
	struct Entry
	{
		Item item = Item();
		Made made = Made();
		uint64_t asked_in = 0; // the picture it was last asked for in
		uint64_t order = 0;    // which it was to be asked for, of them all
		uint64_t bytes = 0;    // what `made` takes
		uint8_t where = 0;     // 0 to be unpacked, 1 being unpacked, 2 unpacked
	};
	using Map = std::unordered_map<std::string, Entry>;
	Map known;                 // by the texture's hash
	uint64_t ready_bytes = 0;  // what lies unpacked
	uint64_t picture = 0;      // the pictures so far
	int64_t picture_ms = 0;    // ... and when the last of them began
	uint64_t asked = 0;        // how many were asked for, ever
	uint32_t round = 0;        // goes up when the mods are read again: what the thread was at then is not wanted
	// for the log: how many were forgotten unused, how many of those lay unpacked, and what those took
	uint64_t dropped = 0, dropped_unpacked = 0, dropped_bytes = 0;

	bool wanted(const Entry &e) const { return e.asked_in + kTextureWantedPictures >= picture; }
	bool full() const { return ready_bytes >= kTextureReadyBytes; }

	// A picture begins (the render thread, before the models ask). Returns whether the thread has work
	// it may be resting from: wake it.
	bool begin_picture(int64_t now_ms)
	{
		++picture;
		picture_ms = now_ms;
		bool waiting = false;
		for (auto it = known.begin(); it != known.end();)
		{
			if (it->second.asked_in + kTextureAskedPictures < picture)
			{
				it = drop(it);
				continue;
			}
			waiting = waiting || (it->second.where == 0 && wanted(it->second));
			++it;
		}
		// room for what is wanted now: of what lies unpacked for models that ask no more, the longest not
		// asked for goes first
		while (waiting && full())
		{
			auto oldest = known.end();
			for (auto it = known.begin(); it != known.end(); ++it)
			{
				const Entry &e = it->second;
				if (e.where != 2 || wanted(e))
					continue;
				if (oldest == known.end() || e.asked_in < oldest->second.asked_in || (e.asked_in == oldest->second.asked_in && e.order < oldest->second.order))
					oldest = it;
			}
			if (oldest == known.end())
				break; // (all that lies there is wanted: the card takes it picture by picture)
			drop(oldest);
		}
		return waiting && !full();
	}
	// A model in view is without this texture (the render thread; in every picture until it has it).
	// `take`: the card takes it in this picture, if it is unpacked - else it stays, asked for. Returns 1:
	// `out` is it (and the queue knows it no more); 0: not yet; -1: it could not be made.
	int ask(const std::string &sha, const Item &item, bool take, Made &out)
	{
		const auto it = known.find(sha);
		if (it == known.end())
		{
			Entry &e = known[sha];
			e.item = item;
			e.asked_in = picture;
			e.order = asked++;
			return 0;
		}
		Entry &e = it->second;
		e.asked_in = picture;
		if (e.where != 2 || !take)
			return 0;
		out = std::move(e.made);
		ready_bytes -= std::min(ready_bytes, e.bytes);
		known.erase(it);
		return out ? 1 : -1;
	}
	// What the thread unpacks next; false: nothing now, it rests (until a model asks or a picture begins).
	// Of what is wanted now the latest asked for, and of those the first asked; nothing while as much
	// lies unpacked as may.
	bool next(Item &item)
	{
		if (full())
			return false;
		Entry *best = nullptr;
		for (auto &kv : known)
		{
			Entry &e = kv.second;
			if (e.where != 0 || !wanted(e))
				continue;
			if (best == nullptr || e.asked_in > best->asked_in || (e.asked_in == best->asked_in && e.order < best->order))
				best = &e;
		}
		if (best == nullptr)
			return false;
		best->where = 1;
		item = best->item;
		return true;
	}
	// The thread has unpacked the texture of that hash (`made` empty: it could not), which it took in
	// round `was_round`. Returns whether it is kept: not if the mods were read again meanwhile, or if
	// nobody asks for it any more - then there would be nothing to take it or to forget it.
	bool done(const std::string &sha, uint32_t was_round, Made &&made, uint64_t bytes)
	{
		const auto it = was_round == round ? known.find(sha) : known.end();
		if (it == known.end() || it->second.where == 2)
			return false;
		Entry &e = it->second;
		e.where = 2;
		e.bytes = made ? bytes : 0;
		e.made = std::move(made);
		e.item = Item();
		ready_bytes += e.bytes;
		return true;
	}
	// The thread rests and looks at the clock: with no picture for a while nothing is wanted. Returns
	// whether anything was forgotten.
	bool idle(int64_t now_ms)
	{
		if (known.empty() || now_ms - picture_ms < kTextureIdleMs)
			return false;
		for (auto it = known.begin(); it != known.end();)
			it = drop(it);
		return true;
	}
	// The mods were read again: the models that are still there ask again.
	void forget()
	{
		known.clear();
		ready_bytes = 0;
		++round;
	}

private:
	typename Map::iterator drop(typename Map::iterator it)
	{
		++dropped;
		if (it->second.where == 2)
		{
			++dropped_unpacked;
			dropped_bytes += it->second.bytes;
			ready_bytes -= std::min(ready_bytes, it->second.bytes);
		}
		return known.erase(it);
	}
};

// A model in view that waits for its textures, and for how long it has: after kTextureLateMs it is
// drawn in its plain colours meanwhile, and the health lines say so (addon.cpp) - a wait that long is
// a slow disk, a great many textured trains at once, or something that does not work, and silence
// tells none of them apart.
constexpr int64_t kTextureLateMs = 20000;
struct TextureWait
{
	uint64_t picture = 0; // the picture it last waited in
	int64_t since = -1;   // since when it waits, picture after picture (-1: it does not)
	// It waits in this picture. Returns whether it has for too long. (A model that was out of view in
	// between did not wait there: its time begins anew.)
	bool waits(uint64_t now_picture, int64_t now_ms)
	{
		if (since < 0 || now_picture > picture + kTextureWantedPictures)
			since = now_ms;
		picture = now_picture;
		return now_ms - since >= kTextureLateMs;
	}
	void over() { since = -1; }
};
} // namespace n3d
