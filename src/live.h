// The track the game is drawing right now, read from what it gives its own track shader.
//
// The game keeps, for every map tile that has track in it, two buffers. One holds "elements":
// 16 bytes for each point of a track's centre line,
//   word 0, 1: x and y as floats, metres from the tile's corner (x east, y north), with their
//              low 6 bits replaced by a 12-bit style number
//   word 2:    distance along the piece in centimetres << 8 | a line-colour palette index
//   word 3:    the across-track unit vector, two signed 16-bit numbers scaled by 1024
// The other is a vertex buffer of plain integers: `2 * element + side`, laid out as triangle
// strips, one strip per piece of track, with an integer repeated where one strip ends and the
// next begins (so between two strips there are vertices that belong to no point of the track). A piece is the track round one node of the network, from the middle of one of
// its edges to the middle of the other (about twenty points on a curve, two on a straight).
//
// A tile's elements are sorted by level, and the game draws the world in that order: the
// tunnels, deepest level first; then one layer of the map's lines; the track on the ground;
// another layer of the map's lines; the viaducts, lowest level first. Each level of a tile is
// drawn several times over (border, bed, sleepers, rails) from the same stretch of the vertex
// buffer; in between, once, comes a stretch with only the short pieces at switches, which
// repeat points the first stretch already has. Where on screen a tile is comes with the
// constants of each draw.
//
// So watching the draws of one frame tells which stretches of which buffers are which level,
// and reading the two buffers once gives the track itself, whatever was built or changed
// since any save. Worked out from three captured frames (tests/make_live_fixture.py turns
// them into test input). Pure C++.
//
// Which kind of level a stretch is (tunnel, ground, viaduct) is not left to the order alone.
// With every draw the game uploads a table of styles, a row for each style the tile's track
// comes in: a colour to tint with, which picture of its track art to use in this pass, a width.
// The first pass of a stretch draws its border, and the border's picture says what it is: the
// teeth of a viaduct, the dots of a tunnel, nothing at all for track on the ground. The
// pictures are told apart by looking at them (classify_border), because their numbers are not
// fixed: the game keeps a sharper copy of each in a second array once the view is close, and
// numbers those as they come. The order of the draws is still what tells one tunnel level
// from the next, and is the fallback where a picture is not known (a mod's own art).
// A blueprint is drawn with the same pictures in white, tinted by its row's colour: a stretch
// whose row is not white is track that is planned, not built.
#pragma once
#include "camera_core.h"

