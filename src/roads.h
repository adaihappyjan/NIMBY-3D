// The roads of the map as things in 3D, and what moves on them. Pure C++ so it can be tested
// offline; the input is a decoded vector tile (tiles.h), the same zoom-14 tiles the buildings
// come from.
//
// - Road surfaces: every road a strip of asphalt as wide as its lanes (real lane widths, so a
//   car fits its lane), with lane markings (the shader paints them), and along town roads a
//   raised pavement with a kerb on each side, broken where another road meets it.
// - Heights: a road the map puts on a higher layer (an elevated expressway, a bridge, a ramp's
//   upper end) stands that many storeys above the ground: a deck on piers where the map calls
//   it a bridge, a ramp between walls where it is on the ground but lifted. Between a raised
//   road and the roads on the ground that it joins, the roads on the ground climb at a ramp's
//   grade; a junction of three or more roads on the ground stays on the ground, and the ramps
//   to it are shortened to fit. Piers are not set down on another road under the deck.
// - Railway crossings: where a road on the ground crosses the player's railway on the ground
//   (the save's track and what the game draws besides), it goes under it: down at 12 % between
//   retaining walls to 6 m below, through a tunnel mouth under the tracks (the railway keeps its
//   ground), and up again. How low the road is at a spot depends only on how far it is from the
//   crossing, so the tiles on either side of a seam agree (a road that runs out of a tile's data
//   is followed on in a straight line to find a crossing in the next tile). (Lifting roads over
//   the tracks raised whole street grids on walls downtown.)
//   A small road (minor, service) over a narrow corridor of tracks crosses them on the level
//   instead (phase three): it rises gently to the tops of the rails, lies on the ballast over the
//   tracks, and has a crossing post on the right of each approach (crossbuck, lamps, gate).
//   Underpasses for every lane and alley had made trenches all along the railway.
// - The road network: the roads split where they meet, so every stretch runs from one junction
//   (or end) to the next. Junctions of bigger roads get traffic lights: a pole on the right of
//   every approach, the approaches in two groups by direction that take turns.
// - Traffic: cars on every lane at a steady flow for the road's class, worked out for any moment
//   from the clock alone (no state): each car enters its stretch at a fixed beat, drives at the
//   road's speed, and if it reaches the stop line while its light is red it waits in the queue
//   (behind the cars that came before it in that red), then drives on when the light changes.
//
// Coordinates are the tile's own (y down), in quarter units, like the buildings.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <queue>
#include <unordered_map>
#include <vector>

#include "clipper2/clipper.h"
#include "polytri.h"
#include "tiles.h"

