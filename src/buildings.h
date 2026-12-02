// Turning the map's own building footprints and roads into things to draw: buildings, each
// given a style of its own (brick, stone, glass tower, house, warehouse...), with parapets,
// rooftop plant, penthouses and pitched roofs, and street lamps along the roads. Pure C++ so
// it can be tested offline; the input is a decoded vector tile (tiles.h).
//
// Coordinates stay in the tile's own grid (y down), stored in quarter units as 16-bit
// integers, so a tile's mesh can be placed anywhere by one offset.
#pragma once
#include <algorithm>

#include "boats.h"
#include "polytri.h"
#include "railcut.h"
#include "roads.h"
#include "tiles.h"

namespace n3d
{
struct BuildingVertex
{
	int16_t x, y;   // position, quarter tile units
	int16_t ax, ay; // the building's anchor (footprint centre): where it meets the ground
	uint16_t h;     // height above the ground, decimetres
	uint16_t u;     // distance along the wall, quarter tile units (wraps)
	int8_t nx, ny;  // outward wall normal in tile axes (y down); 0, 0 on roofs
	uint8_t kind;   // bit 0: roof; bit 1: wall vertex that stands on the ground; bit 2: a wall shared with a lower building beside it (pad2: its height), drawn only while that one is not;
	                // bit 3: of a building whose tallest part is 20 m or more (over the player's track all its parts are lifted together)
	uint8_t rnd;    // one random byte per building
	uint8_t ex, ey; // half the building's size along its own two axes, quarter units, as round(16 * log2(1 + size))
	uint8_t angle;  // the direction of its first axis, 0..255 for 0..180 degrees, in tile axes (y down)
	uint8_t part;   // what this is of the building (bpart)
	uint16_t top;   // the height of its main roof, decimetres: above it a wall is a parapet or plant
	uint8_t style;  // the building's style (bstyle)
	uint8_t pad2;   // a shared wall (kind bit 2): the height of the building beside it, whole metres (at most 255)
};

// What a vertex is of a building, and the building's style (the shader paints by them).
namespace bpart { enum : uint8_t { wall = 0, roof = 1, plant = 3, pitched = 4, gable = 5, penthouse = 6, underside = 7 }; }
namespace bstyle { enum : uint8_t { brick = 0, stone = 1, glass = 2, ribbon = 3, house = 4, industrial = 5, render = 6, pillar = 7 }; }
// The families of a building's faces by what they are made of, each a range of its tile's indices of
// its own (TileMesh::fam_first): a shader pack draws each with a texture of its own (the walls'
// render, brick or glass, with their windows; flat roofs; tiled roofs), from one pass over them.
namespace bfam { enum : uint8_t { render = 0, brick = 1, glass = 2, roof = 3, pitched = 4, count = 5 }; }
inline uint8_t building_family(uint8_t part, uint8_t style)
{
	if (part == bpart::roof)
		return bfam::roof;
	if (part == bpart::pitched)
		return bfam::pitched;
	if (style == bstyle::brick)
		return bfam::brick;
	if (style == bstyle::glass)
		return bfam::glass;
	return bfam::render;
}
// How high a tower over the player's track on the ground is lifted: its deck clears the track,
// a train and its wires (railcut.h).
constexpr double kAirRights = 8.0;


struct LampInstance
{
	int16_t x, y;  // quarter tile units
	uint8_t kind;  // 0 street, 1 main road, 2 motorway
	uint8_t rnd;
	uint16_t pad;
};

struct TileMesh
{
	std::vector<BuildingVertex> verts;
	std::vector<uint32_t> idx;     // by family (bfam), and in each the tallest buildings first
	uint32_t fam_first[bfam::count] = {};  // where each family's indices begin
	uint32_t fam_n[bfam::count][3] = {};   // how many: of all its buildings, of those of 15 m or more, of 40 m or more (a prefix of its range)
	uint32_t idx_tall = 0;         // indices of buildings of at least 40 m (all families)
	uint32_t idx_mid = 0;          // ... of at least 15 m
	std::vector<LampInstance> lamps;
	uint32_t buildings = 0;
	RoadMesh roads; // the roads in 3D, their traffic lights and network (only for tiles near the eye)
	std::vector<BoatSpot> boats; // boats on the water (only for tiles near the eye)
	// the player's railway: whether the buildings were read with it in hand (railcut.h), and what it
	// did to them: outlines cut, buildings left out whole, towers lifted onto a deck over the track
	bool rail_cut = false;
	uint32_t rail_pieces = 0, rail_cut_parts = 0, rail_removed = 0, rail_lifted = 0, rail_columns = 0, rail_not_lifted = 0;
	uint32_t rail_fins = 0; // pieces of cut buildings left out as what is left between tracks
};

namespace detail
{
// A ring's own box: its direction of most spread (u), the middle of the box along u and the
// perpendicular, and its half sizes along them.
struct Obb { double ux = 1, uy = 0, mx = 0, my = 0, e1 = 0, e2 = 0; };
inline Obb oriented_box(const std::vector<P2> &pts, uint32_t a, uint32_t b)
{
	Obb o;
	double cx = 0, cy = 0;
	const double n = double(b - a);
	for (uint32_t k = a; k < b; ++k) { cx += pts[k].x; cy += pts[k].y; }
	cx /= n; cy /= n;
	double sxx = 0, syy = 0, sxy = 0;
	for (uint32_t k = a; k < b; ++k)
	{
		const double dx = pts[k].x - cx, dy = pts[k].y - cy;
		sxx += dx * dx; syy += dy * dy; sxy += dx * dy;
	}
	const double th = 0.5 * std::atan2(2.0 * sxy, sxx - syy);
	o.ux = std::cos(th); o.uy = std::sin(th);
	double lo1 = 1e30, hi1 = -1e30, lo2 = 1e30, hi2 = -1e30;
	for (uint32_t k = a; k < b; ++k)
	{
		const double dx = pts[k].x - cx, dy = pts[k].y - cy;
		const double p1 = dx * o.ux + dy * o.uy, p2 = -dx * o.uy + dy * o.ux;
		lo1 = std::min(lo1, p1); hi1 = std::max(hi1, p1); lo2 = std::min(lo2, p2); hi2 = std::max(hi2, p2);
	}
	const double c1 = (lo1 + hi1) * 0.5, c2 = (lo2 + hi2) * 0.5;
	o.mx = cx + o.ux * c1 - o.uy * c2;
	o.my = cy + o.uy * c1 + o.ux * c2;
	o.e1 = (hi1 - lo1) * 0.5;
	o.e2 = (hi2 - lo2) * 0.5;
	return o;
}
// Is a point inside the polygon (rings as for triangulate: even-odd over all of them)?
inline bool inside(const std::vector<P2> &pts, const std::vector<uint32_t> &start, const P2 &q)
{
	bool in = false;
	for (size_t r = 0; r + 1 < start.size(); ++r)
		for (uint32_t i = start[r], j = start[r + 1] - 1; i < start[r + 1]; j = i++)
		{
			const P2 &a = pts[i], &b = pts[j];
			if ((a.y > q.y) != (b.y > q.y) && q.x < (b.x - a.x) * (q.y - a.y) / (b.y - a.y) + a.x)
				in = !in;
		}
	return in;
}
inline double edge_distance(const std::vector<P2> &pts, const std::vector<uint32_t> &start, const P2 &q)
{
	double best = 1e30;
	for (size_t r = 0; r + 1 < start.size(); ++r)
		for (uint32_t i = start[r], j = start[r + 1] - 1; i < start[r + 1]; j = i++)
		{
			const P2 &a = pts[j], &b = pts[i];
			const double dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy;
			const double t = l2 > 0 ? std::max(0.0, std::min(1.0, ((q.x - a.x) * dx + (q.y - a.y) * dy) / l2)) : 0.0;
			const double ex = a.x + dx * t - q.x, ey = a.y + dy * t - q.y;
			best = std::min(best, ex * ex + ey * ey);
		}
	return std::sqrt(best);
}
} // namespace detail

// What a building is used for (phase three): the map has no such field, so it is told by the
// land-use zone its middle stands in (residential, commercial, retail, industrial; a school, a
// hospital...) and, more surely, by the places of interest inside its outline (an office, shops,
// restaurants and cafes; a school, a library, a church...).
namespace buse { enum : uint8_t { unknown = 0, home = 1, office = 2, shops = 3, industry = 4, institution = 5 }; }
inline uint8_t use_of_landuse(const char *cls)
{
	const auto is = [&](const char *a) { return std::strcmp(cls, a) == 0; };
	if (is("residential")) return buse::home;
	if (is("commercial")) return buse::office;
	if (is("retail")) return buse::shops;
	if (is("industrial") || is("quarry") || is("railway")) return buse::industry;
	if (is("school") || is("college") || is("university") || is("education") || is("hospital") || is("library") || is("kindergarten")) return buse::institution;
	return buse::unknown;
}
inline uint8_t use_of_poi(const char *cls)
{
	static const char *const office[] = { "office", "lodging", "bank", "dentist", "doctors", "veterinary", nullptr };
	static const char *const shops[] = { "shop", "restaurant", "fast_food", "cafe", "clothing_store", "bar", "pub", "grocery", "pharmacy", "beer", "bakery",
		"alcohol_shop", "ice_cream", "laundry", "butcher", "music", "car", "bicycle", "cinema", "art_gallery", "hairdresser", "post", "supermarket", "mall", nullptr };
	static const char *const institution[] = { "school", "college", "university", "library", "hospital", "town_hall", "museum", "theatre", "place_of_worship",
		"police", "fire_station", "kindergarten", "courthouse", nullptr };
	const auto in = [&](const char *const *list) { for (; *list != nullptr; ++list) if (std::strcmp(cls, *list) == 0) return true; return false; };
	if (in(office)) return buse::office;
	if (in(shops)) return buse::shops;
	if (in(institution)) return buse::institution;
	return buse::unknown;
}

// The style a building is given, from how tall and how big it is, what it is used for (where
// that is known) and its own random byte: offices are glass and ribbon windows, homes brick and
// render (houses with pitched roofs when small), shops a row of shopfronts or a big box,
// factories and warehouses sheds, schools and hospitals brick and stone. Where the use is not
// known: towers mostly glass, mid-rises brick and stone, small near-rectangular ones houses,
// big low ones warehouses.
inline uint8_t building_style(double h, double area_m2, double rect, uint32_t corners, uint8_t rnd, uint8_t use = buse::unknown)
{
	const double r = double(rnd) / 255.0;
	const bool small_house = area_m2 < 360.0 && rect > 0.78 && corners <= 10;
	switch (use)
	{
	case buse::home:
		if (h >= 60.0) return r < 0.15 ? bstyle::glass : (r < 0.55 ? bstyle::render : (r < 0.80 ? bstyle::ribbon : bstyle::brick));
		if (h >= 25.0) return r < 0.40 ? bstyle::render : (r < 0.70 ? bstyle::brick : (r < 0.90 ? bstyle::ribbon : bstyle::stone));
		if (h >= 12.0) return r < 0.55 ? bstyle::brick : (r < 0.85 ? bstyle::render : bstyle::stone);
		if (small_house) return bstyle::house;
		return r < 0.6 ? bstyle::brick : bstyle::render;
	case buse::office:
		if (h >= 25.0) return r < 0.70 ? bstyle::glass : (r < 0.85 ? bstyle::stone : bstyle::ribbon);
		if (h >= 12.0) return r < 0.45 ? bstyle::ribbon : (r < 0.75 ? bstyle::glass : bstyle::stone);
		return r < 0.6 ? bstyle::ribbon : bstyle::render;
	case buse::shops:
		if (h >= 25.0) return r < 0.5 ? bstyle::glass : (r < 0.8 ? bstyle::ribbon : bstyle::stone); // a tower over shops
		if (h >= 12.0) return r < 0.5 ? bstyle::brick : (r < 0.8 ? bstyle::ribbon : bstyle::render);
		if (area_m2 > 1500.0) return r < 0.6 ? bstyle::render : bstyle::industrial; // a big box
		return r < 0.5 ? bstyle::render : bstyle::brick;                             // a row of shops
	case buse::industry:
		if (h >= 25.0) return r < 0.5 ? bstyle::brick : bstyle::ribbon;
		if (h >= 12.0) return r < 0.6 ? bstyle::brick : bstyle::industrial;
		return bstyle::industrial;
	case buse::institution:
		if (h >= 25.0) return r < 0.4 ? bstyle::stone : (r < 0.7 ? bstyle::glass : bstyle::brick);
		return r < 0.5 ? bstyle::brick : (r < 0.85 ? bstyle::stone : bstyle::render);
	default:
		break;
	}
	if (h >= 60.0)
		return r < 0.62 ? bstyle::glass : (r < 0.85 ? bstyle::stone : bstyle::brick);
	if (h >= 25.0)
		return r < 0.22 ? bstyle::glass : (r < 0.40 ? bstyle::ribbon : (r < 0.70 ? bstyle::stone : (r < 0.90 ? bstyle::brick : bstyle::render)));
	if (h >= 12.0)
		return r < 0.45 ? bstyle::brick : (r < 0.72 ? bstyle::stone : (r < 0.88 ? bstyle::render : bstyle::ribbon));
	if (area_m2 > 1500.0)
		return bstyle::industrial;
	if (area_m2 < 360.0 && rect > 0.78 && corners <= 10)
		return bstyle::house;
	return r < 0.5 ? bstyle::brick : (r < 0.8 ? bstyle::render : bstyle::stone);
}


// A building's own axes: the directions of most and least spread of its outline's corners
// (from their second moments), and how far it reaches along each from `cx, cy`.
inline void building_axes(const std::vector<detail::P2> &pts, uint32_t a, uint32_t b, double cx, double cy, uint8_t &ex, uint8_t &ey, uint8_t &angle)
{
	double sxx = 0, syy = 0, sxy = 0, mx = 0, my = 0;
	const double n = double(b - a);
	for (uint32_t k = a; k < b; ++k)
	{
		mx += pts[k].x;
		my += pts[k].y;
	}
	mx /= n;
	my /= n;
	for (uint32_t k = a; k < b; ++k)
	{
		const double dx = pts[k].x - mx, dy = pts[k].y - my;
		sxx += dx * dx; syy += dy * dy; sxy += dx * dy;
	}
	double th = 0.5 * std::atan2(2.0 * sxy, sxx - syy);
	if (th < 0)
		th += 3.14159265358979;
	const double ux = std::cos(th), uy = std::sin(th);
	double e1 = 0, e2 = 0;
	for (uint32_t k = a; k < b; ++k)
	{
		const double dx = pts[k].x - cx, dy = pts[k].y - cy;
		e1 = std::max(e1, std::fabs(dx * ux + dy * uy));
		e2 = std::max(e2, std::fabs(-dx * uy + dy * ux));
	}
	const auto code = [](double e) { return uint8_t(std::min(255.0, std::round(16.0 * std::log2(1.0 + e * 4.0)))); };
	ex = code(e1);
	ey = code(e2);
	angle = uint8_t(std::min(255.0, std::floor(th / 3.14159265358979 * 256.0)));
}

// The style of a piece of a building cut off at the tile's edge: by its height and its own
// random byte only (its size and shape here are not the building's).
inline uint8_t clipped_style(double h, uint8_t rnd)
{
	const double r = double(rnd) / 255.0;
	if (h >= 60.0)
		return r < 0.62 ? bstyle::glass : (r < 0.85 ? bstyle::stone : bstyle::brick);
	if (h >= 25.0)
		return r < 0.22 ? bstyle::glass : (r < 0.40 ? bstyle::ribbon : (r < 0.70 ? bstyle::stone : (r < 0.90 ? bstyle::brick : bstyle::render)));
	return r < 0.5 ? bstyle::brick : (r < 0.8 ? bstyle::stone : bstyle::render);
}

// `metres_per_unit`: real metres per tile unit at this tile (for lamp spacing).
// `min_height`: buildings lower than this are left out (0 = keep all).
// `tile_x`, `tile_y`: where the tile is (zoom 14), so a building drawn by two tiles (it lies in
// both of their buffers) gets the same look from both; each tile then draws only what lies in its
// own square (the shader cuts the rest).
// For checking that buildings are closed (tests): every outline edge a building has in the tile,
// the side it stands on and the heights it spans.
struct WallEdgeInfo { uint64_t key; bool side; float base, top; };

// `rails`: the player's railway; with it, every building makes room for it (railcut.h).
inline void build_tile_mesh(const std::vector<VtLayer> &layers, double metres_per_unit, double min_height, TileMesh &out, uint32_t tile_x = 0, uint32_t tile_y = 0,
	std::vector<WallEdgeInfo> *edges_out = nullptr, const RailIndex *rails = nullptr)
{
	using detail::P2;
	out = TileMesh();
	const auto q16 = [](double v) { const double r = std::round(v * 4.0); return int16_t(r < -32768 ? -32768 : (r > 32767 ? 32767 : r)); };
	struct Block { double h, base; uint32_t first_vert, first_idx, n_idx; };
	std::vector<BuildingVertex> verts;
	std::vector<uint32_t> idx;
	std::vector<Block> blocks;
	std::vector<uint32_t> tris;

	// ---- every outline first
	struct PolyRec
	{
		std::vector<P2> pts;
		std::vector<uint32_t> start;
		double h = 0, base = 0, area = 0, area_m2 = 0, rect = 0;
		double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		double group_h = 0; // of a group's root: the height of its tallest part
		uint32_t corners = 0, seed = 0, group = 0, group_size = 1;
		uint8_t rnd = 0;
		uint8_t use = buse::unknown; // what it is used for (buse)
		bool clipped = false, straddles = false, shares = false, kept = true;
		bool lifted = false, column = false, cut = false; // the player's railway: lifted onto a deck over it, a column of that deck, cut back for it
	};
	std::vector<PolyRec> polys;
	// Where the tile's data was cut: its buffer line, as far beyond each of the square's four edges.
	// Every layer of lines and outlines is cut there (the map's tiles: 64 units beyond, of 4096), so it
	// lies as far out as any of their points reaches beyond the square; points (labels, places of
	// interest) are not cut and reach further. Data that reaches nowhere beyond the square was cut
	// nowhere: nothing in it is a cut edge. (The outermost corners of the buildings alone, x and y
	// taken together, had put the line inside a tile with few buildings, and a real wall standing on
	// it was taken for a cut and left out.)
	double clip_lo = -1e30, clip_hi = 1e30;
	{
		double beyond = 0;
		for (const VtLayer &L : layers)
		{
			const double to4096 = 4096.0 / double(L.extent ? L.extent : 4096);
			for (const VtFeature &F : L.features)
				if (F.type != 0 && F.type != 3)
					for (const int32_t v : F.xy)
						beyond = std::max(beyond, std::max(-double(v) * to4096, double(v) * to4096 - 4096.0));
		}
		if (beyond > 0)
		{
			clip_lo = -beyond;
			clip_hi = 4096.0 + beyond;
		}
	}
	for (const VtLayer &L : layers)
	{
		if (L.name != "building")
			continue;
		const double ext = double(L.extent ? L.extent : 4096), to4096 = 4096.0 / ext;
		for (size_t f = 0; f < L.features.size(); ++f)
		{
			const VtFeature &F = L.features[f];
			if ((F.type != 2 && F.type != 5) || L.number(f, "hide_3d", 0) != 0)
				continue;
			double height = L.number(f, "render_height", 0), base = L.number(f, "render_min_height", 0);
			if (base < 0)
				base = 0;
			size_t ring = 0;
			for (size_t pg = 0; pg < F.poly.size(); ++pg)
			{
				const size_t nr = F.poly[pg], first_ring = ring;
				ring += nr;
				if (nr == 0 || first_ring + nr > F.part.size())
					continue;
				PolyRec P;
				std::vector<P2> &pts = P.pts;
				std::vector<uint32_t> &start = P.start;
				for (size_t r = first_ring; r < first_ring + nr; ++r)
				{
					const size_t a = F.part[r], b = r + 1 < F.part.size() ? F.part[r + 1] : F.xy.size() / 2;
					start.push_back(uint32_t(pts.size()));
					for (size_t k = a; k < b; ++k)
					{
						const P2 p{ F.xy[k * 2] * to4096, F.xy[k * 2 + 1] * to4096 };
						if (pts.size() > start.back() && pts.back().x == p.x && pts.back().y == p.y)
							continue;
						pts.push_back(p);
					}
					if (pts.size() - start.back() > 1 && pts.back().x == pts[start.back()].x && pts.back().y == pts[start.back()].y)
						pts.pop_back(); // a ring that repeats its first point
				}
				start.push_back(uint32_t(pts.size()));
				if (start[1] - start[0] < 3)
					continue;
				P.area = std::fabs(detail::ring_area(pts, start[0], start[1]));
				if (P.area < 4.0)
					continue;
				P.x0 = 1e30; P.x1 = -1e30; P.y0 = 1e30; P.y1 = -1e30;
				for (uint32_t k = start[0]; k < start[1]; ++k)
				{
					P.x0 = std::min(P.x0, pts[k].x); P.x1 = std::max(P.x1, pts[k].x);
					P.y0 = std::min(P.y0, pts[k].y); P.y1 = std::max(P.y1, pts[k].y);
				}
				if (P.x1 < 0 || P.y1 < 0 || P.x0 > 4096 || P.y0 > 4096)
					continue; // wholly in the neighbour's part of the buffer: the neighbour draws it
				P.base = base;
				P.h = height;
				P.corners = start[1] - start[0];
				polys.push_back(std::move(P));
			}
		}
	}
	// cut at the edge of the tile's data: two or more corners on one of its outer lines
	for (PolyRec &P : polys)
	{
		int on[4] = { 0, 0, 0, 0 };
		for (const P2 &q : P.pts)
		{
			on[0] += q.x <= clip_lo; on[1] += q.y <= clip_lo; on[2] += q.x >= clip_hi; on[3] += q.y >= clip_hi;
		}
		P.clipped = on[0] >= 2 || on[1] >= 2 || on[2] >= 2 || on[3] >= 2;
	}
	// A random number per building that both tiles agree on. A building inside the tile's square:
	// from its corner furthest west (then north), in the world's own grid. One across the edge
	// of the square is in the neighbour's data too, whole or cut at its margin: from where its
	// outline crosses the edge (the same points in both), its height and the direction of its
	// longest wall.
	const auto mix = [](uint32_t h) { h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16; return h; };
	for (PolyRec &P : polys)
	{
		uint32_t seed;
		P.straddles = P.x0 < 0 || P.y0 < 0 || P.x1 > 4096 || P.y1 > 4096;
		if (!P.straddles)
		{
			size_t best = 0;
			for (size_t k = 1; k < P.start[1]; ++k)
				if (P.pts[k].x < P.pts[best].x || (P.pts[k].x == P.pts[best].x && P.pts[k].y < P.pts[best].y))
					best = k;
			const int64_t wx = int64_t(tile_x) * 16384 + int64_t(std::llround(P.pts[best].x * 4.0)), wy = int64_t(tile_y) * 16384 + int64_t(std::llround(P.pts[best].y * 4.0));
			seed = mix(uint32_t(wx) * 73856093u ^ uint32_t(wy) * 19349663u ^ uint32_t(P.corners) * 83492791u);
		}
		else
		{
			double longest = 0, ang = 0;
			for (uint32_t k = P.start[0]; k < P.start[1]; ++k)
			{
				const P2 &q0 = P.pts[k], &q1 = P.pts[k + 1 < P.start[1] ? k + 1 : P.start[0]];
				const bool cut = (q0.x <= clip_lo && q1.x <= clip_lo) || (q0.y <= clip_lo && q1.y <= clip_lo) || (q0.x >= clip_hi && q1.x >= clip_hi) || (q0.y >= clip_hi && q1.y >= clip_hi);
				const double l = std::hypot(q1.x - q0.x, q1.y - q0.y);
				if (!cut && l > longest)
				{
					longest = l;
					ang = std::atan2(q1.y - q0.y, q1.x - q0.x);
				}
			}
			const int deg = int(std::lround(std::fmod(ang * 57.29577951 + 360.0, 90.0) / 2.0));
			// the crossings of the outline with the square's edges, in the world's grid (to the unit)
			int64_t cross_min = INT64_MAX;
			for (uint32_t k = P.start[0]; k < P.start[1]; ++k)
			{
				const P2 &q0 = P.pts[k], &q1 = P.pts[k + 1 < P.start[1] ? k + 1 : P.start[0]];
				for (int axis = 0; axis < 2; ++axis)
					for (double line : { 0.0, 4096.0 })
					{
						const double a0 = axis == 0 ? q0.x : q0.y, a1 = axis == 0 ? q1.x : q1.y;
						if ((a0 < line) == (a1 < line) || a0 == a1)
							continue;
						const double t = (line - a0) / (a1 - a0);
						const double other = axis == 0 ? q0.y + (q1.y - q0.y) * t : q0.x + (q1.x - q0.x) * t;
						const int64_t w_line = (axis == 0 ? int64_t(tile_x) : int64_t(tile_y)) * 4096 + int64_t(line);
						const int64_t w_other = (axis == 0 ? int64_t(tile_y) : int64_t(tile_x)) * 4096 + int64_t(std::llround(other));
						const int64_t code = (w_line * 2 + axis) * 1000003 + w_other;
						cross_min = std::min(cross_min, code);
					}
			}
			seed = mix(uint32_t(std::lround(P.h * 10.0)) * 2654435761u ^ uint32_t(std::lround(P.base * 10.0)) * 40503u ^ uint32_t(deg) * 977u ^
				uint32_t(uint64_t(cross_min) * 0x9E3779B97F4A7C15ull >> 32));
		}
		P.seed = seed;
		P.rnd = uint8_t((seed ^ (seed >> 11) ^ (seed >> 19)) & 0xff);
		if (P.h <= 0.5) // no height recorded: a low building, a little taller when the footprint is large
			P.h = 5.0 + (P.rnd & 3) + (P.straddles ? 0.0 : std::min(4.0, std::sqrt(P.area) * metres_per_unit * 0.05));
		P.area_m2 = P.area * metres_per_unit * metres_per_unit;
		const detail::Obb ob = detail::oriented_box(P.pts, P.start[0], P.start[1]);
		P.rect = ob.e1 * ob.e2 > 1e-9 ? P.area / (4.0 * ob.e1 * ob.e2) : 0.0;
		P.kept = !(P.h <= P.base + 0.5 || P.h < min_height);
	}
	// ---- what each building is used for: the land-use zone its middle stands in (the smallest that
	// has it: a school's grounds in a residential area), and the places of interest inside its outline,
	// which say more. (Not for a building across the tile's edge: its two tiles must agree, and its
	// style comes from its height alone.)
	{
		struct Zone { std::vector<P2> pts; std::vector<uint32_t> start; double x0, y0, x1, y1, area; uint8_t use; };
		struct Poi { double x, y; uint8_t use; };
		std::vector<Zone> zones;
		std::vector<Poi> pois;
		for (const VtLayer &L : layers)
		{
			const double to4096 = 4096.0 / double(L.extent ? L.extent : 4096);
			if (L.name == "landuse")
				for (size_t f = 0; f < L.features.size(); ++f)
				{
					const VtFeature &F = L.features[f];
					const uint8_t use = use_of_landuse(L.text(f, "class"));
					if (use == buse::unknown || (F.type != 2 && F.type != 5))
						continue;
					size_t ring = 0;
					for (size_t pg = 0; pg < F.poly.size(); ++pg)
					{
						const size_t nr = F.poly[pg], first = ring;
						ring += nr;
						if (nr == 0 || first + nr > F.part.size())
							continue;
						Zone z;
						z.use = use;
						for (size_t r = first; r < first + nr; ++r)
						{
							const size_t a = F.part[r], b = r + 1 < F.part.size() ? F.part[r + 1] : F.xy.size() / 2;
							z.start.push_back(uint32_t(z.pts.size()));
							for (size_t k = a; k < b; ++k)
								z.pts.push_back({ F.xy[k * 2] * to4096, F.xy[k * 2 + 1] * to4096 });
						}
						z.start.push_back(uint32_t(z.pts.size()));
						if (z.start[1] - z.start[0] < 3)
							continue;
						z.x0 = z.y0 = 1e30; z.x1 = z.y1 = -1e30;
						for (uint32_t k = z.start[0]; k < z.start[1]; ++k)
						{
							z.x0 = std::min(z.x0, z.pts[k].x); z.x1 = std::max(z.x1, z.pts[k].x);
							z.y0 = std::min(z.y0, z.pts[k].y); z.y1 = std::max(z.y1, z.pts[k].y);
						}
						z.area = std::fabs(detail::ring_area(z.pts, z.start[0], z.start[1]));
						zones.push_back(std::move(z));
					}
				}
			else if (L.name == "poi")
				for (size_t f = 0; f < L.features.size(); ++f)
				{
					const VtFeature &F = L.features[f];
					if (F.type != 0 || F.xy.size() < 2)
						continue;
					const uint8_t use = use_of_poi(L.text(f, "class"));
					if (use != buse::unknown)
						pois.push_back({ F.xy[0] * to4096, F.xy[1] * to4096, use });
				}
		}
		// inside a polygon of rings (even-odd: holes are out)
		const auto inside = [](const std::vector<P2> &pts, const std::vector<uint32_t> &start, size_t rings, double x, double y) {
			bool in = false;
			for (size_t r = 0; r + 1 < start.size() && r < rings; ++r)
				for (uint32_t i = start[r], j = start[r + 1] - 1; i < start[r + 1]; j = i++)
				{
					const P2 &a = pts[i], &b = pts[j];
					if ((a.y > y) != (b.y > y) && x < (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x)
						in = !in;
				}
			return in;
		};
		// the places of interest by cells of 64 units
		std::unordered_map<uint32_t, std::vector<uint32_t>> cell;
		const auto cell_of = [](double x, double y) { return (uint32_t(std::clamp(int(std::floor(x / 64.0)) + 8, 0, 79)) << 8) | uint32_t(std::clamp(int(std::floor(y / 64.0)) + 8, 0, 79)); };
		for (uint32_t i = 0; i < pois.size(); ++i)
			cell[cell_of(pois[i].x, pois[i].y)].push_back(i);
		// the zones by cells of 256 units, each in every cell its box touches (what lies beyond the
		// tile's data in the outermost ones): a building looks only at those of the cell its middle is
		// in, not at every zone of the tile
		constexpr int kZoneCells = 20;
		const auto zone_cell = [](double v) { return std::clamp(int(std::floor(v / 256.0)) + 2, 0, kZoneCells - 1); };
		std::vector<std::vector<uint32_t>> zone_grid(size_t(kZoneCells) * size_t(kZoneCells));
		for (uint32_t i = 0; i < zones.size(); ++i)
			for (int gy = zone_cell(zones[i].y0); gy <= zone_cell(zones[i].y1); ++gy)
				for (int gx = zone_cell(zones[i].x0); gx <= zone_cell(zones[i].x1); ++gx)
					zone_grid[size_t(gy) * kZoneCells + size_t(gx)].push_back(i);
		for (PolyRec &P : polys)
		{
			if (P.straddles || (zones.empty() && pois.empty()))
				continue;
			// the outline's middle (its area's centroid)
			double cx = 0, cy = 0, a2 = 0;
			for (uint32_t i = P.start[0], j = P.start[1] - 1; i < P.start[1]; j = i++)
			{
				const double c = P.pts[j].x * P.pts[i].y - P.pts[i].x * P.pts[j].y;
				cx += (P.pts[j].x + P.pts[i].x) * c; cy += (P.pts[j].y + P.pts[i].y) * c; a2 += c;
			}
			if (std::fabs(a2) < 1e-9)
				continue;
			cx /= 3.0 * a2; cy /= 3.0 * a2;
			uint8_t use = buse::unknown;
			double zone_area = 1e30;
			for (const uint32_t zi : zone_grid[size_t(zone_cell(cy)) * kZoneCells + size_t(zone_cell(cx))])
			{
				const Zone &z = zones[zi];
				if (cx >= z.x0 && cx <= z.x1 && cy >= z.y0 && cy <= z.y1 && z.area < zone_area && inside(z.pts, z.start, z.start.size() - 1, cx, cy))
				{
					use = z.use;
					zone_area = z.area;
				}
			}
			int votes[6] = {};
			for (int gx = int(std::floor(P.x0 / 64.0)); gx <= int(std::floor(P.x1 / 64.0)); ++gx)
				for (int gy = int(std::floor(P.y0 / 64.0)); gy <= int(std::floor(P.y1 / 64.0)); ++gy)
				{
					const auto it = cell.find(cell_of(gx * 64.0 + 1.0, gy * 64.0 + 1.0));
					if (it == cell.end())
						continue;
					for (uint32_t k : it->second)
					{
						const Poi &q = pois[k];
						if (q.x >= P.x0 && q.x <= P.x1 && q.y >= P.y0 && q.y <= P.y1 && inside(P.pts, P.start, 1, q.x, q.y))
							++votes[q.use];
					}
				}
			if (votes[buse::office] + votes[buse::shops] + votes[buse::institution] > 0)
			{
				if (votes[buse::institution] >= std::max(votes[buse::office], votes[buse::shops]))
					use = buse::institution;
				else if (votes[buse::office] >= votes[buse::shops])
					use = buse::office;
				else
					use = buse::shops;
			}
			P.use = use;
		}
	}
	// the same outline twice (the data has some): the taller one
	{
		std::unordered_map<uint64_t, uint32_t> seen;
		for (uint32_t i = 0; i < polys.size(); ++i)
		{
			PolyRec &P = polys[i];
			if (!P.kept)
				continue;
			std::vector<std::pair<int64_t, int64_t>> c;
			for (uint32_t k = P.start[0]; k < P.start[1]; ++k)
				c.push_back({ std::llround(P.pts[k].x * 4.0), std::llround(P.pts[k].y * 4.0) });
			std::sort(c.begin(), c.end());
			uint64_t key = 1469598103934665603ull ^ uint64_t(std::llround(P.base * 10.0));
			for (const auto &q : c)
				key = (key ^ uint64_t(q.first) * 0x9E3779B97F4A7C15ull ^ uint64_t(q.second) * 0xC2B2AE3D27D4EB4Full) * 1099511628211ull;
			const auto it = seen.find(key);
			if (it == seen.end())
				seen[key] = i;
			else
			{
				PolyRec &Q = polys[it->second];
				if (P.h > Q.h)
				{
					Q.kept = false;
					it->second = i;
				}
				else
					P.kept = false;
			}
		}
	}
	// A part that stands in another outline (its middle inside it) is of that building: it takes
	// the building's look.
	std::vector<uint32_t> parent(polys.size());
	for (uint32_t i = 0; i < polys.size(); ++i)
		parent[i] = i;
	{
		std::unordered_map<uint64_t, std::vector<uint32_t>> grid; // 256-unit cells
		const auto cell = [](int64_t cx, int64_t cy) { return (uint64_t(uint32_t(cx)) << 32) | uint32_t(cy); };
		for (uint32_t i = 0; i < polys.size(); ++i)
		{
			const PolyRec &P = polys[i];
			if (!P.kept)
				continue;
			for (int64_t cy = int64_t(std::floor(P.y0 / 256.0)); cy <= int64_t(std::floor(P.y1 / 256.0)); ++cy)
				for (int64_t cx = int64_t(std::floor(P.x0 / 256.0)); cx <= int64_t(std::floor(P.x1 / 256.0)); ++cx)
					grid[cell(cx, cy)].push_back(i);
		}
		for (uint32_t i = 0; i < polys.size(); ++i)
		{
			const PolyRec &P = polys[i];
			if (!P.kept)
				continue;
			const P2 m{ (P.x0 + P.x1) * 0.5, (P.y0 + P.y1) * 0.5 };
			const auto it = grid.find(cell(int64_t(std::floor(m.x / 256.0)), int64_t(std::floor(m.y / 256.0))));
			if (it == grid.end())
				continue;
			uint32_t best = i;
			double best_area = P.area;
			for (uint32_t j : it->second)
			{
				const PolyRec &Q = polys[j];
				if (j == i || Q.area <= best_area || m.x < Q.x0 || m.x > Q.x1 || m.y < Q.y0 || m.y > Q.y1)
					continue;
				if (detail::inside(Q.pts, Q.start, m))
				{
					best = j;
					best_area = Q.area;
				}
			}
			parent[i] = best;
		}
		for (uint32_t i = 0; i < polys.size(); ++i)
		{
			uint32_t r = i;
			for (int guard = 0; guard < 16 && parent[r] != r; ++guard)
				r = parent[r];
			polys[i].group = r;
		}
		for (PolyRec &P : polys)
			if (P.kept)
				polys[P.group].group_h = std::max(polys[P.group].group_h, P.h);
		for (uint32_t i = 0; i < polys.size(); ++i)
			if (polys[i].kept && polys[i].group != i)
			{
				++polys[polys[i].group].group_size;
				polys[i].group_size = 2;
			}
	}
	// ---- the player's railway: what it takes of the buildings (railcut.h)
	// A tower standing over the track on the ground is lifted onto a deck over it, all of it, and
	// stands on columns clear of the track; every other part loses what the railway needs at the
	// heights it spans, and is put up again from what is left (walls along its new edges); a part
	// with nothing left goes. Done once per building, here, and the same by both tiles that hold a
	// building on their edge (the railway is laid out in the world, not in the tile).
	if (rails != nullptr)
	{
		out.rail_cut = true;
		const RailCuts cuts = rail_cuts_for_tile(*rails, tile_x, tile_y, metres_per_unit);
		out.rail_pieces = uint32_t(cuts.pieces.size());
		if (cuts.any())
		{
			const auto as_cut = [](const PolyRec &P) {
				CutPoly c;
				for (size_t r = 0; r + 1 < P.start.size(); ++r)
				{
					CutRing ring;
					for (uint32_t k = P.start[r]; k < P.start[r + 1]; ++k)
					{
						ring.xy.push_back(P.pts[k].x);
						ring.xy.push_back(P.pts[k].y);
					}
					c.push_back(std::move(ring));
				}
				return c;
			};
			// an outline from what a cut left, on the grid the mesh is stored in (quarter units): points
			// that fall on the same place of it are one (else a wall of no length, and a hole there)
			const auto set_outline = [&](PolyRec &P, const CutPoly &c) {
				P.pts.clear();
				P.start.clear();
				const auto same = [](const P2 &a, const P2 &b) { return std::llround(a.x * 4.0) == std::llround(b.x * 4.0) && std::llround(a.y * 4.0) == std::llround(b.y * 4.0); };
				for (const CutRing &ring : c)
				{
					const uint32_t first = uint32_t(P.pts.size());
					for (size_t i = 0; i + 1 < ring.xy.size(); i += 2)
					{
						const P2 q{ std::round(ring.xy[i] * 4.0) / 4.0, std::round(ring.xy[i + 1] * 4.0) / 4.0 };
						if (P.pts.size() > first && same(P.pts.back(), q))
							continue;
						P.pts.push_back(q);
					}
					while (P.pts.size() - first >= 2 && same(P.pts.back(), P.pts[first]))
						P.pts.pop_back();
					if (P.pts.size() - first < 3)
					{
						P.pts.resize(first);
						if (first == 0)
							break; // no outer ring left
						continue;
					}
					P.start.push_back(first);
				}
				P.start.push_back(uint32_t(P.pts.size()));
				if (P.start.size() < 2)
				{
					P.kept = false;
					return;
				}
				P.area = std::fabs(detail::ring_area(P.pts, P.start[0], P.start[1]));
				P.x0 = 1e30; P.x1 = -1e30; P.y0 = 1e30; P.y1 = -1e30;
				for (uint32_t k = P.start[0]; k < P.start[1]; ++k)
				{
					P.x0 = std::min(P.x0, P.pts[k].x); P.x1 = std::max(P.x1, P.pts[k].x);
					P.y0 = std::min(P.y0, P.pts[k].y); P.y1 = std::max(P.y1, P.pts[k].y);
				}
				P.corners = P.start[1] - P.start[0];
				P.area_m2 = P.area * metres_per_unit * metres_per_unit;
				const detail::Obb ob = detail::oriented_box(P.pts, P.start[0], P.start[1]);
				P.rect = ob.e1 * ob.e2 > 1e-9 ? P.area / (4.0 * ob.e1 * ob.e2) : 0.0;
				P.cut = true;
				P.group_size = std::max(P.group_size, 2u); // (a cut outline gets no pitched roof)
			};
			// whether any of the railway is near a polygon at all (most buildings: far from any track)
			const auto near_cuts = [&](const PolyRec &P) { return rail_cut_near(cuts, P.x0, P.y0, P.x1, P.y1, -1e9, 1e9); };
			const size_t n0 = polys.size();
			for (uint32_t i = 0; i < n0 && rails->lift_towers; ++i)
			{
				if (!polys[i].kept || polys[i].group != i || !near_cuts(polys[i]))
					continue;
				const double gh = std::max(polys[i].h, polys[i].group_h);
				if (gh < 20.0)
					continue;
				const CutPoly root = as_cut(polys[i]);
				if (rail_ground_share(cuts, root) < 0.25)
					continue;
				// only where it can stand: columns between the tracks, one for every 150 m2 of its
				// footprint at least (a deck that would span the yard on a few columns, or on none,
				// is not built; the building is cut back like the rest)
				const double m2u = 1.0 / std::max(metres_per_unit, 1e-6);
				const auto at = rail_cut_columns(cuts, root, 9.0 * m2u, 1.6 * m2u, 64);
				if (at.size() < 4 || double(at.size()) * 150.0 < polys[i].area_m2)
				{
					++out.rail_not_lifted;
					continue;
				}
				for (uint32_t j = 0; j < n0; ++j)
				{
					PolyRec &Q = polys[j];
					if (!Q.kept || Q.group != i)
						continue;
					if (Q.h <= kAirRights + 0.5)
					{
						Q.kept = false;
						continue;
					}
					if (Q.base < kAirRights)
					{
						Q.base = kAirRights;
						Q.lifted = true;
					}
				}
				++out.rail_lifted;
				// the deck stands on those columns
				const uint8_t rnd = polys[i].rnd;
				const uint32_t seed = polys[i].seed;
				const bool straddles = polys[i].straddles;
				for (const auto &c : at)
				{
					PolyRec C;
					const double hw = 0.45 * m2u;
					C.pts = { { c.first - hw, c.second - hw }, { c.first + hw, c.second - hw }, { c.first + hw, c.second + hw }, { c.first - hw, c.second + hw } };
					C.start = { 0, 4 };
					C.h = kAirRights; C.base = 0;
					C.area = 4.0 * hw * hw; C.area_m2 = C.area * metres_per_unit * metres_per_unit; C.rect = 1.0; C.corners = 4;
					C.x0 = c.first - hw; C.x1 = c.first + hw; C.y0 = c.second - hw; C.y1 = c.second + hw;
					C.rnd = rnd; C.seed = seed ^ uint32_t(polys.size()) * 2654435761u; C.straddles = straddles;
					C.group = uint32_t(polys.size()); C.column = true;
					polys.push_back(std::move(C));
					++out.rail_columns;
				}
			}
			// every part, less what the railway needs at the heights it spans
			const size_t n1 = polys.size();
			const double least = 6.0 / std::max(metres_per_unit * metres_per_unit, 1e-9); // 6 m2, in units
			for (uint32_t i = 0; i < n1; ++i)
			{
				if (!polys[i].kept || polys[i].column || !near_cuts(polys[i]))
					continue;
				std::vector<CutPoly> left;
				double share = 0;
				if (rail_cut_outline(cuts, as_cut(polys[i]), polys[i].base, polys[i].h, left, share, 0.3 / std::max(metres_per_unit * metres_per_unit, 1e-9)) == 0)
					continue;
				++out.rail_cut_parts;
				// the pieces big enough to stand (and not mere strips, under 2 m thick), largest first;
				// a part the railway takes most of goes whole (a shed over a yard is not left as fins
				// between its tracks)
				std::vector<std::pair<double, size_t>> order;
				const double thin = 2.0 / std::max(metres_per_unit, 1e-9);
				// How much of a piece's outline the railway made (not on the building's own): a piece
				// cut on most of its sides is what is left between tracks (a station hall the player's
				// yard runs through, a wedge in a throat), not a building; but for a large one.
				const double own_tol = 0.5 / std::max(metres_per_unit, 1e-9), fin_most = 4000.0 / std::max(metres_per_unit * metres_per_unit, 1e-9);
				const auto railway_made = [&](const Clipper2Lib::PathD &piece) {
					const PolyRec &W = polys[i];
					double made = 0, all = 0;
					for (size_t e = 0; e < piece.size(); ++e)
					{
						const Clipper2Lib::PointD &a = piece[e], &b = piece[(e + 1) % piece.size()];
						const double len = std::hypot(b.x - a.x, b.y - a.y);
						const double mx = (a.x + b.x) * 0.5, my = (a.y + b.y) * 0.5;
						double nearest = 1e30;
						for (size_t r = 0; r + 1 < W.start.size(); ++r)
							for (uint32_t k = W.start[r]; k < W.start[r + 1]; ++k)
							{
								const P2 &p0 = W.pts[k], &p1 = W.pts[k + 1 < W.start[r + 1] ? k + 1 : W.start[r]];
								const double dx = p1.x - p0.x, dy = p1.y - p0.y, l2 = dx * dx + dy * dy;
								const double t = l2 > 0 ? std::clamp(((mx - p0.x) * dx + (my - p0.y) * dy) / l2, 0.0, 1.0) : 0.0;
								nearest = std::min(nearest, std::hypot(p0.x + dx * t - mx, p0.y + dy * t - my));
							}
						made += nearest > own_tol ? len : 0.0;
						all += len;
					}
					return all > 0 ? made / all : 0.0;
				};
				for (size_t k = 0; k < left.size() && share <= 0.6; ++k)
				{
					const Clipper2Lib::PathsD p = rail_cut_paths(left[k]);
					const double a = p.empty() ? 0.0 : std::fabs(Clipper2Lib::Area(p[0]));
					const double perimeter = p.empty() ? 0.0 : Clipper2Lib::Length(p[0], true);
					if (a >= least && perimeter > 0 && 2.0 * a / perimeter >= thin)
					{
						if (a < fin_most && railway_made(p[0]) > 0.5)
						{
							++out.rail_fins;
							continue;
						}
						order.push_back({ a, k });
					}
				}
				std::sort(order.rbegin(), order.rend());
				if (order.empty())
				{
					polys[i].kept = false;
					++out.rail_removed;
					continue;
				}
				const PolyRec whole = polys[i];
				set_outline(polys[i], left[order[0].second]);
				for (size_t k = 1; k < order.size(); ++k)
				{
					PolyRec piece = whole;
					set_outline(piece, left[order[k].second]);
					if (piece.kept)
						polys.push_back(std::move(piece));
				}
			}
		}
	}
	// walls two buildings share: the same two corners, either way round
	const auto edge_key = [](const P2 &a, const P2 &b) {
		int64_t ax = std::llround(a.x * 4.0), ay = std::llround(a.y * 4.0), bx = std::llround(b.x * 4.0), by = std::llround(b.y * 4.0);
		if (ax > bx || (ax == bx && ay > by)) { std::swap(ax, bx); std::swap(ay, by); }
		return (uint64_t(uint16_t(ax)) << 48) | (uint64_t(uint16_t(ay)) << 32) | (uint64_t(uint16_t(bx)) << 16) | uint64_t(uint16_t(by));
	};
	// Which side of a shared edge a building stands on (its outside faces the other way), told the
	// same way for every owner: against the edge's direction from its lower corner to its higher.
	// Two that share an edge from opposite sides stand side by side (the wall between them is
	// inside); two on the same side overlap there (one stacked on, or standing in, the other),
	// and the wall is outside for both.
	const auto edge_side = [](const P2 &q0, const P2 &q1, bool solid_left) {
		const int64_t ax = std::llround(q0.x * 4.0), ay = std::llround(q0.y * 4.0), bx = std::llround(q1.x * 4.0), by = std::llround(q1.y * 4.0);
		const bool swapped = ax > bx || (ax == bx && ay > by);
		const double cx = swapped ? q0.x - q1.x : q1.x - q0.x, cy = swapped ? q0.y - q1.y : q1.y - q0.y;
		const double dx = q1.x - q0.x, dy = q1.y - q0.y;
		const double ox = solid_left ? dy : -dy, oy = solid_left ? -dx : dx; // outward
		return ox * cy - oy * cx > 0.0;                                      // (cy, -cx): the canonical right
	};
	struct Owner { uint32_t poly; bool side; };
	std::unordered_map<uint64_t, std::vector<Owner>> edge_owners;
	for (uint32_t i = 0; i < polys.size(); ++i)
	{
		const PolyRec &P = polys[i];
		if (!P.kept)
			continue;
		for (size_t r = 0; r + 1 < P.start.size(); ++r)
		{
			const bool solid_left = (r == 0) == (detail::ring_area(P.pts, P.start[r], P.start[r + 1]) > 0);
			for (uint32_t k = P.start[r]; k < P.start[r + 1]; ++k)
			{
				const P2 &q0 = P.pts[k], &q1 = P.pts[k + 1 < P.start[r + 1] ? k + 1 : P.start[r]];
				edge_owners[edge_key(q0, q1)].push_back({ i, edge_side(q0, q1, solid_left) });
			}
		}
	}
	for (const auto &kv : edge_owners)
		if (kv.second.size() > 1)
			for (const Owner &o : kv.second)
				polys[o.poly].shares = true;

	// ---- then each building
	for (uint32_t pi = 0; pi < polys.size(); ++pi)
	{
		const PolyRec &P = polys[pi];
		if (!P.kept)
			continue;
		const std::vector<P2> &pts = P.pts;
		const std::vector<uint32_t> &start = P.start;
		const double h = P.h, base = P.base, area = P.area;
		const uint8_t rnd = polys[P.group].rnd;
		// The anchor: the middle of the building's box (a piece cut at the edge: kept inside the
		// tile). Every part of a building has the building's anchor and box, so all of them stand
		// on one floor (each worked out its own, and a part stacked on another stood a step off it).
		const PolyRec &R = polys[P.group];
		double cx = (R.x0 + R.x1) * 0.5, cy = (R.y0 + R.y1) * 0.5;
		if (P.clipped || R.clipped)
		{
			cx = std::min(4096.0, std::max(0.0, cx));
			cy = std::min(4096.0, std::max(0.0, cy));
		}
		{
			Block blk{ h, base, uint32_t(verts.size()), uint32_t(idx.size()), 0 };
			const int16_t ax = q16(cx), ay = q16(cy);
			uint8_t bex = 0, bey = 0, bang = 0;
			building_axes(R.pts, R.start[0], R.start[1], cx, cy, bex, bey, bang);
				// its own axes, as numbers: direction, the middle of its box along them, half sizes
				const detail::Obb ob = detail::oriented_box(pts, start[0], start[1]);
				const double area_m2 = area * metres_per_unit * metres_per_unit;
				const double rect = ob.e1 * ob.e2 > 1e-9 ? area / (4.0 * ob.e1 * ob.e2) : 0.0;
				const uint32_t corners = start[1] - start[0];
				// The look comes from the building the piece belongs to (the outline a part stands in);
				// a piece cut off at the tile's edge has no true size or shape here, and gets a style
				// that does not need them (its other half, in the next tile, gets the same).
				const PolyRec &G = polys[P.group];
				// (by the height of its tallest part: a tower standing in a low podium of a warehouse's size
				// had taken the warehouse's ribbed walls with one strip of windows, all the way up)
				const double gh = std::max(G.h, G.group_h);
				const uint8_t style = P.column ? bstyle::pillar : (G.straddles ? clipped_style(gh, G.rnd) : building_style(gh, G.area_m2, G.rect, G.corners, G.rnd, G.use));
				// a pitched roof only on a house that stands on its own
				const bool pitched = style == bstyle::house && !P.straddles && !P.shares && P.group == pi && P.group_size == 1 &&
					rect > 0.78 && corners <= 10 && start.size() == 2 && base <= 0.01;
				// flat roofs have a parapet: the outer walls rise a little above the roof
				const double parapet = (pitched || P.column) ? 0.0 : (style == bstyle::glass ? 1.4 : (style == bstyle::industrial ? 0.6 : 0.9));
				const uint16_t roof_dm = uint16_t(std::min(65535.0, h * 10.0));
				// A tower, as a whole: what is decided over the player's track (lifted onto a deck, or left
				// out) is decided for all of its parts alike. (Each part by its own height, a low podium was
				// left out and the tower part standing on it stayed, floating.)
				const uint8_t tall = gh >= 20.0 ? 8 : 0;
				const auto V = [&](double x, double y, double zh, uint16_t u, int8_t nx, int8_t ny, uint8_t kind, uint8_t part) {
					verts.push_back({ q16(x), q16(y), ax, ay, uint16_t(std::min(65535.0, std::max(0.0, zh) * 10.0)), u, nx, ny, uint8_t(kind | tall), rnd, bex, bey, bang, part, roof_dm, style, 0 });
				};
				// roof
				if (!pitched)
				{
					std::vector<P2> roof_pts = pts;
					std::vector<uint32_t> roof_start = start;
					if (pts.size() > 1200) // a huge outline: roof over the outer ring only, thinned out
					{
						roof_pts.clear();
						const size_t step = (start[1] - start[0]) / 600 + 1;
						for (uint32_t k = start[0]; k < start[1]; k += uint32_t(step))
							roof_pts.push_back(pts[k]);
						roof_start = { 0, uint32_t(roof_pts.size()) };
					}
					triangulate(roof_pts, roof_start, tris);
					const uint32_t roof0 = uint32_t(verts.size());
					for (const P2 &q : roof_pts)
						V(q.x, q.y, h, 0, 0, 0, 1, bpart::roof);
					for (uint32_t t : tris)
						idx.push_back(roof0 + t);
					// A tower's underside: the roof's shape again, facing down, under a tower lifted onto a
					// deck over the player's track: here when the tile was read with the railway in hand;
					// otherwise in the ground, raised by the shader when it finds the track under it.
					const bool deck = P.lifted && std::fabs(base - kAirRights) < 0.01;
					if (deck || (!out.rail_cut && tall && base <= 0.01))
					{
						const uint32_t under0 = uint32_t(verts.size());
						for (const P2 &q : roof_pts)
							V(q.x, q.y, deck ? base : 0.0, 0, 0, 0, 1, bpart::underside);
						for (size_t t = 0; t + 2 < tris.size(); t += 3)
							idx.insert(idx.end(), { under0 + tris[t], under0 + tris[t + 2], under0 + tris[t + 1] });
					}
				}
				// Walls. A wall another building shares (the same two corners) is only drawn where it
				// stands clear of that building: above its roof (with this one's parapet, if this one is
				// the taller), or below its base. Two that are as tall draw nothing there, and their
				// roofs meet flush. (Drawn whole, the two coplanar walls and parapets fought over every
				// pixel, in two different materials.)
				for (size_t r = 0; r + 1 < start.size(); ++r)
				{
					const uint32_t a = start[r], b = start[r + 1];
					if (b - a < 3)
						continue;
					// with the solid on the left of each edge, the outside is on the right
					const double ra = detail::ring_area(pts, a, b);
					const bool solid_left = (r == 0) == (ra > 0);
					// The parapet is a wall of its own (not just the outer wall drawn on above the roof):
					// an inner face, set in by its thickness, and a coping on top. The ring's corners set
					// in, mitred: each corner moved in along both its edges' normals.
					std::vector<P2> inset;
					if (parapet > 0.0)
					{
						const double t = 0.25 / std::max(metres_per_unit, 1e-6); // 25 cm
						const uint32_t m = b - a;
						std::vector<P2> out_n(m, P2{ 0.0, 0.0 });
						for (uint32_t k = 0; k < m; ++k)
						{
							const P2 &e0 = pts[a + k], &e1 = pts[a + (k + 1) % m];
							const double ex = e1.x - e0.x, ey = e1.y - e0.y, el = std::sqrt(ex * ex + ey * ey);
							if (el > 1e-6)
								out_n[k] = solid_left ? P2{ ey / el, -ex / el } : P2{ -ey / el, ex / el };
						}
						inset.resize(m);
						for (uint32_t k = 0; k < m; ++k)
						{
							P2 o1 = out_n[(k + m - 1) % m], o2 = out_n[k];
							if (o1.x == 0.0 && o1.y == 0.0)
								o1 = o2;
							if (o2.x == 0.0 && o2.y == 0.0)
								o2 = o1;
							const double c = 1.0 + o1.x * o2.x + o1.y * o2.y;
							const double f = t / std::max(c, 0.25); // (a sharp corner: not set in further than twice and a half)
							inset[k] = { pts[a + k].x - (o1.x + o2.x) * f, pts[a + k].y - (o1.y + o2.y) * f };
						}
					}
					double along = 0;
					for (uint32_t k = a; k < b; ++k)
					{
						const P2 &q0 = pts[k], &q1 = pts[k + 1 < b ? k + 1 : a];
						const double dx = q1.x - q0.x, dy = q1.y - q0.y, len = std::sqrt(dx * dx + dy * dy);
						if (len < 1e-6)
							continue;
						const double u0 = along;
						along += len;
						// edges made by cutting the building at the tile's buffer are not walls
						if (P.clipped && ((q0.x <= clip_lo && q1.x <= clip_lo) || (q0.y <= clip_lo && q1.y <= clip_lo) || (q0.x >= clip_hi && q1.x >= clip_hi) || (q0.y >= clip_hi && q1.y >= clip_hi)))
							continue;
						if ((q0.x < 0 && q1.x < 0) || (q0.y < 0 && q1.y < 0) || (q0.x > 4096 && q1.x > 4096) || (q0.y > 4096 && q1.y > 4096))
							continue;
						// What of this wall is drawn. Against a building beside it (sharing the edge from the
						// other side) only where it stands clear of that building: above its roof (with this
						// one's parapet if this one is the taller), or below its base; two as tall draw nothing
						// there and their roofs meet flush. Where two overlap at the edge (both on the same side
						// of it: a tower standing in its podium, a part stacked on another) the wall is outside
						// for both, and is drawn once: by the taller over its whole height, by the other only
						// where the taller does not reach. (Each had taken the other for a neighbour and left
						// the wall to it, and a whole face of the building was missing.)
						std::vector<std::pair<double, double>> spans;
						std::vector<std::pair<std::pair<double, double>, double>> shared_spans; // heights a building beside covers, and its height
						{
							const auto it = edge_owners.find(edge_key(q0, q1));
							const bool my_side = edge_side(q0, q1, solid_left);
							if (edges_out)
								edges_out->push_back({ edge_key(q0, q1), my_side, float(base), float(h) });
							double beside_hi = -1e30;
							std::vector<std::pair<double, double>> cut; // heights taken by others
							if (it != edge_owners.end())
								for (const Owner &o : it->second)
								{
									if (o.poly == pi || !polys[o.poly].kept)
										continue;
									const PolyRec &Q = polys[o.poly];
									if (o.side != my_side)
									{
										beside_hi = std::max(beside_hi, Q.h);
										cut.push_back({ Q.base, Q.h });
										// Seen from afar a lower building is left out (only the taller ones are drawn,
										// TileMesh::idx_mid, idx_tall): this one's wall then stands open there. It is
										// drawn again where that building was, while that building is not drawn.
										if (Q.h < h - 0.01)
											shared_spans.push_back({ { std::max(base, Q.base), std::min(h, Q.h) }, Q.h });
									}
									else if (Q.h > h + 0.01 || (std::fabs(Q.h - h) <= 0.01 && o.poly < pi))
										cut.push_back({ Q.base, Q.h + 1.5 }); // the taller draws it, its parapet too
								}
							const double own_top = h > beside_hi + 0.01 ? h + parapet : h; // no parapet along a neighbour as tall
							spans.push_back({ base, own_top });
							for (const auto &c : cut)
							{
								std::vector<std::pair<double, double>> left;
								for (const auto &sp : spans)
								{
									if (c.second <= sp.first + 0.01 || c.first >= sp.second - 0.01)
									{
										left.push_back(sp);
										continue;
									}
									if (c.first > sp.first + 0.01)
										left.push_back({ sp.first, c.first });
									if (c.second < sp.second - 0.01)
										left.push_back({ c.second, sp.second });
								}
								spans.swap(left);
							}
						}
						double nx = dy / len, ny = -dx / len;
						if (!solid_left)
						{
							nx = -nx;
							ny = -ny;
						}
						const int8_t qx = int8_t(std::lround(nx * 127)), qy = int8_t(std::lround(ny * 127));
						const uint16_t ua = uint16_t(uint32_t(std::lround(u0 * 4)) & 0xffff), ub = uint16_t(uint32_t(std::lround(along * 4)) & 0xffff);
						for (const auto &ss : shared_spans)
						{
							if (ss.first.second - ss.first.first < 0.05)
								continue;
							const uint16_t lo = uint16_t(std::min(65535.0, ss.first.first * 10.0)), hi = uint16_t(std::min(65535.0, ss.first.second * 10.0));
							const uint8_t hn = uint8_t(std::min(255.0, std::floor(ss.second)));
							const uint8_t foot_kind = uint8_t((ss.first.first <= 0.01 ? 2 : 0) | 4);
							const uint32_t v0 = uint32_t(verts.size());
							verts.push_back({ q16(q0.x), q16(q0.y), ax, ay, lo, ua, qx, qy, uint8_t(foot_kind | tall), rnd, bex, bey, bang, bpart::wall, roof_dm, style, hn });
							verts.push_back({ q16(q1.x), q16(q1.y), ax, ay, lo, ub, qx, qy, uint8_t(foot_kind | tall), rnd, bex, bey, bang, bpart::wall, roof_dm, style, hn });
							verts.push_back({ q16(q0.x), q16(q0.y), ax, ay, hi, ua, qx, qy, uint8_t(4 | tall), rnd, bex, bey, bang, bpart::wall, roof_dm, style, hn });
							verts.push_back({ q16(q1.x), q16(q1.y), ax, ay, hi, ub, qx, qy, uint8_t(4 | tall), rnd, bex, bey, bang, bpart::wall, roof_dm, style, hn });
							idx.insert(idx.end(), { v0, v0 + 1, v0 + 2, v0 + 2, v0 + 1, v0 + 3 });
						}
						for (const auto &sp : spans)
						{
							if (sp.second - sp.first < 0.05)
								continue;
							const uint16_t lo = uint16_t(std::min(65535.0, sp.first * 10.0)), hi = uint16_t(std::min(65535.0, sp.second * 10.0));
							const uint8_t foot_kind = sp.first <= 0.01 ? 2 : 0; // a wall that stands on the ground reaches into it
							const uint32_t v0 = uint32_t(verts.size());
							verts.push_back({ q16(q0.x), q16(q0.y), ax, ay, lo, ua, qx, qy, uint8_t(foot_kind | tall), rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
							verts.push_back({ q16(q1.x), q16(q1.y), ax, ay, lo, ub, qx, qy, uint8_t(foot_kind | tall), rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
							verts.push_back({ q16(q0.x), q16(q0.y), ax, ay, hi, ua, qx, qy, tall, rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
							verts.push_back({ q16(q1.x), q16(q1.y), ax, ay, hi, ub, qx, qy, tall, rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
							idx.insert(idx.end(), { v0, v0 + 1, v0 + 2, v0 + 2, v0 + 1, v0 + 3 });
							// what of it stands above the roof is the parapet: its inner face, facing the roof,
							// and where it is whole, its coping
							if (!inset.empty() && sp.second > h + 0.05)
							{
								const uint32_t ka = k - a, kb = (k + 1 < b ? k + 1 : a) - a;
								const P2 &i0 = inset[ka], &i1 = inset[kb];
								const uint16_t plo = uint16_t(std::min(65535.0, std::max(sp.first, h) * 10.0));
								const int8_t ix = int8_t(-qx), iy = int8_t(-qy);
								const uint32_t w0 = uint32_t(verts.size());
								verts.push_back({ q16(i0.x), q16(i0.y), ax, ay, plo, ua, ix, iy, tall, rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
								verts.push_back({ q16(i1.x), q16(i1.y), ax, ay, plo, ub, ix, iy, tall, rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
								verts.push_back({ q16(i0.x), q16(i0.y), ax, ay, hi, ua, ix, iy, tall, rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
								verts.push_back({ q16(i1.x), q16(i1.y), ax, ay, hi, ub, ix, iy, tall, rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
								idx.insert(idx.end(), { w0, w0 + 2, w0 + 1, w0 + 1, w0 + 2, w0 + 3 });
								if (sp.second > h + parapet - 0.05)
								{
									// the coping: from the outer face to the inner, at the top (a roof's face, the wall's part)
									const uint32_t c0 = uint32_t(verts.size());
									verts.push_back({ q16(q0.x), q16(q0.y), ax, ay, hi, ua, 0, 0, uint8_t(1 | tall), rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
									verts.push_back({ q16(q1.x), q16(q1.y), ax, ay, hi, ub, 0, 0, uint8_t(1 | tall), rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
									verts.push_back({ q16(i0.x), q16(i0.y), ax, ay, hi, ua, 0, 0, uint8_t(1 | tall), rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
									verts.push_back({ q16(i1.x), q16(i1.y), ax, ay, hi, ub, 0, 0, uint8_t(1 | tall), rnd, bex, bey, bang, bpart::wall, roof_dm, style, 0 });
									idx.insert(idx.end(), { c0, c0 + 1, c0 + 2, c0 + 2, c0 + 1, c0 + 3 });
								}
							}
						}
					}
				}
				const double m2u = 1.0 / std::max(metres_per_unit, 1e-6); // tile units per metre
				// A box standing on the roof: plant, a penthouse. Its sides along the building's axes.
				const auto box = [&](double bx, double by, double hx, double hy, double z0, double z1, uint8_t part) {
					const double ux = ob.ux, uy = ob.uy, vx = -ob.uy, vy = ob.ux;
					const P2 c[4] = { { bx - ux * hx - vx * hy, by - uy * hx - vy * hy }, { bx + ux * hx - vx * hy, by + uy * hx - vy * hy },
						{ bx + ux * hx + vx * hy, by + uy * hx + vy * hy }, { bx - ux * hx + vx * hy, by - uy * hx + vy * hy } };
					// the corners go round the box one way; the outward normal of each side follows
					const double turn = detail::cross2(c[0], c[1], c[2]) > 0 ? 1.0 : -1.0;
					for (int f = 0; f < 4; ++f)
					{
						const P2 &q0 = c[f], &q1 = c[(f + 1) & 3];
						const double dx = q1.x - q0.x, dy = q1.y - q0.y, len = std::sqrt(dx * dx + dy * dy);
						if (len < 1e-9)
							continue;
						const double nx = dy / len * turn, ny = -dx / len * turn;
						const int8_t qx = int8_t(std::lround(nx * 127)), qy = int8_t(std::lround(ny * 127));
						const uint16_t ub = uint16_t(uint32_t(std::lround(len * 4)) & 0xffff);
						const uint32_t v0 = uint32_t(verts.size());
						V(q0.x, q0.y, z0, 0, qx, qy, 0, part); V(q1.x, q1.y, z0, ub, qx, qy, 0, part);
						V(q0.x, q0.y, z1, 0, qx, qy, 0, part); V(q1.x, q1.y, z1, ub, qx, qy, 0, part);
						idx.insert(idx.end(), { v0, v0 + 1, v0 + 2, v0 + 2, v0 + 1, v0 + 3 });
					}
					const uint32_t v0 = uint32_t(verts.size());
					for (int k = 0; k < 4; ++k)
						V(c[k].x, c[k].y, z1, 0, 0, 0, 1, part);
					idx.insert(idx.end(), { v0, v0 + 1, v0 + 2, v0, v0 + 2, v0 + 3 });
				};
				// is a box of these half sizes inside the outline, a margin clear of its edges?
				const auto fits = [&](double bx, double by, double hx, double hy, double margin) {
					const double ux = ob.ux, uy = ob.uy, vx = -ob.uy, vy = ob.ux;
					for (int k = 0; k < 4; ++k)
					{
						const double sx = (k & 1) ? 1.0 : -1.0, sy = (k & 2) ? 1.0 : -1.0;
						const P2 q{ bx + ux * hx * sx + vx * hy * sy, by + uy * hx * sx + vy * hy * sy };
						if (!detail::inside(pts, start, q) || detail::edge_distance(pts, start, q) < margin)
							return false;
					}
					return true;
				};
				uint32_t seed2 = P.seed * 2654435761u ^ uint32_t(pts.size()) * 40503u;
				const auto rand01 = [&]() { seed2 = seed2 * 1664525u + 1013904223u; return double((seed2 >> 8) & 0xffffff) / double(0x1000000); };
				if (pitched)
				{
					// A pitched roof over the house's box: a ridge along its longer side, gables or a hip.
					const bool along_u = ob.e1 >= ob.e2;
					const double lx = along_u ? ob.ux : -ob.uy, ly = along_u ? ob.uy : ob.ux;   // along the ridge
					const double sx = -ly, sy = lx;                                            // across it
					const double el = along_u ? ob.e1 : ob.e2, es = along_u ? ob.e2 : ob.e1;
					const double over = 0.35 * m2u;
					const double rise = es * metres_per_unit * (0.55 + 0.25 * rand01()); // 29 to 38 degrees
					const bool hip = rand01() < 0.45;
					const double L = el + over, S = es + over, ridge_l = hip ? std::max(0.0, L - S) : L;
					const P2 cc{ ob.mx, ob.my };
					const auto at = [&](double a, double b) { return P2{ cc.x + lx * a + sx * b, cc.y + ly * a + sy * b }; };
					const double hr = h + rise;
					// the normal of a slope: across the ridge, tilted up
					const double slope_len = std::sqrt(rise * rise + (S * metres_per_unit) * (S * metres_per_unit));
					const double nh = rise / slope_len; // horizontal part of the normal
					const auto slope = [&](P2 a0, P2 a1, P2 r1, P2 r0, double nxh, double nyh, bool tri) {
						const int8_t qx = int8_t(std::lround(nxh * nh * 127)), qy = int8_t(std::lround(nyh * nh * 127));
						const uint32_t v0 = uint32_t(verts.size());
						V(a0.x, a0.y, h, 0, qx, qy, 0, bpart::pitched); V(a1.x, a1.y, h, 0, qx, qy, 0, bpart::pitched);
						V(r1.x, r1.y, hr, 0, qx, qy, 0, bpart::pitched);
						if (tri)
							idx.insert(idx.end(), { v0, v0 + 1, v0 + 2 });
						else
						{
							V(r0.x, r0.y, hr, 0, qx, qy, 0, bpart::pitched);
							idx.insert(idx.end(), { v0, v0 + 1, v0 + 2, v0, v0 + 2, v0 + 3 });
						}
					};
					slope(at(-L, -S), at(L, -S), at(ridge_l, 0), at(-ridge_l, 0), -sx, -sy, false);
					slope(at(L, S), at(-L, S), at(-ridge_l, 0), at(ridge_l, 0), sx, sy, false);
					if (hip)
					{
						slope(at(L, -S), at(L, S), at(ridge_l, 0), at(ridge_l, 0), lx, ly, true);
						slope(at(-L, S), at(-L, -S), at(-ridge_l, 0), at(-ridge_l, 0), -lx, -ly, true);
					}
					else
						for (int e = -1; e <= 1; e += 2)
						{
							// the gable: the end wall carried up to the ridge
							const double nx = lx * e, ny = ly * e;
							const int8_t qx = int8_t(std::lround(nx * 127)), qy = int8_t(std::lround(ny * 127));
							const uint32_t v0 = uint32_t(verts.size());
							const P2 g0 = at(el * e, -es), g1 = at(el * e, es), g2 = at(el * e, 0);
							V(g0.x, g0.y, h, 0, qx, qy, 0, bpart::gable); V(g1.x, g1.y, h, uint16_t(std::lround(2 * es * 4)), qx, qy, 0, bpart::gable);
							V(g2.x, g2.y, hr, uint16_t(std::lround(es * 4)), qx, qy, 0, bpart::gable);
							idx.insert(idx.end(), { v0, v0 + 1, v0 + 2 });
						}
				}
				else if ((base <= 0.01 || P.lifted) && !P.straddles && !P.column)
				{
					// Plant on a flat roof: units and boxes, more on a big roof, most on a warehouse.
					const double units = style == bstyle::industrial ? area_m2 / 140.0 : area_m2 / 260.0;
					const int want = int(std::min(style == bstyle::industrial ? 28.0 : 14.0, std::floor(units)));
					int placed = 0;
					for (int tries = 0; tries < want * 4 && placed < want; ++tries)
					{
						const double a = (rand01() * 2.0 - 1.0) * ob.e1 * 0.9, b = (rand01() * 2.0 - 1.0) * ob.e2 * 0.9;
						const double bx = ob.mx + ob.ux * a - ob.uy * b, by = ob.my + ob.uy * a + ob.ux * b;
						const double big = style == bstyle::industrial ? 1.6 : 1.0;
						const double hx = (0.8 + 1.4 * rand01()) * big * m2u, hy = (0.6 + 1.0 * rand01()) * big * m2u, bh = 1.0 + 1.8 * rand01();
						if (!fits(bx, by, hx, hy, 1.2 * m2u))
							continue;
						box(bx, by, hx, hy, h, h + bh, bpart::plant);
						++placed;
					}
					// On a taller building, a penthouse of lift and plant rooms over its middle.
					if (h >= 28.0 && area_m2 > 300.0)
					{
						for (double k = 0.55; k >= 0.25; k -= 0.1)
						{
							const double hx = ob.e1 * k * (0.8 + 0.3 * rand01()), hy = ob.e2 * k * (0.8 + 0.3 * rand01());
							if (fits(ob.mx, ob.my, hx, hy, 0.5 * m2u))
							{
								const double ph = (h >= 80.0 ? 6.0 : 4.0) + 2.0 * rand01();
								box(ob.mx, ob.my, hx, hy, h, h + ph, bpart::penthouse);
								// and on a tower, now and then a second, narrower storey of it
								if (h >= 80.0 && rand01() < 0.5 && fits(ob.mx, ob.my, hx * 0.6, hy * 0.6, 0.5 * m2u))
									box(ob.mx, ob.my, hx * 0.6, hy * 0.6, h + ph, h + ph + 3.0 + 3.0 * rand01(), bpart::penthouse);
								break;
							}
						}
					}
				}
				blk.n_idx = uint32_t(idx.size()) - blk.first_idx;
				if (blk.n_idx > 0)
					blocks.push_back(blk);
		}
	}
	// by family, and in each the tallest first, so that drawing a prefix of a family's range draws
	// only the tall ones
	std::stable_sort(blocks.begin(), blocks.end(), [](const Block &a, const Block &b) { return a.h > b.h; });
	out.verts = std::move(verts);
	out.idx.reserve(idx.size());
	out.idx_tall = out.idx_mid = 0;
	for (uint8_t f = 0; f < bfam::count; ++f)
	{
		const uint32_t first = uint32_t(out.idx.size());
		out.fam_first[f] = first;
		for (const Block &b : blocks)
		{
			for (uint32_t t = b.first_idx; t + 2 < b.first_idx + b.n_idx; t += 3)
			{
				const BuildingVertex &v = out.verts[idx[t]];
				if (building_family(v.part, v.style) == f)
					out.idx.insert(out.idx.end(), { idx[t], idx[t + 1], idx[t + 2] });
			}
			const uint32_t n = uint32_t(out.idx.size()) - first;
			if (b.h >= 40.0) out.fam_n[f][2] = n;
			if (b.h >= 15.0) out.fam_n[f][1] = n;
		}
		out.fam_n[f][0] = uint32_t(out.idx.size()) - first;
		out.idx_tall += out.fam_n[f][2];
		out.idx_mid += out.fam_n[f][1];
	}
	out.buildings = uint32_t(blocks.size());

	// street lamps: one every few tens of metres along roads that have any
	for (const VtLayer &L : layers)
	{
		if (L.name != "transportation" || metres_per_unit <= 0)
			continue;
		const double to4096 = 4096.0 / double(L.extent ? L.extent : 4096);
		for (size_t f = 0; f < L.features.size() && out.lamps.size() < 8000; ++f)
		{
			const VtFeature &F = L.features[f];
			if (F.type != 1 && F.type != 4)
				continue;
			const char *cls = L.text(f, "class");
			int kind = -1;
			double spacing = 0;
			if (!strcmp(cls, "motorway") || !strcmp(cls, "trunk")) { kind = 2; spacing = 60; }
			else if (!strcmp(cls, "primary") || !strcmp(cls, "secondary")) { kind = 1; spacing = 42; }
			else if (!strcmp(cls, "tertiary") || !strcmp(cls, "minor") || !strcmp(cls, "busway")) { kind = 0; spacing = 48; }
			if (kind < 0 || !strcmp(L.text(f, "brunnel"), "tunnel"))
				continue;
			// not along a road raised on a deck or a higher layer (its lamps would stand under it),
			// nor one below the others
			const double layer = L.number(f, "layer", 0);
			if (!strcmp(L.text(f, "brunnel"), "bridge") || layer >= 0.5 || layer <= -0.5)
				continue;
			const double step = spacing / metres_per_unit;
			// The lamps stand at the roadside, not on the centre line the map has: on the pavement (where
			// there is none, just off the shoulder), on one side and the other in turn
			int rc = road_class_of(cls);
			if (rc < 0)
				rc = kind == 2 ? rclass::motorway : (kind == 1 ? rclass::primary : rclass::tertiary);
			const RoadClassInfo &ci = road_class(uint8_t(rc));
			const double aside = (road_half(uint8_t(rc), L.number(f, "oneway", 0) != 0) + (ci.pavement > 0 ? ci.pavement * 0.5 : 1.0)) / metres_per_unit;
			int lamp_n = 0;
			for (size_t pr = 0; pr < F.part.size(); ++pr)
			{
				const size_t a = F.part[pr], b = pr + 1 < F.part.size() ? F.part[pr + 1] : F.xy.size() / 2;
				double carry = step * 0.5;
				for (size_t k = a; k + 1 < b; ++k)
				{
					const double x0 = F.xy[k * 2] * to4096, y0 = F.xy[k * 2 + 1] * to4096, x1 = F.xy[k * 2 + 2] * to4096, y1 = F.xy[k * 2 + 3] * to4096;
					const double len = std::sqrt((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0));
					if (len < 1e-6)
						continue;
					double at = carry;
					while (at <= len && out.lamps.size() < 8000)
					{
						const double side = (lamp_n++ & 1) ? 1.0 : -1.0;
						const double x = x0 + (x1 - x0) * at / len - (y1 - y0) / len * aside * side, y = y0 + (y1 - y0) * at / len + (x1 - x0) / len * aside * side;
						if (x >= 0 && y >= 0 && x < 4096 && y < 4096) // each tile lights its own ground only
						{
							const uint32_t s = uint32_t(int32_t(x * 4)) * 2654435761u ^ uint32_t(int32_t(y * 4)) * 40503u;
							out.lamps.push_back({ q16(x), q16(y), uint8_t(kind), uint8_t((s >> 13) & 0xff), 0 });
						}
						at += step;
					}
					carry = at - len;
				}
			}
		}
	}
}
} // namespace n3d