namespace n3d
{
constexpr int kLiveStyles = 12;

// The rows of the style table that came with a track draw.
struct LiveRows
{
	int count = 0;                 // how many of them are this draw's own (the rest of the table is left over from other draws)
	uint16_t layer[kLiveStyles];   // which picture each style is drawn with in this pass
	uint32_t colour[kLiveStyles];  // what it is tinted with, RGBA bytes; white for built track
};

// The table as it sits in the constants the game uploads: rows of four words from byte 192 on,
// (colour, picture | width << 16, least width in pixels | ..., a float).
inline void rows_from_constants(const uint8_t *table, size_t bytes, LiveRows &rows)
{
	rows.count = 0;
	uint32_t first[4] = {};
	for (int i = 0; i < kLiveStyles && size_t(i + 1) * 16 <= bytes; ++i)
	{
		uint32_t w[4];
		memcpy(w, table + size_t(i) * 16, 16);
		if (i == 0)
			memcpy(first, w, 16);
		// every kind of track is drawn equally wide; a row that is not is what some other draw left there
		else if ((w[1] >> 16) != (first[1] >> 16) || (w[2] & 255u) != (first[2] & 255u))
			break;
		rows.layer[i] = uint16_t(w[1] & 0xffffu);
		rows.colour[i] = w[0];
		rows.count = i + 1;
	}
}

enum LiveBorder : uint8_t { border_unknown = 0, border_none = 1, border_dots = 2, border_teeth = 3, border_other = 4 };

// What a picture of the game's track art is: `rgba` is w x h pixels, the track running along
// x. The border of a viaduct is a dark band with teeth, wider than any bed; the border of a
// tunnel is two rows of dark dots with nothing between them; track on the ground has an empty
// picture for a border. Everything else (beds, sleepers, rails) is "other".
inline LiveBorder classify_border(const uint8_t *rgba, int w, int h)
{
	if (rgba == nullptr || w <= 0 || h < 8)
		return border_unknown;
	double cover = 0, light = 0, middle = 0;
	int middle_rows = 0;
	for (int y = 0; y < h; ++y)
	{
		double row = 0;
		for (int x = 0; x < w; ++x)
		{
			const uint8_t *p = rgba + (size_t(y) * w + x) * 4;
			const double a = p[3] / 255.0;
			row += a;
			light += a * (p[0] + p[1] + p[2]) / 765.0;
		}
		cover += row;
		if (y * 8 >= h * 3 && y * 8 < h * 5)
		{
			middle += row;
			++middle_rows;
		}
	}
	const double n = double(w) * h;
	light = cover > 0 ? light / cover : 0;
	middle = middle_rows > 0 ? middle / (double(middle_rows) * w) : 0;
	cover /= n;
	if (cover < 0.01)
		return border_none;
	if (cover > 0.55 && light < 0.62)
		return border_teeth;
	if (cover > 0.02 && cover < 0.30 && middle < 0.02 && light < 0.25)
		return border_dots;
	return border_other;
}

// Which kind of level a draw is, from its rows: 0 tunnel, 1 ground, 2 viaduct, 255 if they do
// not say. `classify(layer)`: what that picture is, as a LiveBorder.
template <class Classify> inline uint8_t class_of_rows(const LiveRows &rows, Classify classify)
{
	bool empty = false;
	for (int i = 0; i < rows.count; ++i)
	{
		const LiveBorder b = classify(rows.layer[i]);
		if (b == border_dots)
			return 0;
		if (b == border_teeth)
			return 2;
		empty = empty || (i == 0 && b == border_none);
	}
	return empty ? 1 : 255;
}

struct LiveRange
{
	uint32_t offset = 0;  // into the vertex buffer of integers, bytes
	uint32_t count = 0;   // vertices
	uint8_t group = 0;    // 0 tunnels, 1 on the ground, 2 viaducts
	uint8_t run = 0;      // which level of that group, in the order drawn
	uint16_t draws = 0;   // how many times it was drawn this frame
	uint8_t styles = 0;   // how many entries of `tint` mean something
	bool pictured = false; // its kind was told by the look of its border, not by the order of the draws
	bool shadowed = false; // it lies within a larger stretch of the same buffer: the same pieces drawn again, not a stretch of its own
	const void *ids = nullptr;  // the vertex buffer it was drawn from, by identity
	uint32_t tint[kLiveStyles]; // per style: the colour it was tinted with in some pass, if not white
};

struct LiveTile
{
	const void *elements = nullptr; // the two buffers, by identity
	const void *ids = nullptr;
	float tx = 0, ty = 0;           // where the tile's corner is on screen: logical pixels from the bottom left
	std::vector<LiveRange> ranges;
};

// Collects one frame's track draws. Feed it every draw of the world layer in order.
struct LiveDraws
{
	std::vector<LiveTile> tiles;
	std::unordered_map<const void *, uint32_t> index;
	int group = 0;      // layers of map lines drawn so far
	int run[3] = { -1, -1, -1 }; // the level being drawn, of each kind
	int runs[3] = { 0, 0, 0 };
	bool in_tracks = false, in_roads = false;
	int last = -1;      // the kind of the track draw before this one
	int track_draws = 0, by_picture = 0, by_order = 0;