namespace n3d
{
// A vertex of the road surfaces.
struct RoadVertex
{
	int16_t x, y;          // position, quarter units
	int16_t cx, cy;        // the point of the centre line it stands across from: its height is the road's there
	int16_t ax0, ay0;      // a bridge: the ground at its two ends (otherwise all 0)
	int16_t ax1, ay1;
	uint16_t t;            // a bridge: how far along it, 0..65535
	uint16_t u;            // distance along the road, decimetres (wraps)
	int8_t across;         // -127..127: across the asphalt, edge to edge (beyond: the pavement)
	uint8_t part;          // rpart
	uint8_t cls;           // rclass
	uint8_t end_m;         // metres to the nearer end of the stretch (capped): no markings at junctions
	int16_t lift;          // centimetres above the road's surface (kerbs, parapets) or below (girders, piers)
	uint8_t flags;         // bit 0 bridge (a deck on piers), bit 1 one way, bit 2 stands on the ground (a pier's or wall's foot), bit 3 raised, bit 4 reaches up to the ground (an underpass's wall), its lift above that,
	                       // bit 5 at a level crossing (the land rises to the road there: no walls)
	uint8_t lanes;         // lanes in each direction (or in all, one way)
	int16_t deck;          // centimetres the road's surface stands above the ground here (a ramp, a viaduct; below it: an underpass)
	uint8_t lane_f;        // a lane's width as a share of half the asphalt, / 255
	uint8_t pad;
};
namespace rpart { enum : uint8_t { asphalt = 0, pavement = 1, kerb = 2, girder = 3, parapet = 4, pier = 5, underside = 6, wall = 7, mouth = 8 }; }
namespace rclass { enum : uint8_t { motorway = 0, trunk = 1, primary = 2, secondary = 3, tertiary = 4, minor = 5, service = 6 }; }

// A traffic light's pole: on the right of an approach, facing the traffic that comes. With `pad`
// 1, a level crossing's post instead (build_light_mesh has both; the shader shows the one asked).
struct LightInstance
{
	int16_t x, y;     // quarter units
	int16_t dx, dy;   // the way the traffic drives, * 32767
	uint8_t group;    // which of the junction's two groups the approach is in
	uint8_t phase;    // where the junction's cycle starts, in 256ths of it
	uint8_t reach;    // how far the arm reaches over the road, decimetres / 2
	uint8_t pad;
};

// A stretch of road between junctions, for the traffic.
struct RoadEdge
{
	uint32_t first = 0, count = 0; // its points in RoadNet::pts
	float length = 0;              // metres
	uint8_t cls = 0, lanes = 1;
	int8_t oneway = 0;             // 1 only along, -1 only against, 0 both ways
	bool bridge = false;           // a deck on piers
	bool raised = false;           // the map puts it on a higher layer (or calls it a bridge)
	int16_t ax0 = 0, ay0 = 0, ax1 = 0, ay1 = 0; // a bridge's ends (quarter units)
	float bt0 = 0, bt1 = 1;        // where this stretch lies along its bridge
	int32_t node[2] = { -1, -1 };  // the junctions at its two ends
	float half = 0;                // half the asphalt's width, metres
	float lane_w = 3;              // a lane's width, metres
	float target = 0;              // a raised road: how high its layer stands, metres
	float lift0 = 0, lift1 = 0;    // how high its two ends stand above the ground, metres (below it: negative)
	// where it crosses the railway: from bump_a to bump_b metres along it at bump_h above the ground
	// (negative: under it), the ramps either side at bump_g
	uint8_t n_bump = 0;
	float bump_a[2] = {}, bump_b[2] = {}, bump_h[2] = {}, bump_g[2] = {};
	bool bump_rail[2] = {};        // the bump takes it under the railway (a tunnel mouth at each end), not along a cutting
	bool bump_level[2] = {};       // the bump is a level crossing: up to the rails' tops over the tracks
	float sink = 0;                // a road the map has below the others (layer -1 and lower, not a tunnel): metres down, in a cutting
	bool near_home = true;         // it reaches the tile it was built for (or within some 75 m of it): built, and its cars put on it
	// where it runs on the ground under the railway's own room (the player built the track over it):
	// metres along it, from cov_a to cov_b; no cars there (the bed hides the road, not a car on it)
	uint8_t n_cov = 0;
	float cov_a[4] = {}, cov_b[4] = {};
};
// how much higher than the room the railway needs a road's deck over it stands: its girders' depth
constexpr float kDeckDepth = 1.3f;
struct RoadNode
{
	float x = 0, y = 0;       // quarter units
	bool light = false;
	uint8_t phase = 0;
	float ax = 1, ay = 0;     // the junction's main direction (group 0 is along it)
	float setback = 0;        // metres back from the junction where traffic stops
	float lift = 0;           // metres above the ground
};
struct RoadNet
{
	std::vector<float> pts;   // x, y quarter units
	std::vector<float> dist;  // metres from the stretch's start, per point
	std::vector<RoadEdge> edges;
	std::vector<RoadNode> nodes;
	double metres_per_quarter = 1;
};

struct RoadMesh
{
	std::vector<RoadVertex> verts;
	std::vector<uint32_t> idx;
	std::vector<LightInstance> lights;
	std::shared_ptr<RoadNet> net;
	uint32_t roads = 0, bridges = 0, raised = 0, piers = 0, piers_moved = 0, piers_dropped = 0;
	uint32_t rail_crossings = 0, overpasses = 0, underpasses = 0, level_crossings = 0; // where roads meet the railway, and how they pass it
	uint32_t overpasses_raised = 0;  // bridges raised where they cross the railway, to clear a train and its wires
	uint32_t roads_under_track = 0;  // stretches on the ground with a part under the railway's own room (no cars there)
};

// The player's railway, for the roads to cross it (its track on the ground) and for the buildings
// to make room for it (all of it but tunnels, railcut.h): segments in Web-Mercator metres, by 250 m
// cells. `kind`: 0 track on the ground, 2 a viaduct, 4 a platform with no track of its own; `half`,
// `z0`, `z1`: the room it needs, real metres (half its width, the band of heights above the ground).
struct RailIndex
{
	struct Seg { double x0, y0, x1, y1; uint8_t kind = 0; float half = 2.8f, z0 = -1.0f, z1 = 7.0f; };
	std::vector<Seg> segs;
	std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
	// a tall building over the track lifted onto a deck on columns (setting air_rights); off: its
	// parts are cut back to clear the track like every other building's
	bool lift_towers = false;
	static constexpr double kCell = 250.0;
	static uint64_t cell(int64_t cx, int64_t cy) { return (uint64_t(uint32_t(int32_t(cx))) << 32) | uint32_t(int32_t(cy)); }
	void add(double x0, double y0, double x1, double y1, uint8_t kind = 0, float half = 2.8f, float z0 = -1.0f, float z1 = 7.0f)
	{
		if (!(std::isfinite(x0) && std::isfinite(y0) && std::isfinite(x1) && std::isfinite(y1)))
			return;
		const uint32_t k = uint32_t(segs.size());
		Seg sg;
		sg.x0 = x0; sg.y0 = y0; sg.x1 = x1; sg.y1 = y1; sg.kind = kind; sg.half = half; sg.z0 = z0; sg.z1 = z1;
		segs.push_back(sg);
		const int64_t cx0 = int64_t(std::floor(std::min(x0, x1) / kCell)), cx1 = int64_t(std::floor(std::max(x0, x1) / kCell));
		const int64_t cy0 = int64_t(std::floor(std::min(y0, y1) / kCell)), cy1 = int64_t(std::floor(std::max(y0, y1) / kCell));
		if ((cx1 - cx0 + 1) * (cy1 - cy0 + 1) > 1600)
		{
			// a long piece (an edge of a viaduct some kilometres long): the cells along it, not every
			// cell of its box (it had been entered in none, and cut no building and crossed no road)
			cells_on_segment(x0, y0, x1, y1, kCell, [&](int64_t cx, int64_t cy) { cells[cell(cx, cy)].push_back(k); });
			return;
		}
		for (int64_t cy = cy0; cy <= cy1; ++cy)
			for (int64_t cx = cx0; cx <= cx1; ++cx)
				cells[cell(cx, cy)].push_back(k);
	}
};

// The size of a road of each class, real metres: a lane's width, lanes in each direction of a
// two-way road and in all of a one-way road, a strip beyond the outer lane (parking, a hard
// shoulder) on each side, the pavement's width (0: none), speed (m/s), seconds between cars on
// a lane.
struct RoadClassInfo { float lane_w; uint8_t lanes2, lanes1; float shoulder, pavement, speed, headway; };
inline const RoadClassInfo &road_class(uint8_t c)
{
	static const RoadClassInfo info[7] = {
		{ 3.6f, 3, 3, 1.2f, 0.0f, 27.0f, 3.0f },  // motorway
		{ 3.5f, 2, 2, 0.8f, 0.0f, 22.0f, 4.0f },  // trunk
		{ 3.3f, 2, 2, 0.4f, 3.0f, 14.0f, 5.0f },  // primary
		{ 3.2f, 1, 2, 1.4f, 2.8f, 12.0f, 6.5f },  // secondary
		{ 3.1f, 1, 1, 1.0f, 2.5f, 11.0f, 10.0f }, // tertiary
		{ 2.9f, 1, 1, 0.7f, 2.2f, 8.5f, 24.0f },  // minor
		{ 2.6f, 1, 1, 0.0f, 0.0f, 6.0f, 60.0f },  // service
	};
	return info[c < 7 ? c : 6];
}
// lanes a road of a class has (in each direction, or in all on a one-way road)
inline int road_lanes(uint8_t c, bool oneway) { const RoadClassInfo &ci = road_class(c); return oneway ? ci.lanes1 : ci.lanes2; }
// half the asphalt's width, metres
inline float road_half(uint8_t c, bool oneway)
{
	const RoadClassInfo &ci = road_class(c);
	return oneway ? ci.lanes1 * ci.lane_w * 0.5f + ci.shoulder : ci.lanes2 * ci.lane_w + ci.shoulder;
}

inline int road_class_of(const char *cls)
{
	const auto is = [&](const char *a) { return std::strcmp(cls, a) == 0; };
	if (is("motorway") || is("motorway_link")) return rclass::motorway;
	if (is("trunk") || is("trunk_link")) return rclass::trunk;
	if (is("primary") || is("primary_link")) return rclass::primary;
	if (is("secondary") || is("secondary_link")) return rclass::secondary;
	if (is("tertiary") || is("tertiary_link")) return rclass::tertiary;
	if (is("minor") || is("minor_road")) return rclass::minor;
	if (is("service")) return rclass::service;
	return -1;
}

// How high a road on a layer of the map stands: a deck clears a lorry under it, and each layer
// more clears the deck under it.
inline float layer_lift(int layer) { return layer <= 1 ? 5.5f : 5.5f + 4.5f * float(layer - 1); }
constexpr float kRampGrade = 0.07f; // the steepest a ramp climbs where it has room
// A level crossing: how high the road lies over the tracks (the tops of the rails of a ballast bed,
// tracks.h kRailTop of 2.6 m vertical units, less a centimetre: the rails show in the road), how
// steeply it climbs to there, and the widest corridor of tracks a small road still crosses on the
// level (beyond it: under it, as the others).
constexpr float kCrossingTop = 0.61f, kCrossingGrade = 0.08f, kLevelCorridor = 25.0f;

// How high a stretch stands above the ground at `s` metres along it: a raised one holds its
// layer's height between its ends, a road on the ground climbs from the ground to a raised one
// it joins. Never steeper than a ramp, unless its ends are closer than that allows.
// The height a crossing of the railway gives a road `s` metres along it: `h` over the span from
// `a` to `b`, falling (or rising, under the railway) at `g` either side.
inline float bump_value(float h, float g, float a, float b, float s)
{
	const float out = std::max({ 0.f, a - s, s - b });
	const float v = std::max(0.f, std::fabs(h) - g * out);
	return h > 0.f ? v : -v;
}
inline float edge_lift(const RoadEdge &e, float s)
{
	const float L = std::max(e.length, 0.01f);
	s = std::clamp(s, 0.f, L);
	const float g = std::max(kRampGrade, std::fabs(e.lift0 - e.lift1) / L);
	float v;
	if (e.raised)
		v = std::max(0.f, std::min({ std::max({ e.target, e.lift0, e.lift1 }), e.lift0 + g * s, e.lift1 + g * (L - s) }));
	else if (e.lift0 >= 0.f && e.lift1 >= 0.f)
		v = std::max({ 0.f, e.lift0 - g * s, e.lift1 - g * (L - s) });
	else if (e.lift0 <= 0.f && e.lift1 <= 0.f)
		v = std::min({ 0.f, e.lift0 + g * s, e.lift1 + g * (L - s) }); // down into an underpass and up again
	else
		v = e.lift0 + (e.lift1 - e.lift0) * s / L;
	for (int j = 0; j < e.n_bump; ++j)
	{
		const float b = bump_value(e.bump_h[j], e.bump_g[j], e.bump_a[j], e.bump_b[j], s);
		// (a rise on a road that is below the ground there adds to it: no step where it ends)
		v = e.bump_h[j] > 0.f ? (v >= 0.f ? std::max(v, b) : v + b) : std::min(v, b);
	}
	return v;
}

namespace rdetail
{
inline uint32_t mix(uint32_t h)
{
	h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
	return h;
}
inline uint64_t key(float x, float y)
{
	const int64_t a = int64_t(std::lround(x * 2.0)), b = int64_t(std::lround(y * 2.0));
	return (uint64_t(uint32_t(a)) << 32) | uint32_t(b);
}
inline int16_t q16(double v) { return int16_t(std::clamp(std::lround(v), -32000L, 32000L)); }
} // namespace rdetail

// The decoded layers of the tiles around one (phase four): by (dy + 1) * 3 + (dx + 1), the middle
// one unused; null where there is none.
typedef std::array<const std::vector<VtLayer> *, 9> RoadsAround;

// `metres_per_unit`: real metres per tile unit (4096 to the tile). `rails`: the player's railway
// on the ground (null: none), and the tile (`tile_x`, `tile_y`, zoom 14) to find it in.
// `around`: the tiles around it. With them, the network is made of the nine tiles together and its
// heights worked out over all of it (a junction is lifted or lowered as the roads around it, in
// whichever tile, ask, the same in every tile that has it: before, each tile worked out its own,
// and a road's height could differ on the two sides of a seam), and what is built is what touches
// this tile; each tile gives the network its own square of its roads, so a road over a seam is one
// road, cut there at the same point from either side. Without them, as before: this tile alone.
inline void build_tile_roads(const std::vector<VtLayer> &layers, double metres_per_unit, RoadMesh &out, const RailIndex *rails = nullptr, uint32_t tile_x = 0, uint32_t tile_y = 0,
	const RoadsAround *around = nullptr)
{
	using rdetail::q16;
	out = RoadMesh();
	auto net = std::make_shared<RoadNet>();
	const double mpq = metres_per_unit / 4.0; // metres per quarter unit
	net->metres_per_quarter = mpq;
	const double qpm = 1.0 / mpq;
	struct Feat { std::vector<float> p; uint8_t cls; int8_t oneway; bool bridge; bool raised; float target; float sink = 0; };
	std::vector<Feat> feats;
	// one tile's roads, its points moved by (ox, oy) quarter units, the part of them in a box of that
	// tile's own (quarter units) only
	const auto take = [&](const std::vector<VtLayer> &from, double ox, double oy, double bx0, double by0, double bx1, double by1) {
		for (const VtLayer &L : from)
		{
			if (L.name != "transportation")
				continue;
			const double to = 4.0 * 4096.0 / double(L.extent ? L.extent : 4096); // tile units to quarter units
			for (size_t f = 0; f < L.features.size(); ++f)
			{
				const VtFeature &F = L.features[f];
				if (F.type != 1 && F.type != 4)
					continue;
				const int c = road_class_of(L.text(f, "class"));
				if (c < 0)
					continue;
				const char *br = L.text(f, "brunnel");
				if (std::strcmp(br, "tunnel") == 0)
					continue;
				const double ow = L.number(f, "oneway", 0);
				const int layer = int(std::lround(L.number(f, "layer", 0)));
				// below the others and not a tunnel: a road in a cutting (Montreal's Decarie and
				// Ville-Marie expressways), 5.5 m down a layer (left out, it ended where the cutting began)
				const float sink = layer < 0 ? -std::min(5.5f * float(-layer), 9.0f) : 0.f;
				const bool bridge = std::strcmp(br, "bridge") == 0;
				for (size_t pr = 0; pr < F.part.size(); ++pr)
				{
					const size_t a = F.part[pr], b = pr + 1 < F.part.size() ? F.part[pr + 1] : F.xy.size() / 2;
					if (b < a + 2)
						continue;
					Feat ft;
					ft.cls = uint8_t(c);
					ft.oneway = int8_t(ow > 0.5 ? 1 : (ow < -0.5 ? -1 : 0));
					ft.bridge = bridge;
					ft.raised = bridge || layer >= 1;
					ft.target = ft.raised ? layer_lift(std::max(layer, 1)) : 0.f;
					ft.sink = ft.raised ? 0.f : sink;
					// the line cut to the box: a piece for every stretch of it inside
					const auto flush = [&]() {
						if (ft.p.size() >= 4)
							feats.push_back(ft);
						ft.p.clear();
					};
					const auto add = [&](double x, double y) {
						const float fx = float(x + ox), fy = float(y + oy);
						if (!ft.p.empty() && ft.p[ft.p.size() - 2] == fx && ft.p.back() == fy)
							return;
						ft.p.push_back(fx);
						ft.p.push_back(fy);
					};
					for (size_t k = a; k + 1 < b; ++k)
					{
						const double x0 = F.xy[k * 2] * to, y0 = F.xy[k * 2 + 1] * to, x1 = F.xy[k * 2 + 2] * to, y1 = F.xy[k * 2 + 3] * to;
						// Liang and Barsky
						double t0 = 0, t1 = 1;
						const double dx = x1 - x0, dy = y1 - y0;
						bool inside = true;
						const double pp[4] = { -dx, dx, -dy, dy }, qq[4] = { x0 - bx0, bx1 - x0, y0 - by0, by1 - y0 };
						for (int e2 = 0; e2 < 4 && inside; ++e2)
						{
							if (pp[e2] == 0)
							{
								inside = qq[e2] >= 0;
								continue;
							}
							const double r = qq[e2] / pp[e2];
							if (pp[e2] < 0) { if (r > t1) inside = false; else if (r > t0) t0 = r; }
							else { if (r < t0) inside = false; else if (r < t1) t1 = r; }
						}
						if (!inside)
						{
							flush();
							continue;
						}
						if (t0 > 0)
							flush(); // entering: a new piece
						add(t0 > 0 ? x0 + t0 * dx : x0, t0 > 0 ? y0 + t0 * dy : y0);
						add(t1 < 1 ? x0 + t1 * dx : x1, t1 < 1 ? y0 + t1 * dy : y1);
						if (t1 < 1)
							flush(); // leaving
					}
					flush();
				}
			}
		}
	};
	if (around == nullptr)
		take(layers, 0, 0, -1e9, -1e9, 1e9, 1e9);
	else
	{
		// this tile's own square, and its data beyond the edges that have no tile beyond them
		const auto have = [&](int dx, int dy) { return (*around)[size_t((dy + 1) * 3 + (dx + 1))] != nullptr; };
		const double far_out = 2048.0;
		take(layers, 0, 0, have(-1, 0) ? 0.0 : -far_out, have(0, -1) ? 0.0 : -far_out, have(1, 0) ? 16384.0 : 16384.0 + far_out, have(0, 1) ? 16384.0 : 16384.0 + far_out);
		for (int dy = -1; dy <= 1; ++dy)
			for (int dx = -1; dx <= 1; ++dx)
				if ((dx != 0 || dy != 0) && have(dx, dy))
					take(*(*around)[size_t((dy + 1) * 3 + (dx + 1))], dx * 16384.0, dy * 16384.0, 0.0, 0.0, 16384.0, 16384.0);
		// A road over a seam whose last point before it differs in the two tiles' data (each cut it at
		// the edge of the margin of its own) is cut at the seam at points a little apart: the ends on
		// a seam within a metre and a half of each other are made one.
		struct End { size_t f; bool last; double along; int line; };
		std::vector<End> ends;
		for (size_t f = 0; f < feats.size(); ++f)
			for (int last = 0; last < 2; ++last)
			{
				const float x = last ? feats[f].p[feats[f].p.size() - 2] : feats[f].p[0], y = last ? feats[f].p.back() : feats[f].p[1];
				for (int line = -1; line <= 2; ++line)
				{
					if (std::fabs(x - line * 16384.f) < 0.01f)
						ends.push_back({ f, last != 0, y, line * 2 });
					if (std::fabs(y - line * 16384.f) < 0.01f)
						ends.push_back({ f, last != 0, x, line * 2 + 1 });
				}
			}
		std::sort(ends.begin(), ends.end(), [](const End &a, const End &b) { return a.line != b.line ? a.line < b.line : a.along < b.along; });
		const double tol = 1.5 * qpm;
		for (size_t i = 0; i < ends.size();)
		{
			size_t j = i + 1;
			while (j < ends.size() && ends[j].line == ends[i].line && ends[j].along - ends[j - 1].along < tol)
				++j;
			if (j - i >= 2)
			{
				double sum = 0;
				for (size_t k = i; k < j; ++k)
					sum += ends[k].along;
				const float mean = float(sum / double(j - i));
				for (size_t k = i; k < j; ++k)
				{
					std::vector<float> &pp = feats[ends[k].f].p;
					const size_t at = ends[k].last ? pp.size() - 2 : 0;
					if (ends[k].line % 2 == 0) pp[at + 1] = mean; // a seam running north and south: the point along it is its y
					else pp[at] = mean;
				}
			}
			i = j;
		}
	}
	// junctions: points shared by two or more roads, and the ends of roads
	std::unordered_map<uint64_t, int> uses;
	for (const Feat &ft : feats)
		for (size_t i = 0; i < ft.p.size(); i += 2)
			uses[rdetail::key(ft.p[i], ft.p[i + 1])] += (i == 0 || i + 2 == ft.p.size()) ? 2 : 1;
	std::unordered_map<uint64_t, int32_t> node_of;
	const auto node_at = [&](float x, float y) {
		const uint64_t k = rdetail::key(x, y);
		const auto it = node_of.find(k);
		if (it != node_of.end())
			return it->second;
		RoadNode n;
		n.x = x; n.y = y;
		net->nodes.push_back(n);
		node_of[k] = int32_t(net->nodes.size() - 1);
		return int32_t(net->nodes.size() - 1);
	};
	// split at junctions into stretches
	for (const Feat &ft : feats)
	{
		const size_t n = ft.p.size() / 2;
		size_t start = 0;
		const int16_t bx0 = q16(ft.p[0]), by0 = q16(ft.p[1]), bx1 = q16(ft.p[n * 2 - 2]), by1 = q16(ft.p[n * 2 - 1]);
		double total = 0;
		for (size_t i = 1; i < n; ++i)
			total += std::hypot(ft.p[i * 2] - ft.p[i * 2 - 2], ft.p[i * 2 + 1] - ft.p[i * 2 - 1]);
		double run = 0, run_start = 0;
		for (size_t i = 1; i < n; ++i)
		{
			run += std::hypot(ft.p[i * 2] - ft.p[i * 2 - 2], ft.p[i * 2 + 1] - ft.p[i * 2 - 1]);
			const bool joint = i + 1 == n || uses[rdetail::key(ft.p[i * 2], ft.p[i * 2 + 1])] >= 2;
			if (!joint)
				continue;
			RoadEdge e;
			e.first = uint32_t(net->pts.size() / 2);
			double d = 0;
			for (size_t k = start; k <= i; ++k)
			{
				if (k > start)
					d += std::hypot(ft.p[k * 2] - ft.p[k * 2 - 2], ft.p[k * 2 + 1] - ft.p[k * 2 - 1]) * mpq;
				net->pts.push_back(ft.p[k * 2]);
				net->pts.push_back(ft.p[k * 2 + 1]);
				net->dist.push_back(float(d));
			}
			e.count = uint32_t(i - start + 1);
			e.length = float(d);
			e.cls = ft.cls;
			e.oneway = ft.oneway;
			e.lanes = uint8_t(road_lanes(ft.cls, ft.oneway != 0));
			e.half = road_half(ft.cls, ft.oneway != 0);
			e.lane_w = road_class(ft.cls).lane_w;
			e.bridge = ft.bridge;
			e.raised = ft.raised;
			e.target = ft.target;
			e.sink = ft.sink;
			if (ft.sink < 0.f)
			{
				// down all along, the roads that join it coming down to it at 12 %
				e.n_bump = 1;
				e.bump_a[0] = 0.f; e.bump_b[0] = float(d); e.bump_h[0] = ft.sink; e.bump_g[0] = 0.12f;
				e.bump_rail[0] = false;
			}
			if (ft.bridge)
			{
				e.ax0 = bx0; e.ay0 = by0; e.ax1 = bx1; e.ay1 = by1;
				e.bt0 = total > 0 ? float(run_start / total) : 0.f;
				e.bt1 = total > 0 ? float(run / total) : 1.f;
			}
			e.node[0] = node_at(ft.p[start * 2], ft.p[start * 2 + 1]);
			e.node[1] = node_at(ft.p[i * 2], ft.p[i * 2 + 1]);
			if (e.length > 0.5f)
				net->edges.push_back(e);
			else
				net->pts.resize(size_t(e.first) * 2), net->dist.resize(e.first);
			start = i;
			run_start = run;
		}
	}
	const size_t NN = net->nodes.size();
	// which stretches reach this tile (or come within some 75 m of it): only those are built; and which
	// come within some 600 m of it: only those are crossed with the railway (what a crossing does to the
	// junctions reaches a hundred metres or so)
	std::vector<char> near_tile;
	for (RoadEdge &e : net->edges)
	{
		float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
		for (uint32_t i = e.first; i < e.first + e.count; ++i)
		{
			x0 = std::min(x0, net->pts[i * 2]); x1 = std::max(x1, net->pts[i * 2]);
			y0 = std::min(y0, net->pts[i * 2 + 1]); y1 = std::max(y1, net->pts[i * 2 + 1]);
		}
		e.near_home = x1 >= -512.f && x0 <= 16896.f && y1 >= -512.f && y0 <= 16896.f;
		near_tile.push_back(x1 >= -4096.f && x0 <= 20480.f && y1 >= -4096.f && y0 <= 20480.f);
	}

	// what meets at each junction
	std::vector<std::vector<uint32_t>> at(NN);
	for (uint32_t k = 0; k < net->edges.size(); ++k)
		for (int s = 0; s < 2; ++s)
			at[size_t(net->edges[k].node[s])].push_back(k);

	// ---- where roads on the ground cross the railway on the ground (the save's track)
	std::vector<std::vector<float>> crossing_at(net->edges.size()); // metres along each stretch
	// a raised stretch over the railway: how high above the ground its girders clear what it crosses,
	// over what (metres along it); it is raised once its ends' heights are known (below)
	struct RaiseOver { float need = 0.f, first = 0.f, last = 0.f; };
	std::vector<RaiseOver> raise_over(net->edges.size());
	if (rails != nullptr && !rails->segs.empty())
	{
		const double W = 40075016.68557849, T = W / 16384.0;
		const double X0 = double(tile_x) * T - W * 0.5, Y0 = W * 0.5 - double(tile_y) * T; // the tile's north-west corner
		const double margin = around != nullptr ? T * 1.05 : T * 0.08; // (with the tiles around: all of them)
		struct RSeg { float x0, y0, x1, y1; uint8_t kind; float half, z0, z1; };
		std::vector<RSeg> rs;
		std::unordered_map<uint32_t, char> seen;
		const int64_t cx0 = int64_t(std::floor((X0 - margin) / RailIndex::kCell)), cx1 = int64_t(std::floor((X0 + T + margin) / RailIndex::kCell));
		const int64_t cy0 = int64_t(std::floor((Y0 - T - margin) / RailIndex::kCell)), cy1 = int64_t(std::floor((Y0 + margin) / RailIndex::kCell));
		const double toq = 16384.0 / T; // quarter units per Mercator metre
		for (int64_t cy = cy0; cy <= cy1; ++cy)
			for (int64_t cx = cx0; cx <= cx1; ++cx)
			{
				const auto it = rails->cells.find(RailIndex::cell(cx, cy));
				if (it == rails->cells.end())
					continue;
				for (uint32_t k : it->second)
					if (seen.emplace(k, 1).second)
					{
						const RailIndex::Seg &g = rails->segs[k];
						// (a viaduct passes over a road on the ground, a platform alone carries no track:
						// both count only for a road raised over them, and a platform for what runs under it)
						rs.push_back({ float((g.x0 - X0) * toq), float((Y0 - g.y0) * toq), float((g.x1 - X0) * toq), float((Y0 - g.y1) * toq), g.kind, g.half, g.z0, g.z1 });
					}
			}
		// the track's pieces by cells of 512 quarter units (with the tiles around, there are many)
		std::unordered_map<uint64_t, std::vector<uint32_t>> rgrid;
		const auto rkey = [](int64_t cx, int64_t cy) { return (uint64_t(uint32_t(int32_t(cx))) << 32) | uint32_t(int32_t(cy)); };
		for (uint32_t j = 0; j < rs.size(); ++j)
		{
			const RSeg &r = rs[j];
			const int64_t cx0 = int64_t(std::floor(std::min(r.x0, r.x1) / 512.f)), cx1 = int64_t(std::floor(std::max(r.x0, r.x1) / 512.f));
			const int64_t cy0 = int64_t(std::floor(std::min(r.y0, r.y1) / 512.f)), cy1 = int64_t(std::floor(std::max(r.y0, r.y1) / 512.f));
			if ((cx1 - cx0 + 1) * (cy1 - cy0 + 1) > 400)
			{
				// a long piece: the cells along it (it had been entered in none, and no road crossed it)
				cells_on_segment(r.x0, r.y0, r.x1, r.y1, 512.0, [&](int64_t cx, int64_t cy) { rgrid[rkey(cx, cy)].push_back(j); });
				continue;
			}
			for (int64_t cy = cy0; cy <= cy1; ++cy)
				for (int64_t cx = cx0; cx <= cx1; ++cx)
					rgrid[rkey(cx, cy)].push_back(j);
		}
		std::vector<uint32_t> seen_at(rs.size(), UINT32_MAX);
		uint32_t stamp = 0;
		std::vector<uint32_t> near_rs;
		// the pieces of track entered in the cells of the box of a segment from (ax, ay) to (bx, by),
		// each once, into near_rs: every piece that crosses the segment is among them
		const auto gather = [&](float ax, float ay, float bx, float by) {
			near_rs.clear();
			++stamp;
			const int64_t cx0 = int64_t(std::floor(std::min(ax, bx) / 512.f)), cx1 = int64_t(std::floor(std::max(ax, bx) / 512.f));
			const int64_t cy0 = int64_t(std::floor(std::min(ay, by) / 512.f)), cy1 = int64_t(std::floor(std::max(ay, by) / 512.f));
			for (int64_t cy = cy0; cy <= cy1; ++cy)
				for (int64_t cx = cx0; cx <= cx1; ++cx)
				{
					const auto it = rgrid.find(rkey(cx, cy));
					if (it == rgrid.end())
						continue;
					for (uint32_t j : it->second)
						if (seen_at[j] != stamp) { seen_at[j] = stamp; near_rs.push_back(j); }
				}
		};
		for (uint32_t k = 0; k < net->edges.size() && !rs.empty(); ++k)
		{
			RoadEdge &e = net->edges[k];
			if (!near_tile[k])
				continue; // (far off)
			if (e.raised)
			{
				// A bridge or a higher layer passes over the railway already, at its layer's height above
				// the ground (enough for a lorry): where it crosses the track it rises, if it must, until its
				// girders clear the room the railway needs there (a train, its wires; on a viaduct, above the
				// deck), on ramps at the steepest a road climbs. Here only what it needs and where; how high
				// it may go depends on how high its ends stand, which is worked out below (raise_over).
				float need = 0.f, first = 1e30f, last = -1e30f;
				for (uint32_t i = e.first; i + 1 < e.first + e.count; ++i)
				{
					const float ax = net->pts[i * 2], ay = net->pts[i * 2 + 1], bx = net->pts[i * 2 + 2], by = net->pts[i * 2 + 3];
					const float rx = bx - ax, ry = by - ay;
					// (the pieces near this segment, not every piece of the nine tiles' railway)
					gather(ax, ay, bx, by);
					for (const uint32_t j : near_rs)
					{
						const RSeg &r = rs[j];
						if (r.kind != 0 && r.kind != 2)
							continue;
						// a viaduct whose room begins a lorry's height (4.5 m) and more above the road's layer
						// passes over it: the road stays under it as it is (with the viaducts' heights as
						// their profiles have them, railcut.h, a deck high over a valley, or of a higher
						// level, had the road climb towards the top of the train on it)
						if (r.kind == 2 && e.target + 4.5f <= r.z0)
							continue;
						if (std::max(r.x0, r.x1) < std::min(ax, bx) - 64.f || std::min(r.x0, r.x1) > std::max(ax, bx) + 64.f || std::max(r.y0, r.y1) < std::min(ay, by) - 64.f || std::min(r.y0, r.y1) > std::max(ay, by) + 64.f)
							continue;
						const float sx = r.x1 - r.x0, sy = r.y1 - r.y0;
						const float den = rx * sy - ry * sx;
						if (std::fabs(den) < 1e-6f)
							continue;
						const float t = ((r.x0 - ax) * sy - (r.y0 - ay) * sx) / den, u = ((r.x0 - ax) * ry - (r.y0 - ay) * rx) / den;
						if (t < 0.f || t > 1.f || u < 0.f || u > 1.f)
							continue;
						const float at_d = net->dist[i] + t * (net->dist[i + 1] - net->dist[i]);
						// the room's width along the road, where it crosses at an angle
						const float sin_a = std::max(0.2f, std::fabs(den) / std::max(std::hypot(rx, ry) * std::hypot(sx, sy), 1e-6f));
						const float reach = r.half / sin_a + 2.f;
						need = std::max(need, r.z1 + kDeckDepth);
						first = std::min(first, at_d - reach);
						last = std::max(last, at_d + reach);
					}
				}
				if (need > 0.f)
					raise_over[k] = { need, first, last };
				continue;
			}
			for (uint32_t i = e.first; i + 1 < e.first + e.count; ++i)
			{
				const float ax = net->pts[i * 2], ay = net->pts[i * 2 + 1], bx = net->pts[i * 2 + 2], by = net->pts[i * 2 + 3];
				const float rx = bx - ax, ry = by - ay;
				gather(ax, ay, bx, by);
				for (uint32_t j : near_rs)
				{
					const RSeg &r = rs[j];
					if (r.kind != 0)
						continue; // (crossed on the ground: track on the ground only)
					const float sx = r.x1 - r.x0, sy = r.y1 - r.y0;
					const float den = rx * sy - ry * sx;
					if (std::fabs(den) < 1e-6f)
						continue;
					const float t = ((r.x0 - ax) * sy - (r.y0 - ay) * sx) / den, u = ((r.x0 - ax) * ry - (r.y0 - ay) * rx) / den;
					if (t < 0.f || t > 1.f || u < 0.f || u > 1.f)
						continue;
					// not a road running along the track and touching it: crossing at 15 degrees or more
					const float sin_a = std::fabs(den) / std::max(std::hypot(rx, ry) * std::hypot(sx, sy), 1e-6f);
					if (sin_a < 0.26f)
						continue;
					crossing_at[k].push_back(net->dist[i] + t * (net->dist[i + 1] - net->dist[i]));
					const float cx = ax + rx * t, cy = ay + ry * t;
					out.rail_crossings += (cx >= 0.f && cy >= 0.f && cx < 16384.f && cy < 16384.f) ? 1 : 0; // (this tile's)
				}
			}
			// Where it runs inside the room of the track on the ground or of a platform (alongside, under
			// the bed: the player built the railway over it), every 3 m: no cars there
			{
				const float step_q = float(3.0 * qpm);
				bool in = false;
				float from = 0.f;
				for (uint32_t i = e.first; i + 1 < e.first + e.count; ++i)
				{
					const float ax = net->pts[i * 2], ay = net->pts[i * 2 + 1], bx = net->pts[i * 2 + 2], by = net->pts[i * 2 + 3];
					const float sl = std::hypot(bx - ax, by - ay);
					const int n = std::max(1, int(std::ceil(sl / step_q)));
					for (int m = 0; m <= n; ++m)
					{
						if (m == n && i + 2 < e.first + e.count)
							continue; // (the next piece starts there)
						const float f = float(m) / float(n), px = ax + (bx - ax) * f, py = ay + (by - ay) * f;
						const float d = net->dist[i] + f * (net->dist[i + 1] - net->dist[i]);
						bool covered = false;
						const int64_t gx = int64_t(std::floor(px / 512.f)), gy = int64_t(std::floor(py / 512.f));
						for (int64_t cy = gy - 1; cy <= gy + 1 && !covered; ++cy)
							for (int64_t cx = gx - 1; cx <= gx + 1 && !covered; ++cx)
							{
								const auto it = rgrid.find(rkey(cx, cy));
								if (it == rgrid.end())
									continue;
								for (uint32_t jj : it->second)
								{
									const RSeg &r = rs[jj];
									if (r.kind != 0 && r.kind != 4)
										continue;
									const float sx = r.x1 - r.x0, sy = r.y1 - r.y0, ll = sx * sx + sy * sy;
									const float tt = ll > 1e-9f ? std::clamp(((px - r.x0) * sx + (py - r.y0) * sy) / ll, 0.f, 1.f) : 0.f;
									const float qx = r.x0 + sx * tt - px, qy = r.y0 + sy * tt - py;
									if (qx * qx + qy * qy < float(double(r.half) * qpm * double(r.half) * qpm))
									{
										covered = true;
										break;
									}
								}
							}
						if (covered && !in)
						{
							in = true;
							from = d;
						}
						else if (!covered && in)
						{
							in = false;
							if (e.n_cov < 4)
							{
								e.cov_a[e.n_cov] = from - 4.f;
								e.cov_b[e.n_cov] = d + 4.f;
								++e.n_cov;
							}
						}
					}
				}
				if (in && e.n_cov < 4)
				{
					e.cov_a[e.n_cov] = from - 4.f;
					e.cov_b[e.n_cov] = e.length + 4.f;
					++e.n_cov;
				}
				out.roads_under_track += e.n_cov > 0 ? 1 : 0;
			}
			// an end of the road where the tile's data stops (outside the tile's own square, no other
			// road there): followed on straight for 120 m, for a crossing in the next tile
			for (int end = 0; end < 2; ++end)
			{
				const RoadNode &nd = net->nodes[size_t(e.node[end])];
				if (nd.x >= 0.f && nd.y >= 0.f && nd.x < 16384.f && nd.y < 16384.f)
					continue;
				if (at[size_t(e.node[end])].size() != 1)
					continue; // (what meets there: a road that goes on)
				const uint32_t a = end == 0 ? e.first + 1 : e.first + e.count - 2, b = end == 0 ? e.first : e.first + e.count - 1;
				float dx = net->pts[b * 2] - net->pts[a * 2], dy = net->pts[b * 2 + 1] - net->pts[a * 2 + 1];
				const float dl = std::hypot(dx, dy);
				if (dl < 1e-6f)
					continue;
				dx /= dl; dy /= dl;
				const float ax = net->pts[b * 2], ay = net->pts[b * 2 + 1];
				const float rx = dx * float(120.0 * qpm), ry = dy * float(120.0 * qpm);
				// (the pieces near the 120 m, not every piece of the railway; and, as for the road itself,
				// only track on the ground: the next tile does not go under a viaduct or a platform alone,
				// and a dip towards one here met a road on the level at the seam)
				gather(ax, ay, ax + rx, ay + ry);
				for (const uint32_t j : near_rs)
				{
					const RSeg &r = rs[j];
					if (r.kind != 0)
						continue;
					const float sx = r.x1 - r.x0, sy = r.y1 - r.y0;
					const float den = rx * sy - ry * sx;
					if (std::fabs(den) < 1e-6f)
						continue;
					const float t = ((r.x0 - ax) * sy - (r.y0 - ay) * sx) / den, u = ((r.x0 - ax) * ry - (r.y0 - ay) * rx) / den;
					if (t < 0.f || t > 1.f || u < 0.f || u > 1.f)
						continue;
					const float sin_a = std::fabs(den) / std::max(std::hypot(rx, ry) * std::hypot(sx, sy), 1e-6f);
					if (sin_a < 0.26f)
						continue;
					const float beyond = t * 120.f;
					crossing_at[k].push_back(end == 0 ? -beyond : e.length + beyond);
				}
			}
		}
	}

	// ---- how high each junction stands
	struct LevelAt { uint32_t edge; float a, b; };
	std::vector<LevelAt> level_at; // the level crossings on this tile's stretches
	{
		const float inf = std::numeric_limits<float>::infinity();
		std::vector<float> top(NN, 0.f);
		std::vector<int> on_ground(NN, 0);
		for (const RoadEdge &e : net->edges)
			for (int s = 0; s < 2; ++s)
			{
				if (e.raised) top[size_t(e.node[s])] = std::max(top[size_t(e.node[s])], e.target);
				else ++on_ground[size_t(e.node[s])];
			}
		// a junction of three or more roads on the ground stays on the ground
		std::vector<char> pinned(NN, 0);
		for (size_t n = 0; n < NN; ++n)
			pinned[n] = top[n] <= 0.f && on_ground[n] >= 3;
		// how far each junction is from such a one, along roads on the ground
		std::vector<float> dpin(NN, inf);
		using QE = std::pair<float, uint32_t>;
		std::priority_queue<QE, std::vector<QE>, std::greater<QE>> pq;
		for (size_t n = 0; n < NN; ++n)
			if (pinned[n]) { dpin[n] = 0; pq.push({ 0.f, uint32_t(n) }); }
		while (!pq.empty())
		{
			const auto [d, n] = pq.top();
			pq.pop();
			if (d > dpin[n])
				continue;
			for (uint32_t k : at[n])
			{
				const RoadEdge &e = net->edges[k];
				if (e.raised)
					continue;
				const uint32_t m = uint32_t(e.node[0] == int32_t(n) ? e.node[1] : e.node[0]);
				if (d + e.length < dpin[m]) { dpin[m] = d + e.length; pq.push({ dpin[m], m }); }
			}
		}
		// Each crossing of the railway: the tracks crossed close together (a corridor) as one span;
		// (level crossings: their stretch, and where they begin and end along it, for their posts)
		// under it, 6 m down from 7 m before the first track to 7 m after the last, at 12 % on either
		// side. (From the distance to the crossing alone: the same in every tile that has the road.)
		std::vector<float> seed_up(NN, 0.f), seed_down(NN, 0.f);
		// the spans of each stretch's crossings; which of them must go under though small
		std::vector<std::vector<std::pair<float, float>>> spans_of(net->edges.size());
		std::vector<std::vector<char>> under(net->edges.size());
		std::vector<uint8_t> base_bumps(net->edges.size());
		for (uint32_t k = 0; k < net->edges.size(); ++k)
		{
			base_bumps[k] = net->edges[k].n_bump;
			std::vector<float> &cs = crossing_at[k];
			std::sort(cs.begin(), cs.end());
			for (float c : cs)
			{
				if (!spans_of[k].empty() && c - spans_of[k].back().second < 30.f)
					spans_of[k].back().second = c;
				else
					spans_of[k].push_back({ c, c });
			}
			under[k].assign(spans_of[k].size(), 0);
		}
		// A junction can be raised by one road's level crossing and lowered by another's underpass:
		// those level crossings go under too (the junction is in the other's cutting), and all is
		// worked out again, until no junction is both.
		uint32_t n_level = 0, n_under = 0;
		for (int pass = 0; pass < 8; ++pass)
		{
		level_at.clear();
		n_level = n_under = 0;
		std::vector<std::array<int, 2>> bump_span(net->edges.size(), std::array<int, 2>{ { -1, -1 } });
		for (uint32_t k = 0; k < net->edges.size(); ++k)
		{
			RoadEdge &e = net->edges[k];
			e.n_bump = base_bumps[k];
			e.bump_level[0] = e.bump_level[1] = false;
			if (e.n_bump < 2)
				e.bump_rail[1] = false;
			const auto &spans = spans_of[k];
			for (size_t si = 0; si < spans.size(); ++si)
			{
				const auto &sp = spans[si];
				// a small road over a narrow corridor: on the level, up to the rails' tops a little
				// before the first track and down again after the last
				const bool level = !under[k][si] && e.cls >= rclass::minor && e.sink == 0.f && sp.second - sp.first <= kLevelCorridor;
				const float a = level ? sp.first - 3.5f : sp.first - 7.f, b = level ? sp.second + 3.5f : sp.second + 7.f; // (an underpass's deck reaches past the outer tracks)
				const float h = level ? kCrossingTop : -6.0f, g = level ? kCrossingGrade : 0.12f;
				const bool here = sp.second >= 0.f && sp.first <= e.length;
				if (e.n_bump < 2)
				{
					e.bump_a[e.n_bump] = a; e.bump_b[e.n_bump] = b; e.bump_h[e.n_bump] = level ? h : std::min(h, e.sink); e.bump_g[e.n_bump] = g;
					e.bump_rail[e.n_bump] = !level;
					e.bump_level[e.n_bump] = level;
					bump_span[k][e.n_bump] = int(si);
					++e.n_bump;
					if (level && here)
						level_at.push_back({ k, a, b });
				}
				else if (!e.bump_level[1] && !level)
				{
					// more than two on one stretch: the last one reaches over the rest
					e.bump_b[1] = b;
					e.bump_h[1] = std::min(e.bump_h[1], h);
				}
				else if (e.bump_level[1] && level)
				{
					e.bump_b[1] = b;
					bump_span[k][1] = int(si);
				}
				if (here && e.near_home)
				{
					if (level)
						++n_level;
					else
						++n_under;
				}
			}
		}
		// what every stretch's bumps (railway crossings, cuttings) make of the junctions at its ends
		std::fill(seed_up.begin(), seed_up.end(), 0.f);
		std::fill(seed_down.begin(), seed_down.end(), 0.f);
		for (const RoadEdge &e : net->edges)
			for (int j = 0; j < e.n_bump; ++j)
				for (int side = 0; side < 2; ++side)
				{
					const size_t n = size_t(e.node[side]);
					const float v = bump_value(e.bump_h[j], e.bump_g[j], e.bump_a[j], e.bump_b[j], side == 0 ? 0.f : e.length);
					if (v > 0.f) seed_up[n] = std::max(seed_up[n], v);
					else if (v < 0.f) seed_down[n] = std::min(seed_down[n], v);
				}
		bool changed = false;
		for (uint32_t k = 0; k < net->edges.size(); ++k)
		{
			const RoadEdge &e = net->edges[k];
			for (int j = 0; j < e.n_bump; ++j)
				for (int side = 0; side < 2 && e.bump_level[j] && bump_span[k][j] >= 0; ++side)
				{
					const size_t n = size_t(e.node[side]);
					if (seed_down[n] < 0.f && bump_value(e.bump_h[j], e.bump_g[j], e.bump_a[j], e.bump_b[j], side == 0 ? 0.f : e.length) > 0.f)
					{
						under[k][size_t(bump_span[k][j])] = 1;
						changed = true;
					}
				}
		}
		// a raised road's end: as high as its layer, or as a ramp from the nearest junction allows
		std::vector<float> lift(NN, 0.f);
		std::priority_queue<QE> up; // highest first
		for (size_t n = 0; n < NN; ++n)
			if (top[n] > 0.f || seed_up[n] > 0.f)
			{
				lift[n] = std::max(std::min(top[n], kRampGrade * dpin[n]), seed_up[n]);
				up.push({ lift[n], uint32_t(n) });
			}
		// and the roads on the ground that join it climb to it
		while (!up.empty())
		{
			const auto [l, n] = up.top();
			up.pop();
			if (l < lift[n])
				continue;
			for (uint32_t k : at[n])
			{
				const RoadEdge &e = net->edges[k];
				if (e.raised)
					continue;
				const uint32_t m = uint32_t(e.node[0] == int32_t(n) ? e.node[1] : e.node[0]);
				const float cand = l - kRampGrade * e.length;
				if (pinned[m] || top[m] > 0.f || cand <= lift[m])
					continue;
				lift[m] = cand;
				up.push({ cand, m });
			}
		}
		// and the roads on the ground that join an underpass go down to it
		std::vector<float> dip(NN, 0.f);
		std::priority_queue<QE, std::vector<QE>, std::greater<QE>> down; // deepest first
		for (size_t n = 0; n < NN; ++n)
			if (seed_down[n] < 0.f && lift[n] <= 0.f)
			{
				dip[n] = seed_down[n];
				down.push({ dip[n], uint32_t(n) });
			}
		while (!down.empty())
		{
			const auto [l, n] = down.top();
			down.pop();
			if (l > dip[n])
				continue;
			for (uint32_t k : at[n])
			{
				const RoadEdge &e = net->edges[k];
				if (e.raised)
					continue;
				const uint32_t m = uint32_t(e.node[0] == int32_t(n) ? e.node[1] : e.node[0]);
				const float cand = l + 0.12f * e.length;
				if (lift[m] > 0.f || cand >= dip[m])
					continue;
				dip[m] = cand;
				down.push({ cand, m });
			}
		}
		for (size_t n = 0; n < NN; ++n)
			net->nodes[n].lift = lift[n] > 0.f ? lift[n] : dip[n];
		for (RoadEdge &e : net->edges)
		{
			e.lift0 = net->nodes[size_t(e.node[0])].lift;
			e.lift1 = net->nodes[size_t(e.node[1])].lift;
		}
		// a level crossing the road does not reach at the rails' tops (on its way down into another
		// road's underpass, or up a ramp but not yet clear of the trains): under the tracks too
		for (uint32_t k = 0; k < net->edges.size(); ++k)
		{
			const RoadEdge &e = net->edges[k];
			for (int j = 0; j < e.n_bump; ++j)
			{
				if (!e.bump_level[j] || bump_span[k][j] < 0)
					continue;
				const float l = edge_lift(e, std::clamp(0.5f * (e.bump_a[j] + e.bump_b[j]), 0.f, e.length));
				if (std::fabs(l - kCrossingTop) > 0.05f && l < 4.5f)
				{
					under[k][size_t(bump_span[k][j])] = 1;
					changed = true;
				}
			}
		}
		if (!changed)
			break;
		}
		out.level_crossings += n_level;
		out.underpasses += n_under;
	}
	// The raised stretches over the railway, now that their ends' heights are known: each rises where
	// it must, but no higher than its ramps can climb within the stretch from its ends (its ends, and
	// so its junctions and the roads that meet them, stay as they are). (Capped with its ends' heights
	// before those were worked out, which were the ground's, a short stretch over the railway rose a
	// few metres at most, or not at all: its girders hung at its layer's height, in the trains.)
	for (uint32_t k = 0; k < net->edges.size(); ++k)
	{
		RoadEdge &e = net->edges[k];
		const RaiseOver &ro = raise_over[k];
		if (ro.need <= 0.f || !e.raised)
			continue;
		const float need = std::min({ ro.need, edge_lift(e, 0.f) + kRampGrade * std::max(0.f, ro.first), edge_lift(e, e.length) + kRampGrade * std::max(0.f, e.length - ro.last) });
		if (need > std::max({ e.target, e.lift0, e.lift1 }) + 0.25f && e.n_bump < 2)
		{
			e.bump_a[e.n_bump] = ro.first;
			e.bump_b[e.n_bump] = ro.last;
			e.bump_h[e.n_bump] = need;
			e.bump_g[e.n_bump] = kRampGrade;
			e.bump_rail[e.n_bump] = false;
			e.bump_level[e.n_bump] = false;
			++e.n_bump;
			++out.overpasses_raised;
		}
	}

	// the direction a stretch leaves a junction by
	const auto leaving = [&](uint32_t k, int s, float &dx, float &dy) {
		const RoadEdge &e = net->edges[k];
		const uint32_t a = s == 0 ? e.first : e.first + e.count - 1, b = s == 0 ? e.first + 1 : e.first + e.count - 2;
		dx = net->pts[b * 2] - net->pts[a * 2];
		dy = net->pts[b * 2 + 1] - net->pts[a * 2 + 1];
		const float l = std::hypot(dx, dy);
		if (l > 1e-6f) { dx /= l; dy /= l; }
	};
	// A level crossing's posts: on the right of each approach, before the tracks (as many as the
	// stretch may be driven in), in the tile that has the spot.
	for (const LevelAt &lv : level_at)
	{
		const RoadEdge &e = net->edges[lv.edge];
		if (std::fabs(edge_lift(e, std::clamp(0.5f * (lv.a + lv.b), 0.f, e.length)) - kCrossingTop) > 0.05f)
			continue; // over the tracks already (the ramp of a road that is lifted there), or under them
		for (int side = 0; side < 2; ++side)
		{
			if ((side == 0 && e.oneway == -1) || (side == 1 && e.oneway == 1))
				continue; // a one-way road: only the approach its traffic comes by
			// 1.5 m before the road starts to rise, or as far as the stretch reaches (a crossing close
			// to a junction); none if there is no room before the rise at all
			const float s = side == 0 ? std::max(lv.a - 1.5f, 0.3f) : std::min(lv.b + 1.5f, e.length - 0.3f);
			if ((side == 0 && s > lv.a - 0.3f) || (side == 1 && s < lv.b + 0.3f) || s < 0.f || s > e.length)
				continue;
			// the point of the stretch at s, and the way along it
			uint32_t i = e.first;
			while (i + 2 < e.first + e.count && net->dist[i + 1] < s)
				++i;
			const float d0 = net->dist[i], d1 = net->dist[i + 1], f = d1 > d0 ? std::clamp((s - d0) / (d1 - d0), 0.f, 1.f) : 0.f;
			const float px = net->pts[i * 2] + (net->pts[i * 2 + 2] - net->pts[i * 2]) * f, py = net->pts[i * 2 + 1] + (net->pts[i * 2 + 3] - net->pts[i * 2 + 1]) * f;
			float dx = net->pts[i * 2 + 2] - net->pts[i * 2], dy = net->pts[i * 2 + 3] - net->pts[i * 2 + 1];
			const float dl = std::hypot(dx, dy);
			if (dl < 1e-6f)
				continue;
			dx /= dl; dy /= dl;
			const float drive_x = side == 0 ? dx : -dx, drive_y = side == 0 ? dy : -dy;
			const float rx = -drive_y, ry = drive_x; // on the right of the traffic (y is down)
			const float out_m = e.half + road_class(e.cls).pavement * 0.5f + 0.6f;
			LightInstance li;
			li.x = q16(px + rx * out_m * qpm);
			li.y = q16(py + ry * out_m * qpm);
			if (li.x < 0 || li.y < 0 || li.x >= 16384 || li.y >= 16384)
				continue;
			li.dx = int16_t(std::lround(drive_x * 32767.f));
			li.dy = int16_t(std::lround(drive_y * 32767.f));
			li.group = 0;
			li.phase = 0;
			li.reach = uint8_t(std::min(255.f, (e.oneway ? 2.0f * e.half : e.half) * 5.0f)); // the gate's arm, when down, over the approach's lanes
			li.pad = 1;
			out.lights.push_back(li);
		}
	}

	// Traffic lights: where three or more stretches meet on the ground and two of them are
	// tertiary or bigger (not on motorways, which have no junctions on the level).
	for (size_t ni = 0; ni < NN; ++ni)
	{
		RoadNode &nd = net->nodes[ni];
		const std::vector<uint32_t> &es = at[ni];
		int big = 0, best = -1;
		uint8_t best_cls = 255;
		float widest = 0;
		bool motorway = false;
		for (uint32_t k : es)
		{
			const RoadEdge &e = net->edges[k];
			big += e.cls <= rclass::tertiary ? 1 : 0;
			motorway = motorway || e.cls <= rclass::trunk;
			widest = std::max(widest, e.half + road_class(e.cls).pavement);
			if (e.cls < best_cls) { best_cls = e.cls; best = int(k); }
		}
		nd.setback = widest + 2.0f;
		if (es.size() < 3 || big < 2 || motorway || std::fabs(nd.lift) > 0.3f)
			continue;
		nd.light = true;
		nd.phase = uint8_t(rdetail::mix(uint32_t(std::lround(nd.x)) * 73856093u ^ uint32_t(std::lround(nd.y)) * 19349663u) & 255u);
		float dx, dy;
		const int s0 = net->edges[size_t(best)].node[0] == int32_t(ni) ? 0 : 1;
		leaving(uint32_t(best), s0, dx, dy);
		nd.ax = dx; nd.ay = dy;
		if (nd.x < 0 || nd.y < 0 || nd.x >= 16384 || nd.y >= 16384)
			continue; // the neighbour's junction: its tile puts up the poles
		for (uint32_t k : es)
		{
			const RoadEdge &e = net->edges[k];
			if (e.cls > rclass::minor)
				continue;
			const int s = e.node[0] == int32_t(ni) ? 0 : 1;
			// traffic comes in towards the junction: the way it drives is the reverse of leaving
			if ((s == 0 && e.oneway == 1) || (s == 1 && e.oneway == -1))
				continue; // a one-way stretch that only leaves here
			float lx, ly;
			leaving(k, s, lx, ly);
			const float drive_x = -lx, drive_y = -ly;
			// on the right of the traffic: y is down, so the right of (dx, dy) is (-dy, dx)
			const float rx = -drive_y, ry = drive_x;
			const float back = nd.setback - 1.0f, side = e.half + 0.9f;
			LightInstance li;
			li.x = q16(nd.x + (lx * back + rx * side) * qpm);
			li.y = q16(nd.y + (ly * back + ry * side) * qpm);
			li.dx = int16_t(std::lround(drive_x * 32767.f));
			li.dy = int16_t(std::lround(drive_y * 32767.f));
			li.group = std::fabs(lx * nd.ax + ly * nd.ay) > 0.7071f ? 0 : 1;
			li.phase = nd.phase;
			// the arm reaches over the approach's lanes
			const float lanes_w = e.oneway ? 2.0f * e.half : e.half;
			li.reach = uint8_t(std::min(255.f, (lanes_w * 0.7f + 0.9f) * 5.0f));
			li.pad = 0;
			out.lights.push_back(li);
		}
	}

	// ---- where the piers may stand: not on another road that passes under the deck
	// (a grid of every stretch's segments, cells of 512 quarter units)
	std::unordered_map<uint64_t, std::vector<uint32_t>> seg_grid; // cell -> point index (segment from it to the next)
	std::vector<uint32_t> seg_edge(net->pts.size() / 2, 0);
	const auto cell_key = [](int64_t cx, int64_t cy) { return (uint64_t(uint32_t(int32_t(cx))) << 32) | uint32_t(int32_t(cy)); };
	std::vector<uint64_t> long_cells;
	for (uint32_t k = 0; k < net->edges.size(); ++k)
	{
		const RoadEdge &e = net->edges[k];
		for (uint32_t i = e.first; i + 1 < e.first + e.count; ++i)
		{
			seg_edge[i] = k;
			const float x0 = net->pts[i * 2], y0 = net->pts[i * 2 + 1], x1 = net->pts[i * 2 + 2], y1 = net->pts[i * 2 + 3];
			const int64_t cx0 = int64_t(std::floor(std::min(x0, x1) / 512.f)) - 1, cx1 = int64_t(std::floor(std::max(x0, x1) / 512.f)) + 1;
			const int64_t cy0 = int64_t(std::floor(std::min(y0, y1) / 512.f)) - 1, cy1 = int64_t(std::floor(std::max(y0, y1) / 512.f)) + 1;
			if ((cx1 - cx0) * (cy1 - cy0) > 400)
			{
				// a long segment: the cells along it and those next to them (as a short one's box is
				// widened by a cell), not every cell of its box; it had been entered in none, and a
				// pier could stand on it
				long_cells.clear();
				cells_on_segment(x0, y0, x1, y1, 512.0, [&](int64_t cx, int64_t cy) {
					for (int64_t qy = cy - 1; qy <= cy + 1; ++qy)
						for (int64_t qx = cx - 1; qx <= cx + 1; ++qx)
							long_cells.push_back(cell_key(qx, qy));
				});
				std::sort(long_cells.begin(), long_cells.end());
				long_cells.erase(std::unique(long_cells.begin(), long_cells.end()), long_cells.end());
				for (const uint64_t c : long_cells)
					seg_grid[c].push_back(i);
				continue;
			}
			for (int64_t cy = cy0; cy <= cy1; ++cy)
				for (int64_t cx = cx0; cx <= cx1; ++cx)
					seg_grid[cell_key(cx, cy)].push_back(i);
		}
	}
	// is a spot (quarter units) clear of every other road lower than `deck` metres there?
	const auto clear_below = [&](uint32_t own, float px, float py, float deck) {
		const auto it = seg_grid.find(cell_key(int64_t(std::floor(px / 512.f)), int64_t(std::floor(py / 512.f))));
		if (it == seg_grid.end())
			return true;
		for (uint32_t i : it->second)
		{
			const uint32_t k = seg_edge[i];
			if (k == own)
				continue;
			const RoadEdge &e2 = net->edges[k];
			const float x0 = net->pts[i * 2], y0 = net->pts[i * 2 + 1], x1 = net->pts[i * 2 + 2], y1 = net->pts[i * 2 + 3];
			const float dx = x1 - x0, dy = y1 - y0, l2 = dx * dx + dy * dy;
			const float t = l2 > 1e-9f ? std::clamp(((px - x0) * dx + (py - y0) * dy) / l2, 0.f, 1.f) : 0.f;
			const float d = std::hypot(px - (x0 + dx * t), py - (y0 + dy * t)) * float(mpq);
			if (d > e2.half + 0.8f)
				continue; // (a pier may stand on a pavement, or in the middle between two carriageways)
			const float s = net->dist[i] + t * (net->dist[i + 1] - net->dist[i]);
			if (edge_lift(e2, s) < deck - 1.0f)
				return false;
		}
		return true;
	};

	// ---- the surfaces
	std::vector<RoadVertex> &V = out.verts;
	std::vector<uint32_t> &I = out.idx;
	// (each stretch's points, heights and normals, kept for the outlines of all of them together)
	struct EdgeGeo
	{
		bool valid = false;
		std::vector<float> x, y, d, lf, nx, ny, nk;
		std::vector<char> over, at_level;
		float most = 0, lowest = 0;
	};
	std::vector<EdgeGeo> geo(net->edges.size());
	for (uint32_t k = 0; k < net->edges.size(); ++k)
	{
		const RoadEdge &e = net->edges[k];
		if (!e.near_home)
			continue;
		// points every 10 m at most, so the strip follows the ground (and a ramp its climb)
		struct Q { float x, y, d; };
		std::vector<Q> q;
		for (uint32_t i = 0; i < e.count; ++i)
		{
			const float x = net->pts[(e.first + i) * 2], y = net->pts[(e.first + i) * 2 + 1], d = net->dist[e.first + i];
			if (i > 0)
			{
				const Q &p = q.back();
				const int steps = int(std::ceil((d - p.d) / 10.0f));
				for (int s = 1; s < steps; ++s)
				{
					const float t = float(s) / float(steps);
					q.push_back({ p.x + (x - p.x) * t, p.y + (y - p.y) * t, p.d + (d - p.d) * t });
				}
			}
			q.push_back({ x, y, d });
		}
		if (q.size() < 2)
			continue;
		// a point where each deck over the railway begins and ends, and where each tunnel mouth stands
		// (4 m outside the outermost tracks it passes under)
		for (int j = 0; j < e.n_bump; ++j)
			for (float cut : { e.bump_a[j], e.bump_b[j], e.bump_a[j] + 3.f, e.bump_b[j] - 3.f })
			{
				if (cut <= 0.5f || cut >= e.length - 0.5f)
					continue;
				size_t i = 0;
				while (i + 1 < q.size() && q[i + 1].d < cut) ++i;
				if (i + 1 >= q.size() || std::fabs(q[i].d - cut) < 0.3f || std::fabs(q[i + 1].d - cut) < 0.3f)
					continue;
				const float t = (cut - q[i].d) / std::max(q[i + 1].d - q[i].d, 1e-6f);
				q.insert(q.begin() + std::ptrdiff_t(i + 1), Q{ q[i].x + (q[i + 1].x - q[i].x) * t, q[i].y + (q[i + 1].y - q[i].y) * t, cut });
			}
		std::vector<float> lf(q.size());
		std::vector<char> over(q.size(), 0); // on a deck over the railway
		std::vector<char> at_level(q.size(), 0); // on a level crossing or its ramps: the land rises to the road, no walls
		float most = 0;
		for (size_t i = 0; i < q.size(); ++i)
		{
			lf[i] = edge_lift(e, q[i].d);
			for (int j = 0; j < e.n_bump; ++j)
			{
				over[i] = over[i] || (e.bump_h[j] > 0.f && !e.bump_level[j] && q[i].d >= e.bump_a[j] - 0.01f && q[i].d <= e.bump_b[j] + 0.01f);
				const float ramp = e.bump_level[j] ? e.bump_h[j] / e.bump_g[j] + 0.5f : 0.f;
				at_level[i] = at_level[i] || (e.bump_level[j] && q[i].d >= e.bump_a[j] - ramp && q[i].d <= e.bump_b[j] + ramp && lf[i] <= kCrossingTop + 0.05f);
			}
			most = std::max(most, at_level[i] ? 0.f : std::fabs(lf[i]));
		}
		// the normals at each point (mitred, capped)
		std::vector<float> nx(q.size()), ny(q.size()), nk(q.size()), tx(q.size()), ty(q.size());
		for (size_t i = 0; i < q.size(); ++i)
		{
			float ax = 0, ay = 0;
			if (i > 0) { const float dx = q[i].x - q[i - 1].x, dy = q[i].y - q[i - 1].y, l = std::hypot(dx, dy); if (l > 1e-6f) { ax += dx / l; ay += dy / l; } }
			if (i + 1 < q.size()) { const float dx = q[i + 1].x - q[i].x, dy = q[i + 1].y - q[i].y, l = std::hypot(dx, dy); if (l > 1e-6f) { ax += dx / l; ay += dy / l; } }
			const float l = std::hypot(ax, ay);
			if (l < 1e-6f) { ax = 1; ay = 0; } else { ax /= l; ay /= l; }
			tx[i] = ax; ty[i] = ay;
			nx[i] = -ay; ny[i] = ax;
			// the mitre: as wide as the segments are, up to twice
			float k2 = 1.0f;
			if (i > 0 && i + 1 < q.size())
			{
				const float dx = q[i + 1].x - q[i].x, dy = q[i + 1].y - q[i].y, ll = std::hypot(dx, dy);
				if (ll > 1e-6f)
					k2 = 1.0f / std::max(0.5f, (nx[i] * -dy + ny[i] * dx) / ll);
			}
			nk[i] = k2;
		}
		{
			EdgeGeo &g = geo[k];
			g.valid = true;
			for (const Q &p : q) { g.x.push_back(p.x); g.y.push_back(p.y); g.d.push_back(p.d); }
			g.lf = lf; g.nx = nx; g.ny = ny; g.nk = nk; g.over = over; g.at_level = at_level; g.most = most;
			g.lowest = *std::min_element(lf.begin(), lf.end());
		}
		const int16_t ax0 = e.bridge ? e.ax0 : 0, ay0 = e.bridge ? e.ay0 : 0, ax1 = e.bridge ? e.ax1 : 0, ay1 = e.bridge ? e.ay1 : 0;
		const uint8_t flags = uint8_t((e.bridge ? 1 : 0) | (e.oneway ? 2 : 0));
		const uint8_t lane_f = uint8_t(std::clamp(std::lround(e.lane_w / std::max(e.half, 0.1f) * 255.f), 1L, 255L));
		// a vertex `across_m` metres from the centre line at point i (or anywhere near it: `px`, `py`)
		const auto put = [&](size_t i, float px, float py, int8_t across, uint8_t part, int16_t lift_cm, uint8_t extra) {
			const Q &p = q[i];
			RoadVertex v;
			v.x = q16(px);
			v.y = q16(py);
			v.cx = q16(p.x);
			v.cy = q16(p.y);
			v.ax0 = ax0; v.ay0 = ay0; v.ax1 = ax1; v.ay1 = ay1;
			const float bt = e.bt0 + (e.bt1 - e.bt0) * (e.length > 0 ? p.d / e.length : 0.f);
			v.t = uint16_t(std::clamp(std::lround(bt * 65535.0f), 0L, 65535L));
			v.u = uint16_t(uint32_t(std::lround(p.d * 10.0f)) & 0xffff);
			v.across = across;
			v.part = part;
			v.cls = e.cls;
			v.end_m = uint8_t(std::min(255.f, std::min(p.d, e.length - p.d)));
			v.lift = lift_cm;
			v.flags = uint8_t(flags | extra | (lf[i] > 0.3f && !at_level[i] ? 8 : 0) | (at_level[i] ? 32 : 0));
			v.lanes = e.lanes;
			v.deck = int16_t(std::clamp(std::lround(lf[i] * 100.0f), -32000L, 32000L));
			v.lane_f = lane_f;
			v.pad = 0;
			V.push_back(v);
		};
		const auto vert = [&](size_t i, float across_m, int8_t across, uint8_t part, int16_t lift_cm, uint8_t extra = 0) {
			const float off = across_m * float(qpm) * nk[i];
			put(i, q[i].x + nx[i] * off, q[i].y + ny[i] * off, across, part, lift_cm, extra);
		};
		// a band from (a0, lift0) to (a1, lift1) across, along points from..to
		const auto band = [&](float a0, int8_t c0, int16_t l0, uint8_t x0, float a1, int8_t c1, int16_t l1, uint8_t x1, uint8_t part, size_t from, size_t to) {
			const uint32_t base = uint32_t(V.size());
			for (size_t i = from; i <= to; ++i)
			{
				vert(i, a0, c0, part, l0, x0);
				vert(i, a1, c1, part, l1, x1);
			}
			for (size_t i = 0; i < to - from; ++i)
			{
				const uint32_t a = base + uint32_t(i * 2);
				I.insert(I.end(), { a, a + 2, a + 1, a + 1, a + 2, a + 3 });
			}
		};
		const size_t last = q.size() - 1;
		band(-e.half, -127, 0, 0, e.half, 127, 0, 0, rpart::asphalt, 0, last);
		++out.roads;
		out.raised += most > 0.3f ? 1 : 0; // (raised, or lowered into an underpass)
		// (pavements with kerbs: from the outlines of all the roads together, below)
		if (e.bridge)
		{
			// a deck: its edges, its parapets, its underside
			++out.bridges;
			for (float sd : { -1.f, 1.f })
			{
				const int8_t c = int8_t(sd * 127);
				const float w = e.half + 0.5f;
				band(sd * e.half, c, 0, 0, sd * w, c, 0, 0, rpart::underside, 0, last);   // a ledge
				band(sd * w, c, -120, 0, sd * w, c, 0, 0, rpart::girder, 0, last);        // the side of the deck
				band(sd * w, c, 0, 0, sd * w, c, 95, 0, rpart::parapet, 0, last);         // the parapet
			}
			band(-e.half - 0.5f, -127, -120, 0, e.half + 0.5f, 127, -120, 0, rpart::underside, 0, last);
			// Piers about every 32 m: a cap beam across under the deck on one or two columns. Not on
			// a road that passes under the deck: moved along a little, or left out. (The shader also
			// leaves out those that would stand less than about 2.5 m tall, or on the railway.)
			// where its columns may stand across the deck: two under a wide deck, else one in the
			// middle, or one moved to a side to stand clear of a road below (in its median, say)
			struct Cols { int n; float a[2]; };
			Cols layouts[6];
			int n_layouts = 0;
			if (e.half > 5.0f)
				layouts[n_layouts++] = { 2, { -(e.half - 2.0f), e.half - 2.0f } };
			layouts[n_layouts++] = { 1, { 0.f, 0.f } };
			for (float side : { 0.4f, -0.4f, 0.8f, -0.8f })
				layouts[n_layouts++] = { 1, { side * std::max(e.half - 1.0f, 0.f), 0.f } };
			for (float d0 = 16.f; d0 < e.length - 8.f; d0 += 32.f)
			{
				float d = -1;
				Cols use = layouts[0];
				for (float shift : { 0.f, 4.f, -4.f, 8.f, -8.f, 12.f, -12.f })
				{
					const float dd = d0 + shift;
					if (dd < 4.f || dd > e.length - 4.f)
						continue;
					size_t i = 0;
					while (i + 1 < q.size() && q[i + 1].d < dd) ++i;
					const size_t j = std::min(i + 1, last);
					const float f = q[j].d > q[i].d ? (dd - q[i].d) / (q[j].d - q[i].d) : 0.f;
					const float px = q[i].x + (q[j].x - q[i].x) * f, py = q[i].y + (q[j].y - q[i].y) * f;
					const float deck_here = edge_lift(e, dd);
					for (int L = 0; L < n_layouts && d < 0; ++L)
					{
						bool ok = true;
						for (int c = 0; c < layouts[L].n && ok; ++c)
							ok = clear_below(k, px + nx[i] * layouts[L].a[c] * float(qpm), py + ny[i] * layouts[L].a[c] * float(qpm), deck_here);
						if (ok) { d = dd; use = layouts[L]; out.piers_moved += (shift != 0.f || L > 0) ? 1 : 0; }
					}
					if (d >= 0)
						break;
				}
				if (d < 0)
				{
					++out.piers_dropped;
					continue;
				}
				size_t i = 0;
				while (i + 1 < q.size() && q[i + 1].d < d) ++i;
				const size_t j = std::min(i + 1, last);
				const size_t at_i = (d - q[i].d) < (q[j].d - d) ? i : j; // its height: the nearer point's
				const float f = q[j].d > q[i].d ? (d - q[i].d) / (q[j].d - q[i].d) : 0.f;
				const float px = q[i].x + (q[j].x - q[i].x) * f, py = q[i].y + (q[j].y - q[i].y) * f;
				const float ux = tx[i], uy = ty[i], vx = nx[i], vy = ny[i];
				// a box of half sizes `ha` along and `hc` across about a spot `ac` metres across, from z0 to z1
				// (lifts in centimetres under the deck; foot: from the ground)
				const auto box = [&](float ac, float ha, float hc, int16_t top_cm, int16_t bottom_cm, bool foot, bool bottom_face) {
					const float bx = px + vx * ac * float(qpm), by = py + vy * ac * float(qpm);
					float cx[4], cy[4];
					for (int c = 0; c < 4; ++c)
					{
						const float sa = (c == 1 || c == 2) ? 1.f : -1.f, sc = (c >= 2) ? 1.f : -1.f;
						cx[c] = bx + (ux * sa * ha + vx * sc * hc) * float(qpm);
						cy[c] = by + (uy * sa * ha + vy * sc * hc) * float(qpm);
					}
					for (int f2 = 0; f2 < 4; ++f2)
					{
						const int a = f2, b = (f2 + 1) & 3;
						const uint32_t base = uint32_t(V.size());
						put(at_i, cx[a], cy[a], 0, rpart::pier, top_cm, 0);
						put(at_i, cx[b], cy[b], 0, rpart::pier, top_cm, 0);
						put(at_i, cx[a], cy[a], 0, rpart::pier, bottom_cm, foot ? 4 : 0);
						put(at_i, cx[b], cy[b], 0, rpart::pier, bottom_cm, foot ? 4 : 0);
						I.insert(I.end(), { base, base + 1, base + 2, base + 2, base + 1, base + 3 });
					}
					if (bottom_face)
					{
						const uint32_t base = uint32_t(V.size());
						for (int c = 0; c < 4; ++c)
							put(at_i, cx[c], cy[c], 0, rpart::pier, bottom_cm, 0);
						I.insert(I.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
					}
				};
				box(0.f, 0.7f, e.half + 0.3f, -120, -230, false, true); // the cap beam
				for (int c = 0; c < use.n; ++c)
					box(use.a[c], 0.55f, use.n == 1 ? 0.9f : 0.6f, -230, 0, true, false); // a column
				++out.piers;
			}
		}
		// (an underpass's walls: from the outline of all of them together, below)
		if (!e.bridge)
		{
			// where it passes under the railway, the railway's deck over it: a slab of concrete at
			// the ground's height, a metre deep, from wall to wall
			for (int jb = 0; jb < e.n_bump; ++jb)
			{
				if (e.bump_h[jb] >= 0.f || !e.bump_rail[jb])
					continue;
				const float d0 = std::max(e.bump_a[jb] + 3.f, 0.f), d1 = std::min(e.bump_b[jb] - 3.f, e.length);
				if (d1 <= d0)
					continue;
				size_t ia = 0, ib = 0;
				while (ia + 1 < q.size() && q[ia].d < d0 - 0.01f) ++ia;
				while (ib + 1 < q.size() && q[ib].d < d1 - 0.01f) ++ib;
				if (ib <= ia)
					continue;
				const float w = e.half + 0.4f;
				band(-w, -127, 0, 16, w, 127, 0, 16, rpart::underside, ia, ib);       // its top
				band(-w, -127, -100, 16, w, 127, -100, 16, rpart::underside, ia, ib); // its underside
			}
		}
		if (e.bridge)
		{
		}
		else if (most > 0.3f && *std::max_element(lf.begin(), lf.end()) > 0.3f)
		{
			// a ramp: its walls from the outlines of all of them together (below); here the underside
			// of its deck where it passes over the railway
			size_t a = 0;
			while (a < last)
			{
				if (!over[a] || !over[a + 1]) { ++a; continue; }
				size_t b = a;
				while (b + 1 <= last && over[b + 1]) ++b;
				band(-e.half - 0.4f, -127, -120, 0, e.half + 0.4f, 127, -120, 0, rpart::underside, a, b);
				a = b;
			}
		}
	}

	// ---- Pavements, and the walls of underpasses and ramps: from the outlines of the roads together.
	// (Built stretch by stretch, each cut off where another road met it, a pavement ran on across a
	// road the map's lines crossed without a shared point, and at a junction lowered into an
	// underpass each stretch's walls stood in the others' lanes, their mitres jutting out.)
	// A pavement is its strip less every road's asphalt; an underpass's walls stand along the
	// outline of all the lowered roads together, a ramp's along the outline of all the raised ones,
	// and where the outline crosses a road (where a stretch goes on lowered or raised beyond it) none.
	{
		namespace C2 = Clipper2Lib;
		// every stretch's segments in cells (quarter units), for the road nearest a spot
		// (a flat grid over the tile and a little beyond: every stretch built lies in it)
		const float cellq = 128.f, grid0 = -1024.f;
		const int64_t gside = 144;
		const auto ckey = [&](int64_t cx, int64_t cy) -> int64_t {
			cx -= int64_t(grid0 / cellq); cy -= int64_t(grid0 / cellq);
			return cx < 0 || cy < 0 || cx >= gside || cy >= gside ? -1 : cy * gside + cx;
		};
		std::vector<std::vector<uint32_t>> grid(size_t(gside * gside)); // cell -> point index i (the segment from it to the next)
		std::vector<uint32_t> edge_at(net->pts.size() / 2, 0);
		for (uint32_t k = 0; k < net->edges.size(); ++k)
		{
			const RoadEdge &e = net->edges[k];
			if (!e.near_home)
				continue; // (what is built is near this tile: so are the roads it looks for)
			for (uint32_t i = e.first; i + 1 < e.first + e.count; ++i)
			{
				edge_at[i] = k;
				const float x0 = net->pts[i * 2], y0 = net->pts[i * 2 + 1], x1 = net->pts[i * 2 + 2], y1 = net->pts[i * 2 + 3];
				// the cells along it, and those beside them
				const int steps = int(std::ceil(std::hypot(x1 - x0, y1 - y0) / (cellq * 0.5f))) + 1;
				for (int st = 0; st <= steps; ++st)
				{
					const float f = float(st) / float(steps);
					const int64_t mx = int64_t(std::floor((x0 + (x1 - x0) * f) / cellq)), my = int64_t(std::floor((y0 + (y1 - y0) * f) / cellq));
					for (int64_t cy = my - 1; cy <= my + 1; ++cy)
						for (int64_t cx = mx - 1; cx <= mx + 1; ++cx)
						{
							const int64_t c = ckey(cx, cy);
							if (c >= 0 && (grid[size_t(c)].empty() || grid[size_t(c)].back() != i))
								grid[size_t(c)].push_back(i);
						}
				}
			}
		}
		// the point of a stretch's centre line nearest a spot (of the stretches `ok` takes)
		struct Near { int32_t k = -1; float s = 0, d = 1e9f, side = 0, tx = 1, ty = 0; bool at_end = false; };
		// (segment i of stretch k against the best so far, by the square of the distance in quarter units)
		const auto try_segment = [&](uint32_t k, uint32_t i, double px, double py, Near &best, double &best2) {
			const double x0 = net->pts[i * 2], y0 = net->pts[i * 2 + 1], dx = net->pts[i * 2 + 2] - x0, dy = net->pts[i * 2 + 3] - y0;
			const double l2 = dx * dx + dy * dy;
			const double t = l2 > 1e-9 ? std::clamp(((px - x0) * dx + (py - y0) * dy) / l2, 0.0, 1.0) : 0.0;
			const double ex = px - (x0 + dx * t), ey = py - (y0 + dy * t), d2 = ex * ex + ey * ey;
			if (d2 >= best2)
				return;
			best2 = d2;
			const RoadEdge &e = net->edges[k];
			const double l = std::sqrt(std::max(l2, 1e-12));
			best.k = int32_t(k);
			best.s = float(net->dist[i] + t * (net->dist[i + 1] - net->dist[i]));
			best.d = float(std::sqrt(d2) * mpq);
			best.side = float(dx * (py - y0) - dy * (px - x0)) > 0.f ? 1.f : -1.f;
			best.tx = float(dx / l); best.ty = float(dy / l);
			best.at_end = best.s < 0.5f || best.s > e.length - 0.5f;
		};
		const auto nearest = [&](double px, double py, const auto &ok) {
			Near best;
			double best2 = 1e300;
			const int64_t c = ckey(int64_t(std::floor(px / cellq)), int64_t(std::floor(py / cellq)));
			if (c < 0)
				return best;
			for (uint32_t i : grid[size_t(c)])
				if (ok(edge_at[i]))
					try_segment(edge_at[i], i, px, py, best, best2);
			return best;
		};
		// ... of one stretch
		const auto nearest_on = [&](uint32_t k, double px, double py) {
			Near best;
			double best2 = 1e300;
			const RoadEdge &e = net->edges[k];
			for (uint32_t i = e.first; i + 1 < e.first + e.count; ++i)
				try_segment(k, i, px, py, best, best2);
			return best;
		};
		const auto on_ground = [&](uint32_t k) { return !net->edges[k].bridge; };
		// a vertex at a spot (quarter units), its height that of the road at the nearest point of stretch n.k
		const auto at_spot = [&](double px, double py, const Near &n, int8_t across, uint8_t part, int16_t lift_cm, uint8_t extra) {
			const RoadEdge &e = net->edges[size_t(n.k)];
			uint32_t i = e.first;
			while (i + 2 < e.first + e.count && net->dist[i + 1] < n.s)
				++i;
			const float d0 = net->dist[i], d1 = net->dist[i + 1], f = d1 > d0 ? std::clamp((n.s - d0) / (d1 - d0), 0.f, 1.f) : 0.f;
			const float cx = net->pts[i * 2] + (net->pts[i * 2 + 2] - net->pts[i * 2]) * f, cy = net->pts[i * 2 + 1] + (net->pts[i * 2 + 3] - net->pts[i * 2 + 1]) * f;
			const float l = edge_lift(e, n.s);
			// on a level crossing's rise the land rises with the road
			bool level = false;
			for (int j = 0; j < e.n_bump; ++j)
			{
				const float ramp = e.bump_level[j] ? e.bump_h[j] / e.bump_g[j] + 0.5f : 0.f;
				level = level || (e.bump_level[j] && n.s >= e.bump_a[j] - ramp && n.s <= e.bump_b[j] + ramp && l <= kCrossingTop + 0.05f);
			}
			RoadVertex v{};
			v.x = q16(px); v.y = q16(py);
			v.cx = q16(cx); v.cy = q16(cy);
			v.t = 0;
			v.u = uint16_t(uint32_t(std::lround(n.s * 10.0f)) & 0xffff);
			v.across = across;
			v.part = part;
			v.cls = e.cls;
			v.end_m = uint8_t(std::min(255.f, std::max(0.f, std::min(n.s, e.length - n.s))));
			v.lift = lift_cm;
			v.flags = uint8_t((e.oneway ? 2 : 0) | extra | (l > 0.3f && !level ? 8 : 0) | (level ? 32 : 0));
			v.lanes = e.lanes;
			v.deck = int16_t(std::clamp(std::lround(l * 100.0f), -32000L, 32000L));
			v.lane_f = uint8_t(std::clamp(std::lround(e.lane_w / std::max(e.half, 0.1f) * 255.f), 1L, 255L));
			V.push_back(v);
		};
		// a strip along a stretch between its points a..b, from `in` to `out` metres across its centre line
		const auto strip = [&](const EdgeGeo &g, size_t a, size_t b, float in, float out_m) {
			C2::PathD p;
			for (size_t i = a; i <= b; ++i)
				p.push_back({ g.x[i] + g.nx[i] * out_m * float(qpm) * g.nk[i], g.y[i] + g.ny[i] * out_m * float(qpm) * g.nk[i] });
			for (size_t i = b + 1; i-- > a;)
				p.push_back({ g.x[i] + g.nx[i] * in * float(qpm) * g.nk[i], g.y[i] + g.ny[i] * in * float(qpm) * g.nk[i] });
			// (all one way round: unions are taken by the non-zero rule, and a strip the other way round
			// than one it overlaps took that one away)
			if (C2::Area(p) < 0)
				std::reverse(p.begin(), p.end());
			return p;
		};
		// each stretch's box (quarter units), wide enough for its pavements
		struct Box { double x0, y0, x1, y1; };
		std::vector<Box> box(net->edges.size(), Box{ 1e30, 1e30, -1e30, -1e30 });
		for (uint32_t k = 0; k < net->edges.size(); ++k)
		{
			if (!geo[k].valid)
				continue;
			const double r = (net->edges[k].half + 4.0) * qpm;
			for (size_t i = 0; i < geo[k].x.size(); ++i)
			{
				box[k].x0 = std::min(box[k].x0, double(geo[k].x[i]) - r); box[k].x1 = std::max(box[k].x1, double(geo[k].x[i]) + r);
				box[k].y0 = std::min(box[k].y0, double(geo[k].y[i]) - r); box[k].y1 = std::max(box[k].y1, double(geo[k].y[i]) + r);
			}
		}
		const auto overlap = [&](const Box &a, const Box &b) { return a.x0 <= b.x1 && b.x0 <= a.x1 && a.y0 <= b.y1 && b.y0 <= a.y1; };
		// A junction on the ground: the asphalt between the ends of the stretches that meet there (their
		// strips end square at its middle, and at an angle left a wedge of the land between them at its
		// corners): the hull of their ends and of their asphalt a little way in.
		struct Apron { C2::PathD hull; Box box; uint32_t node; };
		std::vector<Apron> aprons;
		for (uint32_t ni = 0; ni < uint32_t(NN); ++ni)
		{
			if (at[ni].size() < 2 || std::fabs(net->nodes[ni].lift) > 0.3f)
				continue;
			std::vector<std::pair<double, double>> p;
			for (uint32_t k : at[ni])
			{
				const RoadEdge &e = net->edges[k];
				const EdgeGeo &g = geo[k];
				if (!g.valid || e.bridge || g.x.size() < 2)
					continue;
				const size_t last = g.x.size() - 1;
				const bool from_start = e.node[0] == int32_t(ni);
				const float reach = std::min(e.half * 1.2f, e.length * 0.5f);
				size_t j = from_start ? 0 : last;
				while (from_start ? (j < last && g.d[j] < reach) : (j > 0 && e.length - g.d[j] < reach))
					from_start ? ++j : --j;
				for (size_t i : { from_start ? size_t(0) : last, j })
					for (float sd : { -1.f, 1.f })
						p.push_back({ g.x[i] + g.nx[i] * sd * e.half * float(qpm) * g.nk[i], g.y[i] + g.ny[i] * sd * e.half * float(qpm) * g.nk[i] });
			}
			if (p.size() < 6)
				continue;
			// the hull (Andrew's monotone chain)
			std::sort(p.begin(), p.end());
			std::vector<std::pair<double, double>> h(p.size() * 2);
			size_t n = 0;
			const auto turn = [](const std::pair<double, double> &o, const std::pair<double, double> &a, const std::pair<double, double> &b) {
				return (a.first - o.first) * (b.second - o.second) - (a.second - o.second) * (b.first - o.first);
			};
			for (size_t i = 0; i < p.size(); ++i)
			{
				while (n >= 2 && turn(h[n - 2], h[n - 1], p[i]) <= 0) --n;
				h[n++] = p[i];
			}
			for (size_t i = p.size() - 1, t = n + 1; i-- > 0;)
			{
				while (n >= t && turn(h[n - 2], h[n - 1], p[i]) <= 0) --n;
				h[n++] = p[i];
			}
			if (n < 4)
				continue;
			Apron a;
			// (turned the way the strips are: see strip)
			a.node = ni;
			a.box = Box{ 1e30, 1e30, -1e30, -1e30 };
			for (size_t i = 0; i + 1 < n; ++i)
			{
				a.hull.push_back({ h[i].first, h[i].second });
				a.box.x0 = std::min(a.box.x0, h[i].first); a.box.x1 = std::max(a.box.x1, h[i].first);
				a.box.y0 = std::min(a.box.y0, h[i].second); a.box.y1 = std::max(a.box.y1, h[i].second);
			}
			if (C2::Area(a.hull) < 0)
				std::reverse(a.hull.begin(), a.hull.end());
			aprons.push_back(std::move(a));
		}
		// drawn as asphalt (no markings: a junction's), each corner as high as the nearest of its stretches
		for (const Apron &a : aprons)
		{
			const uint32_t ni = a.node;
			const auto meets = [&](uint32_t k) { return net->edges[k].node[0] == int32_t(ni) || net->edges[k].node[1] == int32_t(ni); };
			const uint32_t base = uint32_t(V.size());
			bool ok = true;
			for (const C2::PointD &q2 : a.hull)
			{
				const Near n = nearest(q2.x, q2.y, meets);
				if (n.k < 0) { ok = false; break; }
				at_spot(q2.x, q2.y, n, 0, rpart::asphalt, 0, 0);
				V.back().end_m = 0;
			}
			if (!ok)
			{
				V.resize(base);
				continue;
			}
			for (uint32_t i = 1; i + 1 < a.hull.size(); ++i)
				I.insert(I.end(), { base, base + i, base + i + 1 });
		}
		// the asphalt of the roads on the ground near a stretch (its own too, `margin` metres wider), and
		// of the junctions there
		// (the stretches built on the ground by cells of 2048 quarter units, for those near a spot)
		std::unordered_map<int64_t, std::vector<uint32_t>> built_in;
		const auto bkey = [](int64_t cx, int64_t cy) { return cy * 1048576 + cx; };
		for (uint32_t k2 = 0; k2 < net->edges.size(); ++k2)
		{
			const RoadEdge &e2 = net->edges[k2];
			if (!geo[k2].valid || e2.bridge || geo[k2].x.size() < 2)
				continue;
			for (int64_t cy = int64_t(std::floor(box[k2].y0 / 2048.0)); cy <= int64_t(std::floor(box[k2].y1 / 2048.0)); ++cy)
				for (int64_t cx = int64_t(std::floor(box[k2].x0 / 2048.0)); cx <= int64_t(std::floor(box[k2].x1 / 2048.0)); ++cx)
					built_in[bkey(cx, cy)].push_back(k2);
		}
		std::vector<uint32_t> seen_k(net->edges.size(), UINT32_MAX);
		uint32_t seen_stamp = 0;
		const auto asphalt_in = [&](const Box &b, float margin) {
			C2::PathsD clip;
			++seen_stamp;
			for (int64_t cy = int64_t(std::floor(b.y0 / 2048.0)); cy <= int64_t(std::floor(b.y1 / 2048.0)); ++cy)
				for (int64_t cx = int64_t(std::floor(b.x0 / 2048.0)); cx <= int64_t(std::floor(b.x1 / 2048.0)); ++cx)
				{
					const auto it = built_in.find(bkey(cx, cy));
					if (it == built_in.end())
						continue;
					for (uint32_t k2 : it->second)
					{
						if (seen_k[k2] == seen_stamp || !overlap(b, box[k2]))
							continue;
						seen_k[k2] = seen_stamp;
						// only the part of it within the box (and a point beyond at either end)
						const EdgeGeo &g2 = geo[k2];
						size_t a = SIZE_MAX, z = 0;
						for (size_t i = 0; i < g2.x.size(); ++i)
							if (g2.x[i] >= b.x0 && g2.x[i] <= b.x1 && g2.y[i] >= b.y0 && g2.y[i] <= b.y1)
							{
								a = std::min(a, i);
								z = i;
							}
						if (a == SIZE_MAX)
						{
							// none of its points in the box: a long piece of it may still cross it
							a = 0;
							z = g2.x.size() - 1;
						}
						else
						{
							a = a > 0 ? a - 1 : 0;
							z = std::min(z + 1, g2.x.size() - 1);
						}
						if (z > a)
							clip.push_back(strip(g2, a, z, -(net->edges[k2].half + margin), net->edges[k2].half + margin));
					}
				}
			for (const Apron &a : aprons)
				if (overlap(b, a.box))
					clip.push_back(a.hull);
			return clip;
		};
		const auto asphalt_near = [&](uint32_t k, float margin) { return asphalt_in(box[k], margin); };
		// the polygons of a tree, each with its holes, as surfaces of a part at the height of stretch k's
		// road (each vertex at that of its nearest point): triangulated
		const auto fill = [&](const C2::PolyTreeD &tree, uint32_t k, uint8_t part, int16_t lift_cm, double least_m2, const auto &on_ring) {
			std::vector<const C2::PolyPathD *> stack;
			for (const auto &child : tree)
				stack.push_back(child.get());
			while (!stack.empty())
			{
				const C2::PolyPathD *outer = stack.back();
				stack.pop_back();
				for (const auto &hole : *outer)
					for (const auto &inner : *hole)
						stack.push_back(inner.get());
				if (std::fabs(C2::Area(outer->Polygon())) * mpq * mpq < least_m2)
					continue;
				std::vector<detail::P2> pts;
				std::vector<uint32_t> start;
				const auto add_ring = [&](const C2::PathD &r) {
					start.push_back(uint32_t(pts.size()));
					for (const C2::PointD &q2 : r)
						pts.push_back({ q2.x, q2.y });
				};
				add_ring(outer->Polygon());
				for (const auto &hole : *outer)
					add_ring(hole->Polygon());
				start.push_back(uint32_t(pts.size()));
				std::vector<uint32_t> tris;
				triangulate(pts, start, tris);
				if (tris.empty())
					continue;
				const uint32_t base = uint32_t(V.size());
				bool placed = true;
				for (const detail::P2 &q2 : pts)
				{
					Near n = k != UINT32_MAX ? nearest_on(k, q2.x, q2.y) : nearest(q2.x, q2.y, [&](uint32_t k2) { return !net->edges[k2].bridge && geo[k2].valid && geo[k2].most < 0.3f; });
					if (n.k < 0)
						n = nearest(q2.x, q2.y, on_ground);
					if (n.k < 0)
					{
						placed = false; // (no road near enough to stand on: left out)
						break;
					}
					at_spot(q2.x, q2.y, n, int8_t(n.side * 127.f), part, lift_cm, 0);
				}
				if (!placed)
				{
					V.resize(base);
					continue;
				}
				for (uint32_t t : tris)
					I.push_back(base + t);
				on_ring(outer->Polygon());
				for (const auto &hole : *outer)
					on_ring(hole->Polygon());
			}
		};
		const auto quad = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d) { I.insert(I.end(), { a, b, c, b, d, c }); };

		// pavements: the stretches' strips beside their asphalt less every road's asphalt (the stretches
		// of a cell of some 300 m at a time: one by one, the clipping cost more in setting up than in
		// clipping); a kerb along where what is left meets a road
		std::unordered_map<int64_t, std::vector<uint32_t>> pave_cells;
		for (uint32_t k = 0; k < net->edges.size(); ++k)
		{
			const RoadEdge &e = net->edges[k];
			const EdgeGeo &g = geo[k];
			if (!g.valid || road_class(e.cls).pavement <= 0 || e.raised || g.most >= 0.3f || g.x.size() < 2)
				continue;
			pave_cells[bkey(int64_t(std::floor((box[k].x0 + box[k].x1) * 0.5 / 2048.0)), int64_t(std::floor((box[k].y0 + box[k].y1) * 0.5 / 2048.0)))].push_back(k);
		}
		for (const auto &cell : pave_cells)
		{
			C2::PathsD band;
			Box cb{ 1e30, 1e30, -1e30, -1e30 };
			for (uint32_t k : cell.second)
			{
				const RoadEdge &e = net->edges[k];
				const EdgeGeo &g = geo[k];
				const RoadClassInfo &ci = road_class(e.cls);
				const size_t last = g.x.size() - 1;
				band.push_back(strip(g, 0, last, e.half, e.half + ci.pavement));
				band.push_back(strip(g, 0, last, -(e.half + ci.pavement), -e.half));
				cb.x0 = std::min(cb.x0, box[k].x0); cb.y0 = std::min(cb.y0, box[k].y0);
				cb.x1 = std::max(cb.x1, box[k].x1); cb.y1 = std::max(cb.y1, box[k].y1);
			}
			C2::ClipperD c(2);
			c.AddSubject(band);
			c.AddClip(asphalt_in(cb, 0.02f));
			C2::PolyTreeD tree;
			c.Execute(C2::ClipType::Difference, C2::FillRule::NonZero, tree);
			fill(tree, UINT32_MAX, rpart::pavement, 15, 0.4, [&](const C2::PathD &ring) {
				// the kerb's face where the pavement's edge runs along a road's edge
				const size_t n = ring.size();
				std::vector<Near> at_pt(n);
				for (size_t j = 0; j < n; ++j)
					at_pt[j] = nearest(ring[j].x, ring[j].y, on_ground);
				for (size_t j = 0; j < n; ++j)
				{
					const C2::PointD &p0 = ring[j], &p1 = ring[(j + 1) % n];
					const Near &a = at_pt[j], &b = at_pt[(j + 1) % n];
					if (a.k < 0 || b.k < 0)
						continue;
					const float ea = a.d - net->edges[size_t(a.k)].half, eb = b.d - net->edges[size_t(b.k)].half;
					if (std::fabs(ea) > 0.3f || std::fabs(eb) > 0.3f)
						continue;
					const uint32_t base = uint32_t(V.size());
					at_spot(p0.x, p0.y, a, int8_t(a.side * 127.f), rpart::kerb, 0, 0);
					at_spot(p1.x, p1.y, b, int8_t(b.side * 127.f), rpart::kerb, 0, 0);
					at_spot(p0.x, p0.y, a, int8_t(a.side * 127.f), rpart::kerb, 15, 0);
					at_spot(p1.x, p1.y, b, int8_t(b.side * 127.f), rpart::kerb, 15, 0);
					quad(base, base + 1, base + 2, base + 3);
				}
			});
		}

		// the runs of a stretch where `in_run` holds at its points (with the point before and after)
		const auto runs_of = [&](const EdgeGeo &g, const auto &in_run, auto &&each) {
			const size_t last = g.x.size() - 1;
			size_t i = 0;
			while (i <= last)
			{
				while (i <= last && !in_run(i) && !(i + 1 <= last && in_run(i + 1))) ++i;
				if (i > last)
					break;
				size_t j = i;
				while (j + 1 <= last && (in_run(j + 1) || in_run(j))) ++j;
				if (j > i)
					each(i, j);
				i = j + 1;
			}
		};
		// Walls along the outline of runs: of every stretch `take` takes, the runs `in_run` gives.
		// `wall` makes the wall of a piece of the outline between two spots (their nearest points n0,
		// n1 on the stretches, and `out_x`, `out_y` the way out of the outline).
		const auto outline_walls = [&](const auto &take, const auto &in_run_of, float min_h, bool lowered, const auto &wall) {
			C2::PathsD pieces;
			for (uint32_t k = 0; k < net->edges.size(); ++k)
			{
				const EdgeGeo &g = geo[k];
				if (!g.valid || !take(k) || g.x.size() < 2)
					continue;
				const RoadEdge &e = net->edges[k];
				runs_of(g, [&](size_t i) { return in_run_of(k, i); }, [&](size_t a, size_t b) {
					pieces.push_back(strip(g, a, b, -(e.half + 0.4f), e.half + 0.4f));
					// the strip between the asphalt and the wall: at the road's height (the ledge of a
					// ramp's wall, the floor of an underpass beside the road), less every road's asphalt
					C2::ClipperD c(2);
					c.AddSubject(C2::PathsD{ strip(g, a, b, e.half - 0.05f, e.half + 0.4f), strip(g, a, b, -(e.half + 0.4f), -(e.half - 0.05f)) });
					c.AddClip(asphalt_near(k, 0.0f));
					C2::PolyTreeD tree;
					c.Execute(C2::ClipType::Difference, C2::FillRule::NonZero, tree);
					fill(tree, k, rpart::underside, 0, 0.05, [](const C2::PathD &) {});
				});
			}
			const C2::PathsD outline = C2::Union(pieces, C2::FillRule::NonZero, 2);
			for (const C2::PathD &ring : outline)
			{
				const size_t n = ring.size();
				for (size_t j = 0; j < n; ++j)
				{
					const C2::PointD &p0 = ring[j], &p1 = ring[(j + 1) % n];
					const double sx = p1.x - p0.x, sy = p1.y - p0.y, sl = std::hypot(sx, sy);
					if (sl * mpq < 0.02)
						continue;
					const Near m = nearest((p0.x + p1.x) * 0.5, (p0.y + p1.y) * 0.5, take);
					if (m.k < 0)
						continue;
					const float h = edge_lift(net->edges[size_t(m.k)], m.s);
					if ((lowered ? -h : h) < min_h)
						continue; // shallow: the land meets the road there
					// across the end of a stretch where it goes on beyond (into a bridge, say): no wall
					if (m.at_end && std::fabs((sx * m.tx + sy * m.ty) / sl) < 0.5)
						continue;
					// well inside another road on the ground at another height (the map's roads overlap
					// there): none in its lanes
					{
						bool inside_other = false;
						for (const C2::PointD &pt : { p0, p1, C2::PointD{ (p0.x + p1.x) * 0.5, (p0.y + p1.y) * 0.5 } })
						{
							const Near o = nearest(pt.x, pt.y, [&](uint32_t k2) { return on_ground(k2) && !take(k2); });
							inside_other = inside_other || (o.k >= 0 && o.d < net->edges[size_t(o.k)].half - 1.5f && std::fabs(edge_lift(net->edges[size_t(o.k)], o.s) - h) > 1.5f);
						}
						if (inside_other)
							continue;
					}
					const Near n0 = nearest(p0.x, p0.y, take), n1 = nearest(p1.x, p1.y, take);
					if (n0.k < 0 || n1.k < 0)
						continue;
					// the outline runs with the inside on its left (Clipper's outer rings positive, holes
					// negative): out is to the right
					wall(p0, p1, n0, n1, m, float(sy / sl), float(-sx / sl));
				}
			}
		};
		// an underpass: a retaining wall from the road up to the land, a parapet over the land and a
		// coping beside it (none under the railway: its deck spans the cut there)
		const auto under_rail = [&](const Near &n) {
			const RoadEdge &e = net->edges[size_t(n.k)];
			for (int jb = 0; jb < e.n_bump; ++jb)
				if (e.bump_rail[jb] && e.bump_h[jb] < 0.f && n.s > e.bump_a[jb] + 3.f - 0.01f && n.s < e.bump_b[jb] - 3.f + 0.01f)
					return true;
			return false;
		};
		outline_walls([&](uint32_t k) { return !net->edges[k].bridge && geo[k].valid && geo[k].lowest < -0.3f; },
			[&](uint32_t k, size_t i) { return geo[k].lf[i] < -0.3f; }, 0.35f, true,
			[&](const C2::PointD &p0, const C2::PointD &p1, const Near &n0, const Near &n1, const Near &m, float ox, float oy) {
				const int8_t c0 = int8_t(n0.side * 127.f), c1 = int8_t(n1.side * 127.f);
				uint32_t base = uint32_t(V.size());
				at_spot(p0.x, p0.y, n0, c0, rpart::wall, 0, 0);
				at_spot(p1.x, p1.y, n1, c1, rpart::wall, 0, 0);
				at_spot(p0.x, p0.y, n0, c0, rpart::wall, 0, 16);
				at_spot(p1.x, p1.y, n1, c1, rpart::wall, 0, 16);
				quad(base, base + 1, base + 2, base + 3);
				if (under_rail(m))
					return;
				base = uint32_t(V.size());
				at_spot(p0.x, p0.y, n0, c0, rpart::parapet, 0, 16);
				at_spot(p1.x, p1.y, n1, c1, rpart::parapet, 0, 16);
				at_spot(p0.x, p0.y, n0, c0, rpart::parapet, 100, 16);
				at_spot(p1.x, p1.y, n1, c1, rpart::parapet, 100, 16);
				quad(base, base + 1, base + 2, base + 3);
				const double reach = 3.0 * qpm;
				base = uint32_t(V.size());
				at_spot(p0.x, p0.y, n0, c0, rpart::pavement, 0, 16);
				at_spot(p1.x, p1.y, n1, c1, rpart::pavement, 0, 16);
				at_spot(p0.x + ox * reach, p0.y + oy * reach, n0, c0, rpart::pavement, 0, 16);
				at_spot(p1.x + ox * reach, p1.y + oy * reach, n1, c1, rpart::pavement, 0, 16);
				quad(base, base + 1, base + 2, base + 3);
			});
		// a ramp on the ground: a wall down to the land and a parapet above the road; over the railway
		// the deck's edge instead of a wall (the trains pass under it)
		outline_walls([&](uint32_t k) { return !net->edges[k].bridge && geo[k].valid && geo[k].most > 0.3f; },
			[&](uint32_t k, size_t i) { return geo[k].lf[i] > 0.3f && !geo[k].at_level[i]; }, 0.35f, false,
			[&](const C2::PointD &p0, const C2::PointD &p1, const Near &n0, const Near &n1, const Near &m, float, float) {
				const int8_t c0 = int8_t(n0.side * 127.f), c1 = int8_t(n1.side * 127.f);
				// over the railway at the middle of this piece?
				const EdgeGeo &g = geo[size_t(m.k)];
				size_t i = 0;
				while (i + 1 < g.d.size() && g.d[i + 1] < m.s) ++i;
				const bool over_rail = g.over[i] && g.over[std::min(i + 1, g.d.size() - 1)];
				uint32_t base = uint32_t(V.size());
				if (over_rail)
				{
					at_spot(p0.x, p0.y, n0, c0, rpart::girder, -120, 0);
					at_spot(p1.x, p1.y, n1, c1, rpart::girder, -120, 0);
				}
				else
				{
					at_spot(p0.x, p0.y, n0, c0, rpart::wall, 0, 4);
					at_spot(p1.x, p1.y, n1, c1, rpart::wall, 0, 4);
				}
				at_spot(p0.x, p0.y, n0, c0, over_rail ? rpart::girder : rpart::wall, 0, 0);
				at_spot(p1.x, p1.y, n1, c1, over_rail ? rpart::girder : rpart::wall, 0, 0);
				quad(base, base + 1, base + 2, base + 3);
				base = uint32_t(V.size());
				at_spot(p0.x, p0.y, n0, c0, rpart::parapet, 0, 0);
				at_spot(p1.x, p1.y, n1, c1, rpart::parapet, 0, 0);
				at_spot(p0.x, p0.y, n0, c0, rpart::parapet, 95, 0);
				at_spot(p1.x, p1.y, n1, c1, rpart::parapet, 95, 0);
				quad(base, base + 1, base + 2, base + 3);
			});
	}
	out.net = net;
}

// ---- traffic -------------------------------------------------------------------------------
// One car, where it is at a moment: on a stretch, its place and heading (quarter units), the
// point of the centre line beside it, how far along a bridge it is, how high the road stands
// there, its kind and colour, whether it is braking.
struct CarPlace { float x, y, hx, hy, cx, cy; uint32_t edge; float bt, lift; uint8_t kind, colour, brake, lane; float speed = 0; uint32_t id = 0; }; // speed: m/s now; id: the same car from frame to frame

constexpr double kLightCycle = 60.0; // seconds: group 0 green for the first 45 %, then group 1

// whether the approach of `group` at a junction of `phase` shows red (or amber) at time `t`;
// and if so, when it turns green again
inline bool light_red(double t, uint8_t phase, uint8_t group, double &green_at)
{
	const double P = kLightCycle;
	double tau = std::fmod(t + phase / 256.0 * P + (group ? 0.5 * P : 0.0), P);
	if (tau < 0) tau += P;
	if (tau < 0.45 * P)
		return false;
	green_at = t + (P - tau);
	return true;
}

// The cars on a stretch at time `t` (seconds), appended to `out`. `density`: 0..1+, how busy.
inline void cars_on_edge(const RoadNet &net, uint32_t k, double t, double density, std::vector<CarPlace> &out, size_t most)
{
	const RoadEdge &e = net.edges[k];
	const RoadClassInfo &ci = road_class(e.cls);
	if (density <= 0.01 || e.length < 2.0f)
		return;
	const double v = ci.speed, h = ci.headway / density;
	for (int dir = 0; dir < 2; ++dir)
	{
		if ((dir == 0 && e.oneway == -1) || (dir == 1 && e.oneway == 1))
			continue;
		const int lanes = std::max(1, int(e.lanes));
		const int32_t to_node = e.node[dir == 0 ? 1 : 0];
		const RoadNode &nd = net.nodes[size_t(to_node)];
		const double L = e.length;
		// the light at the end, if any, and which group this approach is in
		bool lit = nd.light && e.cls <= rclass::minor;
		uint8_t group = 0;
		if (lit)
		{
			const uint32_t a = dir == 0 ? e.first + e.count - 1 : e.first, b = dir == 0 ? e.first + e.count - 2 : e.first + 1;
			float lx = net.pts[b * 2] - net.pts[a * 2], ly = net.pts[b * 2 + 1] - net.pts[a * 2 + 1];
			const float l = std::hypot(lx, ly);
			if (l > 1e-6f) { lx /= l; ly /= l; }
			group = std::fabs(lx * nd.ax + ly * nd.ay) > 0.7071f ? 0 : 1;
		}
		const double stop0 = lit ? std::max(0.0, L - double(nd.setback)) : L;
		for (int lane = 0; lane < lanes; ++lane)
		{
			const uint32_t seed = rdetail::mix(k * 2654435761u ^ uint32_t(dir * 7 + lane * 131) * 40503u);
			const double t0 = (seed & 0xffff) / 65535.0 * h;
			const double lv = v * (0.85 + 0.3 * ((seed >> 16) & 0xff) / 255.0);
			// how long ago a car can have entered and still be on it (one that met no light is gone after L / lv)
			const double span = L / lv + (lit ? kLightCycle + 20.0 : 0.5);
			const int64_t kmax = int64_t(std::floor((t - t0) / h)), kmin = int64_t(std::floor((t - t0 - span) / h));
			for (int64_t c = kmin; c <= kmax; ++c)
			{
				if (out.size() >= most)
					return;
				const double enter = t0 + double(c) * h;
				if (enter > t)
					continue;
				// some beats have no car: the flow is not a parade
				const uint32_t cs = rdetail::mix(seed ^ uint32_t(c * 2246822519LL));
				if ((cs & 255u) < 70u)
					continue;
				double s;
				bool brake = false;
				const double arrive = enter + stop0 / lv;
				double green = 0;
				if (lit && light_red(arrive, nd.phase, group, green))
				{
					// stopped in the queue of this red: behind those that came before it in it
					const double red_from = green - 0.55 * kLightCycle;
					const int q = int(std::floor(std::max(0.0, arrive - red_from) / h));
					const double S = std::max(0.0, stop0 - 7.0 * q);
					const double reach = enter + S / lv, go = green + 1.6 * q;
					if (t < reach) s = (t - enter) * lv;
					else if (t < go) { s = S; brake = true; }
					else s = S + (t - go) * lv;
				}
				else
					s = (t - enter) * lv;
				if (s < 0 || s >= L)
					continue;
				const double sd = dir == 0 ? s : L - s;
				bool buried = false;
				for (int c2 = 0; c2 < e.n_cov; ++c2)
					buried = buried || (sd >= e.cov_a[c2] && sd <= e.cov_b[c2] && std::fabs(edge_lift(e, float(sd))) < 1.5f);
				if (buried)
					continue; // (under the railway's bed: the player built the track over this road)
				// where that is on the stretch
				uint32_t i = e.first;
				while (i + 1 < e.first + e.count && net.dist[i + 1] < sd) ++i;
				const uint32_t j = std::min(i + 1, e.first + e.count - 1);
				const double seg = std::max(1e-6, double(net.dist[j] - net.dist[i]));
				const double f = std::clamp((sd - net.dist[i]) / seg, 0.0, 1.0);
				float hx = net.pts[j * 2] - net.pts[i * 2], hy = net.pts[j * 2 + 1] - net.pts[i * 2 + 1];
				const float hl = std::hypot(hx, hy);
				if (hl < 1e-6f) continue;
				hx /= hl; hy /= hl;
				if (dir == 1) { hx = -hx; hy = -hy; }
				// on the right of the way it drives (y down: right of (hx, hy) is (-hy, hx)), in its lane
				const double off = e.oneway ? (lane + 0.5 - lanes * 0.5) * e.lane_w : (lane + 0.5) * e.lane_w;
				const double offq = off / net.metres_per_quarter;
				CarPlace cp;
				cp.cx = float(net.pts[i * 2] + (net.pts[j * 2] - net.pts[i * 2]) * f);
				cp.cy = float(net.pts[i * 2 + 1] + (net.pts[j * 2 + 1] - net.pts[i * 2 + 1]) * f);
				cp.x = float(cp.cx - hy * offq);
				cp.y = float(cp.cy + hx * offq);
				cp.hx = hx; cp.hy = hy;
				cp.edge = k;
				cp.bt = e.bridge ? float(e.bt0 + (e.bt1 - e.bt0) * (sd / L)) : 0.f;
				cp.lift = edge_lift(e, float(sd));
				const uint32_t kr = (cs >> 8) & 255u;
				cp.kind = uint8_t(e.cls <= rclass::trunk ? (kr < 30 ? 3 : (kr < 50 ? 1 : 0)) : (e.cls <= rclass::secondary ? (kr < 12 ? 2 : (kr < 35 ? 1 : 0)) : (kr < 20 ? 1 : 0)));
				cp.colour = uint8_t((cs >> 16) & 255u);
				cp.brake = brake ? 1 : 0;
				cp.lane = uint8_t(lane);
				cp.speed = brake ? 0.f : float(lv);
				cp.id = cs;
				out.push_back(cp);
			}
		}
	}
}

// A small car in unit size, its parts told apart by `kind`: 0 body, 1 glass, 2 wheels,
// 3 front lamps, 4 rear lamps. x along (front +), y across, z up; the vertex shader stretches
// it to a van, a bus or a lorry.
struct CarModelVertex { float x, y, z, nx, ny, nz, kind; };
namespace rdetail
{
// A solid of eight corners (0-3 the bottom, 4-7 the top above them, going round the same way),
// each side flat, its normal from its corners.
inline void solid(std::vector<CarModelVertex> &v, std::vector<uint16_t> &idx, const float c[8][3], float kind, bool bottom)
{
	const int faces[6][4] = { { 0, 1, 5, 4 }, { 1, 2, 6, 5 }, { 2, 3, 7, 6 }, { 3, 0, 4, 7 }, { 4, 5, 6, 7 }, { 3, 2, 1, 0 } };
	for (int f = 0; f < (bottom ? 6 : 5); ++f)
	{
		const float *a = c[faces[f][0]], *b = c[faces[f][1]], *d = c[faces[f][3]];
		float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2], wx = d[0] - a[0], wy = d[1] - a[1], wz = d[2] - a[2];
		float nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx;
		const float l = std::sqrt(nx * nx + ny * ny + nz * nz);
		if (l < 1e-9f)
			continue;
		nx /= l; ny /= l; nz /= l;
		const uint16_t base = uint16_t(v.size());
		for (int k = 0; k < 4; ++k)
			v.push_back({ c[faces[f][k]][0], c[faces[f][k]][1], c[faces[f][k]][2], nx, ny, nz, kind });
		idx.insert(idx.end(), { base, uint16_t(base + 1), uint16_t(base + 2), base, uint16_t(base + 2), uint16_t(base + 3) });
	}
}
inline void box(std::vector<CarModelVertex> &v, std::vector<uint16_t> &idx, float x0, float x1, float y0, float y1, float z0, float z1, float kind, bool bottom = false)
{
	const float c[8][3] = { { x0, y0, z0 }, { x1, y0, z0 }, { x1, y1, z0 }, { x0, y1, z0 }, { x0, y0, z1 }, { x1, y0, z1 }, { x1, y1, z1 }, { x0, y1, z1 } };
	solid(v, idx, c, kind, bottom);
}
} // namespace rdetail
inline void build_vehicle_mesh(std::vector<CarModelVertex> &v, std::vector<uint16_t> &idx)
{
	v.clear(); idx.clear();
	// the body: its top falls a little towards the bonnet, its nose and tail drawn in
	{
		const float c[8][3] = { { -0.50f, -0.48f, 0.12f }, { 0.50f, -0.48f, 0.12f }, { 0.50f, 0.48f, 0.12f }, { -0.50f, 0.48f, 0.12f },
			{ -0.49f, -0.47f, 0.50f }, { 0.48f, -0.47f, 0.44f }, { 0.48f, 0.47f, 0.44f }, { -0.49f, 0.47f, 0.50f } };
		rdetail::solid(v, idx, c, 0, false);
	}
	// the cabin: a raked windscreen and rear window (glass; the shader puts the roof on)
	{
		const float c[8][3] = { { -0.36f, -0.45f, 0.50f }, { 0.20f, -0.45f, 0.47f }, { 0.20f, 0.45f, 0.47f }, { -0.36f, 0.45f, 0.50f },
			{ -0.27f, -0.40f, 0.86f }, { 0.06f, -0.40f, 0.86f }, { 0.06f, 0.40f, 0.86f }, { -0.27f, 0.40f, 0.86f } };
		rdetail::solid(v, idx, c, 1, false);
	}
	// wheels, a little out from the body
	for (float wx : { 0.32f, -0.32f })
		for (float sy : { -1.f, 1.f })
			rdetail::box(v, idx, wx - 0.075f, wx + 0.075f, sy > 0 ? 0.40f : -0.50f, sy > 0 ? 0.50f : -0.40f, 0.0f, 0.27f, 2);
	// lamps
	rdetail::box(v, idx, 0.495f, 0.505f, -0.42f, -0.26f, 0.33f, 0.40f, 3);
	rdetail::box(v, idx, 0.495f, 0.505f, 0.26f, 0.42f, 0.33f, 0.40f, 3);
	rdetail::box(v, idx, -0.505f, -0.495f, -0.44f, -0.28f, 0.38f, 0.45f, 4);
	rdetail::box(v, idx, -0.505f, -0.495f, 0.28f, 0.44f, 0.38f, 0.45f, 4);
}

