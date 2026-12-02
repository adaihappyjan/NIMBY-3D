// A frame of the game as the add-on saw it, written to a file so that it can be looked at
// afterwards with the same code and no game running.
//
// The add-on writes one whenever a screenshot is taken (F12, the key Steam takes them with):
// a screenshot is how a problem gets reported, and next to it then lies what the add-on knew
// at that moment: where the view was, and for every map tile the game drew track for, the
// tile's own buffers and which stretches of them were drawn as what. tests/dump_probe.cpp
// reads one back and rebuilds the railway model from it.
//
// "N3DD", u32 version (2; 1 had no platforms), then the fields below in order; vectors as u32 count + items.
// Pure C++.
#pragma once
#include "live.h"
#include "trains.h"

namespace n3d
{
struct DumpTile
{
	float tx = 0, ty = 0;                    // the tile's corner on screen, logical pixels from the bottom left
	std::vector<uint8_t> elements;           // its element buffer
	std::vector<std::vector<uint8_t>> ids;   // its vertex buffers of integers (one, as a rule)
	std::vector<LiveRange> ranges;           // the stretches drawn; in a dump `ids` is the number of the buffer above plus one
};

struct FrameDump
{
	uint64_t frame = 0;
	uint16_t when[8] = {};                   // year, month, day of week, day, hour, minute, second, millisecond
	double Xc = 0, Yc = 0, s = 0, W = 0, H = 0, T = 0;
	int32_t z = 0;
	uint8_t locked = 0, by_memory = 0, mode3d = 0, split = 0;
	double pitch = 90, yaw = 0, exag = 1, clock = 0;
	std::vector<float> map_tiles;            // tx, ty of every map tile the game drew
	int32_t group = 0, runs[3] = {}, track_draws = 0, by_picture = 0, by_order = 0;
	std::vector<DumpTile> tiles;
	std::vector<uint8_t> classes;            // what each picture of the track art was taken for (LiveBorder)
	std::vector<Prop> props;                 // the icons the game drew
	std::vector<std::vector<float>> platforms; // the platform tracks read from the game's concrete: x, y pairs, metres from the view's centre

	template <class T> static bool put(FILE *f, const T &v) { return fwrite(&v, sizeof(T), 1, f) == 1; }
	template <class T> static bool get(FILE *f, T &v) { return fread(&v, sizeof(T), 1, f) == 1; }
	static bool put_bytes(FILE *f, const std::vector<uint8_t> &v)
	{
		const uint32_t n = uint32_t(v.size());
		return put(f, n) && (n == 0 || fwrite(v.data(), 1, n, f) == n);
	}
	static bool get_bytes(FILE *f, std::vector<uint8_t> &v)
	{
		uint32_t n = 0;
		if (!get(f, n) || n > (64u << 20))
			return false;
		v.resize(n);
		return n == 0 || fread(v.data(), 1, n, f) == n;
	}