	void reset()
	{
		tiles.clear(); index.clear();
		group = 0;
		run[0] = run[1] = run[2] = -1;
		runs[0] = runs[1] = runs[2] = 0;
		in_tracks = in_roads = false;
		last = -1;
		track_draws = by_picture = by_order = 0;
	}
	// Whether a tile's draws from this vertex buffer have been seen this frame.
	bool knows(const void *elements, const void *ids) const
	{
		const auto it = index.find(elements);
		if (it == index.end())
			return false;
		for (const LiveRange &r : tiles[it->second].ranges)
			if (r.ids == ids)
				return true;
		return false;
	}
	// Call when the world layer is done. A range that lies within a larger one of the same
	// buffer is the same pieces drawn a second time (a selection, a highlight), not track of
	// its own: it is marked, and left out when the tile is read.
	void finish()
	{
		for (LiveTile &t : tiles)
			for (LiveRange &r : t.ranges)
			{
				r.shadowed = false;
				for (const LiveRange &o : t.ranges)
					if (&o != &r && o.ids == r.ids && o.count > r.count && r.offset >= o.offset && uint64_t(r.offset) + uint64_t(r.count) * 4 <= uint64_t(o.offset) + uint64_t(o.count) * 4)
						r.shadowed = true;
			}
	}
	// a draw of the map's lines (roads and the like)
	void roads()
	{
		if (!in_roads)
			++group;
		in_roads = true;
		in_tracks = false;
	}
	// any other draw that is not track
	void other() { in_tracks = false; in_roads = false; }
	// The kind of level the track drawn last was: what is drawn right after it (the trains on it) goes with it.
	uint8_t last_class() const { return track_draws > 0 && last >= 0 ? uint8_t(last) : uint8_t(255); }
	// `kind`: what the draw's own rows say it is (class_of_rows), 255 if they do not: then the
	// order of the draws decides. `rows`: for the colours.
	void track(const void *elements, const void *ids, uint32_t offset, uint32_t count, float tx, float ty, uint8_t kind = 255, const LiveRows *rows = nullptr)
	{
		in_roads = false;
		++track_draws;
		auto it = index.find(elements);
		if (it == index.end())
		{
			it = index.emplace(elements, uint32_t(tiles.size())).first;
			LiveTile t;
			t.elements = elements; t.ids = ids;
			tiles.push_back(t);
		}
		LiveTile &t = tiles[it->second];
		t.tx = tx; t.ty = ty;
		t.ids = ids;
		// A stretch is one range of one vertex buffer, and it is one thing: what its first draw
		// says it is. Only that first pass draws the border; the passes after it (bed, sleepers,
		// rails) are of the same stretch whatever their own pictures happen to look like (a
		// pair of rails is two dark lines with nothing between them, like a tunnel's dots).
		LiveRange *found = nullptr;
		for (LiveRange &r : t.ranges)
			if (r.offset == offset && r.count == count && r.ids == ids)
				found = &r;
		const uint8_t g = found != nullptr ? found->group : (kind < 3 ? kind : uint8_t(group > 2 ? 2 : group));
		const bool pictured = found != nullptr ? found->pictured : kind < 3;
		by_picture += pictured ? 1 : 0;
		by_order += pictured ? 0 : 1;
		// After something else was drawn (or track of another kind), a stretch not seen before
		// starts its kind's next level; a known one carries on with the level it belongs to.
		if ((!in_tracks || last != int(g)) && (found == nullptr || run[g] < 0))
			++run[g];
		in_tracks = true;
		last = int(g);
		if (run[g] + 1 > runs[g])
			runs[g] = run[g] + 1;
		if (found == nullptr)
		{
			LiveRange r;
			r.offset = offset; r.count = count; r.group = g; r.run = uint8_t(run[g] > 255 ? 255 : run[g]); r.draws = 0;
			r.ids = ids;
			r.pictured = pictured;
			for (uint32_t &c : r.tint)
				c = 0xFFFFFFFFu;
			t.ranges.push_back(r);
			found = &t.ranges.back();
		}
		++found->draws;
		if (rows != nullptr)
			for (int i = 0; i < rows->count; ++i)
			{
				if (found->tint[i] == 0xFFFFFFFFu && (rows->colour[i] & 0xFFFFFFu) != 0xFFFFFFu)
					found->tint[i] = rows->colour[i];
				if (i + 1 > int(found->styles))
					found->styles = uint8_t(i + 1);
			}
	}
	// The level of a stretch, as TrackNode::level has it: 0 ground, odd tunnels (1 the
	// shallowest), even viaducts (2 the lowest).
	uint8_t level(const LiveRange &r) const
	{
		if (r.group == 1)
			return 0;
		if (r.group == 0)
		{
			const int depth = runs[0] - int(r.run); // the last level drawn is the shallowest
			return uint8_t(2 * (depth < 1 ? 1 : (depth > 3 ? 3 : depth)) - 1);
		}
		const int height = int(r.run) + 1;
		return uint8_t(2 * (height > 3 ? 3 : height));
	}
};

struct LiveSegment
{
	uint8_t level = 0;
	uint32_t tint = 0;     // 0 for built track; else the colour the game tints it with (RGBA bytes): a blueprint
	std::vector<float> xy; // x, y pairs, metres from the tile's corner
};

// The pieces of track of one tile. `elements`, `ids`: the contents of its two buffers.
// Stretches drawn only once are the pieces at switches and are left out, unless a tile has
// no other kind. Returns false if a stretch points outside the buffers (they are stale).
// `ids_of(buffer, data, bytes)`: the contents of one of the tile's vertex buffers, false if they
// are not to be had (a tile is nearly always drawn from one, but nothing says it must be).
template <class IdsOf> inline bool decode_tile_from(const LiveDraws &frame, const LiveTile &tile, const uint8_t *elements, size_t element_bytes, IdsOf ids_of, std::vector<LiveSegment> &out)
{
	const size_t count = element_bytes / 16;
	bool repeated = false, sound = true;
	for (const LiveRange &r : tile.ranges)
		repeated = repeated || (r.draws >= 2 && !r.shadowed);
	const uint8_t *ids = nullptr;
	size_t id_bytes = 0;
	std::vector<uint32_t> line;
	const LiveRange *range = nullptr;
	const auto flush = [&](uint8_t level) {
		if (line.size() >= 2)
		{
			LiveSegment s;
			s.level = level;
			{
				// the piece's style: twelve bits kept in the low bits of its first point
				uint32_t w[2];
				memcpy(w, elements + size_t(line[0]) * 16, 8);
				const uint32_t style = (w[0] & 63u) | ((w[1] & 63u) << 6);
				if (range != nullptr && style < uint32_t(range->styles) && range->tint[style] != 0xFFFFFFFFu)
					s.tint = range->tint[style] | 0xFF000000u;
			}
			s.xy.reserve(line.size() * 2);
			for (uint32_t e : line)
			{
				uint32_t w[2];
				memcpy(w, elements + size_t(e) * 16, 8);
				w[0] &= ~uint32_t(63); w[1] &= ~uint32_t(63);
				float f[2];
				memcpy(f, w, 8);
				if (!std::isfinite(f[0]) || !std::isfinite(f[1]) || std::fabs(f[0]) > 1e8f || std::fabs(f[1]) > 1e8f)
				{
					s.xy.clear();
					break;
				}
				s.xy.push_back(f[0]); s.xy.push_back(f[1]);
			}
			if (s.xy.size() >= 4)
				out.push_back(std::move(s));
		}
		line.clear();
	};
	for (const LiveRange &r : tile.ranges)
	{
		if (r.shadowed || (repeated && r.draws < 2))
			continue;
		if (!ids_of(r.ids, ids, id_bytes) || size_t(r.offset) + size_t(r.count) * 4 > id_bytes || r.count > 4000000)
		{
			sound = false;
			continue;
		}
		const uint8_t level = frame.level(r);
		range = &r;
		const auto id_at = [&](uint32_t k) {
			uint32_t id;
			memcpy(&id, ids + r.offset + size_t(k) * 4, 4);
			return id;
		};
		line.clear();
		for (uint32_t k = 0; k < r.count;)
		{
			const uint32_t id = id_at(k);
			if (k > 0 && id == id_at(k - 1))
				flush(level); // a repeated vertex: one strip ends, the next begins
			// A point of the track is its two vertices, the even one and the odd one after it. A
			// vertex on its own belongs to the stitch between two strips (a stretch even starts
			// with one: the last vertex of the stretch before it) and is no point of anything.
			if ((id & 1u) == 0 && k + 1 < r.count && id_at(k + 1) == id + 1)
			{
				const uint32_t e = id >> 1;
				if (e >= count)
				{
					sound = false;
					line.clear();
					break;
				}
				line.push_back(e);
				k += 2;
			}
			else
				++k;
		}
		flush(level);
	}
	return sound;
}
inline bool decode_tile(const LiveDraws &frame, const LiveTile &tile, const uint8_t *elements, size_t element_bytes, const uint8_t *ids, size_t id_bytes, std::vector<LiveSegment> &out)
{
	return decode_tile_from(frame, tile, elements, element_bytes, [&](const void *, const uint8_t *&data, size_t &bytes) { data = ids; bytes = id_bytes; return true; }, out);
}

// ---- the platforms the game is drawing ---------------------------------------------------
//
// A station's platform tracks lie on concrete: the game draws it as ribbons ten metres wide
// that follow each platform track, from another small buffer of every map tile (vertices of
// 24 bytes: x and y as floats in metres from the tile's corner, then texture coordinates, a
// picture number and a colour; indexed as quads that share their cross-sections along a
// ribbon). The middle of such a ribbon is the centre line of a platform track, as it is now,
// whatever the save had (measured on the captures: the ribbons' ends are the save's platform
// nodes and the middles of its platform edges, to the centimetre).

struct LivePlatform
{
	std::vector<float> xy; // the centre line of a stretch of platform track: x, y pairs, metres from the tile's corner
};

// The ribbons of one draw. `vertices`: the buffer from the draw's vertex offset on, 24 bytes
// each; `indices`: its indices from the draw's first index on, `index_size` bytes each.
// Ribbons that meet end to end become one line; points a line can lose without moving by more
// than `tolerance` are dropped.
inline void decode_platforms(const uint8_t *vertices, size_t vertex_bytes, const uint8_t *indices, size_t index_bytes, size_t index_size, uint32_t index_count, int32_t base_vertex, float tolerance, std::vector<LivePlatform> &out)
{
	const size_t nv = vertex_bytes / 24;
	if ((index_size != 2 && index_size != 4) || index_count < 6 || size_t(index_count) * index_size > index_bytes)
		return;
	const auto index_at = [&](uint32_t k) {
		uint32_t v = 0;
		memcpy(&v, indices + size_t(k) * index_size, index_size);
		return int64_t(v) + base_vertex;
	};
	const auto middle = [&](int64_t a, int64_t b, float &x, float &y) {
		if (a < 0 || b < 0 || size_t(a) >= nv || size_t(b) >= nv)
			return false;
		float p[2], q[2];
		memcpy(p, vertices + size_t(a) * 24, 8);
		memcpy(q, vertices + size_t(b) * 24, 8);
		x = (p[0] + q[0]) * 0.5f; y = (p[1] + q[1]) * 0.5f;
		return std::isfinite(x) && std::isfinite(y) && std::fabs(x) < 1e7f && std::fabs(y) < 1e7f;
	};
	std::vector<LivePlatform> lines;
	int64_t last[2] = { -1, -1 };
	for (uint32_t q = 0; q + 6 <= index_count; q += 6)
	{
		// a quad: a b c, b d c; its two cross-sections are (a, b) and (c, d)
		const int64_t a = index_at(q), b = index_at(q + 1), c = index_at(q + 2), b2 = index_at(q + 3), d = index_at(q + 4), c2 = index_at(q + 5);
		if (b2 != b || c2 != c)
		{
			last[0] = last[1] = -1;
			continue;
		}
		float x0, y0, x1, y1;
		if (!middle(a, b, x0, y0) || !middle(c, d, x1, y1))
		{
			last[0] = last[1] = -1;
			continue;
		}
		if (lines.empty() || last[0] != a || last[1] != b)
		{
			lines.emplace_back();
			lines.back().xy = { x0, y0 };
		}
		lines.back().xy.push_back(x1);
		lines.back().xy.push_back(y1);
		last[0] = c; last[1] = d;
	}
	// ribbons that meet end to end are one stretch of platform
	const auto meet = [](float ax, float ay, float bx, float by) { return std::fabs(ax - bx) < 0.5f && std::fabs(ay - by) < 0.5f; };
	for (bool merged = true; merged;)
	{
		merged = false;
		for (size_t i = 0; i < lines.size() && !merged; ++i)
			for (size_t j = 0; j < lines.size() && !merged; ++j)
			{
				if (i == j || lines[i].xy.size() < 4 || lines[j].xy.size() < 4)
					continue;
				std::vector<float> &p = lines[i].xy, &q = lines[j].xy;
				const size_t n = p.size(), m = q.size();
				// the end of i on an end of j, and carrying straight on
				const bool head = meet(p[n - 2], p[n - 1], q[0], q[1]), tail = !head && meet(p[n - 2], p[n - 1], q[m - 2], q[m - 1]);
				if (!head && !tail)
					continue;
				const float ux = p[n - 2] - p[n - 4], uy = p[n - 1] - p[n - 3];
				const float vx = head ? q[2] - q[0] : q[m - 4] - q[m - 2], vy = head ? q[3] - q[1] : q[m - 3] - q[m - 1];
				if (ux * vx + uy * vy < 0.7f * std::sqrt((ux * ux + uy * uy) * (vx * vx + vy * vy)))
					continue;
				if (head)
					p.insert(p.end(), q.begin() + 2, q.end());
				else
					for (long pt = long(m / 2) - 2; pt >= 0; --pt)
					{
						// backwards, from the point before the shared one
						p.push_back(q[size_t(pt) * 2]); p.push_back(q[size_t(pt) * 2 + 1]);
					}
				q.clear();
				merged = true;
			}
	}
	for (LivePlatform &l : lines)
	{
		std::vector<float> &p = l.xy;
		if (p.size() < 4)
			continue;
		// the points that matter: the ends, and those further than the tolerance from the line between their kept neighbours
		const uint32_t n = uint32_t(p.size() / 2);
		std::vector<uint8_t> stay(n, 0);
		stay[0] = stay[n - 1] = 1;
		std::vector<std::pair<uint32_t, uint32_t>> spans = { { 0, n - 1 } };
		while (!spans.empty())
		{
			const uint32_t a = spans.back().first, b = spans.back().second;
			spans.pop_back();
			const float ax = p[2 * a], ay = p[2 * a + 1], ex = p[2 * b] - ax, ey = p[2 * b + 1] - ay, l2 = ex * ex + ey * ey;
			float worst = tolerance;
			uint32_t at = 0;
			for (uint32_t i = a + 1; i < b; ++i)
			{
				float t = l2 > 0 ? ((p[2 * i] - ax) * ex + (p[2 * i + 1] - ay) * ey) / l2 : 0;
				t = t < 0 ? 0 : (t > 1 ? 1 : t);
				const float dd = std::sqrt((ax + ex * t - p[2 * i]) * (ax + ex * t - p[2 * i]) + (ay + ey * t - p[2 * i + 1]) * (ay + ey * t - p[2 * i + 1]));
				if (dd > worst) { worst = dd; at = i; }
			}
			if (at != 0)
			{
				stay[at] = 1;
				spans.push_back({ a, at });
				spans.push_back({ at, b });
			}
		}
		LivePlatform kept;
		for (uint32_t i = 0; i < n; ++i)
			if (stay[i]) { kept.xy.push_back(p[2 * i]); kept.xy.push_back(p[2 * i + 1]); }
		out.push_back(std::move(kept));
	}
}

// ---- where the view is, from the track itself ---------------------------------------------
//
// The constants give the view's centre only up to a whole number of tiles. The ends of the
// game's pieces of track are the middles of the network's edges, to within centimetres; the
// save has those edges. So every piece end seen on screen that is the middle of a save edge
// says which tile the view is in, and they all say the same.

// The middles of the save's edges, ready to be looked up by where they fall within a tile.
struct MidpointIndex
{
	double T = 0;
	std::vector<Vec2d> points;
	std::unordered_map<uint64_t, std::vector<uint32_t>> cells; // by 2 m cell of (x mod T, y mod T)
	static constexpr double kCellSize = 2.0;