// A traffic light: a pole, an arm over the road (along +y, the road's side to its middle: the
// shader turns it), and a head of three lamps facing -x (the traffic coming). kind: 0 pole and
// arm, 1 the head, 2 red lamp, 3 amber, 4 green.
inline void build_light_mesh(std::vector<CarModelVertex> &v, std::vector<uint16_t> &idx)
{
	v.clear(); idx.clear();
	const auto box = [&](float x0, float x1, float y0, float y1, float z0, float z1, float kind) { rdetail::box(v, idx, x0, x1, y0, y1, z0, z1, kind); };
	box(-0.09f, 0.09f, -0.09f, 0.09f, 0.0f, 5.6f, 0);    // the pole
	box(-0.06f, 0.06f, 0.0f, 1.0f, 5.35f, 5.5f, 0);      // the arm (stretched across the road by the shader)
	box(-0.14f, 0.14f, 0.82f, 1.10f, 4.25f, 5.35f, 1);   // the head, at the arm's end
	box(-0.16f, -0.14f, 0.88f, 1.04f, 5.05f, 5.21f, 2);  // red, amber, green, facing the traffic
	box(-0.16f, -0.14f, 0.88f, 1.04f, 4.72f, 4.88f, 3);
	box(-0.16f, -0.14f, 0.88f, 1.04f, 4.39f, 4.55f, 4);
	box(-0.12f, 0.12f, -0.30f, -0.10f, 2.3f, 2.9f, 1);   // a small head on the pole too, for the pavement
	box(-0.14f, -0.12f, -0.27f, -0.13f, 2.72f, 2.84f, 2);
	box(-0.14f, -0.12f, -0.27f, -0.13f, 2.36f, 2.48f, 4);
	// A level crossing's post (kinds 5 and up: the shader shows these for a crossing, the parts
	// above for a traffic light): a white post, the crossbuck facing the traffic, two red lamps on
	// a beam, the gate's box and its arm, raised.
	box(-0.07f, 0.07f, -0.07f, 0.07f, 0.0f, 3.7f, 5);
	box(-0.05f, 0.05f, -0.55f, 0.55f, 2.62f, 2.74f, 5);   // the lamps' beam
	box(-0.17f, -0.05f, -0.52f, -0.30f, 2.45f, 2.67f, 7); // the lamps, facing the traffic
	box(-0.17f, -0.05f, 0.30f, 0.52f, 2.45f, 2.67f, 7);
	box(0.08f, 0.40f, -0.18f, 0.18f, 0.0f, 1.25f, 5);     // the gate's box, behind the post
	box(0.18f, 0.30f, 0.18f, 0.30f, 1.0f, 6.4f, 8);       // its arm, raised
	// the crossbuck: two boards crossed at right angles, in front of the post
	const auto board = [&](float y0, float z0, float y1, float z1) {
		const float ly = y1 - y0, lz = z1 - z0, l = std::sqrt(ly * ly + lz * lz), w = 0.11f;
		const float py = -lz / l * w, pz = ly / l * w;
		const uint16_t b = uint16_t(v.size());
		for (float x : { -0.11f, -0.08f })
		{
			const float nx = x < -0.1f ? -1.f : 1.f;
			v.push_back({ x, y0 + py, z0 + pz, nx, 0.f, 0.f, 6.f });
			v.push_back({ x, y1 + py, z1 + pz, nx, 0.f, 0.f, 6.f });
			v.push_back({ x, y1 - py, z1 - pz, nx, 0.f, 0.f, 6.f });
			v.push_back({ x, y0 - py, z0 - pz, nx, 0.f, 0.f, 6.f });
		}
		idx.insert(idx.end(), { b, uint16_t(b + 1), uint16_t(b + 2), b, uint16_t(b + 2), uint16_t(b + 3),
			uint16_t(b + 4), uint16_t(b + 6), uint16_t(b + 5), uint16_t(b + 4), uint16_t(b + 7), uint16_t(b + 6) });
	};
	board(-0.62f, 2.85f, 0.62f, 3.65f);
	board(-0.62f, 3.65f, 0.62f, 2.85f);
}
} // namespace n3d