	bool write(FILE *f) const
	{
		bool ok = fwrite("N3DD", 1, 4, f) == 4 && put(f, uint32_t(2)) && put(f, frame) && put(f, when);
		ok = ok && put(f, Xc) && put(f, Yc) && put(f, s) && put(f, W) && put(f, H) && put(f, T) && put(f, z);
		ok = ok && put(f, locked) && put(f, by_memory) && put(f, mode3d) && put(f, split);
		ok = ok && put(f, pitch) && put(f, yaw) && put(f, exag) && put(f, clock);
		ok = ok && put(f, uint32_t(map_tiles.size()));
		for (float v : map_tiles) ok = ok && put(f, v);
		ok = ok && put(f, group) && put(f, runs) && put(f, track_draws) && put(f, by_picture) && put(f, by_order);
		ok = ok && put(f, uint32_t(tiles.size()));
		for (const DumpTile &t : tiles)
		{
			ok = ok && put(f, t.tx) && put(f, t.ty) && put_bytes(f, t.elements) && put(f, uint32_t(t.ids.size()));
			for (const std::vector<uint8_t> &b : t.ids) ok = ok && put_bytes(f, b);
			ok = ok && put(f, uint32_t(t.ranges.size()));
			for (const LiveRange &r : t.ranges)
			{
				const uint32_t buffer = uint32_t(reinterpret_cast<uintptr_t>(r.ids));
				const uint8_t flags = uint8_t((r.pictured ? 1 : 0) | (r.shadowed ? 2 : 0));
				ok = ok && put(f, r.offset) && put(f, r.count) && put(f, r.group) && put(f, r.run) && put(f, r.draws) && put(f, r.styles) && put(f, flags) && put(f, buffer) && put(f, r.tint);
			}
		}
		ok = ok && put_bytes(f, classes) && put(f, uint32_t(props.size()));
		for (const Prop &p : props) ok = ok && put(f, p);
		ok = ok && put(f, uint32_t(platforms.size()));
		for (const std::vector<float> &l : platforms)
		{
			ok = ok && put(f, uint32_t(l.size()));
			for (float v : l) ok = ok && put(f, v);
		}
		return ok;
	}
	bool read(FILE *f)
	{
		char magic[4];
		uint32_t version = 0, n = 0;
		if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "N3DD", 4) != 0 || !get(f, version) || (version != 1 && version != 2))
			return false;
		bool ok = get(f, frame) && get(f, when) && get(f, Xc) && get(f, Yc) && get(f, s) && get(f, W) && get(f, H) && get(f, T) && get(f, z);
		ok = ok && get(f, locked) && get(f, by_memory) && get(f, mode3d) && get(f, split) && get(f, pitch) && get(f, yaw) && get(f, exag) && get(f, clock);
		if (!ok || !get(f, n) || n > 100000)
			return false;
		map_tiles.resize(n);
		for (float &v : map_tiles) ok = ok && get(f, v);
		ok = ok && get(f, group) && get(f, runs) && get(f, track_draws) && get(f, by_picture) && get(f, by_order);
		if (!ok || !get(f, n) || n > 100000)
			return false;
		tiles.resize(n);
		for (DumpTile &t : tiles)
		{
			uint32_t m = 0;
			if (!get(f, t.tx) || !get(f, t.ty) || !get_bytes(f, t.elements) || !get(f, m) || m > 64)
				return false;
			t.ids.resize(m);
			for (std::vector<uint8_t> &b : t.ids)
				if (!get_bytes(f, b))
					return false;
			if (!get(f, m) || m > 100000)
				return false;
			t.ranges.resize(m);
			for (LiveRange &r : t.ranges)
			{
				uint32_t buffer = 0;
				uint8_t flags = 0;
				if (!get(f, r.offset) || !get(f, r.count) || !get(f, r.group) || !get(f, r.run) || !get(f, r.draws) || !get(f, r.styles) || !get(f, flags) || !get(f, buffer) || !get(f, r.tint))
					return false;
				r.pictured = (flags & 1) != 0; r.shadowed = (flags & 2) != 0;
				r.ids = reinterpret_cast<const void *>(uintptr_t(buffer));
			}
		}
		if (!get_bytes(f, classes) || !get(f, n) || n > 1000000)
			return false;
		props.resize(n);
		for (Prop &p : props)
			if (!get(f, p))
				return false;
		platforms.clear();
		if (version >= 2)
		{
			if (!get(f, n) || n > 100000)
				return false;
			platforms.resize(n);
			for (std::vector<float> &l : platforms)
			{
				uint32_t m = 0;
				if (!get(f, m) || m > 1000000)
					return false;
				l.resize(m);
				for (float &v : l)
					if (!get(f, v))
						return false;
			}
		}
		return true;
	}

	// The frame's draws as LiveDraws has them, for decode_tile_from: tile i is known by the
	// address of tiles[i], and a range's buffer by its number plus one.
	void draws(LiveDraws &d) const
	{
		d.reset();
		d.group = group;
		for (int k = 0; k < 3; ++k)
			d.runs[k] = runs[k];
		d.track_draws = track_draws; d.by_picture = by_picture; d.by_order = by_order;
		for (const DumpTile &t : tiles)
		{
			LiveTile lt;
			lt.elements = &t;
			lt.tx = t.tx; lt.ty = t.ty;
			lt.ranges = t.ranges;
			d.index.emplace(lt.elements, uint32_t(d.tiles.size()));
			d.tiles.push_back(std::move(lt));
		}
	}
	// The pieces of track of tile i, as the add-on reads them.
	bool pieces(const LiveDraws &d, size_t i, std::vector<LiveSegment> &out) const
	{
		const DumpTile &t = tiles[i];
		return decode_tile_from(d, d.tiles[i], t.elements.data(), t.elements.size(), [&](const void *buffer, const uint8_t *&data, size_t &bytes) {
			const size_t k = size_t(reinterpret_cast<uintptr_t>(buffer));
			if (k == 0 || k > t.ids.size())
				return false;
			data = t.ids[k - 1].data(); bytes = t.ids[k - 1].size();
			return true;
		}, out);
	}
};
} // namespace n3d