	static double wrap(double v, double T) { return v - std::floor(v / T) * T; }
	static uint64_t key(int64_t cx, int64_t cy) { return (uint64_t(uint32_t(cx)) << 32) | uint32_t(cy); }
	void build(double tile_size)
	{
		T = tile_size;
		cells.clear();
		if (!(T > 0))
			return;
		for (size_t i = 0; i < points.size(); ++i)
		{
			const double u = wrap(points[i].x + kWorld * 0.5, T), v = wrap(kWorld * 0.5 - points[i].y, T);
			cells[key(int64_t(u / kCellSize), int64_t(v / kCellSize))].push_back(uint32_t(i));
		}
	}
};

struct GeoMatch
{
	bool ok = false;
	double Xc = 0, Yc = 0;
	int votes = 0, second = 0, ends = 0;
};

// `ends`: piece ends, metres from the centre of the screen (x east, y north).
inline GeoMatch match_geometry(const Camera &cam, const MidpointIndex &ix, const std::vector<Vec2d> &ends)
{
	GeoMatch r;
	r.ends = int(ends.size());
	if (!(ix.T > 0) || std::fabs(ix.T - cam.T) > 1e-6 * cam.T || ends.empty())
		return r;
	std::unordered_map<uint64_t, int> votes;
	const double T = cam.T, tol = 0.75;
	const int64_t cells_across = int64_t(std::ceil(T / MidpointIndex::kCellSize));
	for (const Vec2d &e : ends)
	{
		// with the view's centre at centre_x(cam, i), centre_y(cam, j) this end is at
		//   x = -World/2 + i T - offx + e.x,   y = World/2 - (j + 1) T - offy + e.y
		const double u = MidpointIndex::wrap(e.x - cam.offx, T), v = MidpointIndex::wrap(cam.offy - e.y, T);
		const int64_t cu = int64_t(u / MidpointIndex::kCellSize), cv = int64_t(v / MidpointIndex::kCellSize);
		uint64_t voted[4];
		int nvoted = 0;
		for (int64_t dv = -1; dv <= 1; ++dv)
			for (int64_t du = -1; du <= 1; ++du)
			{
				const int64_t qu = ((cu + du) % cells_across + cells_across) % cells_across, qv = ((cv + dv) % cells_across + cells_across) % cells_across;
				const auto it = ix.cells.find(MidpointIndex::key(qu, qv));
				if (it == ix.cells.end())
					continue;
				for (uint32_t k : it->second)
				{
					const Vec2d &m = ix.points[k];
					const double fi = (m.x + kWorld * 0.5 + cam.offx - e.x) / T, fj = (kWorld * 0.5 - cam.offy + e.y - m.y) / T - 1.0;
					const double i = std::round(fi), j = std::round(fj);
					if (std::fabs(fi - i) * T > tol || std::fabs(fj - j) * T > tol)
						continue;
					const uint64_t key = (uint64_t(uint32_t(int64_t(i))) << 32) | uint32_t(int64_t(j));
					bool again = false; // one end, one vote for a place
					for (int q = 0; q < nvoted; ++q)
						again = again || voted[q] == key;
					if (again)
						continue;
					if (nvoted < 4)
						voted[nvoted++] = key;
					++votes[key];
				}
			}
	}
	uint64_t best = 0;
	for (const auto &kv : votes)
	{
		if (kv.second > r.votes) { r.second = r.votes; r.votes = kv.second; best = kv.first; }
		else if (kv.second > r.second) r.second = kv.second;
	}
	if (r.votes == 0)
		return r;
	r.Xc = centre_x(cam, int64_t(int32_t(uint32_t(best >> 32))));
	r.Yc = centre_y(cam, int64_t(int32_t(uint32_t(best))));
	// a handful of ends in agreement, and nothing else close: chance agreement puts single votes all over
	r.ok = r.votes >= 6 && r.votes >= 3 * r.second;
	return r;
}
} // namespace n3d
