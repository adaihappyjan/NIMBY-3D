// The save's track graph and the railway built from it: track on its ballast, viaducts,
// tunnels, platforms and signals.
//
// The game draws every track flat on the map, so in the 3D view a tunnel climbs over the
// mountain it runs through and a viaduct dips into the valley it spans. Here each run of
// tunnel or viaduct gets its own height profile, independent of the bumps of the ground:
//   - a viaduct is the lowest line that keeps its clearance above the ground everywhere and
//     never climbs or falls steeper than a set grade, so it bridges hollows instead of
//     following them;
//   - a tunnel is the highest line that keeps its cover below the ground and respects the
//     same grade, so it goes under hills instead of over them.
//
// Two meshes are built from the graph. The near one covers the image the game has just drawn
// and is a model: a bed of ballast with sleepers and rails, box-girder decks with parapets on
// piers, covered ramps where a track goes underground, platforms with canopies, signal masts.
// Its cross-sections are written in "units" (half the width of a track bed), so the same mesh
// can be drawn as wide as the game paints its tracks at the current zoom: true to scale close
// in, and as much wider as the map's own symbols further out. The far one reaches to the
// horizon and is every track as a plain ribbon, so the network does not end where the game's
// image does.
//
// Where the track is comes from two places. The save the add-on was installed with gives the
// whole network as a control polygon (TrackGraph::load). The game itself gives, every frame,
// the centre lines of the tracks it is drawing, piece by piece (live.h): those are what is
// there now, whatever was built or changed since the save. Both are turned into "segments"
// (a polyline with a level) and one graph is built from them for the land around the view
// (build_region); that graph is what the model and the trains' places come from.
// Pure C++; a mesh is built for a rectangle around the view and placed by one offset.
#pragma once
#include "view3d.h"
#include "polytri.h"
#include "platform_mesh.h" // (the continuous platform sweep: experiments/continuous_platform_v1, as the integration candidate extended it)
#include <algorithm>
#include <deque>
#include <string>

namespace n3d
{
struct TrackNode
{
	double x = 0, y = 0;    // Web-Mercator metres
	int32_t a = -1, b = -1; // the two neighbours, -1 for none
	uint8_t level = 0;      // 0 ground; odd = tunnel (1 shallowest); even = viaduct (2 lowest)
	uint8_t variant = 0;
	uint8_t plan = 0;       // 0 built; 1 planned (a blueprint); 2 planned and in conflict
};

inline bool is_tunnel(uint8_t level) { return (level & 1) != 0; }
inline bool is_viaduct(uint8_t level) { return level != 0 && (level & 1) == 0; }

struct TrackEdge
{
	int32_t a, b;
	uint8_t kind;     // 0 on the ground, 1 tunnel, 2 viaduct, 3 a tunnel meeting a viaduct (left as painted)
	uint8_t platform; // 1 if trains stop here; 2 for an edge that stands for a platform only and carries no track of its own
	float length;     // Mercator metres
	int32_t station = -1; // of an edge with a platform: the number of its station in the save, -1 if not known
	uint8_t plan = 0;     // 0 built, 1 planned (a blueprint), 2 planned and in conflict: of the piece of track the edge is of
};

struct TrackPlatform { int32_t a, b, station; };

// A station of the save: where its marker is, and what it is called (UTF-8).
struct TrackStation
{
	double x = 0, y = 0;
	std::string name;
	std::vector<uint16_t> badges; // indices in TrackGraph::station_icons
};

struct StationIcon
{
	static constexpr int side = 64;
	uint8_t rgba[side * side * 4];
};

struct TrackSignal
{
	double x = 0, y = 0;   // Web-Mercator metres
	float dx = 0, dy = 0;  // the direction of travel it speaks to
	uint8_t kind = 0;      // as stored by the game; 0 is the plain signal
	int32_t edge = -1;     // the edge it stands on, -1 if none was found
	float t = 0;           // where along that edge, 0..1
};

// What a surface is made of; the pixel shader paints it accordingly.
namespace mat
{
enum : int
{
	ballast = 0,       // top of the bed: gravel, sleepers, and rails where they are not modelled
	slope = 1,         // the bed's shoulders
	rail = 2,
	concrete = 3,
	slab = 4,          // top of a deck: slab track
	platform = 5,      // top of a platform; `v` runs from the track-side edge outwards
	platform_side = 6,
	roof = 7,
	roof_under = 8,    // lit after dark
	steel = 9,
	signal_head = 10,
	signal_face = 11,  // the side with the lamps: `u` -1..1 across, `v` 0..1 up
	name_board = 16,   // a station's name board: `u` is the board's place in the picture of names plus one (0: no name known) plus 0..1 across, `v` 0 (top) .. 1
	furniture = 17,    // benches
	lamp_head = 18,    // a platform lamp: lit after dark
	pier = 19,         // a pier of a viaduct: concrete; left out where it would stand on a road (the shader looks)
	stair = 21,        // the glazed housing of a stair down from (or up from) a platform
	railing = 22,      // a railing along the back of a platform
	portal = 12,       // where a track goes underground: `u` across in units, `v` up in vertical units
	plan = 13,         // a blueprint: track that is planned, not built; `v` across it in units
	plan_bad = 14,     // the part of one the game marks as in conflict
	earth = 15,        // the side of an embankment: the land itself, carried up to the track
	ghost = 20,        // a tunnel, seen through the ground
	wall_low = 23,     // a wall under a ramp or a low deck: concrete, opened where a road passes under with room enough (the shader looks)
	pinned = 100,      // added to a material: this vertex sits in the ground under its centre line
};
}

// A vertex of the model. A point on a track's centre line, plus an offset sideways in units
// and upwards in vertical units.
struct TrackVertex
{
	float x, y;       // the point on the centre line, metres from the mesh origin
	float qx, qy;     // sideways (and lengthways) offset from it, in units
	float off;        // height of the centre line above the ground under it, metres stretched like the terrain (negative underground)
	float vert;       // further vertical offset, in vertical units
	float nx, ny, nz; // normal
	float kind;       // a material, see mat
	float u, v;       // along the track (Mercator metres, wrapped) and across it (units), or what the material says
};

// A vertex of the strips that tell the ground shader where a tunnel or viaduct is painted.
struct MaskVertex
{
	float x, y;   // centre line, metres from the mesh origin
	float px, py; // unit vector across the track
	float side;   // -1 or +1
	float kind;   // 1 tunnel, 0.5 viaduct, 0.25 bed, 0.20 platform (0.30: a car, in addon.cpp)
	float w = 0;  // half the width of what stands there, units (the world mask's strips are this wide)
};

// A vertex of the far ribbons: the ground height is baked in, as the image's own height
// field does not reach out there.
struct FarVertex
{
	float x, y;   // centre line, metres from the mesh origin
	float z;      // ground height there, metres stretched like the terrain
	float qx, qy; // unit vector across the track, signed for the side
	float off;    // height of the track above that ground
	float kind;   // 0 ground, 2 viaduct
	float u;      // along the track
};

// What a pier must not stand on besides the railway itself: the roads (the add-on's tiles), as
// segments with half their width (pavements included), Web-Mercator metres, by 100 m cells.
struct GroundObstacles
{
	struct Seg { double x0, y0, x1, y1; float half; };
	std::vector<Seg> segs;
	std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
	float widest = 0;
	static constexpr double kCell = 100.0;
	static uint64_t key(int64_t cx, int64_t cy) { return (uint64_t(uint32_t(int32_t(cx))) << 32) | uint32_t(int32_t(cy)); }
	void add(double x0, double y0, double x1, double y1, float half)
	{
		if (!(std::isfinite(x0) && std::isfinite(y0) && std::isfinite(x1) && std::isfinite(y1) && std::isfinite(half)))
			return;
		const uint32_t k = uint32_t(segs.size());
		segs.push_back({ x0, y0, x1, y1, half });
		widest = std::max(widest, half);
		const int64_t cx0 = int64_t(std::floor(std::min(x0, x1) / kCell)), cx1 = int64_t(std::floor(std::max(x0, x1) / kCell));
		const int64_t cy0 = int64_t(std::floor(std::min(y0, y1) / kCell)), cy1 = int64_t(std::floor(std::max(y0, y1) / kCell));
		if ((cx1 - cx0 + 1) * (cy1 - cy0 + 1) > 400)
		{
			// a long one: the cells along it (it had been entered in none, and a pier could stand on it)
			cells_on_segment(x0, y0, x1, y1, kCell, [&](int64_t cx, int64_t cy) { cells[key(cx, cy)].push_back(k); });
			return;
		}
		for (int64_t cy = cy0; cy <= cy1; ++cy)
			for (int64_t cx = cx0; cx <= cx1; ++cx)
				cells[key(cx, cy)].push_back(k);
	}
	// whether anything lies within `r` of (x, y) (beyond its own half width)
	bool close_to(double x, double y, double r) const
	{
		const double reach = r + widest;
		const int64_t cx0 = int64_t(std::floor((x - reach) / kCell)), cx1 = int64_t(std::floor((x + reach) / kCell));
		const int64_t cy0 = int64_t(std::floor((y - reach) / kCell)), cy1 = int64_t(std::floor((y + reach) / kCell));
		for (int64_t cy = cy0; cy <= cy1; ++cy)
			for (int64_t cx = cx0; cx <= cx1; ++cx)
			{
				const auto it = cells.find(key(cx, cy));
				if (it == cells.end())
					continue;
				for (uint32_t k : it->second)
				{
					const Seg &g = segs[k];
					const double dx = g.x1 - g.x0, dy = g.y1 - g.y0, l2 = dx * dx + dy * dy;
					const double t = l2 > 1e-12 ? std::max(0.0, std::min(1.0, ((x - g.x0) * dx + (y - g.y0) * dy) / l2)) : 0.0;
					if (std::hypot(x - (g.x0 + dx * t), y - (g.y0 + dy * t)) < r + g.half)
						return true;
				}
			}
		return false;
	}
};

struct MeshOptions
{
	double x0 = 0, y0 = 0, x1 = 0, y1 = 0; // what to build, Web-Mercator metres
	double unit = 3.7;      // Mercator metres per unit: half the width a track is drawn with
	double vunit = 2.6;     // metres per vertical unit
	double step = 100;      // a track on the ground is bent to the terrain at least this often, Mercator metres
	bool beds = true;       // tracks on the ground get their ballast
	bool rails = true;      // rails are modelled rather than painted on the bed
	bool decks = true;      // viaducts
	bool fine = true;       // decks get their parapets and the shape of their girder; otherwise a plain slab
	bool pillars = true;
	bool platforms = true;
	bool continuous_platforms = true;
	bool signals = true;
	bool furniture = true;  // what stands on a platform: name boards, benches, lamps
	std::shared_ptr<const GroundObstacles> roads; // what piers must not stand on besides the railway (null: the railway only)
	// What each piece is given by its distance from the eye (Web-Mercator metres; the eye's place and
	// its height above the land): each of the above (when on) only within its distance, 0 everywhere.
	// A piece has what would show at its distance (rails where they are a pixel or two apart...),
	// near and far in one view each as detailed as they look.
	double eye_x = 0, eye_y = 0, eye_h = 0;
	double d_decks = 0, d_fine = 0, d_pillars = 0, d_beds = 0, d_signals = 0, d_rails = 0, d_furniture = 0;
	bool within(double x, double y, double d) const
	{
		if (d <= 0)
			return true;
		const double dx = x - eye_x, dy = y - eye_y;
		return dx * dx + dy * dy + eye_h * eye_h <= d * d;
	}
};

constexpr size_t kNameSlots = 64; // stations that can have their name on boards at one time

struct TrackMesh
{
	std::vector<TrackVertex> verts;
	std::vector<uint32_t> idx;
	uint32_t idx_solid = 0;   // everything solid comes first, then planned track (idx_solid .. idx_planned), tunnel ribbons after
	uint32_t idx_planned = 0;
	std::vector<MaskVertex> mask;
	std::vector<uint32_t> mask_idx;
	// the platforms' lamps, and the lamps under their canopies: a vertex at each where its light comes
	// from (kind lamp_head; addon.cpp lights what is under them after dark from these)
	std::vector<TrackVertex> lamps;
	double ox = 0, oy = 0;  // origin, Web-Mercator metres
	double x0 = 0, y0 = 0, x1 = 0, y1 = 0; // what it covers
	double built_scale = 0;
	MeshOptions built;
	uint64_t profile_stamp = 0;
	bool valid = false;
	size_t piers = 0, platforms = 0, signals = 0, portals = 0, plans = 0; // what went into it
	size_t piers_left_out = 0, boards = 0;  // piers not built because a track passes where they would stand; name boards
	size_t piers_moved = 0, portal_piers = 0; // piers moved along the deck off a track or road under it; portals (two legs and a beam) where none could stand
	size_t platforms_shortened = 0; // platform ends taken back off a road (a level crossing at the station's end)
	size_t foundations = 0, footbridges = 0; // stations on a foundation, footbridges over a station's tracks
	std::vector<int32_t> name_stations;     // the stations whose names the boards show: place k of the picture of names is station name_stations[k]
	struct PlatformSide { uint32_t run; double c0, c1; uint8_t sides; };
	std::vector<PlatformSide> platform_sides; // the platforms built: which run, which stretch of its distance, on which side (1: left of the way the distance grows, 2: right)
	struct ContinuousClaim { int32_t station; uint32_t run; uint8_t side; double c0,c1; uint64_t revision; };
	std::vector<ContinuousClaim> continuous_claims;
	size_t continuous_fallbacks=0;

	bool covers(double ax, double ay, double bx, double by) const { return valid && ax >= x0 && ay >= y0 && bx <= x1 && by <= y1; }
};

#include "platform_adapter.h"

struct FarMesh
{
	std::vector<FarVertex> verts;
	std::vector<uint32_t> idx;
	double ox = 0, oy = 0;
	double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	double built_scale = 0;
	uint64_t profile_stamp = 0;
	bool valid = false;

	bool covers(double ax, double ay, double bx, double by) const { return valid && ax >= x0 && ay >= y0 && bx <= x1 && by <= y1; }
};

// Patterns along a track (sleepers, piers, dashes) repeat at 0.9 Mercator metres times a power
// of two, whatever the zoom: zooming changes which power is used, so a sleeper that is drawn
// at two zooms is in the same place at both.
// How far the top of a deck's slab lies above the height of its track, in vertical units; the
// top of its rails is 0.11 above that, which is where the rails of a ballast bed are (0.24).
constexpr float kDeckLift = 0.13f;
constexpr float kRailTop = 0.24f;
constexpr double kPatternBase = 0.9;
constexpr double kPatternWrap = kPatternBase * 4096.0; // `u` is kept below this, so it stays exact in a float
inline double pattern_step(double wanted)
{
	double s = kPatternBase;
	while (s * 1.5 < wanted && s < kPatternBase * 4096.0)
		s *= 2.0;
	return s;
}

struct TrackGraph
{
	std::vector<TrackNode> nodes;
	std::vector<TrackEdge> edges;   // every pair of nodes that name each other
	std::vector<TrackPlatform> platforms;
	std::vector<TrackSignal> signals;
	std::vector<TrackStation> stations; // of the save, in the save's order (a platform's `station` is a number in this list)
	std::vector<StationIcon> station_icons;
	std::vector<uint32_t> game_index;   // per node (if the file has them): its number in the game, as the game's memory names tracks (trainmem.h)
	std::vector<int32_t> incident;  // per node, two entries: the edges with track that meet there, -1 for none (index_edges)
	std::vector<std::pair<int32_t, int32_t>> joined; // (node, end of another run that joins there), sorted (index_edges)
	std::vector<float> ground;      // per node: ground height, metres stretched like the terrain
	std::vector<float> offset;      // per node: height of the track above that ground
	std::vector<float> mitre_x, mitre_y; // per node: the across-track vector shared by its two edges
	std::vector<double> chain;      // per node: Mercator metres along its run of track
	std::vector<uint32_t> run;      // per node: which run it belongs to
	std::vector<uint32_t> order;    // the nodes run by run, in the order each run is walked
	std::vector<uint32_t> run_first; // where each run starts in `order`, and one entry past the last
	// A graph built from segments (build_region): its nodes are points of the centre line
	// itself, closely spaced, not the corners of a control polygon.
	bool polyline = false;
	std::vector<uint8_t> flags;     // per node (may be shorter than `nodes`): 1 = an end of a platform, not of a track
	std::vector<int32_t> attach;    // per node (may be shorter): the node of another run this end of a run joins at a switch, -1 for none
	uint64_t stamp = 0;             // changes whenever the profiles do
	std::unordered_map<uint64_t, std::vector<uint32_t>> grid; // edges by 250 m cell, for looking up what is near a point
	size_t structure_edges = 0;     // tunnels and viaducts among the edges
	size_t crossings_parted = 0;    // places where one viaduct was lifted over another it crosses
	static constexpr double kCell = 250.0;
	static uint64_t cell_key(int64_t cx, int64_t cy) { return (uint64_t(uint32_t(cx)) << 32) | uint32_t(cy); }
	// Whether an edge is track that is only planned (a blueprint), and which kind: 0 built, 1 planned, 2 planned and in conflict.
	// (phase three: an edge's own, from the segment it was built from, not its nodes': where a short
	// planned piece joined built track at both ends, its nodes were built and so had it been)
	uint8_t planned(const TrackEdge &e) const { return e.plan; }
	// a graph built from segments: each pair of neighbouring nodes' plan state (lo << 32 | hi);
	// empty: an edge is as planned as the more planned of its nodes (a save's graph)
	std::unordered_map<uint64_t, uint8_t> edge_plan;

	// "N3DT", u32 nodes, the nodes; then any of "PLAT" (u32 n; i32 a, i32 b, i32 station),
	// "SIGN" (u32 n; f64 x, f64 y, f32 dx, f32 dy, u32 kind) and "STAT" (u32 n; f64 x, f64 y,
	// u16 bytes of name, the name in UTF-8). Files without the sections load too.
	// SIC1 is optional and last. Commit the links together only after checking all of them.
	void read_station_icons(FILE *f, uint32_t count)
	{
		if (!count || count > 512 || stations.empty() || bytes_left(f) < int64_t(count * sizeof(StationIcon) + 4))
			return;
		std::vector<StationIcon> images(count);
		uint32_t links;
		if (fread(images.data(), sizeof(StationIcon), count, f) != count ||
			fread(&links, 4, 1, f) != 1 || links > stations.size() || bytes_left(f) < int64_t(links) * 7)
			return;
		std::vector<std::pair<uint32_t, std::vector<uint16_t>>> pending;
		for (uint32_t i = 0; i < links; ++i)
		{
			uint32_t index;
			uint8_t n;
			if (fread(&index, 4, 1, f) != 1 || index >= stations.size() || (i && index <= pending.back().first) ||
				fread(&n, 1, 1, f) != 1 || n == 0 || n > 9)
				return;
			std::vector<uint16_t> ids(n);
			if (fread(ids.data(), 2, n, f) != n || *std::max_element(ids.begin(), ids.end()) >= count)
				return;
			pending.emplace_back(index, std::move(ids));
		}
		station_icons = std::move(images);
		for (auto &entry : pending)
			stations[entry.first].badges = std::move(entry.second);
	}

	// The file is read into a graph of its own, which replaces this one only once all of it has
	// read: a file that fails leaves the graph as it was. (Read in place, a file that failed half
	// way left new nodes with the old edges, grid, runs and signals, which build() never redid,
	// and the old node numbers of the game when the new file had none.)
	bool load(FILE *f)
	{
		TrackGraph g;
		if (!g.read(f))
			return false;
		g.stamp = stamp; // (build() moves it on: whatever was made from this graph's profiles is made again)
		g.build();
		*this = std::move(g);
		return true;
	}
	// The bytes left in a file from where it is read, -1 if that cannot be told (not a file one can seek in).
	static int64_t bytes_left(FILE *f)
	{
#if defined(_WIN32)
		const int64_t at = _ftelli64(f);
		if (at < 0 || _fseeki64(f, 0, SEEK_END) != 0)
			return -1;
		const int64_t end = _ftelli64(f);
		if (_fseeki64(f, at, SEEK_SET) != 0)
			return -1;
#else
		const int64_t at = int64_t(ftello(f));
		if (at < 0 || fseeko(f, 0, SEEK_END) != 0)
			return -1;
		const int64_t end = int64_t(ftello(f));
		if (fseeko(f, off_t(at), SEEK_SET) != 0)
			return -1;
#endif
		return end >= at ? end - at : -1;
	}
	// The file into this graph, which must be new (load does that); false if it is not a whole file of
	// the kind. The nodes are not joined up yet (build()).
	bool read(FILE *f)
	{
		char magic[4];
		uint32_t count = 0;
		if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "N3DT", 4) != 0 || fread(&count, 4, 1, f) != 1 || count > 20000000)
			return false;
		// a node is 28 bytes: a file too short for all of them is not read (and its count not allocated)
		const int64_t left = bytes_left(f);
		if (left >= 0 && left < int64_t(count) * 28)
			return false;
		nodes.resize(count);
		for (TrackNode &n : nodes)
		{
			uint8_t lv[4];
			if (fread(&n.x, 8, 1, f) != 1 || fread(&n.y, 8, 1, f) != 1 || fread(&n.a, 4, 1, f) != 1 || fread(&n.b, 4, 1, f) != 1 || fread(lv, 1, 4, f) != 4)
				return false;
			n.level = lv[0];
			n.variant = lv[1];
			if (n.a < -1 || n.a >= int32_t(count) || n.b < -1 || n.b >= int32_t(count))
				return false;
			// a node with no place on the map is a broken file (it would put NaN into every grid and profile)
			if (!std::isfinite(n.x) || !std::isfinite(n.y))
				return false;
		}
		char tag[4];
		uint32_t n = 0;
		while (fread(tag, 1, 4, f) == 4 && fread(&n, 4, 1, f) == 1 && n <= 4000000)
		{
			if (memcmp(tag, "PLAT", 4) == 0)
			{
				for (uint32_t i = 0; i < n; ++i)
				{
					TrackPlatform p;
					if (fread(&p, 12, 1, f) != 1)
						return false;
					if (p.a >= 0 && p.b >= 0 && p.a < int32_t(count) && p.b < int32_t(count))
						platforms.push_back(p);
				}
			}
			else if (memcmp(tag, "SIGN", 4) == 0)
			{
				for (uint32_t i = 0; i < n; ++i)
				{
					TrackSignal s;
					uint32_t kind = 0;
					if (fread(&s.x, 8, 1, f) != 1 || fread(&s.y, 8, 1, f) != 1 || fread(&s.dx, 4, 1, f) != 1 || fread(&s.dy, 4, 1, f) != 1 || fread(&kind, 4, 1, f) != 1)
						return false;
					s.kind = uint8_t(kind > 255 ? 255 : kind);
					if (std::isfinite(s.x) && std::isfinite(s.y) && std::isfinite(s.dx) && std::isfinite(s.dy))
						signals.push_back(s);
				}
			}
			else if (memcmp(tag, "STAT", 4) == 0)
			{
				for (uint32_t i = 0; i < n; ++i)
				{
					TrackStation st;
					uint16_t bytes = 0;
					if (fread(&st.x, 8, 1, f) != 1 || fread(&st.y, 8, 1, f) != 1 || fread(&bytes, 2, 1, f) != 1)
						return false;
					st.name.resize(bytes);
					if (bytes != 0 && fread(&st.name[0], 1, bytes, f) != bytes)
						return false;
					stations.push_back(std::move(st));
				}
			}
			else if (memcmp(tag, "SIC1", 4) == 0)
			{
				read_station_icons(f, n);
				break;
			}
			else if (memcmp(tag, "NIDS", 4) == 0 && n == count)
			{
				const int64_t rest = bytes_left(f);
				if (rest >= 0 && rest < int64_t(n) * 4)
					return false;
				game_index.resize(n);
				if (fread(game_index.data(), 4, n, f) != n)
					return false;
			}
			else
				break;
		}
		return true;
	}

	// The nearest point of an edge to (x, y): squared distance, and where along the edge.
	double edge_distance2(const TrackEdge &e, double x, double y, double &t) const
	{
		const TrackNode &A = nodes[size_t(e.a)], &B = nodes[size_t(e.b)];
		const double ex = B.x - A.x, ey = B.y - A.y, l2 = ex * ex + ey * ey;
		t = l2 > 0 ? ((x - A.x) * ex + (y - A.y) * ey) / l2 : 0;
		t = t < 0 ? 0 : (t > 1 ? 1 : t);
		const double qx = A.x + ex * t - x, qy = A.y + ey * t - y;
		return qx * qx + qy * qy;
	}

	// Enters an edge in every cell it passes through, however long it is. (It was entered at points
	// half a cell apart, at most 400 of them: the corner of a cell it cut between two points was
	// missed, and an edge of more than some 50 km was entered along its first 50 only.)
	void grid_insert(size_t k)
	{
		const TrackNode &A = nodes[size_t(edges[k].a)], &B = nodes[size_t(edges[k].b)];
		cells_on_segment(A.x, A.y, B.x, B.y, kCell, [&](int64_t cx, int64_t cy) { grid[cell_key(cx, cy)].push_back(uint32_t(k)); });
	}

	// A platform along a track: the run of track it serves, the stretch of that run's own
	// distance (`chain`) it covers, its station (-1 if not known) and the kind of track there.
	struct PlatformRun { uint32_t run; double c0, c1; int32_t station; uint8_t kind; };
	std::vector<PlatformRun> platform_runs; // a graph built from segments: its platforms (add_platform, finish_platforms)

	// Where along run r (its own distance) the point nearest to (x, y) is, if the run passes within `reach`.
	bool chain_on_run(double x, double y, uint32_t r, double reach, double &out) const
	{
		double best = reach * reach;
		bool found = false;
		scan(x, y, reach, [&](uint32_t k) {
			const TrackEdge &e = edges[k];
			if (e.platform == 2 || run[size_t(e.a)] != r || run[size_t(e.b)] != r)
				return;
			const double ca = chain[size_t(e.a)], cb = chain[size_t(e.b)];
			if (std::fabs(std::fabs(cb - ca) - double(e.length)) > 0.5)
				return; // where a loop closes on itself
			double t = 0;
			const double d2 = edge_distance2(e, x, y, t);
			if (d2 < best)
			{
				best = d2;
				found = true;
				out = ca + (cb - ca) * t;
			}
		});
		return found;
	}
	// The edge of run r that holds the place `c` along it, and where on that edge (0 at its a).
	bool edge_at_chain(uint32_t r, double c, uint32_t &edge, double &t) const
	{
		if (size_t(r) + 1 >= run_first.size())
			return false;
		const size_t i0 = run_first[r], i1 = run_first[r + 1];
		if (i1 < i0 + 2)
			return false;
		// the walk's distance grows along `order`
		size_t lo = i0, hi = i1 - 1;
		if (c <= chain[order[lo]])
			hi = lo + 1;
		else if (c >= chain[order[hi]])
			lo = hi - 1;
		else
			while (hi - lo > 1)
			{
				const size_t mid = (lo + hi) / 2;
				if (chain[order[mid]] <= c) lo = mid; else hi = mid;
			}
		const uint32_t i = order[lo], j = order[hi];
		const double span = chain[j] - chain[i];
		const double frac = span > 1e-9 ? std::min(1.0, std::max(0.0, (c - chain[i]) / span)) : 0.0;
		bool found = false;
		scan(nodes[i].x, nodes[i].y, 1.0, [&](uint32_t k) {
			const TrackEdge &e = edges[k];
			if (found || !((e.a == int32_t(i) && e.b == int32_t(j)) || (e.a == int32_t(j) && e.b == int32_t(i))))
				return;
			found = true;
			edge = k;
			t = e.a == int32_t(i) ? frac : 1.0 - frac;
		});
		return found;
	}

	// A platform along the track from (ax, ay) to (bx, by) (a stretch of the game's platform
	// concrete, or a platform edge of the save), noted against the run of track it lies along
	// as the stretch of that run's distance it covers. For a graph built from segments; a graph
	// read from a save has its platforms on its edges. Call finish_platforms when all are in.
	// Returns false if no track runs there.
	bool add_platform(double ax, double ay, double bx, double by, int32_t station = -1)
	{
		if (!(std::isfinite(ax) && std::isfinite(ay) && std::isfinite(bx) && std::isfinite(by)))
			return false; // (a NaN passed the length test below and went on into the grid)
		const double len = std::sqrt((bx - ax) * (bx - ax) + (by - ay) * (by - ay));
		if (len < 3.0 || len > 1500.0)
			return false;
		const Spot mid = locate((ax + bx) * 0.5, (ay + by) * 0.5, 6.0, -1, bx - ax, by - ay);
		if (!mid.found || mid.edge < 0)
			return false;
		const TrackEdge &e = edges[size_t(mid.edge)];
		const uint32_t r = run[size_t(e.a)];
		const double ca = chain[size_t(e.a)], cb = chain[size_t(e.b)];
		if (std::fabs(std::fabs(cb - ca) - double(e.length)) > 0.5)
			return false;
		const double cm = ca + (cb - ca) * double(mid.t);
		// which way the run's distance grows there
		const TrackNode &A = nodes[size_t(e.a)], &B = nodes[size_t(e.b)];
		const double el = std::max(double(e.length), 1e-6), sgn = cb >= ca ? 1.0 : -1.0;
		const double tx = (B.x - A.x) / el * sgn, ty = (B.y - A.y) / el * sgn;
		double c[2];
		const double px[2] = { ax, bx }, py[2] = { ay, by };
		for (int k = 0; k < 2; ++k)
			if (!chain_on_run(px[k], py[k], r, 8.0, c[k]))
				c[k] = cm + (px[k] - mid.x) * tx + (py[k] - mid.y) * ty; // off the run (past its end): along its way
		platform_runs.push_back({ r, std::min(c[0], c[1]), std::max(c[0], c[1]), station, e.kind });
		return true;
	}
	// Platforms on one run that overlap or nearly touch (the game's concrete comes in pieces) become one.
	static void merge_platforms(std::vector<PlatformRun> &list)
	{
		std::sort(list.begin(), list.end(), [](const PlatformRun &p, const PlatformRun &q) { return p.run != q.run ? p.run < q.run : p.c0 < q.c0; });
		std::vector<PlatformRun> out;
		for (const PlatformRun &p : list)
		{
			if (!out.empty() && out.back().run == p.run && out.back().station == p.station && out.back().kind == p.kind && p.c0 <= out.back().c1 + 0.01)
			{
				out.back().c1 = std::max(out.back().c1, p.c1);
				if (out.back().station < 0)
					out.back().station = p.station;
				continue;
			}
			out.push_back(p);
		}
		list.swap(out);
	}
	void finish_platforms() { merge_platforms(platform_runs); }

	// ---- stations: a foundation under each, a footbridge over its tracks (a graph built from segments)
	// What is wanted, for every station and for single stations the player has set otherwise (-1: as
	// for every station). Set before update_profiles.
	struct StationRule { int32_t station = -1; int8_t base = -1; float raise = 0; int8_t bridge = -1; };
	struct StationPlan
	{
		bool base = false, bridges = false;
		double unit = 3.7;              // as the model will be built (MeshOptions::unit): 2.6 m of the model at true scale
		std::vector<StationRule> rules;
	};
	StationPlan station_plan;
	// A station in its own frame: the middle of its platforms, the way its tracks run (`a`, a unit
	// vector; `b` across, to the left), the box its platforms take (Mercator metres either way), the
	// height its track on the ground is levelled to (as `ground`), the player's raise in it, and the
	// land under the box on a grid (as `ground`).
	struct StationZone
	{
		int32_t station = -1;
		double cx = 0, cy = 0, ax = 1, ay = 0, a0 = 0, a1 = 0, b0 = 0, b1 = 0;
		bool base = false, bridge = false, parallel = true, bridge_asked = false;
		float z = 0, raise = 0;
		int gn = 0, gm = 0;
		std::vector<float> g;
		std::vector<PlatformRun> plats;
		void frame(double x, double y, double &a, double &b) const
		{
			const double dx = x - cx, dy = y - cy;
			a = dx * ax + dy * ay;
			b = -dx * ay + dy * ax;
		}
		void place(double a, double b, double &x, double &y) const
		{
			x = cx + ax * a - ay * b;
			y = cy + ay * a + ax * b;
		}
		bool inside(double x, double y) const
		{
			double a, b;
			frame(x, y, a, b);
			return a >= a0 && a <= a1 && b >= b0 && b <= b1;
		}
		float land(double a, double b) const
		{
			if (gn < 2 || gm < 2)
				return z;
			const double fa = std::min(double(gn - 1), std::max(0.0, (a - a0) / (a1 - a0) * double(gn - 1)));
			const double fb = std::min(double(gm - 1), std::max(0.0, (b - b0) / (b1 - b0) * double(gm - 1)));
			const int ia = std::min(int(fa), gn - 2), ib = std::min(int(fb), gm - 2);
			const double ta = fa - ia, tb = fb - ib;
			const float *r0 = &g[size_t(ib) * size_t(gn)], *r1 = r0 + gn;
			return float((r0[ia] * (1 - ta) + r0[ia + 1] * ta) * (1 - tb) + (r1[ia] * (1 - ta) + r1[ia + 1] * ta) * tb);
		}
	};
	std::vector<StationZone> zones;
	int stations_levelled = 0;

	// The stations of the platforms on the ground, each with its frame, box and land (the ground's
	// heights must be in `ground`). A station's track is levelled to the highest of the land under its
	// platforms' track, plus whatever the player raised it by.
	void make_station_zones(const Dem &dem, double exaggeration)
	{
		zones.clear();
		const StationPlan &sp = station_plan;
		if (platform_runs.empty() || (!sp.base && !sp.bridges && sp.rules.empty()))
			return;
		// Platforms of a station the save does not have yet (built since it was read): one station
		// of those that lie side by side, by where they lie and the way they run.
		{
			std::vector<size_t> loose;
			std::vector<double> mx, my, dx, dy;
			for (size_t k = 0; k < platform_runs.size(); ++k)
			{
				const PlatformRun &pl = platform_runs[k];
				uint32_t ek = 0;
				double et = 0;
				if (pl.station >= 0 || (pl.kind != 0 && pl.kind != 2) || !edge_at_chain(pl.run, (pl.c0 + pl.c1) * 0.5, ek, et))
					continue;
				const TrackNode &A = nodes[size_t(edges[ek].a)], &B = nodes[size_t(edges[ek].b)];
				const double l = std::max(1e-9, std::sqrt((B.x - A.x) * (B.x - A.x) + (B.y - A.y) * (B.y - A.y)));
				loose.push_back(k);
				mx.push_back(A.x + (B.x - A.x) * et); my.push_back(A.y + (B.y - A.y) * et);
				dx.push_back((B.x - A.x) / l); dy.push_back((B.y - A.y) / l);
			}
			// Each platform in turn, in the order they are listed, takes the others it lies beside into its
			// group (a group so joined takes the label of the one whose turn it is), and one that no
			// earlier platform took starts a group of its own. The groups as sets with a label each
			// (union-find), and the others looked for only among those near it (they lie within
			// 400 m along it and 90 m across, so within 410 m): the same groups with the same labels
			// as the pass over every pair that relabelled a whole group at every join, which took the
			// cube of the platforms' number.
			const size_t L = loose.size();
			std::vector<uint32_t> parent(L);
			std::vector<int> label(L, -1);
			for (size_t i = 0; i < L; ++i)
				parent[i] = uint32_t(i);
			const auto root = [&](uint32_t i) {
				while (parent[i] != i)
				{
					parent[i] = parent[parent[i]];
					i = parent[i];
				}
				return i;
			};
			constexpr double kNear = 440.0; // (more than 410 m: a way a little short of unit length still passes)
			std::unordered_map<uint64_t, std::vector<uint32_t>> by_cell;
			for (uint32_t i = 0; i < uint32_t(L); ++i)
				by_cell[cell_key(int64_t(std::floor(mx[i] / kNear)), int64_t(std::floor(my[i] / kNear)))].push_back(i);
			int groups = 0;
			for (uint32_t i = 0; i < uint32_t(L); ++i)
			{
				if (label[root(i)] < 0)
					label[root(i)] = groups++;
				const int64_t gx = int64_t(std::floor(mx[i] / kNear)), gy = int64_t(std::floor(my[i] / kNear));
				for (int64_t cy = gy - 1; cy <= gy + 1; ++cy)
					for (int64_t cx = gx - 1; cx <= gx + 1; ++cx)
					{
						const auto it = by_cell.find(cell_key(cx, cy));
						if (it == by_cell.end())
							continue;
						for (const uint32_t j : it->second)
						{
							if (j <= i)
								continue;
							const double ox = mx[j] - mx[i], oy = my[j] - my[i];
							const double along = std::fabs(ox * dx[i] + oy * dy[i]), across = std::fabs(-ox * dy[i] + oy * dx[i]);
							if (!(along < 400.0 && across < 90.0 && std::fabs(dx[i] * dx[j] + dy[i] * dy[j]) > 0.94))
								continue;
							const uint32_t ri = root(i), rj = root(j);
							if (ri != rj)
								parent[rj] = ri; // (the joined group takes the label of i's)
						}
					}
			}
			for (size_t i = 0; i < L; ++i)
				platform_runs[loose[i]].station = -2 - label[root(uint32_t(i))];
		}
		std::vector<int32_t> ids;
		for (const PlatformRun &pl : platform_runs)
			if (pl.station != -1 && (pl.kind == 0 || pl.kind == 2))
				ids.push_back(pl.station);
		std::sort(ids.begin(), ids.end());
		ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
		const double mpm = sp.unit / 2.6; // Mercator metres per metre of the model
		for (const int32_t id : ids)
		{
			StationRule rule;
			for (const StationRule &r : sp.rules)
				if (r.station == id)
					rule = r;
			StationZone zn;
			zn.station = id;
			zn.base = rule.base < 0 ? sp.base : rule.base != 0;
			zn.bridge = rule.bridge < 0 ? sp.bridges : rule.bridge != 0;
			zn.raise = zn.base ? std::max(0.f, rule.raise) : 0.f;
			if (!zn.base && !zn.bridge)
				continue;
			// points along its platforms, and the way they run
			std::vector<double> px, py;
			double dx = 0, dy = 0;
			bool all_ground = true;
			for (const PlatformRun &pl : platform_runs)
			{
				if (pl.station != id || (pl.kind != 0 && pl.kind != 2))
					continue;
				all_ground = all_ground && pl.kind == 0;
				zn.plats.push_back(pl);
				const double L = pl.c1 - pl.c0;
				const int n = std::max(2, std::min(200, int(L / (8.0 * mpm))));
				for (int k = 0; k <= n; ++k)
				{
					uint32_t ek = 0;
					double et = 0;
					if (!edge_at_chain(pl.run, pl.c0 + L * k / n, ek, et))
						continue;
					const TrackNode &A = nodes[size_t(edges[ek].a)], &B = nodes[size_t(edges[ek].b)];
					px.push_back(A.x + (B.x - A.x) * et);
					py.push_back(A.y + (B.y - A.y) * et);
					double tx = B.x - A.x, ty = B.y - A.y;
					const double tl = std::sqrt(tx * tx + ty * ty);
					if (tl < 1e-9)
						continue;
					tx /= tl; ty /= tl;
					if (tx * dx + ty * dy < 0) { tx = -tx; ty = -ty; }
					dx += tx; dy += ty;
				}
			}
			const double dl = std::sqrt(dx * dx + dy * dy);
			if (px.size() < 2 || dl < 1e-9)
				continue;
			zn.ax = dx / dl; zn.ay = dy / dl;
			// how far its platforms turn from its way (a fan of platforms, a curve): the most of any of them
			double worst = 1.0;
			for (const PlatformRun &pl : zn.plats)
				for (int k = 0; k <= 8; ++k)
				{
					uint32_t ek = 0;
					double et = 0;
					if (!edge_at_chain(pl.run, pl.c0 + (pl.c1 - pl.c0) * k / 8.0, ek, et))
						continue;
					const TrackNode &A = nodes[size_t(edges[ek].a)], &B = nodes[size_t(edges[ek].b)];
					const double l = std::sqrt((B.x - A.x) * (B.x - A.x) + (B.y - A.y) * (B.y - A.y));
					if (l > 1e-9)
						worst = std::min(worst, std::fabs(((B.x - A.x) * zn.ax + (B.y - A.y) * zn.ay) / l));
				}
			// Of itself (the player not asking at this station) a foundation only under a simple station
			// on the ground: a few platforms that run alike, little to fill under it. (Under a large
			// station with track coming in from every side, its levelled track and its slab cut through
			// the track and the roads around it.) A footbridge only over platforms that run alike.
			zn.parallel = worst > 0.94;
			if (rule.base < 0 && (!all_ground || zn.plats.size() > 4 || !zn.parallel))
				zn.base = false, zn.raise = 0;
			if (rule.base > 0 && !all_ground)
				zn.base = false, zn.raise = 0; // (on a viaduct there is nothing to level)
			zn.bridge_asked = rule.bridge > 0;
			if (rule.bridge < 0 && !zn.parallel)
				zn.bridge = false;
			if (!zn.base && !zn.bridge)
				continue;
			for (size_t k = 0; k < px.size(); ++k) { zn.cx += px[k]; zn.cy += py[k]; }
			zn.cx /= double(px.size()); zn.cy /= double(px.size());
			zn.a0 = zn.b0 = 1e300; zn.a1 = zn.b1 = -1e300;
			for (size_t k = 0; k < px.size(); ++k)
			{
				double a, b;
				zn.frame(px[k], py[k], a, b);
				zn.a0 = std::min(zn.a0, a); zn.a1 = std::max(zn.a1, a);
				zn.b0 = std::min(zn.b0, b); zn.b1 = std::max(zn.b1, b);
			}
			zn.a0 -= 14.0 * mpm; zn.a1 += 14.0 * mpm;         // the platforms' ramps, and a little more
			zn.b0 -= 3.3 * sp.unit; zn.b1 += 3.3 * sp.unit;     // the outer platforms, and a little more
			if (zn.a1 - zn.a0 > 2500.0 * mpm || zn.b1 - zn.b0 > 400.0 * mpm)
				continue; // two places of one name, or a line of them: no one station
			// the land under it
			zn.gn = std::max(2, std::min(64, int((zn.a1 - zn.a0) / (10.0 * mpm)) + 1));
			zn.gm = std::max(2, std::min(24, int((zn.b1 - zn.b0) / (10.0 * mpm)) + 1));
			zn.g.resize(size_t(zn.gn) * size_t(zn.gm));
			for (int j = 0; j < zn.gm; ++j)
				for (int i = 0; i < zn.gn; ++i)
				{
					double x, y;
					zn.place(zn.a0 + (zn.a1 - zn.a0) * i / (zn.gn - 1), zn.b0 + (zn.b1 - zn.b0) * j / (zn.gm - 1), x, y);
					zn.g[size_t(j) * size_t(zn.gn) + size_t(i)] = float(double(dem.sample(x, y, 8)) * exaggeration);
				}
			// its level: the highest of the land under its platforms' track
			float top = -1e30f, low = 1e30f;
			for (const PlatformRun &pl : zn.plats)
			{
				if (size_t(pl.run) + 1 >= run_first.size())
					continue;
				for (size_t k = run_first[pl.run]; k < run_first[pl.run + 1]; ++k)
				{
					const size_t i = order[k];
					if (nodes[i].level == 0 && chain[i] >= pl.c0 - 4.0 * mpm && chain[i] <= pl.c1 + 4.0 * mpm)
					{
						top = std::max(top, ground[i]);
						low = std::min(low, ground[i]);
					}
				}
			}
			// on a steep slope the foundation would stand many storeys tall at its low end: not unless
			// the player asks for it at this station
			if (rule.base < 0 && top > -1e29f && top - low > 3.0f)
				zn.base = false, zn.raise = 0;
			if (!zn.base && !zn.bridge)
				continue;
			if (top < -1e29f) // no node of its track within: the land at its platforms then
				for (size_t k = 0; k < px.size(); ++k)
				{
					double a, b;
					zn.frame(px[k], py[k], a, b);
					top = std::max(top, zn.land(a, b));
				}
			zn.z = top + zn.raise;
			zones.push_back(std::move(zn));
		}
	}
	// The track on the ground in a levelled station is lifted to its level, and from there runs down
	// to its own height at no more than `slope`. (Only ever lifted: the station stands on a foundation.)
	void level_stations(std::vector<float> &z, double slope)
	{
		const size_t n = nodes.size();
		std::vector<float> want;
		stations_levelled = 0;
		for (const StationZone &zn : zones)
		{
			if (!zn.base)
				continue;
			if (want.empty())
				want.assign(n, -1e30f);
			++stations_levelled;
			for (size_t i = 0; i < n; ++i)
				if (nodes[i].level == 0 && zn.inside(nodes[i].x, nodes[i].y))
					want[i] = std::max(want[i], zn.z);
		}
		if (want.empty())
			return;
		const float g = float(slope);
		for (int pass = 0; pass < 400; ++pass)
		{
			bool moved = false;
			const auto relax = [&](const TrackEdge &e) {
				if (e.platform == 2)
					return;
				const size_t a = size_t(e.a), b = size_t(e.b);
				if (nodes[a].level != 0 || nodes[b].level != 0)
					return;
				const float step = g * e.length;
				if (want[b] < want[a] - step) { want[b] = want[a] - step; moved = true; }
				if (want[a] < want[b] - step) { want[a] = want[b] - step; moved = true; }
			};
			for (size_t k = 0; k < edges.size(); ++k) relax(edges[k]);
			for (size_t k = edges.size(); k-- > 0;) relax(edges[k]);
			if (!moved)
				break;
		}
		for (size_t i = 0; i < n; ++i)
			if (nodes[i].level == 0 && want[i] > z[i])
				z[i] = want[i];
	}

	void build()
	{
		edges.clear();
		structure_edges = 0;
		const size_t n = nodes.size();
		// A link the other node does not return is no link: it is cut, so that the edges (a pair of
		// nodes that name each other) and the walks along the runs (which follow the links) agree.
		// (Such a pair had an edge when the lower-numbered node named the other, and none the other way.)
		for (size_t i = 0; i < n; ++i)
			for (int32_t *slot : { &nodes[i].a, &nodes[i].b })
			{
				const int32_t j = *slot;
				if (j >= 0 && (size_t(j) >= n || (nodes[size_t(j)].a != int32_t(i) && nodes[size_t(j)].b != int32_t(i))))
					*slot = -1;
			}
		std::unordered_map<uint64_t, uint32_t> edge_of;
		for (size_t i = 0; i < n; ++i)
			for (int32_t j : { nodes[i].a, nodes[i].b })
			{
				if (j < 0 || size_t(j) <= i)
					continue; // each pair once
				if (j == nodes[i].b && nodes[i].a == nodes[i].b && edge_of.count((uint64_t(i) << 32) | uint32_t(j)) != 0)
					continue; // (a node that names the same neighbour twice)
				const uint8_t la = nodes[i].level, lb = nodes[size_t(j)].level;
				// a tunnel meeting a viaduct directly has no sensible shape: it is left as painted
				const bool tun = is_tunnel(la) || is_tunnel(lb), via = is_viaduct(la) || is_viaduct(lb);
				const uint8_t kind = uint8_t(tun && via ? 3 : (tun ? 1 : (via ? 2 : 0)));
				const double dx = nodes[size_t(j)].x - nodes[i].x, dy = nodes[size_t(j)].y - nodes[i].y;
				edge_of[(uint64_t(i) << 32) | uint32_t(j)] = uint32_t(edges.size());
				const bool only_platform = i < flags.size() && size_t(j) < flags.size() && flags[i] != 0 && flags[size_t(j)] != 0;
				edges.push_back({ int32_t(i), j, kind, uint8_t(only_platform ? 2 : 0), float(std::sqrt(dx * dx + dy * dy)) });
				{
					const auto pl = edge_plan.find((uint64_t(i) << 32) | uint32_t(j));
					edges.back().plan = pl != edge_plan.end() ? pl->second : std::max(nodes[i].plan, nodes[size_t(j)].plan);
				}
				structure_edges += (kind == 1 || kind == 2) && !only_platform ? 1 : 0;
			}
		for (const TrackPlatform &p : platforms)
		{
			const uint64_t lo = uint64_t(p.a < p.b ? p.a : p.b), hi = uint64_t(p.a < p.b ? p.b : p.a);
			const auto it = edge_of.find((lo << 32) | uint32_t(hi));
			if (it != edge_of.end())
			{
				edges[it->second].platform = 1;
				edges[it->second].station = p.station;
			}
		}
		grid.clear();
		for (size_t k = 0; k < edges.size(); ++k)
			grid_insert(k);
		ground.assign(n, 0.f);
		offset.assign(n, 0.f);
		chain.assign(n, 0.0);
		run.assign(n, 0);
		mitre_x.assign(n, 0.f);
		mitre_y.assign(n, 0.f);
		// across-track vector at each node: the bisector of its two edges, lengthened so that a
		// ribbon keeps its width through the bend
		for (size_t i = 0; i < n; ++i)
		{
			double dx = 0, dy = 0;
			int used = 0;
			const TrackNode &p = nodes[i];
			if (p.a >= 0)
			{
				const double ex = p.x - nodes[size_t(p.a)].x, ey = p.y - nodes[size_t(p.a)].y, l = std::sqrt(ex * ex + ey * ey);
				if (l > 1e-6) { dx += ex / l; dy += ey / l; ++used; }
			}
			if (p.b >= 0)
			{
				const double ex = nodes[size_t(p.b)].x - p.x, ey = nodes[size_t(p.b)].y - p.y, l = std::sqrt(ex * ex + ey * ey);
				if (l > 1e-6) { dx += ex / l; dy += ey / l; ++used; }
			}
			const double l = std::sqrt(dx * dx + dy * dy);
			if (used == 0 || l < 1e-6)
				continue;
			// |sum of two unit vectors| / 2 is the cosine of half the turn
			const double stretch = used == 2 ? std::min(2.5, 2.0 / l) : 1.0;
			mitre_x[i] = float(-dy / l * stretch);
			mitre_y[i] = float(dx / l * stretch);
		}
		// Distance along each run of track, so sleepers, piers and dashes line up from edge to
		// edge. A node has at most two neighbours, so a run is a path or a closed loop; the two
		// neighbour slots are in no particular order, so it is walked by "the neighbour I did
		// not come from", starting at an end (or anywhere, for a loop).
		std::vector<uint8_t> seen(n, 0);
		uint32_t runs = 0;
		order.clear();
		run_first.clear();
		order.reserve(n);
		const auto walk = [&](size_t start) {
			double d = 0;
			int32_t from = -1;
			size_t at = start;
			run_first.push_back(uint32_t(order.size()));
			for (size_t guard = 0; guard < n; ++guard)
			{
				seen[at] = 1;
				chain[at] = d;
				run[at] = runs;
				order.push_back(uint32_t(at));
				const TrackNode &p = nodes[at];
				int32_t next = -1;
				for (int32_t c : { p.a, p.b })
					if (c >= 0 && c != from && next < 0)
						next = c;
				if (next < 0 || seen[size_t(next)])
					break;
				const double ex = nodes[size_t(next)].x - p.x, ey = nodes[size_t(next)].y - p.y;
				d += std::sqrt(ex * ex + ey * ey);
				from = int32_t(at);
				at = size_t(next);
			}
			++runs;
		};
		for (int loops = 0; loops < 2; ++loops)
			for (size_t s = 0; s < n; ++s)
			{
				if (seen[s])
					continue;
				const TrackNode &p = nodes[s];
				const int links = (p.a >= 0 ? 1 : 0) + (p.b >= 0 && p.b != p.a ? 1 : 0);
				if (links < 2 || loops == 1) // ends first; what is left after that is closed loops
					walk(s);
			}
		run_first.push_back(uint32_t(order.size()));
		// each signal stands on the edge it is nearest to
		for (TrackSignal &s : signals)
		{
			s.edge = -1;
			double best = 4.0 * 4.0, t = 0;
			const int64_t cx = int64_t(std::floor(s.x / kCell)), cy = int64_t(std::floor(s.y / kCell));
			for (int64_t dy = -1; dy <= 1; ++dy)
				for (int64_t dx = -1; dx <= 1; ++dx)
				{
					const auto it = grid.find(cell_key(cx + dx, cy + dy));
					if (it == grid.end())
						continue;
					for (uint32_t k : it->second)
					{
						if (edges[k].platform == 2)
							continue;
						const double d2 = edge_distance2(edges[k], s.x, s.y, t);
						if (d2 < best)
						{
							best = d2;
							s.edge = int32_t(k);
							s.t = float(t);
						}
					}
				}
		}
		++stamp;
	}

	// Clearance of a viaduct level and cover of a tunnel level, metres.
	static double clearance(uint8_t level) { return 9.0 * double(level / 2); }
	static double cover(uint8_t level) { return 10.0 + 12.0 * double(level / 2); }

	// The heights' limits are relaxed along the edges: `relax(e)` relaxes one edge and says which of
	// its ends moved (1: a, 2: b). First in sweeps over the edges in their order, forward and back,
	// at most `passes` of them; returns whether the last one still moved something.
	template <class Relax> bool sweep(Relax &relax, int passes) const
	{
		for (int pass = 0; pass < passes; ++pass)
		{
			bool moved = false;
			for (size_t k = 0; k < edges.size(); ++k) moved = relax(edges[k]) != 0 || moved;
			for (size_t k = edges.size(); k-- > 0;) moved = relax(edges[k]) != 0 || moved;
			if (!moved)
				return false;
		}
		return true;
	}
	// ... and what the sweeps left unfinished, by a work list: the edges at a node are relaxed again
	// whenever it moves, until nothing moves. (A sweep carries a change along a structure only as far
	// as its edges come in order: a long one whose nodes the save lists in no order along it moves on
	// by a node or two a sweep, and a fixed number of sweeps had left it half done.) The relaxations
	// are the sweeps' own, so where those had settled nothing changes; at most `budget` of them, in
	// case rules that pull a node two ways (a ground node between a viaduct and a tunnel) never settle.
	template <class Relax> void settle(Relax &relax) const
	{
		const size_t n = nodes.size();
		size_t budget = 64 * (edges.size() + 64);
		std::vector<uint32_t> first(n + 1, 0), at_node(edges.size() * 2);
		for (const TrackEdge &e : edges)
		{
			++first[size_t(e.a) + 1];
			++first[size_t(e.b) + 1];
		}
		for (size_t i = 0; i < n; ++i)
			first[i + 1] += first[i];
		{
			std::vector<uint32_t> fill(first.begin(), first.end() - 1);
			for (uint32_t k = 0; k < uint32_t(edges.size()); ++k)
			{
				at_node[fill[size_t(edges[k].a)]++] = k;
				at_node[fill[size_t(edges[k].b)]++] = k;
			}
		}
		std::vector<uint8_t> queued(n, 1);
		std::deque<uint32_t> work;
		for (uint32_t i = 0; i < uint32_t(n); ++i)
			work.push_back(i);
		while (!work.empty() && budget > 0)
		{
			const uint32_t i = work.front();
			work.pop_front();
			queued[i] = 0;
			for (uint32_t s = first[i]; s < first[size_t(i) + 1] && budget > 0; ++s, --budget)
			{
				const TrackEdge &e = edges[at_node[s]];
				const int moved = relax(e);
				if ((moved & 1) != 0 && !queued[size_t(e.a)]) { queued[size_t(e.a)] = 1; work.push_back(uint32_t(e.a)); }
				if ((moved & 2) != 0 && !queued[size_t(e.b)]) { queued[size_t(e.b)] = 1; work.push_back(uint32_t(e.b)); }
			}
		}
	}

	// Works out every tunnel's and viaduct's height. `exaggeration` stretches the ground the
	// same way the terrain mesh does; `grade` is the steepest slope allowed, as a fraction,
	// on unstretched ground (5 % is about the limit of real metro lines).
	// `window`: for a graph built from segments, half the length over which a change of grade
	// is rounded, Mercator metres (see solve_polyline). `hold`: how far apart (Mercator metres)
	// a branch and the track it leaves at a switch must be before the branch goes its own way
	// up or down (0: at once).
	void update_profiles(const Dem &dem, double exaggeration, double grade = 0.05, double window = 60.0, double hold = 0.0)
	{
		for (size_t i = 0; i < nodes.size(); ++i)
			ground[i] = float(double(dem.sample(nodes[i].x, nodes[i].y, 8)) * exaggeration);
		if (polyline)
			make_station_zones(dem, exaggeration);
		else
			zones.clear();
		if (polyline)
			solve_polyline(grade * exaggeration, window, hold);
		else
			solve(grade * exaggeration);
	}

	// The heights of a graph built from segments, from ground heights already in `ground`.
	//
	// A node of level 0 is on the ground: either plain track, or the point where a structure
	// begins (build_region gives every point where a tunnel or viaduct meets something else
	// level 0). From there a viaduct climbs and a tunnel dives at no more than `slope`; once
	// clear, a viaduct is the lowest line that keeps its clearance and that slope, a tunnel the
	// highest that keeps its cover. So a viaduct that runs straight into a tunnel comes down
	// to the ground between the two and goes under from there.
	// Then every run is smoothed along its length over `window` to either side, which turns
	// each change of grade (the foot and the top of a ramp, a crest, a sag) into a curve. Track
	// on the ground far from any structure is left on the ground.
	void solve_polyline(double slope, double window, double hold = 0.0)
	{
		const size_t n = nodes.size();
		crossings_parted = 0;
		std::vector<float> z(n), lim(n);
		const auto flagged = [&](size_t i) { return i < flags.size() && flags[i] != 0; };
		for (size_t i = 0; i < n; ++i)
		{
			const TrackNode &p = nodes[i];
			if (is_viaduct(p.level)) { z[i] = ground[i] + float(clearance(p.level)); lim[i] = 1e30f; }
			else if (is_tunnel(p.level)) { z[i] = ground[i] - float(cover(p.level)); lim[i] = -1e30f; }
			else { z[i] = ground[i]; lim[i] = ground[i]; }
		}
		const float g = float(slope);
		// (says which ends moved: 1 a, 2 b)
		const auto relax = [&](const TrackEdge &e) {
			if ((e.kind != 1 && e.kind != 2) || e.platform == 2)
				return 0;
			const size_t a = size_t(e.a), b = size_t(e.b);
			const float step = g * e.length;
			int moved = 0;
			if (e.kind == 2)
			{
				// how high the ramp up from the ground has got by here
				if (lim[a] > lim[b] + step) { lim[a] = lim[b] + step; moved |= 1; }
				if (lim[b] > lim[a] + step) { lim[b] = lim[a] + step; moved |= 2; }
				if (nodes[a].level != 0 && nodes[b].level != 0)
				{
					if (z[a] < z[b] - step) { z[a] = z[b] - step; moved |= 1; }
					if (z[b] < z[a] - step) { z[b] = z[a] - step; moved |= 2; }
				}
			}
			else
			{
				if (lim[a] < lim[b] - step) { lim[a] = lim[b] - step; moved |= 1; }
				if (lim[b] < lim[a] - step) { lim[b] = lim[a] - step; moved |= 2; }
				if (nodes[a].level != 0 && nodes[b].level != 0)
				{
					if (z[a] > z[b] + step) { z[a] = z[b] + step; moved |= 1; }
					if (z[b] > z[a] + step) { z[b] = z[a] + step; moved |= 2; }
				}
			}
			return moved;
		};
		if (sweep(relax, 80))
			settle(relax);
		for (size_t i = 0; i < n; ++i)
		{
			if (is_viaduct(nodes[i].level)) z[i] = std::min(z[i], lim[i]);
			else if (is_tunnel(nodes[i].level)) z[i] = std::max(z[i], lim[i]);
		}

		// smoothing, run by run
		if (window > 1.0 && run_first.size() >= 2)
		{
			std::vector<double> d, zs, acc;
			std::vector<float> gap;
			const double ds = std::max(3.0, window / 6.0), reach = 2.5 * window;
			for (size_t r = 0; r + 1 < run_first.size(); ++r)
			{
				const size_t i0 = run_first[r], i1 = run_first[r + 1], m = i1 - i0;
				if (m < 3 || flagged(order[i0]))
					continue;
				bool any = false;
				for (size_t k = i0; k < i1 && !any; ++k)
					any = nodes[order[k]].level != 0;
				if (!any)
					continue; // plain track on the ground all the way
				// distance along the run (the walk's own, which starts at 0)
				d.resize(m);
				d[0] = 0;
				for (size_t k = 1; k < m; ++k)
				{
					const TrackNode &P = nodes[order[i0 + k - 1]], &Q = nodes[order[i0 + k]];
					d[k] = d[k - 1] + std::sqrt((Q.x - P.x) * (Q.x - P.x) + (Q.y - P.y) * (Q.y - P.y));
				}
				const double total = d[m - 1];
				if (total < ds)
					continue;
				// the profile at even steps
				size_t cnt = size_t(total / ds) + 2;
				cnt = cnt > 200000 ? 200000 : cnt;
				const double step = total / double(cnt - 1);
				zs.resize(cnt);
				for (size_t j = 0, k = 0; j < cnt; ++j)
				{
					const double at = step * double(j);
					while (k + 2 < m && d[k + 1] < at) ++k;
					const double span = d[k + 1] - d[k], t = span > 1e-9 ? std::min(1.0, std::max(0.0, (at - d[k]) / span)) : 0.0;
					zs[j] = double(z[order[i0 + k]]) + (double(z[order[i0 + k + 1]]) - double(z[order[i0 + k]])) * t;
				}
				// a running mean twice over: a kernel shaped like a tent, so the slope changes smoothly
				const long w = long(window / step + 0.5);
				if (w >= 1)
					for (int twice = 0; twice < 2; ++twice)
					{
						acc.assign(cnt + 1, 0.0);
						for (size_t j = 0; j < cnt; ++j) acc[j + 1] = acc[j] + zs[j];
						// past an end of the run the profile carries on level
						const double first = zs[0], last = zs[cnt - 1];
						for (long j = 0; j < long(cnt); ++j)
						{
							const long lo = j - w, hi = j + w;
							double sum = acc[size_t(std::min(hi, long(cnt) - 1)) + 1] - acc[size_t(std::max(lo, 0L))];
							if (lo < 0) sum += first * double(-lo);
							if (hi > long(cnt) - 1) sum += last * double(hi - (long(cnt) - 1));
							zs[size_t(j)] = sum / double(2 * w + 1);
						}
					}
				// how far each ground node is from the nearest structure along the run
				gap.assign(m, 1e30f);
				float since = 1e30f;
				for (size_t k = 0; k < m; ++k)
				{
					since = nodes[order[i0 + k]].level != 0 ? 0.f : since + (k > 0 ? float(d[k] - d[k - 1]) : 0.f);
					gap[k] = since;
				}
				since = 1e30f;
				for (size_t k = m; k-- > 0;)
				{
					since = nodes[order[i0 + k]].level != 0 ? 0.f : since + (k + 1 < m ? float(d[k + 1] - d[k]) : 0.f);
					gap[k] = std::min(gap[k], since);
				}
				for (size_t k = 0; k < m; ++k)
				{
					const size_t i = order[i0 + k];
					const double at = d[k] / step;
					const size_t j = std::min(size_t(at), cnt - 2);
					const double smooth = zs[j] + (zs[j + 1] - zs[j]) * std::min(1.0, at - double(j));
					const double share = nodes[i].level != 0 ? 1.0 : std::max(0.0, 1.0 - double(gap[k]) / reach);
					z[i] = float(double(z[i]) + (smooth - double(z[i])) * share);
				}
			}
		}
		part_crossings(z, slope);
		// stations on their foundations (before the branches are matched to what they leave)
		level_stations(z, slope);
		// The end of a run that branches off another one at a switch starts at that one's height.
		// A short run with a switch at either end (a crossover, a connecting curve, the few dozen
		// metres between a switch on a viaduct and one on the ground) is simply an even ramp from
		// the one height to the other. Otherwise the run comes back to its own profile over the
		// next stretch, and by its far end at the latest: what it joins there, or the ground it
		// ends on, stays where it is. Ground that is lifted this way becomes an embankment.
		{
			const double fade0 = std::max(120.0, 3.0 * window);
			std::vector<double> along;
			for (size_t r = 0; r + 1 < run_first.size(); ++r)
			{
				const size_t i0 = run_first[r], i1 = run_first[r + 1], m = i1 - i0;
				if (m < 2)
					continue;
				const size_t first = order[i0], last = order[i1 - 1];
				const bool at_first = first < attach.size() && attach[first] >= 0 && size_t(attach[first]) < n;
				const bool at_last = last < attach.size() && attach[last] >= 0 && size_t(attach[last]) < n;
				if (!at_first && !at_last)
					continue;
				along.assign(m, 0.0);
				for (size_t k = 1; k < m; ++k)
				{
					const TrackNode &P = nodes[order[i0 + k - 1]], &Q = nodes[order[i0 + k]];
					along[k] = along[k - 1] + std::sqrt((Q.x - P.x) * (Q.x - P.x) + (Q.y - P.y) * (Q.y - P.y));
				}
				const double total = along[m - 1];
				if (total < 0.5)
					continue;
				if (at_first && at_last && total < 2.0 * fade0)
				{
					const double za = double(z[size_t(attach[first])]), zb = double(z[size_t(attach[last])]);
					for (size_t k = 0; k < m; ++k)
					{
						const double t = along[k] / total;
						z[order[i0 + k]] = float(za + (zb - za) * t * t * (3.0 - 2.0 * t));
					}
					continue;
				}
				const double fade = std::min(fade0, at_first && at_last ? total * 0.5 : total);
				for (int end = 0; end < 2; ++end)
				{
					if (!(end == 0 ? at_first : at_last))
						continue;
					const size_t e = end == 0 ? first : last;
					double delta = double(z[size_t(attach[e])]) - double(z[e]);
					// Close to the switch the two tracks still lie side by side and their decks (or
					// beds) overlap: there the branch keeps to the height of the track it leaves, point
					// by point, and turns towards its own height only once the two are `hold` apart.
					double held = 0;
					const uint32_t other = run[size_t(attach[e])];
					if (hold > 0 && other != uint32_t(r))
						for (size_t q = 0; q < m; ++q)
						{
							const size_t kk = end == 0 ? q : m - 1 - q;
							const size_t i = order[i0 + kk];
							const double d = end == 0 ? along[kk] : total - along[kk];
							if (d > fade0 || d > total * 0.5)
								break;
							double best = hold * hold;
							float beside = 0;
							bool found = false;
							scan(nodes[i].x, nodes[i].y, hold, [&](uint32_t j) {
								const TrackEdge &f = edges[j];
								if (f.platform == 2 || run[size_t(f.a)] != other)
									return;
								double t = 0;
								const double d2 = edge_distance2(f, nodes[i].x, nodes[i].y, t);
								if (d2 < best)
								{
									best = d2;
									found = true;
									beside = z[size_t(f.a)] + (z[size_t(f.b)] - z[size_t(f.a)]) * float(t);
								}
							});
							if (!found)
								break;
							delta = double(beside) - double(z[i]);
							z[i] = beside;
							held = d;
						}
					if (std::fabs(delta) < 0.02)
						continue;
					for (size_t k = 0; k < m; ++k)
					{
						const double d = end == 0 ? along[k] : total - along[k];
						if (held > 0 && d <= held)
							continue; // kept to the other track's height
						const double t = 1.0 - (d - held) / fade;
						if (t <= 0)
							continue;
						z[order[i0 + k]] = float(double(z[order[i0 + k]]) + delta * t * t * (3.0 - 2.0 * t));
					}
				}
			}
		}
		for (size_t i = 0; i < n; ++i)
			offset[i] = z[i] - ground[i];
		// a platform stands at the height of the track it serves
		for (size_t i = 0; i < n && i < flags.size(); ++i)
			if (flags[i] != 0)
			{
				int kind = -1;
				const float at = track_at(nodes[i].x, nodes[i].y, 8.0, kind);
				offset[i] = kind == 1 ? 0.f : at;
			}
		++stamp;
	}

	// Two viaducts that cross without meeting, at the same height, would run through each other
	// (the game lets tracks of one level cross as if the other were not there). One of them goes
	// over: it is lifted by a level across the crossing, on ramps of the given slope. Which one:
	// the one with more room for the ramps (track of its own to either side before it reaches
	// the ground or its end); with about the same room, the one that heads more to the north,
	// so that the two tracks of a double line are treated alike.
	void part_crossings(std::vector<float> &z, double slope)
	{
		const size_t n = nodes.size();
		if (n == 0 || edges.empty())
			return;
		std::vector<uint32_t> place(n, 0);
		for (size_t k = 0; k < order.size(); ++k)
			place[order[k]] = uint32_t(k);
		// how far along its run from node i (towards the run's start, towards its end) the viaduct goes on
		const auto room = [&](size_t i) {
			const size_t r = run[i], i0 = run_first[r], i1 = run_first[r + 1];
			double both[2] = { 0, 0 };
			for (int dir = 0; dir < 2; ++dir)
			{
				size_t k = place[i];
				while (both[dir] < 400.0)
				{
					if (nodes[order[k]].level == 0 || (dir == 0 ? k == i0 : k + 1 >= i1))
						break;
					const size_t next = dir == 0 ? k - 1 : k + 1;
					const TrackNode &P = nodes[order[k]], &Q = nodes[order[next]];
					both[dir] += std::sqrt((Q.x - P.x) * (Q.x - P.x) + (Q.y - P.y) * (Q.y - P.y));
					k = next;
				}
			}
			return std::min(both[0], both[1]);
		};
		// A crossing with a switch close by on either track is a junction laid out on the flat (the
		// track that leaves the far line of a double track crosses the near one on its way out):
		// those are left as they are.
		std::vector<uint8_t> is_switch(n, 0);
		for (size_t i = 0; i < n && i < attach.size(); ++i)
			if (attach[i] >= 0 && size_t(attach[i]) < n)
				is_switch[i] = is_switch[size_t(attach[i])] = 1;
		const auto switch_near = [&](size_t i) {
			const size_t r = run[i], i0 = run_first[r], i1 = run_first[r + 1];
			for (int dir = 0; dir < 2; ++dir)
			{
				size_t k = place[i];
				double gone = 0;
				while (gone < 160.0)
				{
					if (is_switch[order[k]])
						return true;
					if (dir == 0 ? k == i0 : k + 1 >= i1)
						break;
					const size_t next = dir == 0 ? k - 1 : k + 1;
					const TrackNode &P = nodes[order[k]], &Q = nodes[order[next]];
					gone += std::sqrt((Q.x - P.x) * (Q.x - P.x) + (Q.y - P.y) * (Q.y - P.y));
					k = next;
				}
			}
			return false;
		};
		const double rise = clearance(2), flat = 14.0, ramp = std::max(60.0, rise / std::max(slope, 0.02));
		std::vector<float> bump(n, 0.f);
		for (size_t k = 0; k < edges.size(); ++k)
		{
			const TrackEdge &e = edges[k];
			if (e.kind != 2 || e.platform == 2 || e.length < 0.5f || planned(e))
				continue;
			const TrackNode &A = nodes[size_t(e.a)], &B = nodes[size_t(e.b)];
			const int64_t cx0 = int64_t(std::floor(std::min(A.x, B.x) / kCell)), cx1 = int64_t(std::floor(std::max(A.x, B.x) / kCell));
			const int64_t cy0 = int64_t(std::floor(std::min(A.y, B.y) / kCell)), cy1 = int64_t(std::floor(std::max(A.y, B.y) / kCell));
			for (int64_t cy = cy0; cy <= cy1; ++cy)
				for (int64_t cx = cx0; cx <= cx1; ++cx)
				{
					const auto it = grid.find(cell_key(cx, cy));
					if (it == grid.end())
						continue;
					for (uint32_t j : it->second)
					{
						const TrackEdge &f = edges[j];
						if (j <= k || f.kind != 2 || f.platform == 2 || f.length < 0.5f || planned(f) || run[size_t(f.a)] == run[size_t(e.a)])
							continue;
						if (f.a == e.a || f.a == e.b || f.b == e.a || f.b == e.b)
							continue;
						const TrackNode &C = nodes[size_t(f.a)], &D = nodes[size_t(f.b)];
						const double rx = B.x - A.x, ry = B.y - A.y, sx = D.x - C.x, sy = D.y - C.y, den = rx * sy - ry * sx;
						if (std::fabs(den) < 0.17 * double(e.length) * double(f.length))
							continue; // all but parallel: tracks side by side, or one joining the other
						const double t = ((C.x - A.x) * sy - (C.y - A.y) * sx) / den, u = ((C.x - A.x) * ry - (C.y - A.y) * rx) / den;
						if (t < 0 || t > 1 || u < 0 || u > 1)
							continue;
						const double ze = double(z[size_t(e.a)]) + (double(z[size_t(e.b)]) - double(z[size_t(e.a)])) * t;
						const double zf = double(z[size_t(f.a)]) + (double(z[size_t(f.b)]) - double(z[size_t(f.a)])) * u;
						if (std::fabs(ze - zf) > rise * 0.75)
							continue; // one is well over the other already
						if (switch_near(size_t(e.a)) || switch_near(size_t(f.a)))
							continue;
						const double re = room(size_t(t < 0.5 ? e.a : e.b)), rf = room(size_t(u < 0.5 ? f.a : f.b));
						const double ne = std::fabs(ry) / double(e.length), nf = std::fabs(sy) / double(f.length); // how much each heads north
						const bool lift_e = re > 2.0 * rf ? true : (rf > 2.0 * re ? false : ne > nf);
						const double px = A.x + rx * t, py = A.y + ry * t, want = rise - ((lift_e ? ze - zf : zf - ze));
						// along the lifted run, both ways from the crossing
						const size_t start = size_t(lift_e ? (t < 0.5 ? e.a : e.b) : (u < 0.5 ? f.a : f.b));
						const size_t r = run[start], i0 = run_first[r], i1 = run_first[r + 1];
						for (int dir = 0; dir < 2; ++dir)
						{
							size_t at = place[start];
							if (dir == 1)
							{
								if (at + 1 >= i1)
									continue;
								++at; // the other way starts one node on
							}
							for (;;)
							{
								const size_t i = order[at];
								if (nodes[i].level == 0)
									break;
								const double dist = std::sqrt((nodes[i].x - px) * (nodes[i].x - px) + (nodes[i].y - py) * (nodes[i].y - py));
								const double w = dist <= flat ? 1.0 : 1.0 - (dist - flat) / ramp;
								if (w <= 0)
									break;
								const float b = float(want * w * w * (3.0 - 2.0 * w));
								if (b > bump[i]) bump[i] = b;
								if (dir == 0)
								{
									if (at == i0) break;
									--at;
								}
								else
								{
									if (at + 1 >= i1) break;
									++at;
								}
							}
						}
						++crossings_parted;
					}
				}
		}
		// A lift cannot start on the ground or at a switch: it grows from there at no more than
		// one and a half times the slope, however near the crossing is.
		{
			std::vector<float> togo(n, 1e30f);
			for (size_t r = 0; r + 1 < run_first.size(); ++r)
			{
				const size_t i0 = run_first[r], i1 = run_first[r + 1];
				for (int dir = 0; dir < 2; ++dir)
				{
					float since = 1e30f;
					for (size_t c = 0; c < i1 - i0; ++c)
					{
						const size_t k = dir == 0 ? i0 + c : i1 - 1 - c, i = order[k];
						const bool fixed = nodes[i].level == 0 || (i < attach.size() && attach[i] >= 0);
						if (c > 0 && since < 1e29f)
						{
							const size_t prev = order[dir == 0 ? k - 1 : k + 1];
							since += float(std::sqrt((nodes[i].x - nodes[prev].x) * (nodes[i].x - nodes[prev].x) + (nodes[i].y - nodes[prev].y) * (nodes[i].y - nodes[prev].y)));
						}
						if (fixed)
							since = 0;
						togo[i] = std::min(togo[i], since);
					}
				}
			}
			for (size_t i = 0; i < n; ++i)
				if (bump[i] > 0)
					bump[i] = std::min(bump[i], float(1.5 * slope) * togo[i]);
		}
		for (size_t i = 0; i < n; ++i)
			z[i] += bump[i];
	}

	// The same, from ground heights already in `ground`. `slope`: the steepest slope allowed.
	void solve(double slope)
	{
		const size_t n = nodes.size();
		std::vector<float> z(n);
		for (size_t i = 0; i < n; ++i)
		{
			const TrackNode &p = nodes[i];
			if (is_viaduct(p.level)) z[i] = ground[i] + float(clearance(p.level));
			else if (is_tunnel(p.level)) z[i] = ground[i] - float(cover(p.level));
			else z[i] = ground[i];
		}
		// Sweep the limits along the edges until nothing moves: viaducts are pushed up by their
		// higher neighbours, tunnels pulled down by their lower ones. Ground nodes stay put; the
		// edge that joins a structure to the ground is its ramp and takes whatever slope it needs.
		const float g = float(slope);
		const auto relax = [&](const TrackEdge &e) {
			if (e.kind != 1 && e.kind != 2)
				return 0;
			const uint8_t la = nodes[size_t(e.a)].level, lb = nodes[size_t(e.b)].level;
			if (la == 0 || lb == 0)
				return 0;
			float &za = z[size_t(e.a)], &zb = z[size_t(e.b)];
			const float lim = g * e.length;
			int moved = 0;
			if (e.kind == 2)
			{
				if (za < zb - lim) { za = zb - lim; moved |= 1; }
				if (zb < za - lim) { zb = za - lim; moved |= 2; }
			}
			else
			{
				if (za > zb + lim) { za = zb + lim; moved |= 1; }
				if (zb > za + lim) { zb = za + lim; moved |= 2; }
			}
			return moved;
		};
		if (sweep(relax, 60))
			settle(relax);
		for (size_t i = 0; i < n; ++i)
			offset[i] = z[i] - ground[i];
		++stamp;
	}

	// The track under a point, for something standing on it: the nearest edge within `reach`
	// metres. Returns its height above the ground there (0 on plain ground or with no track
	// near) and, in `kind`, what it is (-1 for no track).
	float track_at(double x, double y, double reach, int &kind) const
	{
		const int64_t cx = int64_t(std::floor(x / kCell)), cy = int64_t(std::floor(y / kCell));
		double best = reach * reach, t = 0;
		float result = 0;
		kind = -1;
		for (int64_t dy = -1; dy <= 1; ++dy)
			for (int64_t dx = -1; dx <= 1; ++dx)
			{
				const auto it = grid.find(cell_key(cx + dx, cy + dy));
				if (it == grid.end())
					continue;
				for (uint32_t k : it->second)
				{
					const TrackEdge &e = edges[k];
					if (e.platform == 2 || planned(e))
						continue;
					const double d2 = edge_distance2(e, x, y, t);
					if (d2 < best)
					{
						best = d2;
						result = float(offset[size_t(e.a)] + (offset[size_t(e.b)] - offset[size_t(e.a)]) * t);
						kind = e.kind;
					}
				}
			}
		return result;
	}
	float offset_at(double x, double y, double reach = 12.0) const
	{
		int kind;
		return track_at(x, y, reach, kind);
	}

	// Where something that runs on the rails is: the point of the nearest track to (x, y).
	struct Spot
	{
		bool found = false;
		double x = 0, y = 0;   // the point on the centre line
		float tx = 0, ty = 0;  // unit vector along the track
		float height = 0;      // of the track there: ground plus offset, metres stretched like the terrain
		float ground = 0;
		int kind = -1;
		int32_t edge = -1;     // the edge it lies on
		float t = 0;           // ... and how far along it, 0 at its a to 1 at its b
	};
	// `want`: 0 ground, 1 tunnel, 2 viaduct, or -1 for whatever is nearest. `dx, dy`: if not
	// zero, the way the thing points; a track that runs across it is not the one it is on.
	Spot locate(double x, double y, double reach, int want, double dx = 0, double dy = 0) const
	{
		Spot s;
		// the cells the reach touches: an edge is entered in every cell it passes through
		const int64_t cx0 = int64_t(std::floor((x - reach) / kCell)), cx1 = int64_t(std::floor((x + reach) / kCell));
		const int64_t cy0 = int64_t(std::floor((y - reach) / kCell)), cy1 = int64_t(std::floor((y + reach) / kCell));
		double best = reach * reach, t = 0;
		const double dl = std::sqrt(dx * dx + dy * dy);
		for (int64_t gy = cy0; gy <= cy1 && gy <= cy0 + 8; ++gy)
			for (int64_t gx = cx0; gx <= cx1 && gx <= cx0 + 8; ++gx)
			{
				const auto it = grid.find(cell_key(gx, gy));
				if (it == grid.end())
					continue;
				for (uint32_t k : it->second)
				{
					const TrackEdge &e = edges[k];
					if (e.platform == 2 || e.length < 0.01f || (want >= 0 && int(e.kind) != want) || planned(e))
						continue;
					const double d2 = edge_distance2(e, x, y, t);
					if (d2 >= best)
						continue;
					const TrackNode &A = nodes[size_t(e.a)], &B = nodes[size_t(e.b)];
					const double ex = (B.x - A.x) / e.length, ey = (B.y - A.y) / e.length;
					if (dl > 1e-6 && std::fabs(ex * dx + ey * dy) < 0.7 * dl)
						continue;
					best = d2;
					s.found = true;
					s.x = A.x + (B.x - A.x) * t; s.y = A.y + (B.y - A.y) * t;
					s.tx = float(ex); s.ty = float(ey);
					s.ground = float(ground[size_t(e.a)] + (ground[size_t(e.b)] - ground[size_t(e.a)]) * t);
					s.height = s.ground + float(offset[size_t(e.a)] + (offset[size_t(e.b)] - offset[size_t(e.a)]) * t);
					s.kind = e.kind;
					s.edge = int32_t(k);
					s.t = float(t);
				}
			}
		return s;
	}

	// Every edge entered in the cells a circle touches (an edge that passes through several of
	// them is given more than once).
	template <class F> void scan(double x, double y, double radius, F f) const
	{
		const int64_t cx0 = int64_t(std::floor((x - radius) / kCell)), cx1 = int64_t(std::floor((x + radius) / kCell));
		const int64_t cy0 = int64_t(std::floor((y - radius) / kCell)), cy1 = int64_t(std::floor((y + radius) / kCell));
		for (int64_t gy = cy0; gy <= cy1 && gy <= cy0 + 8; ++gy)
			for (int64_t gx = cx0; gx <= cx1 && gx <= cx0 + 8; ++gx)
			{
				const auto it = grid.find(cell_key(gx, gy));
				if (it == grid.end())
					continue;
				for (uint32_t k : it->second)
					f(k);
			}
	}
	// The other tracks within `radius` of a point: f(edge, where along it, squared distance) for
	// every edge that carries built track of its own and is neither edge `self`, nor joined to
	// it, nor (in a graph of closely spaced points) a piece of the same run within reach of
	// `self_chain`, the place along that run the point belongs to.
	template <class F> void each_other(double x, double y, double radius, uint32_t self, double self_chain, F f) const
	{
		const TrackEdge &me = edges[self];
		scan(x, y, radius, [&](uint32_t k) {
			const TrackEdge &e = edges[k];
			if (k == self || e.platform == 2 || e.length < 0.01f || e.a == me.a || e.a == me.b || e.b == me.a || e.b == me.b || planned(e))
				return;
			if (polyline && run[size_t(e.a)] == run[size_t(me.a)] && std::fabs(chain[size_t(e.a)] - self_chain) < 4.0 * radius + 60.0)
				return;
			double t = 0;
			const double d2 = edge_distance2(e, x, y, t);
			if (d2 < radius * radius)
				f(k, t, d2);
		});
	}
	// How high the track of an edge is above its ground at a point of it.
	float offset_on(uint32_t k, double t) const
	{
		const TrackEdge &e = edges[k];
		return offset[size_t(e.a)] + (offset[size_t(e.b)] - offset[size_t(e.a)]) * float(t);
	}
	// How far it is from an edge to the nearest other track on one side of it (+1 left of
	// a -> b, -1 right) at about its own height, in units, looking `reach` units out; `reach` if
	// there is none. Nearer than 0.3 units it is the same track (a switch, a duplicate, the track
	// a platform's own edge lies along). `at`: where along the edge, 0..1. `who`, `who_t`: the
	// edge of that track and where on it (-1 if there is none).
	float side_gap(uint32_t k, float side, double reach, double unit, double at, int32_t &who, double &who_t) const
	{
		who = -1;
		who_t = 0;
		const TrackEdge &e = edges[k];
		const TrackNode &A = nodes[size_t(e.a)], &B = nodes[size_t(e.b)];
		if (e.length < 0.01f)
			return 0;
		const double dx = (B.x - A.x) / e.length, dy = (B.y - A.y) / e.length;
		const double px = -dy * side, py = dx * side, r = reach * unit;
		double best = r;
		for (double t : { at })
		{
			const double x = A.x + (B.x - A.x) * t, y = A.y + (B.y - A.y) * t;
			const float mine = offset_on(k, t);
			scan(x, y, r, [&](uint32_t j) {
				const TrackEdge &f = edges[j];
				if (j == k || f.platform == 2 || f.kind == 1 || f.kind == 3 || f.length < 0.01f || planned(f))
					return;
				double u = 0;
				if (edge_distance2(f, x, y, u) >= best * best)
					return;
				const TrackNode &P = nodes[size_t(f.a)], &Q = nodes[size_t(f.b)];
				const double qx = P.x + (Q.x - P.x) * u - x, qy = P.y + (Q.y - P.y) * u - y;
				const double lateral = qx * px + qy * py, along = qx * dx + qy * dy;
				if (lateral < 0.3 * unit || std::fabs(along) > lateral || lateral >= best)
					return;
				if (std::fabs(offset_on(j, u) - mine) > 3.5f)
					return; // on another level: over or under, not beside
				best = lateral; who = int32_t(j); who_t = u;
			});
		}
		return float(best / unit);
	}

	// Which station a platform at (x, y) belongs to, in a graph read from a save: that of the
	// save's platform nearest to it (its middle within 60 m), or else the station whose marker
	// is nearest (within 400 m); -1 if neither.
	int32_t station_near(double x, double y) const
	{
		int32_t found = -1;
		double best = 60.0 * 60.0;
		for (const TrackPlatform &pf : platforms)
		{
			const TrackNode &A = nodes[size_t(pf.a)], &B = nodes[size_t(pf.b)];
			const double mx = (A.x + B.x) * 0.5 - x, my = (A.y + B.y) * 0.5 - y, d2 = mx * mx + my * my;
			if (d2 < best && pf.station >= 0)
			{
				best = d2;
				found = pf.station;
			}
		}
		if (found >= 0)
			return found;
		best = 400.0 * 400.0;
		for (size_t i = 0; i < stations.size(); ++i)
		{
			const double mx = stations[i].x - x, my = stations[i].y - y, d2 = mx * mx + my * my;
			if (d2 < best)
			{
				best = d2;
				found = int32_t(i);
			}
		}
		return found;
	}

	// ---- what a signal shows
	// The game's icon for a signal is the same whether the line beyond it is clear or not, so
	// that is worked out here, the way block signalling does it: a signal is at danger while a
	// train stands or runs between it and the next signal for the same direction, at caution
	// while that next signal is at danger, and clear otherwise.
	struct BlockMarks
	{
		std::unordered_map<uint32_t, std::pair<float, float>> busy; // edge -> the stretch of it trains are on (from, to; 0 at its a)
		std::unordered_map<uint64_t, float> posts;                  // edge * 2 + (1 for travel from b to a) -> how far in from where that travel enters it the first signal for it stands, 0..1
		void clear() { busy.clear(); posts.clear(); }
	};
	// The edges that meet at each node and the ends of runs that join other runs, for walking
	// along the track. Call when the graph is complete.
	void index_edges()
	{
		incident.assign(nodes.size() * 2, -1);
		for (size_t k = 0; k < edges.size(); ++k)
		{
			if (edges[k].platform == 2 || planned(edges[k]))
				continue;
			for (int32_t i : { edges[k].a, edges[k].b })
			{
				int32_t *slot = &incident[size_t(i) * 2];
				if (slot[0] < 0) slot[0] = int32_t(k);
				else if (slot[1] < 0) slot[1] = int32_t(k);
			}
		}
		joined.clear();
		for (size_t i = 0; i < attach.size() && i < nodes.size(); ++i)
			if (attach[i] >= 0 && size_t(attach[i]) < nodes.size())
				joined.push_back({ attach[i], int32_t(i) });
		std::sort(joined.begin(), joined.end());
	}
	// A point of a train (metres, Web-Mercator; `want` and `dx, dy` as for locate).
	void mark_train(BlockMarks &m, double x, double y, double reach, int want, double dx, double dy) const
	{
		Spot sp = locate(x, y, reach, want, dx, dy);
		if (!sp.found && want >= 0)
			sp = locate(x, y, reach, -1, dx, dy);
		if (!sp.found || sp.edge < 0)
			return;
		const auto it = m.busy.find(uint32_t(sp.edge));
		if (it == m.busy.end())
			m.busy[uint32_t(sp.edge)] = { sp.t, sp.t };
		else
		{
			it->second.first = std::min(it->second.first, sp.t);
			it->second.second = std::max(it->second.second, sp.t);
		}
	}
	// A signal at (x, y) that speaks to trains going the way (dx, dy). Returns false if it is
	// on no track; otherwise where it stands: the edge, how far along it in the direction of
	// that travel, and whether that travel runs from the edge's b to its a.
	bool mark_signal(BlockMarks &m, double x, double y, double reach, double dx, double dy, uint32_t &edge, float &along, bool &against) const
	{
		const Spot sp = locate(x, y, reach, -1, dx, dy);
		if (!sp.found || sp.edge < 0)
			return false;
		const double way = double(sp.tx) * dx + double(sp.ty) * dy;
		edge = uint32_t(sp.edge);
		against = way < 0;
		along = against ? 1.f - sp.t : sp.t;
		const uint64_t key = uint64_t(edge) * 2 + (against ? 1 : 0);
		const auto it = m.posts.find(key);
		if (it == m.posts.end() || along < it->second)
			m.posts[key] = along;
		return true;
	}
	// How many signals a train passing the signal at (`edge`, `along`, `against`) meets before
	// it comes upon another train: 0 (the signal is at danger), 1 (caution), 2 (clear, also when
	// nothing is known). At a switch the walk carries on along the run it is on and where that
	// ends on the track it joins; a branch that leaves the run is looked into for `branch`
	// metres, enough to see a train that has just taken it.
	int signals_clear(const BlockMarks &m, uint32_t edge, float along, bool against, double reach = 2500.0, double branch = 250.0) const
	{
		if (incident.size() != nodes.size() * 2 || edge >= edges.size())
			return 2;
		struct Walk { uint32_t k; bool rev; float from; int passed; double left; bool first; };
		std::vector<Walk> todo;
		todo.push_back({ edge, against, along, 0, reach, true });
		int result = 2, steps = 0;
		while (!todo.empty() && steps < 3000 && result > 0)
		{
			Walk w = todo.back();
			todo.pop_back();
			for (; steps < 3000; ++steps)
			{
				const TrackEdge &e = edges[w.k];
				const double len = std::max(double(e.length), 1e-3);
				// everything on this edge in the direction of travel: 0 where it is entered
				const float start = w.first ? w.from + float(2.0 / len) : 0.f; // a train standing at the signal has not passed it
				bool train = false;
				float train_at = 2.f;
				const auto b = m.busy.find(w.k);
				if (b != m.busy.end())
				{
					const float b0 = w.rev ? 1.f - b->second.second : b->second.first, b1 = w.rev ? 1.f - b->second.first : b->second.second;
					if (b1 >= start)
					{
						train = true;
						train_at = std::max(b0, start);
					}
				}
				const auto post = m.posts.find(uint64_t(w.k) * 2 + (w.rev ? 1 : 0));
				const bool signal = post != m.posts.end() && post->second > (w.first ? w.from + float(1.0 / len) : -1.f);
				if (train && (!signal || train_at < post->second))
				{
					result = std::min(result, w.passed);
					break;
				}
				if (signal)
				{
					if (++w.passed >= 2)
						break;
					if (train)
					{
						result = std::min(result, w.passed);
						break;
					}
				}
				w.left -= len * double(1.f - (w.first ? w.from : 0.f));
				if (w.left <= 0 || result == 0)
					break;
				// on to the next edge
				const int32_t node = w.rev ? e.a : e.b, back = w.rev ? e.b : e.a;
				const TrackNode &N0 = nodes[size_t(back)], &N1 = nodes[size_t(node)];
				const double hx = (N1.x - N0.x) / len, hy = (N1.y - N0.y) / len;
				const auto leaves = [&](int32_t from, int32_t via, double least, uint32_t &k2, bool &rev2) {
					// the edge at node `from` (other than `via`) that carries on most nearly the way we are going
					double best = least;
					bool found = false;
					for (int q = 0; q < 2; ++q)
					{
						const int32_t c = incident[size_t(from) * 2 + size_t(q)];
						if (c < 0 || c == via)
							continue;
						const TrackEdge &f = edges[size_t(c)];
						const int32_t far_end = f.a == from ? f.b : f.a;
						const double fl = std::max(double(f.length), 1e-3);
						const double d = ((nodes[size_t(far_end)].x - nodes[size_t(from)].x) * hx + (nodes[size_t(far_end)].y - nodes[size_t(from)].y) * hy) / fl;
						if (d > best)
						{
							best = d; found = true;
							k2 = uint32_t(c); rev2 = f.b == from;
						}
					}
					return found;
				};
				// branches that leave the run here
				if (w.left > 0)
				{
					auto j = std::lower_bound(joined.begin(), joined.end(), std::make_pair(node, int32_t(-1)));
					for (; j != joined.end() && j->first == node && todo.size() < 64; ++j)
					{
						uint32_t k2 = 0;
						bool rev2 = false;
						if (leaves(j->second, -1, 0.5, k2, rev2))
							todo.push_back({ k2, rev2, 0.f, w.passed, std::min(w.left, branch), false });
					}
				}
				uint32_t k2 = 0;
				bool rev2 = false;
				if (leaves(node, int32_t(w.k), -0.5, k2, rev2))
					;
				else if (size_t(node) < attach.size() && attach[size_t(node)] >= 0 && size_t(attach[size_t(node)]) < nodes.size() && leaves(attach[size_t(node)], -1, 0.3, k2, rev2))
					;
				else
					break; // the track ends
				w.k = k2; w.rev = rev2; w.first = false; w.from = 0;
			}
		}
		return result;
	}

	// Whether some other track passes within `radius` of a point: any edge that does not share
	// a node with edge `self` and, if `viaducts_only`, is a viaduct.
	bool other_track_near(double x, double y, double radius, uint32_t self, bool viaducts_only) const
	{
		const TrackEdge &me = edges[self];
		const int64_t r = int64_t(std::ceil(radius / kCell));
		const int64_t cx = int64_t(std::floor(x / kCell)), cy = int64_t(std::floor(y / kCell));
		double t;
		for (int64_t dy = -r; dy <= r; ++dy)
			for (int64_t dx = -r; dx <= r; ++dx)
			{
				const auto it = grid.find(cell_key(cx + dx, cy + dy));
				if (it == grid.end())
					continue;
				for (uint32_t k : it->second)
				{
					const TrackEdge &e = edges[k];
					if (k == self || e.platform == 2 || e.a == me.a || e.a == me.b || e.b == me.a || e.b == me.b || (viaducts_only && e.kind != 2) || planned(e))
						continue;
					// in a graph of closely spaced points the pieces just up and down the same track are not "another track"
					if (polyline && run[size_t(e.a)] == run[size_t(me.a)] && std::fabs(chain[size_t(e.a)] - chain[size_t(me.a)]) < 4.0 * radius + 60.0)
						continue;
					if (edge_distance2(e, x, y, t) < radius * radius)
						return true;
				}
			}
		return false;
	}

	// Whether one side of an edge (+1 left of a -> b, -1 right) is free of other tracks: none
	// whose centre line lies within `reach` units of this one's. (Closer than 0.3 units it is
	// taken for the same track: a switch, or a duplicate.)
	bool side_clear(uint32_t k, float side, double reach, double unit, bool viaducts_only) const
	{
		const TrackEdge &e = edges[k];
		const TrackNode &A = nodes[size_t(e.a)], &B = nodes[size_t(e.b)];
		if (e.length < 0.01f)
			return false;
		const double dx = (B.x - A.x) / e.length, dy = (B.y - A.y) / e.length;
		const double px = -dy * side, py = dx * side;
		const double mid = (0.3 + reach) * 0.5 * unit, radius = (reach - 0.3) * 0.5 * unit;
		for (double t : { 0.15, 0.5, 0.85 })
			if (other_track_near(A.x + (B.x - A.x) * t + px * mid, A.y + (B.y - A.y) * t + py * mid, radius, k, viaducts_only))
				return false;
		return true;
	}

	// A point of a track's centre line.
	struct PathPoint
	{
		double x, y;   // Web-Mercator metres
		double tx, ty; // unit vector along the track, from the edge's a towards its b
		double f;      // how far along the edge, 0 at a's end to 1 at b's
	};

	// The neighbour of node `i` that is not `from`, or -1.
	int32_t beyond(int32_t i, int32_t from) const
	{
		const TrackNode &p = nodes[size_t(i)];
		if (p.a >= 0 && p.a != from) return p.a;
		if (p.b >= 0 && p.b != from) return p.b;
		return -1;
	}

	// The centre line of an edge, as the game lays it. A node is not a point of the track but a
	// corner of its control polygon: the track runs straight through the middle of every edge
	// and rounds each node on a curve from the middle of one edge to the middle of the next
	// (measured against the game's own track geometry: a quadratic curve with the node as its
	// control point, which takes of the longer of the two edges at most one and a half times what
	// it takes of the shorter; that fits to within a couple of decimetres). An edge is therefore the second half of
	// the curve round its first node followed by the first half of the curve round its second.
	// At the end of a run the track is straight from the node to the middle of its only edge.
	// `turn_step`: the heading changes by at most this many degrees from one point to the next;
	// `max_step`: and the points are at most this far apart.
	void edge_path(const TrackEdge &e, double turn_step, double max_step, std::vector<PathPoint> &out) const
	{
		out.clear();
		const TrackNode &A = nodes[size_t(e.a)], &B = nodes[size_t(e.b)];
		const double L = double(e.length);
		if (L < 0.01)
			return;
		const double mx = (A.x + B.x) * 0.5, my = (A.y + B.y) * 0.5, cdx = (B.x - A.x) / L, cdy = (B.y - A.y) / L;
		if (polyline)
		{
			// the nodes are on the centre line already: straight from one to the next, and at
			// each node the track points along the bisector of the two edges that meet there
			const auto along = [&](int32_t i, double &tx, double &ty) {
				const double ax = double(mitre_y[size_t(i)]), ay = -double(mitre_x[size_t(i)]), al = std::sqrt(ax * ax + ay * ay);
				tx = cdx; ty = cdy;
				if (al > 1e-6 && (ax * cdx + ay * cdy) / al > 0.5) { tx = ax / al; ty = ay / al; }
				else if (al > 1e-6 && (ax * cdx + ay * cdy) / al < -0.5) { tx = -ax / al; ty = -ay / al; }
			};
			double t0x, t0y, t1x, t1y;
			along(e.a, t0x, t0y);
			along(e.b, t1x, t1y);
			int parts = max_step > 0 ? int(std::ceil(L / max_step)) : 1;
			parts = parts < 1 ? 1 : (parts > 64 ? 64 : parts);
			for (int k = 0; k <= parts; ++k)
			{
				const double t = double(k) / parts;
				double tx = t0x + (t1x - t0x) * t, ty = t0y + (t1y - t0y) * t;
				const double tl = std::sqrt(tx * tx + ty * ty);
				out.push_back({ A.x + (B.x - A.x) * t, A.y + (B.y - A.y) * t, tl > 1e-9 ? tx / tl : cdx, tl > 1e-9 ? ty / tl : cdy, t });
			}
			return;
		}
		const auto half = [&](const TrackNode &C, int32_t other, bool first) {
			if (other < 0)
			{
				out.push_back({ C.x, C.y, cdx, cdy, first ? 0.0 : 1.0 });
				return;
			}
			const TrackNode &O = nodes[size_t(other)];
			const double lo = std::sqrt((O.x - C.x) * (O.x - C.x) + (O.y - C.y) * (O.y - C.y));
			if (lo < 0.01)
			{
				out.push_back({ C.x, C.y, cdx, cdy, first ? 0.0 : 1.0 });
				return;
			}
			// how much of each of the two edges the curve takes: half, but of the longer one no
			// more than one and a half times what it takes of the shorter
			const double ho = lo * 0.5, hm = L * 0.5, to = ho < 1.5 * hm ? ho : 1.5 * hm, tm = hm < 1.5 * ho ? hm : 1.5 * ho;
			const double ox = C.x + (O.x - C.x) / lo * to, oy = C.y + (O.y - C.y) / lo * to;                  // where it starts or ends on the other edge
			const double ex = C.x + (first ? cdx : -cdx) * tm, ey = C.y + (first ? cdy : -cdy) * tm;          // and on this one
			// the curve round C: from p0 through the corner to p2, in the direction a -> b
			const double p0x = first ? ox : ex, p0y = first ? oy : ey, p2x = first ? ex : ox, p2y = first ? ey : oy;
			const double ux = C.x - p0x, uy = C.y - p0y, vx = p2x - C.x, vy = p2y - C.y;
			const double turn = std::fabs(std::atan2(ux * vy - uy * vx, ux * vx + uy * vy)) * 57.29577951308232;
			int n = int(std::ceil(turn * 0.5 / turn_step));
			n = n < 1 ? 1 : (n > 16 ? 16 : n);
			const double share = tm / hm; // of this half of the edge, the part that is curve
			if (!first && share < 0.999)
				out.push_back({ ex, ey, cdx, cdy, 1.0 - 0.5 * share });
			for (int k = first ? 0 : 1; k <= (first ? n - 1 : n); ++k)
			{
				const double t = first ? 0.5 + 0.5 * double(k) / n : 0.5 * double(k) / n, w = 1.0 - t;
				double tx = w * ux + t * vx, ty = w * uy + t * vy;
				const double tl = std::sqrt(tx * tx + ty * ty);
				if (tl > 1e-9) { tx /= tl; ty /= tl; } else { tx = cdx; ty = cdy; }
				out.push_back({ w * w * p0x + 2 * w * t * C.x + t * t * p2x, w * w * p0y + 2 * w * t * C.y + t * t * p2y, tx, ty, first ? (t - 0.5) * share : 1.0 - (0.5 - t) * share });
			}
			if (first && share < 0.999)
				out.push_back({ ex, ey, cdx, cdy, 0.5 * share });
		};
		half(A, beyond(e.a, e.b), true);
		out.push_back({ mx, my, cdx, cdy, 0.5 });
		half(B, beyond(e.b, e.a), false);
		// a straight edge needs no point in its middle
		for (size_t i = 1; i + 1 < out.size();)
		{
			const PathPoint &a = out[i - 1], &c = out[i + 1];
			const bool straight = a.tx * c.tx + a.ty * c.ty > 0.9999995 && a.tx * out[i].tx + a.ty * out[i].ty > 0.9999995;
			if (straight)
				out.erase(out.begin() + long(i));
			else
				++i;
		}
		// and a long stretch is cut up
		if (max_step > 0)
			for (size_t i = 0; i + 1 < out.size(); ++i)
			{
				const PathPoint a = out[i], b = out[i + 1];
				const double d = std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
				int parts = int(std::ceil(d / max_step));
				parts = parts > 64 ? 64 : parts;
				for (int k = 1; k < parts; ++k)
				{
					const double t = double(k) / parts;
					double tx = a.tx + (b.tx - a.tx) * t, ty = a.ty + (b.ty - a.ty) * t;
					const double tl = std::sqrt(tx * tx + ty * ty);
					out.insert(out.begin() + long(i + size_t(k)), { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, tx / tl, ty / tl, a.f + (b.f - a.f) * t });
				}
				i += size_t(parts > 1 ? parts - 1 : 0);
			}
	}

	// Builds the model and the paint mask for the edges that touch the rectangle.
	void build_mesh(const MeshOptions &o, TrackMesh &m) const
	{
		// A cross-section of the track: where it is, which way "across" is, how high, how far along.
		struct Section { float x, y, px, py, off, u; };
		m.verts.clear(); m.idx.clear(); m.mask.clear(); m.mask_idx.clear(); m.lamps.clear();
		m.ox = (o.x0 + o.x1) * 0.5; m.oy = (o.y0 + o.y1) * 0.5;
		m.x0 = o.x0; m.y0 = o.y0; m.x1 = o.x1; m.y1 = o.y1;
		m.built = o;
		m.profile_stamp = stamp;
		m.valid = true;
		m.piers = m.platforms = m.signals = m.portals = m.plans = 0;
		m.piers_left_out = m.boards = 0;
		m.piers_moved = m.portal_piers = 0;
		m.platforms_shortened = 0;
		m.foundations = m.footbridges = 0;
		// The platforms: those noted along runs (a graph built from segments), or the platform
		// edges of a graph read from a save, as stretches of their runs.
		m.platform_sides.clear();
		m.continuous_claims.clear(); m.continuous_fallbacks=0;
		std::vector<PlatformRun> plats;
		if (o.platforms)
		{
			plats = platform_runs;
			if (!polyline)
				for (const TrackEdge &e : edges)
					if (e.platform == 1 && std::fabs(std::fabs(chain[size_t(e.b)] - chain[size_t(e.a)]) - double(e.length)) <= 0.5)
						plats.push_back({ run[size_t(e.a)], std::min(chain[size_t(e.a)], chain[size_t(e.b)]), std::max(chain[size_t(e.a)], chain[size_t(e.b)]), e.station, e.kind });
			merge_platforms(plats);
			// A platform on the ground that ends at a road (a level crossing at the end of a station, as
			// the map has it): it ends before the road, its ramp too (it had run out across the road)
			if (o.roads)
			{
				const double run_out = 1.6 * o.unit, margin = 0.8 * o.unit, beside = 2.0 * o.unit;
				for (PlatformRun &pl : plats)
				{
					if (pl.kind != 0)
						continue;
					const double L = pl.c1 - pl.c0;
					for (int end = 0; end < 2; ++end)
					{
						// from beyond the end's ramp to three tenths of the way in: the innermost spot a road is at
						const double inward = end == 0 ? 1.0 : -1.0, ce = end == 0 ? pl.c0 : pl.c1;
						double last = -1e30;
						for (double d = -run_out - margin; d <= 0.3 * L; d += 0.5 * o.unit)
						{
							uint32_t ek = 0;
							double et = 0;
							if (!edge_at_chain(pl.run, ce + inward * d, ek, et))
								continue;
							const TrackNode &A = nodes[size_t(edges[ek].a)], &B = nodes[size_t(edges[ek].b)];
							if (o.roads->close_to(A.x + (B.x - A.x) * et, A.y + (B.y - A.y) * et, beside))
								last = d;
						}
						if (last <= -1e29)
							continue;
						const double cut = last + run_out + margin;
						if (cut <= 0.0 || cut > 0.3 * L)
							continue; // (clear of it already; or the road takes much of it: left as it is)
						(end == 0 ? pl.c0 : pl.c1) += inward * cut;
						++m.platforms_shortened;
					}
				}
			}
		}
		std::vector<continuous::Claim> continuous_claims(plats.size()*2);
		// where a platform's middle is, Web-Mercator metres
		const auto plat_middle = [&](const PlatformRun &pl, double &x, double &y) {
			uint32_t ek = 0;
			double et = 0;
			if (!edge_at_chain(pl.run, (pl.c0 + pl.c1) * 0.5, ek, et))
				return false;
			const TrackNode &A = nodes[size_t(edges[ek].a)], &B = nodes[size_t(edges[ek].b)];
			x = A.x + (B.x - A.x) * et; y = A.y + (B.y - A.y) * et;
			return true;
		};
		// The stations whose platforms are built here each get a place in the picture of names,
		// the nearest to the middle first.
		m.name_stations.clear();
		if (o.platforms && o.furniture)
		{
			std::unordered_map<int32_t, double> nearest;
			for (const PlatformRun &pl : plats)
			{
				double mx = 0, my = 0;
				if (pl.station < 0 || pl.kind == 1 || !plat_middle(pl, mx, my))
					continue;
				if (mx < o.x0 || mx > o.x1 || my < o.y0 || my > o.y1)
					continue;
				const double d2 = (mx - m.ox) * (mx - m.ox) + (my - m.oy) * (my - m.oy);
				const auto it = nearest.find(pl.station);
				if (it == nearest.end() || d2 < it->second)
					nearest[pl.station] = d2;
			}
			std::vector<std::pair<double, int32_t>> by_distance;
			for (const auto &kv : nearest)
				by_distance.push_back({ kv.second, kv.first });
			std::sort(by_distance.begin(), by_distance.end());
			for (size_t i = 0; i < by_distance.size() && i < kNameSlots; ++i)
				m.name_stations.push_back(by_distance[i].second);
		}
		const auto name_slot = [&](int32_t station) {
			for (size_t i = 0; i < m.name_stations.size(); ++i)
				if (m.name_stations[i] == station)
					return float(i + 1);
			return 0.f;
		};
		// Which sides of a platform's track have a platform, and how far it reaches out, at
		// either end of it: worked out once per platform, when a piece of its track is built.
		// Side 0 is left of the way the run's distance grows, side 1 right of it.
		struct PlatSide { bool built = false, island = false, owner = true; float reach0 = 0, reach1 = 0; };
		std::vector<PlatSide> plat_sides(plats.size() * 2);
		std::vector<uint8_t> plat_known(plats.size(), 0), plat_counted(plats.size(), 0);
		const auto platform_on = [&](uint32_t r, double c) {
			const auto from = std::lower_bound(plats.begin(), plats.end(), r, [](const PlatformRun &p, uint32_t rr) { return p.run < rr; });
			for (auto it = from; it != plats.end() && it->run == r; ++it)
				if (c >= it->c0 - 8.0 && c <= it->c1 + 8.0)
					return true;
			return false;
		};
		const auto sides_of = [&](size_t pi) -> const PlatSide * {
			if (!plat_known[pi])
			{
				plat_known[pi] = 1;
				const PlatformRun &pl = plats[pi];
				const double L = pl.c1 - pl.c0, inset = std::min(4.0, L * 0.25);
				const double at_c[2] = { pl.c0 + inset, pl.c1 - inset };
				for (int si = 0; si < 2; ++si)
				{
					float room[2] = { 0, 0 };
					bool shared = false, owner = true;
					for (int end = 0; end < 2; ++end)
					{
						uint32_t ek = 0;
						double et = 0;
						if (!edge_at_chain(pl.run, at_c[end], ek, et))
							continue;
						const TrackEdge &f = edges[ek];
						// the side as seen along the edge's own way
						const float s_edge = (si == 0 ? 1.f : -1.f) * (chain[size_t(f.b)] >= chain[size_t(f.a)] ? 1.f : -1.f);
						int32_t who = -1;
						double who_t = 0;
						const float gap = side_gap(ek, s_edge, 9.6, o.unit, et, who, who_t);
						bool here_shared = false;
						if (who >= 0)
						{
							const TrackEdge &g = edges[size_t(who)];
							const uint32_t rn = run[size_t(g.a)];
							here_shared = g.platform == 1 || platform_on(rn, chain[size_t(g.a)] + (chain[size_t(g.b)] - chain[size_t(g.a)]) * who_t);
							if (here_shared && rn < pl.run)
								owner = false; // of an island, what both halves share is built by one of them
						}
						shared = shared || here_shared;
						room[end] = here_shared ? gap * 0.5f : gap - 1.0f;
					}
					PlatSide &ps = plat_sides[pi * 2 + size_t(si)];
					const float widest = shared ? 4.7f : 2.55f;
					ps.built = std::min(room[0], room[1]) >= 1.4f;
					ps.reach0 = std::min(widest, room[0]);
					ps.reach1 = std::min(widest, room[1]);
					ps.island = shared && std::max(room[0], room[1]) < widest;
					ps.owner = owner;
				}
				const uint8_t mask = uint8_t((plat_sides[pi * 2].built ? 1 : 0) | (plat_sides[pi * 2 + 1].built ? 2 : 0));
				if (mask != 0 && pl.kind != 1)
					m.platform_sides.push_back({ pl.run, pl.c0, pl.c1, mask });
			}
			return &plat_sides[pi * 2];
		};
		// The footbridges: for each station that has one, the line across its platforms where it stands
		// (the middle of the stretch they all share), and the face of each platform under it. A platform
		// with a footbridge has no stair housing of its own, nor benches or boards where the bridge's
		// stair comes down.
		struct BridgeFace { size_t pi; double b_lo, b_hi, c; float z, dir; };
		struct BridgePlan { size_t zone; double a; float z; std::vector<BridgeFace> faces; };
		std::vector<BridgePlan> bridges;
		std::vector<double> bridge_c(plats.size(), -1e300);
		std::vector<double> bridge_gap(plats.size() * 2, 0.0); // the stretch of a platform's canopy left open for the stair
		const double mpm = o.unit / 2.6; // Mercator metres per metre of the model
		for (size_t zi = 0; zi < zones.size(); ++zi)
		{
			const StationZone &zn = zones[zi];
			if (!zn.bridge || zn.plats.size() < 2 || zn.cx < o.x0 || zn.cx > o.x1 || zn.cy < o.y0 || zn.cy > o.y1)
				continue;
			struct Pl { size_t pi; double amin, amax; std::vector<double> cs, as; };
			std::vector<Pl> pls;
			for (const PlatformRun &zp : zn.plats)
				for (size_t pi = 0; pi < plats.size(); ++pi)
				{
					const PlatformRun &pl = plats[pi];
					if (pl.run != zp.run || pl.c1 < zp.c0 || pl.c0 > zp.c1)
						continue;
					Pl p{ pi, 1e300, -1e300, {}, {} };
					const double L = pl.c1 - pl.c0;
					const int n = std::max(2, std::min(160, int(L / (3.0 * mpm))));
					for (int k = 0; k <= n; ++k)
					{
						const double c = pl.c0 + L * k / n;
						uint32_t ek = 0;
						double et = 0;
						if (!edge_at_chain(pl.run, c, ek, et))
							continue;
						const TrackNode &A = nodes[size_t(edges[ek].a)], &B = nodes[size_t(edges[ek].b)];
						double a, b;
						zn.frame(A.x + (B.x - A.x) * et, A.y + (B.y - A.y) * et, a, b);
						p.cs.push_back(c);
						p.as.push_back(a);
						p.amin = std::min(p.amin, a);
						p.amax = std::max(p.amax, a);
					}
					if (p.amax > p.amin)
						pls.push_back(std::move(p));
					break;
				}
			if (pls.size() < 2)
				continue;
			double A0 = -1e300, A1 = 1e300;
			for (const Pl &p : pls)
			{
				A0 = std::max(A0, p.amin);
				A1 = std::min(A1, p.amax);
			}
			if (A1 - A0 < 24.0 * mpm)
				continue; // the platforms hardly lie side by side
			BridgePlan bp;
			bp.zone = zi;
			bp.a = (A0 + A1) * 0.5;
			bp.z = -1e30f;
			std::vector<std::pair<size_t, double>> served;
			for (const Pl &p : pls)
			{
				// where its track crosses the bridge's line
				double c = -1e300;
				for (size_t k = 0; k + 1 < p.as.size(); ++k)
					if ((p.as[k] - bp.a) * (p.as[k + 1] - bp.a) <= 0 && p.as[k + 1] != p.as[k])
					{
						c = p.cs[k] + (p.cs[k + 1] - p.cs[k]) * (bp.a - p.as[k]) / (p.as[k + 1] - p.as[k]);
						break;
					}
				uint32_t ek = 0;
				double et = 0;
				const PlatformRun &pl = plats[p.pi];
				if (c < -1e299 || !edge_at_chain(pl.run, c, ek, et))
					continue;
				const TrackEdge &e = edges[ek];
				const size_t ia = size_t(e.a), ib = size_t(e.b);
				const TrackNode &A = nodes[ia], &B = nodes[ib];
				double a_t, b_t;
				zn.frame(A.x + (B.x - A.x) * et, A.y + (B.y - A.y) * et, a_t, b_t);
				const float zt = (ground[ia] + offset[ia]) * float(1.0 - et) + (ground[ib] + offset[ib]) * float(et);
				const double sg = chain[ib] >= chain[ia] ? 1.0 : -1.0;
				const double with = ((B.x - A.x) * zn.ax + (B.y - A.y) * zn.ay) * sg >= 0 ? 1.0 : -1.0;
				const PlatSide *sd = sides_of(p.pi);
				const double L = std::max(pl.c1 - pl.c0, 1e-6), f = std::min(1.0, std::max(0.0, (c - pl.c0) / L));
				const float dir = (p.amin + p.amax) * 0.5 >= bp.a ? 1.f : -1.f; // its stair goes towards the platform's middle
				bool any = false;
				for (int si = 0; si < 2; ++si)
				{
					const PlatSide &ps = sd[si];
					if (!ps.built || (ps.island && !ps.owner))
						continue;
					const double reach = double(ps.reach0) + double(ps.reach1 - ps.reach0) * f;
					const double side = (si == 0 ? 1.0 : -1.0) * with;
					const double inner = b_t + side * 1.05 * o.unit;
					const double outer = b_t + side * (ps.island ? 2.0 * reach - 1.05 : reach) * o.unit;
					bp.faces.push_back({ p.pi, std::min(inner, outer), std::max(inner, outer), c, zt, dir });
					any = true;
				}
				if (any)
				{
					bp.z = std::max(bp.z, zt);
					served.push_back({ p.pi, c });
				}
			}
			if (bp.faces.size() < 2)
				continue;
			{
				double lo = 1e300, hi = -1e300;
				for (const BridgeFace &f : bp.faces)
				{
					lo = std::min(lo, f.b_lo);
					hi = std::max(hi, f.b_hi);
				}
				if (hi - lo > 120.0 * mpm && !zn.bridge_asked)
					continue; // across a dozen platforms: not of itself
			}
			for (const auto &sv : served)
				bridge_c[sv.first] = sv.second;
			// the canopy is open over the deck and the stair: from the bridge's line towards the platform's middle
			for (const BridgeFace &f : bp.faces)
			{
				const PlatformRun &pl = plats[f.pi];
				const double up_m = (2.62 - 0.52) * o.vunit + double(bp.z - f.z);
				const double run = (1.5 + std::max(4.0, std::round(up_m / 0.18)) * 0.29 + 1.0) * mpm;
				const double toward = (pl.c0 + pl.c1) * 0.5 >= f.c ? 1.0 : -1.0;
				const double g0 = f.c - toward * 1.8 * mpm, g1 = f.c + toward * run;
				bridge_gap[f.pi * 2] = std::min(g0, g1);
				bridge_gap[f.pi * 2 + 1] = std::max(g0, g1);
			}
			bridges.push_back(std::move(bp));
		}
		const auto near_bridge = [&](size_t pi, double c) { return bridge_c[pi] > -1e299 && std::fabs(c - bridge_c[pi]) < 13.0 * mpm; };
		m.footbridges = bridges.size();

		std::vector<size_t> plat_here;
		std::vector<Section> slab, roof_part;
		std::vector<TrackVertex> ghost_v;
		std::vector<uint32_t> ghost_i;
		const float vunit = float(o.vunit);
		// A band between two cross-sections, from (l0, v0) to (l1, v1) in each: sideways in units
		// (positive to the left of a -> b), upwards in vertical units. `face` +1 turns the band's
		// direction a quarter turn for its normal: up for a band laid towards the left, towards
		// the right for one stood bottom to top; -1 the other way.
		// `ex, ey`: the true across direction, for the normal; m0, m1: the material's own coordinate.
		const auto band = [&](std::vector<TrackVertex> &V, std::vector<uint32_t> &I, const Section &A, const Section &B,
			float l0, float v0, float l1, float v1, float face, int kind, float m0, float m1, bool pin0 = false, bool pin1 = false) {
			const float dl = l1 - l0, dv = v1 - v0, len = std::sqrt(dl * dl + dv * dv);
			const float nl = len > 0 ? -dv / len * face : 0, nv = len > 0 ? dl / len * face : 1;
			const float k0 = float(kind + (pin0 ? mat::pinned : 0)), k1 = float(kind + (pin1 ? mat::pinned : 0));
			const uint32_t v = uint32_t(V.size());
			V.push_back({ A.x, A.y, A.px * l0, A.py * l0, A.off, v0, A.px * nl, A.py * nl, nv, k0, A.u, m0 });
			V.push_back({ A.x, A.y, A.px * l1, A.py * l1, A.off, v1, A.px * nl, A.py * nl, nv, k1, A.u, m1 });
			V.push_back({ B.x, B.y, B.px * l0, B.py * l0, B.off, v0, B.px * nl, B.py * nl, nv, k0, B.u, m0 });
			V.push_back({ B.x, B.y, B.px * l1, B.py * l1, B.off, v1, B.px * nl, B.py * nl, nv, k1, B.u, m1 });
			I.insert(I.end(), { v, v + 1, v + 2, v + 2, v + 1, v + 3 });
		};
		// The same with the band's edges at different places in the two cross-sections: (la, va) to
		// (lb, vb) in each, [0] at A and [1] at B.
		const auto taper = [&](const Section &A, const Section &B, const float la[2], const float va[2], const float lb[2], const float vb[2], float face, int kind, float m0, const float m1[2], bool pin0 = false) {
			const float dl = lb[0] - la[0], dv = vb[0] - va[0], len = std::sqrt(dl * dl + dv * dv);
			const float nl = len > 0 ? -dv / len * face : 0, nv = len > 0 ? dl / len * face : 1;
			const float k0 = float(kind + (pin0 ? mat::pinned : 0)), k1 = float(kind);
			const uint32_t v = uint32_t(m.verts.size());
			m.verts.push_back({ A.x, A.y, A.px * la[0], A.py * la[0], A.off, va[0], A.px * nl, A.py * nl, nv, k0, A.u, m0 });
			m.verts.push_back({ A.x, A.y, A.px * lb[0], A.py * lb[0], A.off, vb[0], A.px * nl, A.py * nl, nv, k1, A.u, m1[0] });
			m.verts.push_back({ B.x, B.y, B.px * la[1], B.py * la[1], B.off, va[1], B.px * nl, B.py * nl, nv, k0, B.u, m0 });
			m.verts.push_back({ B.x, B.y, B.px * lb[1], B.py * lb[1], B.off, vb[1], B.px * nl, B.py * nl, nv, k1, B.u, m1[1] });
			m.idx.insert(m.idx.end(), { v, v + 1, v + 2, v + 2, v + 1, v + 3 });
		};
		// A wall across the track at one cross-section, between two sideways positions and two heights.
		const auto wall = [&](const Section &S, float nx, float ny, float l0, float l1, float v0, float v1, int kind, bool material_uv) {
			const uint32_t v = uint32_t(m.verts.size());
			const float k = float(kind);
			m.verts.push_back({ S.x, S.y, S.px * l0, S.py * l0, S.off, v0, nx, ny, 0, k, material_uv ? l0 : S.u, v0 });
			m.verts.push_back({ S.x, S.y, S.px * l1, S.py * l1, S.off, v0, nx, ny, 0, k, material_uv ? l1 : S.u, v0 });
			m.verts.push_back({ S.x, S.y, S.px * l0, S.py * l0, S.off, v1, nx, ny, 0, k, material_uv ? l0 : S.u, v1 });
			m.verts.push_back({ S.x, S.y, S.px * l1, S.py * l1, S.off, v1, nx, ny, 0, k, material_uv ? l1 : S.u, v1 });
			m.idx.insert(m.idx.end(), { v, v + 1, v + 2, v + 2, v + 1, v + 3 });
		};
		// An upright box around a point: `ax, ay` along and `px, py` across are unit vectors;
		// it spans a0..a1 along and l0..l1 across (units) and v0..v1 up (vertical units).
		const auto box = [&](float cx, float cy, float off, float u, float ax, float ay, float px, float py,
			float a0, float a1, float l0, float l1, float v0, float v1, int kind, bool pin_bottom, bool top) {
			const float cl[4] = { l0, l1, l1, l0 }, ca[4] = { a0, a0, a1, a1 };           // corners, going round
			const float fnx[4] = { -ax, px, ax, -px }, fny[4] = { -ay, py, ay, -py };     // normals of the faces after each corner
			for (int f = 0; f < 4; ++f)
			{
				const int g = (f + 1) & 3;
				const float q0x = px * cl[f] + ax * ca[f], q0y = py * cl[f] + ay * ca[f], q1x = px * cl[g] + ax * ca[g], q1y = py * cl[g] + ay * ca[g];
				const uint32_t v = uint32_t(m.verts.size());
				const float kb = float(kind + (pin_bottom ? mat::pinned : 0)), kt = float(kind);
				m.verts.push_back({ cx, cy, q0x, q0y, off, v0, fnx[f], fny[f], 0, kb, u, 0 }); m.verts.push_back({ cx, cy, q1x, q1y, off, v0, fnx[f], fny[f], 0, kb, u, 0 });
				m.verts.push_back({ cx, cy, q0x, q0y, off, v1, fnx[f], fny[f], 0, kt, u, 1 }); m.verts.push_back({ cx, cy, q1x, q1y, off, v1, fnx[f], fny[f], 0, kt, u, 1 });
				m.idx.insert(m.idx.end(), { v, v + 1, v + 2, v + 2, v + 1, v + 3 });
			}
			if (top)
			{
				const uint32_t v = uint32_t(m.verts.size());
				for (int c = 0; c < 4; ++c)
					m.verts.push_back({ cx, cy, px * cl[c] + ax * ca[c], py * cl[c] + ay * ca[c], off, v1, 0, 0, 1, float(kind), u, 1 });
				m.idx.insert(m.idx.end(), { v, v + 1, v + 2, v, v + 2, v + 3 });
			}
		};
		const auto wrap = [](double c) { return float(c - std::floor(c / kPatternWrap) * kPatternWrap); };
		const auto between = [](const Section &P, const Section &Q, float t) {
			float px = P.px + (Q.px - P.px) * t, py = P.py + (Q.py - P.py) * t;
			const float pl = std::sqrt(px * px + py * py);
			return Section{ P.x + (Q.x - P.x) * t, P.y + (Q.y - P.y) * t, pl > 1e-6f ? px / pl : P.px, pl > 1e-6f ? py / pl : P.py, P.off + (Q.off - P.off) * t, P.u + (Q.u - P.u) * t };
		};
		// two rails on a bed whose top is at height `base`
		const auto rails = [&](const Section &A, const Section &B, float base, float top) {
			for (float c : { -0.29f, 0.29f })
			{
				band(m.verts, m.idx, A, B, c - 0.035f, top, c + 0.035f, top, 1, mat::rail, 1, 1);
				band(m.verts, m.idx, A, B, c - 0.035f, base, c - 0.035f, top, 1, mat::rail, 0, 0);
				band(m.verts, m.idx, A, B, c + 0.035f, base, c + 0.035f, top, -1, mat::rail, 0, 0);
			}
		};

		const double pier_step = pattern_step(11.0 * o.unit);           // piers about eleven units apart
		const double post_step = pattern_step(5.0 * o.unit);            // canopy posts about five
		const float deck_depth = 0.69f;                                 // top of the deck to the underside of its girder, vertical units
		std::vector<PathPoint> pts;
		std::vector<Section> path, piece;
		std::vector<float> at_f;
		// What is built piece by piece: every edge, or, in a graph of closely spaced points, every
		// stretch of edges that lie in one straight line on one even grade, taken as one piece
		// (the points along a straight are there for the heights to be worked out, and a deck
		// that is straight in every way needs no joint at each of them).
		std::vector<uint8_t> decks_at(nodes.size(), 0);
		for (const TrackEdge &e : edges)
			if (e.kind == 2 && e.platform != 2 && !planned(e))
			{
				if (decks_at[size_t(e.a)] < 255) ++decks_at[size_t(e.a)];
				if (decks_at[size_t(e.b)] < 255) ++decks_at[size_t(e.b)];
			}
		struct Piece { TrackEdge e; uint32_t ref; };
		std::vector<Piece> pieces_to_build;
		std::vector<uint32_t> plan_idx; // the triangles of planned track, drawn after the solid ones
		if (!polyline)
			for (size_t k = 0; k < edges.size(); ++k)
				pieces_to_build.push_back({ edges[k], uint32_t(k) });
		else
		{
			const size_t n = nodes.size();
			std::vector<int32_t> first(n, -1), second(n, -1); // the edges at each node
			for (size_t k = 0; k < edges.size(); ++k)
				for (int32_t i : { edges[k].a, edges[k].b })
				{
					if (first[size_t(i)] < 0) first[size_t(i)] = int32_t(k);
					else if (second[size_t(i)] < 0) second[size_t(i)] = int32_t(k);
				}
			const auto height = [&](int32_t i, uint8_t kind) { return kind == 0 ? double(offset[size_t(i)]) : double(ground[size_t(i)]) + double(offset[size_t(i)]); };
			// whether the track runs through node i without a bend, a break of grade or a change of kind
			const auto through = [&](int32_t i) {
				const int32_t ka = first[size_t(i)], kb = second[size_t(i)];
				if (ka < 0 || kb < 0)
					return false;
				const TrackEdge &ea = edges[size_t(ka)], &eb = edges[size_t(kb)];
				if (ea.kind != eb.kind || ea.platform != eb.platform || ea.length < 0.01f || eb.length < 0.01f || planned(ea) != planned(eb))
					return false;
				if (ea.kind != 0 && nodes[size_t(i)].level == 0)
					return false;
				const int32_t p = ea.a == i ? ea.b : ea.a, q = eb.a == i ? eb.b : eb.a;
				const TrackNode &P = nodes[size_t(p)], &C = nodes[size_t(i)], &Q = nodes[size_t(q)];
				const double ux = C.x - P.x, uy = C.y - P.y, vx = Q.x - C.x, vy = Q.y - C.y;
				if (std::fabs(ux * vy - uy * vx) > 0.004 * (ux * vx + uy * vy)) // about a quarter of a degree
					return false;
				const double t = double(ea.length) / (double(ea.length) + double(eb.length));
				const double zp = height(p, ea.kind), zc = height(i, ea.kind), zq = height(q, ea.kind);
				return std::fabs(zc - (zp + (zq - zp) * t)) < 0.03;
			};
			std::vector<uint8_t> done(edges.size(), 0);
			for (size_t k = 0; k < edges.size(); ++k)
			{
				if (done[k])
					continue;
				done[k] = 1;
				// grow the stretch both ways from this edge, for as long as the track stays on this
				// edge's own line and grade (a gentle curve bends a little at every point, and a
				// little at every point adds up)
				int32_t ends[2] = { edges[k].a, edges[k].b };
				double length = double(edges[k].length);
				const TrackNode &S0 = nodes[size_t(edges[k].a)], &S1 = nodes[size_t(edges[k].b)];
				const double sl = std::max(double(edges[k].length), 1e-6), sx = (S1.x - S0.x) / sl, sy = (S1.y - S0.y) / sl;
				const double z0 = height(edges[k].a, edges[k].kind), grade = (height(edges[k].b, edges[k].kind) - z0) / sl;
				for (int side = 0; side < 2 && edges[k].length >= 2.0f; ++side)
				{
					int32_t via = int32_t(k);
					while (length < 1500.0 && through(ends[side]))
					{
						const int32_t next = first[size_t(ends[side])] == via ? second[size_t(ends[side])] : first[size_t(ends[side])];
						if (next < 0 || done[size_t(next)])
							break;
						const int32_t far_end = edges[size_t(next)].a == ends[side] ? edges[size_t(next)].b : edges[size_t(next)].a;
						const TrackNode &F = nodes[size_t(far_end)];
						const double along = (F.x - S0.x) * sx + (F.y - S0.y) * sy, off_line = std::fabs((F.x - S0.x) * sy - (F.y - S0.y) * sx);
						if (off_line > 0.15 || std::fabs(height(far_end, edges[k].kind) - (z0 + grade * along)) > 0.06)
							break;
						done[size_t(next)] = 1;
						length += double(edges[size_t(next)].length);
						ends[side] = far_end;
						via = next;
					}
				}
				TrackEdge e = edges[k];
				e.a = ends[0]; e.b = ends[1];
				const double dx = nodes[size_t(e.b)].x - nodes[size_t(e.a)].x, dy = nodes[size_t(e.b)].y - nodes[size_t(e.a)].y;
				e.length = float(std::sqrt(dx * dx + dy * dy));
				pieces_to_build.push_back({ e, uint32_t(k) });
			}
		}
		// The track a bed can reach across to (on the ground or a deck, built, not a platform's own
		// edge), by 32 m cell, each edge entered at points 8 m apart along it: what is within 12 m of
		// a point is then in the 3 x 3 cells about it. (The graph's own cells are 250 m: in a yard
		// each holds hundreds of edges, too many to look through at every cross-section of a bed.)
		constexpr double kBesideCell = 32.0;
		std::vector<std::pair<uint64_t, uint32_t>> beside_cells;
		if (o.beds)
		{
			const double pad = 3.4 * o.unit + kBesideCell;
			for (uint32_t j = 0; j < uint32_t(edges.size()); ++j)
			{
				const TrackEdge &f = edges[j];
				if (f.kind == 1 || f.kind == 3 || f.platform == 2 || f.length < 0.01f || planned(f))
					continue;
				const TrackNode &P = nodes[size_t(f.a)], &Q = nodes[size_t(f.b)];
				if (std::max(P.x, Q.x) < o.x0 - pad || std::min(P.x, Q.x) > o.x1 + pad || std::max(P.y, Q.y) < o.y0 - pad || std::min(P.y, Q.y) > o.y1 + pad)
					continue;
				if (o.d_beds > 0)
				{
					double t = 0;
					edge_distance2(f, o.eye_x, o.eye_y, t);
					if (!o.within(P.x + (Q.x - P.x) * t, P.y + (Q.y - P.y) * t, o.d_beds + pad))
						continue;
				}
				const int n = std::min(4000, std::max(1, int(std::ceil(double(f.length) / 8.0))));
				uint64_t last = ~uint64_t(0);
				for (int q = 0; q <= n; ++q)
				{
					const double x = P.x + (Q.x - P.x) * q / n, y = P.y + (Q.y - P.y) * q / n;
					const uint64_t key = cell_key(int64_t(std::floor(x / kBesideCell)), int64_t(std::floor(y / kBesideCell)));
					if (key != last)
						beside_cells.push_back({ key, j });
					last = key;
				}
			}
			std::sort(beside_cells.begin(), beside_cells.end());
			beside_cells.erase(std::unique(beside_cells.begin(), beside_cells.end()), beside_cells.end());
		}
		// What is beside a cross-section of a bed, on each side ([0] right of the path, [1] left):
		// whether another track runs within 3.4 units at about its level, and if so where its flat
		// ends: on the line midway between the two (a little past it), at the mean of the two
		// tracks' heights, so that the flat from either track reaches the same place at the same
		// height. Nearer than 1.24 units the other's ballast covers this one's edge, and the flat
		// has no width.
		struct Beside { bool flat; float x, y, qx, qy, off, v; };
		std::vector<Section> subs;
		std::vector<Beside> beside_of;
		std::vector<size_t> sub_at;
		const auto beside = [&](const Section &S, uint32_t own_run, Beside out[2]) {
			const double wx = m.ox + double(S.x), wy = m.oy + double(S.y), tx = S.py, ty = -S.px, reach = 3.4 * o.unit;
			double best[2] = { reach, reach }, bq[2][2] = {}, bu[2] = {};
			int32_t who[2] = { -1, -1 };
			const int64_t cx = int64_t(std::floor(wx / kBesideCell)), cy = int64_t(std::floor(wy / kBesideCell));
			for (int64_t gy = cy - 1; gy <= cy + 1; ++gy)
				for (int64_t gx = cx - 1; gx <= cx + 1; ++gx)
				{
					const uint64_t key = cell_key(gx, gy);
					auto it = std::lower_bound(beside_cells.begin(), beside_cells.end(), std::make_pair(key, uint32_t(0)));
					for (; it != beside_cells.end() && it->first == key; ++it)
					{
						const uint32_t j = it->second;
						const TrackEdge &f = edges[j];
						if (run[size_t(f.a)] == own_run)
							continue;
						double u = 0;
						if (edge_distance2(f, wx, wy, u) >= std::max(best[0], best[1]) * std::max(best[0], best[1]))
							continue;
						const TrackNode &P = nodes[size_t(f.a)], &Q = nodes[size_t(f.b)];
						const double qx = P.x + (Q.x - P.x) * u - wx, qy = P.y + (Q.y - P.y) * u - wy;
						const double lateral = qx * S.px + qy * S.py, along = qx * tx + qy * ty, lat = std::fabs(lateral);
						const int sd = lateral > 0 ? 1 : 0;
						// (not the same place: the tip of a switch, a duplicate; not ahead or behind; not on another level)
						if (lat < 0.005 * o.unit || std::fabs(along) > lat || lat >= best[sd] || std::fabs(offset_on(j, u) - S.off) > 1.0f)
							continue;
						best[sd] = lat; who[sd] = int32_t(j); bu[sd] = u; bq[sd][0] = qx; bq[sd][1] = qy;
					}
				}
			for (int sd = 0; sd < 2; ++sd)
			{
				const float side = sd == 1 ? 1.f : -1.f;
				out[sd] = { false, S.x, S.y, S.px * 0.62f * side, S.py * 0.62f * side, S.off, 0.62f * side };
				if (who[sd] < 0)
					continue;
				out[sd].flat = true;
				const double half = 0.5 * best[sd] / o.unit;
				if (half + 0.03 <= 0.62)
					continue; // within the other's ballast: no width
				// the point midway between the two, a little further on
				const double dl = std::sqrt(bq[sd][0] * bq[sd][0] + bq[sd][1] * bq[sd][1]), past = 0.03 * o.unit / std::max(dl, 1e-9);
				out[sd].x = float(wx + bq[sd][0] * (0.5 + past) - m.ox);
				out[sd].y = float(wy + bq[sd][1] * (0.5 + past) - m.oy);
				out[sd].qx = out[sd].qy = 0;
				out[sd].off = 0.5f * (S.off + offset_on(uint32_t(who[sd]), bu[sd]));
				out[sd].v = float(half + 0.03) * side;
			}
		};
		for (const Piece &pc : pieces_to_build)
		{
			const TrackEdge &e = pc.e;
			const size_t k = pc.ref; // an edge of the graph that lies in this piece, for looking at what is beside it
			const TrackNode &A = nodes[size_t(e.a)], &B = nodes[size_t(e.b)];
			// a curve can swing a little outside the box of its two nodes
			const double slack = 0.3 * double(e.length);
			if (std::max(A.x, B.x) + slack < o.x0 || std::min(A.x, B.x) - slack > o.x1 || std::max(A.y, B.y) + slack < o.y0 || std::min(A.y, B.y) - slack > o.y1 || e.length < 0.01f || e.kind == 3)
				continue;
			const bool only_platform = e.platform == 2;
			const uint8_t plan = planned(edges[k]);
			// what this piece is given, by its distance from the eye (MeshOptions::within)
			const double emx = (A.x + B.x) * 0.5, emy = (A.y + B.y) * 0.5;
			const bool beds_here = o.beds && o.within(emx, emy, o.d_beds), decks_here = o.decks && o.within(emx, emy, o.d_decks);
			const bool fine_here = o.fine && o.within(emx, emy, o.d_fine), pillars_here = o.pillars && o.within(emx, emy, o.d_pillars);
			const bool rails_here = o.rails && o.within(emx, emy, o.d_rails);
			// Phase three: planned track is built as it would be (bed, deck, piers), into an index
			// list of its own, its vertices' kinds marked (1000: planned, 2000: in conflict), and drawn
			// as a see-through blueprint after everything solid. (It used to be a hatched band.)
			struct PlanGuard
			{
				TrackMesh &m;
				std::vector<uint32_t> &other;
				size_t vstart;
				uint8_t plan;
				~PlanGuard()
				{
					if (plan == 0)
						return;
					std::swap(m.idx, other);
					for (size_t v = vstart; v < m.verts.size(); ++v)
						m.verts[v].kind += 1000.0f * float(plan);
				}
			} plan_guard{ m, plan_idx, m.verts.size(), plan };
			if (plan)
				std::swap(m.idx, plan_idx);
			const bool bed = e.kind == 0 && beds_here && !only_platform, deck = e.kind == 2 && decks_here && !only_platform, tunnel = e.kind == 1 && !only_platform && !plan;
			// metres along the run at both ends (not where a loop closes on itself)
			double ca = chain[size_t(e.a)], cb = chain[size_t(e.b)];
			const bool chain_ok = std::fabs(std::fabs(cb - ca) - double(e.length)) <= 0.5;
			if (!chain_ok)
				cb = ca + double(e.length);
			// the platforms along this piece
			const uint32_t own_run = run[size_t(e.a)];
			const double c_lo = std::min(ca, cb), c_hi = std::max(ca, cb);
			plat_here.clear();
			if (!plats.empty() && chain_ok && !plan && !only_platform && (e.kind == 0 || e.kind == 1 || (e.kind == 2 && decks_here)))
			{
				const auto from = std::lower_bound(plats.begin(), plats.end(), own_run, [](const PlatformRun &q, uint32_t rr) { return q.run < rr; });
				for (auto it = from; it != plats.end() && it->run == own_run; ++it)
					if (std::min(it->c1, c_hi) - std::max(it->c0, c_lo) > 0.3)
						plat_here.push_back(size_t(it - plats.begin()));
			}
			const bool platform = !plat_here.empty();
			if (!bed && !deck && !tunnel && !platform && !plan)
				continue;
			const float oa = offset[size_t(e.a)], ob = offset[size_t(e.b)];
			const float ua = wrap(ca), ub = ua + float(cb - ca);
			// tracks that overlap (the throat of a turnout) would flicker where their tops coincide: each run
			// sits a hair higher or lower, up to 3 cm (it was up to 12, a step that showed as a seam)
			const float hair = float(run[size_t(e.a)] % 5u) * 0.003f;

			// the centre line: curved where the track turns, and (on the ground) cut finely enough to follow the terrain
			edge_path(e, 2.5, e.kind == 0 ? o.step : 0.0, pts);
			path.clear();
			at_f.clear();
			for (const PathPoint &q : pts)
			{
				path.push_back({ float(q.x - m.ox), float(q.y - m.oy), float(-q.ty), float(q.tx), oa + (ob - oa) * float(q.f), ua + (ub - ua) * float(q.f) });
				at_f.push_back(float(q.f));
			}
			if (path.size() < 2)
				continue;
			// the cross-section at any point of the edge
			const auto at = [&](float f) {
				if (f <= at_f.front()) return path.front();
				if (f >= at_f.back()) return path.back();
				size_t i = 1;
				while (i + 1 < path.size() && at_f[i] < f) ++i;
				const Section &P = path[i - 1], &Q = path[i];
				const float t = (f - at_f[i - 1]) / (at_f[i] - at_f[i - 1]);
				float px = P.px + (Q.px - P.px) * t, py = P.py + (Q.py - P.py) * t;
				const float pl = std::sqrt(px * px + py * py);
				return Section{ P.x + (Q.x - P.x) * t, P.y + (Q.y - P.y) * t, px / pl, py / pl, P.off + (Q.off - P.off) * t, P.u + (Q.u - P.u) * t };
			};
			// where along the piece a cross-section of it is, 0..1
			const auto along = [&](const std::vector<Section> &sections, size_t i) {
				const float total = path.back().u - path.front().u;
				return std::fabs(total) > 1e-6f ? (sections[i].u - path.front().u) / total : 0.f;
			};
			// the cross-sections of a stretch of it
			const auto stretch = [&](float f0, float f1) -> const std::vector<Section> & {
				if (f0 <= 0 && f1 >= 1)
					return path;
				piece.clear();
				piece.push_back(at(f0));
				for (size_t i = 0; i < path.size(); ++i)
					if (at_f[i] > f0 + 1e-4f && at_f[i] < f1 - 1e-4f)
						piece.push_back(path[i]);
				piece.push_back(at(f1));
				return piece;
			};

			if (plan)
				++m.plans;
			if (plan && e.kind == 1)
			{
				// a planned tunnel: a band where it would run, at its height (seen through the ground)
				const int kind = plan == 2 ? mat::plan_bad : mat::plan;
				for (size_t i = 0; i + 1 < path.size(); ++i)
					band(m.verts, m.idx, path[i], path[i + 1], -1.0f, 0.02f, 1.0f, 0.02f, 1, kind, -1, 1);
				continue;
			}
			// what the game paints here is not shown where a model stands in for it
			if ((tunnel || deck || bed) && !plan)
			{
				const float mk = tunnel ? 1.f : (deck ? 0.5f : 0.25f), mw = tunnel ? 1.1f : 1.25f;
				for (size_t i = 0; i + 1 < path.size(); ++i)
				{
					const Section &P = path[i], &Q = path[i + 1];
					const uint32_t mv = uint32_t(m.mask.size());
					m.mask.push_back({ P.x, P.y, P.px, P.py, -1, mk, mw }); m.mask.push_back({ P.x, P.y, P.px, P.py, 1, mk, mw });
					m.mask.push_back({ Q.x, Q.y, Q.px, Q.py, -1, mk, mw }); m.mask.push_back({ Q.x, Q.y, Q.px, Q.py, 1, mk, mw });
					m.mask_idx.insert(m.mask_idx.end(), { mv, mv + 1, mv + 2, mv + 2, mv + 1, mv + 3 });
				}
			}

			if (bed)
			{
				// Where another track runs close beside this one at its level (a yard, a double track,
				// the throat of a turnout, a crossover), the ballast between them is one flat bed instead
				// of each track's own sloping shoulders: each track's flat reaches out to the line midway
				// between the two, where the other's flat meets it at the same place and height, and
				// each keeps its own sleepers and rails. That is looked at every two units or so along
				// the track, as the gap opens or closes. (It used to be looked at once, in the middle of
				// each piece of track: at a turnout the flat was too wide at one end and short at the
				// other, and a shoulder left standing in the throat poked up through the other track's
				// ballast in thin triangles.)
				// Where the flat does not run straight from one cross-section to the next (a track
				// starts beside this one at a switch, the nearest track beside changes, the flat gives
				// way to a shoulder), a cross-section between them, and so on down to 8 cm: the flat ends
				// where the next track's begins. (Drawn straight across a few metres, it left a
				// triangle of open ground between the two.)
				subs.clear(); beside_of.clear(); sub_at.clear();
				const auto between = [](const Section &P, const Section &Q, float t) {
					float px = P.px + (Q.px - P.px) * t, py = P.py + (Q.py - P.py) * t;
					const float pl = std::sqrt(px * px + py * py);
					return Section{ P.x + (Q.x - P.x) * t, P.y + (Q.y - P.y) * t, px / pl, py / pl, P.off + (Q.off - P.off) * t, P.u + (Q.u - P.u) * t };
				};
				const auto off_line = [&](const Beside *a, const Beside *mid, const Beside *b) {
					for (int sd = 0; sd < 2; ++sd)
					{
						if (a[sd].flat != mid[sd].flat || mid[sd].flat != b[sd].flat)
							return true;
						if (mid[sd].flat && std::fabs(mid[sd].v - 0.5f * (a[sd].v + b[sd].v)) > 0.04f)
							return true;
						if (mid[sd].flat && std::fabs(mid[sd].x - 0.5f * (a[sd].x + b[sd].x)) + std::fabs(mid[sd].y - 0.5f * (a[sd].y + b[sd].y)) > 0.1f * float(o.unit))
							return true;
					}
					return false;
				};
				const auto refine = [&](auto &&self, const Section &P, const Section &Q, double len, float ta, float tb, const Beside *ba, const Beside *bb, int depth) -> void {
					if (depth >= 7 || double(tb - ta) * len < 0.03 * o.unit)
						return;
					const float tm = 0.5f * (ta + tb);
					const Section M = between(P, Q, tm);
					Beside bm[2];
					beside(M, own_run, bm);
					if (!off_line(ba, bm, bb))
						return;
					self(self, P, Q, len, ta, tm, ba, bm, depth + 1);
					subs.push_back(M);
					beside_of.push_back(bm[0]); beside_of.push_back(bm[1]);
					self(self, P, Q, len, tm, tb, bm, bb, depth + 1);
				};
				Beside last[2];
				for (size_t i = 0; i < path.size(); ++i)
				{
					if (i > 0)
					{
						const Section &P = path[i - 1], &Q = path[i];
						const double len = std::sqrt(double(Q.x - P.x) * double(Q.x - P.x) + double(Q.y - P.y) * double(Q.y - P.y));
						const int n = std::min(64, std::max(1, int(std::ceil(len / (2.0 * o.unit)))));
						for (int j = 1; j <= n; ++j)
						{
							const float t0 = float(j - 1) / float(n), t1 = float(j) / float(n);
							const Section S = j == n ? Q : between(P, Q, t1);
							Beside now[2];
							beside(S, own_run, now);
							refine(refine, P, Q, len, t0, t1, last, now, 0);
							if (j == n)
								sub_at.push_back(subs.size());
							subs.push_back(S);
							beside_of.push_back(now[0]); beside_of.push_back(now[1]);
							last[0] = now[0]; last[1] = now[1];
						}
						continue;
					}
					sub_at.push_back(subs.size());
					subs.push_back(path[i]);
					beside(path[i], own_run, last);
					beside_of.push_back(last[0]); beside_of.push_back(last[1]);
				}
				const float kFlat = 0.166f; // the flat between tracks: just under every ballast top
				// a stretch of one side between two cross-sections, each end flat or a shoulder
				const auto side_quad = [&](size_t ja, size_t jb, int sd) {
					const float side = sd == 1 ? 1.f : -1.f;
					const Section *S[2] = { &subs[ja], &subs[jb] };
					const Beside *Bs[2] = { &beside_of[ja * 2 + size_t(sd)], &beside_of[jb * 2 + size_t(sd)] };
					const uint32_t v = uint32_t(m.verts.size());
					for (int end = 0; end < 2; ++end)
					{
						const Section &C = *S[end];
						const Beside &W = *Bs[end];
						TrackVertex in, out;
						if (W.flat)
						{
							in = { C.x, C.y, C.px * 0.62f * side, C.py * 0.62f * side, C.off, kFlat, 0, 0, 1, float(mat::slope), C.u, 0.62f * side };
							out = { W.x, W.y, W.qx, W.qy, W.off, kFlat, 0, 0, 1, float(mat::slope), C.u, W.v };
						}
						else
						{
							// the shoulder: from the ballast's edge down to the ground a unit out
							const float dl = 0.38f, dv = 0.23f + hair, len = std::sqrt(dl * dl + dv * dv), nl = dv / len * side, nv = dl / len;
							in = { C.x, C.y, C.px * 0.62f * side, C.py * 0.62f * side, C.off, 0.17f + hair, C.px * nl, C.py * nl, nv, float(mat::slope), C.u, 0.62f * side };
							out = { C.x, C.y, C.px * side, C.py * side, C.off, -0.06f, C.px * nl, C.py * nl, nv, float(mat::slope), C.u, side };
						}
						// in the order band() has them: across the track from right to left
						if (sd == 1) { m.verts.push_back(in); m.verts.push_back(out); }
						else { m.verts.push_back(out); m.verts.push_back(in); }
					}
					m.idx.insert(m.idx.end(), { v, v + 1, v + 2, v + 2, v + 1, v + 3 });
				};
				for (size_t i = 0; i + 1 < path.size(); ++i)
				{
					const Section &P = path[i], &Q = path[i + 1];
					band(m.verts, m.idx, P, Q, -0.62f, 0.17f + hair, 0.62f, 0.17f + hair, 1, mat::ballast, -0.62f, 0.62f);
					for (int sd = 0; sd < 2; ++sd)
					{
						bool any_flat = false;
						for (size_t j = sub_at[i]; j <= sub_at[i + 1]; ++j)
							any_flat = any_flat || beside_of[j * 2 + size_t(sd)].flat;
						if (!any_flat)
						{
							// nothing beside: the shoulder in one
							if (sd == 0)
								band(m.verts, m.idx, P, Q, -1.0f, -0.06f, -0.62f, 0.17f + hair, 1, mat::slope, -1, -0.62f);
							else
								band(m.verts, m.idx, P, Q, 0.62f, 0.17f + hair, 1.0f, -0.06f, 1, mat::slope, 0.62f, 1);
							continue;
						}
						for (size_t j = sub_at[i]; j < sub_at[i + 1]; ++j)
							side_quad(j, j + 1, sd);
					}
					if (rails_here)
						rails(P, Q, 0.17f + hair, 0.24f + hair);
					// Where the bed is lifted off the ground (the foot of a ramp) it stands on an embankment;
					// where that would be more than about two metres high, between retaining walls, which
					// carry on the walls under the low end of a deck (an embankment's slopes reached out
					// past them, through whatever was beside the track).
					const float lifted = std::max(P.off, Q.off);
					if (lifted > 0.85f * vunit)
					{
						band(m.verts, m.idx, P, Q, -1.0f, -1.0f, -1.0f, -0.06f, 1, mat::wall_low, 0, 0, true, false);
						band(m.verts, m.idx, P, Q, 1.0f, -1.0f, 1.0f, -0.06f, -1, mat::wall_low, 0, 0, true, false);
						// its underside, seen where the walls open for a road
						band(m.verts, m.idx, P, Q, -1.0f, -0.06f, 1.0f, -0.06f, -1, mat::concrete, 0, 0);
					}
					else if (lifted > 0.3f)
					{
						band(m.verts, m.idx, P, Q, -2.2f, -0.06f, -1.0f, -0.06f, 1, mat::earth, -2.2f, -1, true, false);
						band(m.verts, m.idx, P, Q, 1.0f, -0.06f, 2.2f, -0.06f, 1, mat::earth, 1, 2.2f, false, true);
					}
				}
			}

			if (tunnel)
			{
				// seen through the ground: a ribbon the width of the bore
				for (size_t i = 0; i + 1 < path.size(); ++i)
				{
					const Section &P = path[i], &Q = path[i + 1];
					const uint32_t v = uint32_t(ghost_v.size());
					ghost_v.push_back({ P.x, P.y, -P.px * 0.8f, -P.py * 0.8f, P.off, 0, 0, 0, 1, float(mat::ghost), P.u, -1 }); ghost_v.push_back({ P.x, P.y, P.px * 0.8f, P.py * 0.8f, P.off, 0, 0, 0, 1, float(mat::ghost), P.u, 1 });
					ghost_v.push_back({ Q.x, Q.y, -Q.px * 0.8f, -Q.py * 0.8f, Q.off, 0, 0, 0, 1, float(mat::ghost), Q.u, -1 }); ghost_v.push_back({ Q.x, Q.y, Q.px * 0.8f, Q.py * 0.8f, Q.off, 0, 0, 0, 1, float(mat::ghost), Q.u, 1 });
					ghost_i.insert(ghost_i.end(), { v, v + 1, v + 2, v + 2, v + 1, v + 3 });
				}
				// Where the track leaves the ground for the tunnel, a covered ramp: a concrete box
				// over the track with its mouth at ground level, its roof sinking into the ground
				// as the track goes down.
				const bool from_a = A.level == 0, from_b = B.level == 0;
				const float roof_units = 2.3f, under = -roof_units * vunit; // deeper than this, the roof of the ramp is below the ground
				if (plan)
					;
				else if (polyline && beds_here && (oa > under || ob > under))
				{
					// The same in a graph of closely spaced points: every piece of tunnel whose roof
					// would still stand out of the ground is covered, however many pieces that is,
					// and the mouth is where the track comes in from the open.
					float f0 = 0, f1 = 1;
					if (oa <= under && ob > oa) f0 = (under - oa) / (ob - oa);
					else if (ob <= under && oa > ob) f1 = (under - oa) / (ob - oa);
					const std::vector<Section> &ramp = stretch(f0, f1);
					for (size_t i = 0; i + 1 < ramp.size(); ++i)
					{
						band(m.verts, m.idx, ramp[i], ramp[i + 1], -1.1f, roof_units, 1.1f, roof_units, 1, mat::concrete, 0, 0);
						band(m.verts, m.idx, ramp[i], ramp[i + 1], -1.1f, 0, -1.1f, roof_units, 1, mat::concrete, 0, roof_units, true, false);
						band(m.verts, m.idx, ramp[i], ramp[i + 1], 1.1f, 0, 1.1f, roof_units, -1, mat::concrete, 0, roof_units, true, false);
					}
					if (from_a && f0 <= 0 && !ramp.empty())
					{
						wall(ramp.front(), -ramp.front().py, ramp.front().px, -1.1f, 1.1f, 0, roof_units, mat::portal, true);
						++m.portals;
					}
					if (from_b && f1 >= 1 && !ramp.empty())
					{
						wall(ramp.back(), ramp.back().py, -ramp.back().px, -1.1f, 1.1f, 0, roof_units, mat::portal, true);
						++m.portals;
					}
				}
				else if (!polyline && beds_here && (from_a != from_b))
				{
					const float deep = from_a ? ob : oa;              // how far down the far end is (negative)
					const float roof = 2.3f;                           // above the track, vertical units
					float reach = deep < -0.01f ? roof * vunit / -deep : 1.0f; // the share of the edge the roof stays above ground
					reach = reach > 1 ? 1 : reach;
					const std::vector<Section> &ramp = from_a ? stretch(0, reach) : stretch(1 - reach, 1);
					for (size_t i = 0; i + 1 < ramp.size(); ++i)
					{
						band(m.verts, m.idx, ramp[i], ramp[i + 1], -1.1f, roof, 1.1f, roof, 1, mat::concrete, 0, 0);
						band(m.verts, m.idx, ramp[i], ramp[i + 1], -1.1f, 0, -1.1f, roof, 1, mat::concrete, 0, roof, true, false);
						band(m.verts, m.idx, ramp[i], ramp[i + 1], 1.1f, 0, 1.1f, roof, -1, mat::concrete, 0, roof, true, false);
					}
					// the mouth looks back along the track towards the open air
					const Section &M = from_a ? ramp.front() : ramp.back();
					const float sign = from_a ? -1.f : 1.f;
					wall(M, M.py * sign, -M.px * sign, -1.1f, 1.1f, 0, roof, mat::portal, true);
					++m.portals;
				}
			}

			if (deck)
			{
				// A parapet stands along each side of the deck, but not where something else is
				// alongside at about its height: another deck carrying on from this one, a branch
				// leaving it, track on the ground beside the foot of its ramp. (A deck is a unit wide
				// to either side: a track within two units touches it.) That is looked at every few
				// units along, for a long straight deck is one piece and meets many things.
				const auto open_side = [&](const Section &S, double chain_here, float s) {
					const double wx = m.ox + double(S.x) + double(S.px) * s * 1.025 * o.unit, wy = m.oy + double(S.y) + double(S.py) * s * 1.025 * o.unit;
					bool hit = false;
					each_other(wx, wy, 0.975 * o.unit, uint32_t(k), chain_here, [&](uint32_t j, double t, double) {
						const TrackEdge &f = edges[j];
						if (f.kind == 1 || f.kind == 3)
							return;
						const float h = offset_on(j, t);
						if (h > S.off - (deck_depth * vunit + 0.5f) && h < S.off + 0.8f * vunit)
							hit = true;
					});
					return !hit;
				};
				// The slab lies a little above the track's own height: its rails then run on at
				// the height of the rails of a ballast bed, where a viaduct meets track on the ground.
				const float lift = kDeckLift, top = lift + hair, wing = lift - 0.14f, under = lift - deck_depth;
				// Where the deck is too low for a pier (on its ramp, at an abutment) it stands on walls.
				const float low = deck_depth * vunit + 1.5f;
				for (size_t i = 0; i + 1 < path.size(); ++i)
				{
					const Section &P = path[i], &Q = path[i + 1];
					band(m.verts, m.idx, P, Q, -1.0f, top, 1.0f, top, 1, mat::slab, -1, 1);
					for (float s : { -1.f, 1.f })
					{
						if (!fine_here)
						{
							// seen from far away: a slab as deep as the girder
							band(m.verts, m.idx, P, Q, s, under, s, top, -s, mat::concrete, 0, 0);
							continue;
						}
						// the edge of the slab, the wing under it, the side of the girder
						band(m.verts, m.idx, P, Q, s, wing, s, top, -s, mat::concrete, 0, 0);
						band(m.verts, m.idx, P, Q, s * 0.5f, wing, s, wing, -s, mat::concrete, 0, 0);
						band(m.verts, m.idx, P, Q, s * 0.5f, under, s * 0.5f, wing, -s, mat::concrete, 0, 0);
						// the parapet, over the stretches of this side that are open
						const double seg = std::sqrt(double(Q.x - P.x) * double(Q.x - P.x) + double(Q.y - P.y) * double(Q.y - P.y));
						int parts = int(std::ceil(seg / (3.0 * o.unit)));
						parts = parts < 1 ? 1 : (parts > 96 ? 96 : parts);
						int open_from = -1;
						for (int q = 0; q <= parts; ++q)
						{
							bool open = false;
							if (q < parts)
							{
								const float tm = (float(q) + 0.5f) / float(parts);
								const double f_here = double(at_f[i]) + (double(at_f[i + 1]) - double(at_f[i])) * tm;
								open = open_side(between(P, Q, tm), ca + (cb - ca) * f_here, s);
							}
							if (open && open_from < 0)
								open_from = q;
							if (!open && open_from >= 0)
							{
								const Section F = open_from == 0 ? P : between(P, Q, float(open_from) / float(parts)), T = q == parts ? Q : between(P, Q, float(q) / float(parts));
								band(m.verts, m.idx, F, T, s, top, s, lift + 0.38f, -s, mat::concrete, 0, 0);
								band(m.verts, m.idx, F, T, s * 0.93f, lift + 0.38f, s, lift + 0.38f, s, mat::concrete, 0, 0);
								band(m.verts, m.idx, F, T, s * 0.93f, top, s * 0.93f, lift + 0.38f, s, mat::concrete, 0, 0);
								// and, where the deck is too low for piers, the wall it stands on
								if (std::min(F.off, T.off) < low)
									band(m.verts, m.idx, F, T, s * 0.9f, -1.0f, s * 0.9f, wing, -s, mat::wall_low, 0, 0, true, false);
								open_from = -1;
							}
						}
					}
					band(m.verts, m.idx, P, Q, fine_here ? -0.5f : -1.0f, under, fine_here ? 0.5f : 1.0f, under, -1, mat::concrete, 0, 0);
					if (rails_here)
						rails(P, Q, top, top + 0.11f);
					if (!fine_here && std::min(P.off, Q.off) < low)
						for (float s : { -1.f, 1.f })
							band(m.verts, m.idx, P, Q, s * 0.9f, -1.0f, s * 0.9f, wing, -s, mat::wall_low, 0, 0, true, false);
				}
				// Where the deck ends (it meets track on the ground, or the track simply stops) it is
				// closed: an abutment down into the ground where it is low, its own cross-section where
				// it is high. Not where another deck carries on, or at a switch.
				for (int end = 0; end < 2; ++end)
				{
					const int32_t node = end == 0 ? e.a : e.b;
					if (decks_at[size_t(node)] >= 2 || (size_t(node) < attach.size() && attach[size_t(node)] >= 0))
						continue;
					const Section &S = end == 0 ? path.front() : path.back();
					const float nx = end == 0 ? -S.py : S.py, ny = end == 0 ? S.px : -S.px;
					if (S.off < low + 0.3f * vunit)
					{
						const uint32_t v = uint32_t(m.verts.size());
						const float kc = float(mat::concrete);
						m.verts.push_back({ S.x, S.y, S.px * -1.0f, S.py * -1.0f, S.off, -1.0f, nx, ny, 0, kc + float(mat::pinned), S.u, 0 });
						m.verts.push_back({ S.x, S.y, S.px * 1.0f, S.py * 1.0f, S.off, -1.0f, nx, ny, 0, kc + float(mat::pinned), S.u, 0 });
						m.verts.push_back({ S.x, S.y, S.px * -1.0f, S.py * -1.0f, S.off, top, nx, ny, 0, kc, S.u, 1 });
						m.verts.push_back({ S.x, S.y, S.px * 1.0f, S.py * 1.0f, S.off, top, nx, ny, 0, kc, S.u, 1 });
						m.idx.insert(m.idx.end(), { v, v + 1, v + 2, v + 2, v + 1, v + 3 });
					}
					else
					{
						wall(S, nx, ny, -1.0f, 1.0f, fine_here ? wing : under, top, mat::concrete, false);
						if (fine_here)
							wall(S, nx, ny, -0.5f, 0.5f, under, wing, mat::concrete, false);
					}
				}
				if (pillars_here)
				{
					// Piers, about eleven units apart: a column with a head, standing in the ground.
					// One that would stand on a track that passes underneath (the ground's, or a lower
					// viaduct's) or on a road (o.roads) is moved along the deck to the nearest spot
					// clear of both, up to half the way to the next; where there is none (the
					// deck runs along over a road or a corridor of tracks) it becomes a portal: two legs
					// beside the deck, clear of what is under it, and a beam across under the deck.
					// (Until phase three such a pier was left out and the deck hung in the air.)
					const double lo = std::min(ca, cb), hi = std::max(ca, cb);
					const auto at_c = [&](double c) { return at(float((c - ca) / (cb - ca))); };
					// clear of tracks underneath within `track_r`, and of roads within `road_r` (Mercator metres)
					const auto clear_at = [&](double X, double Y, float off, double track_r, double road_r, double c) {
						bool blocked = false;
						each_other(X, Y, track_r, uint32_t(k), c, [&](uint32_t j, double t, double) {
							const TrackEdge &f = edges[j];
							if (f.kind != 1 && f.kind != 3 && offset_on(j, t) < off - 4.0f)
								blocked = true;
						});
						return !blocked && !(o.roads && o.roads->close_to(X, Y, road_r));
					};
					for (double d = std::ceil(lo / pier_step) * pier_step; d < hi; d += pier_step)
					{
						Section S = at_c(d);
						if (S.off < low + 0.3f * vunit)
							continue;
						const auto free_here = [&](const Section &T, double c) { return clear_at(m.ox + double(T.x), m.oy + double(T.y), T.off, 1.7 * o.unit, 0.7 * o.unit, c); };
						bool placed = free_here(S, d);
						for (int step = 1; step <= 5 && !placed; ++step)
							for (int sg : { -1, 1 })
							{
								const double c = d + double(sg * step) * 0.1 * pier_step;
								if (c <= lo || c >= hi)
									continue;
								const Section T = at_c(c);
								if (T.off < low + 0.3f * vunit || !free_here(T, c))
									continue;
								S = T;
								placed = true;
								++m.piers_moved;
								break;
							}
						// a taller pier is a stouter one
						const float stout = 1.0f + std::min(S.off / (14.0f * vunit), 1.6f);
						if (placed)
						{
							box(S.x, S.y, S.off, 0, S.py, -S.px, S.px, S.py, -0.20f * stout, 0.20f * stout, -0.62f, 0.62f, under - 0.26f, under, mat::pier, false, false);
							box(S.x, S.y, S.off, 0, S.py, -S.px, S.px, S.py, -0.16f * stout, 0.16f * stout, -0.30f * stout, 0.30f * stout, under - 0.26f, under - 0.26f, mat::pier, true, false);
							++m.piers;
							continue;
						}
						// a portal, its legs as close beside the deck as they are clear (concrete, not
						// `pier`: the shader leaves out a pier whose middle is on a road, and the middle
						// of a portal is over one)
						bool built = false;
						for (float L = 1.9f; L <= 4.01f && !built; L += 0.3f)
						{
							bool ok = true;
							for (float sd : { -1.f, 1.f })
								ok = ok && clear_at(m.ox + double(S.x) + double(S.px) * sd * L * o.unit, m.oy + double(S.y) + double(S.py) * sd * L * o.unit, S.off, 1.2 * o.unit, 0.3 * o.unit, d);
							if (!ok)
								continue;
							const float beam_top = under - 0.26f, beam_bottom = beam_top - 0.32f;
							box(S.x, S.y, S.off, 0, S.py, -S.px, S.px, S.py, -0.24f, 0.24f, -L - 0.3f, L + 0.3f, beam_bottom, beam_top, mat::concrete, false, true);
							for (float sd : { -1.f, 1.f })
								box(S.x, S.y, S.off, 0, S.py, -S.px, S.px, S.py, -0.18f * stout, 0.18f * stout, sd * L - 0.22f * stout, sd * L + 0.22f * stout, beam_bottom, beam_bottom, mat::concrete, true, false);
							++m.portal_piers;
							built = true;
						}
						if (!built)
							++m.piers_left_out;
					}
				}
			}

			// A platform on each side of its track that has room for one (see sides_of), along the
			// track itself: the stretch of this piece the platform covers. Its canopy is over the
			// middle six tenths of the whole platform, whatever pieces its track is built in.
			for (const size_t pi : plat_here)
			{
				const PlatformRun &pl = plats[pi];
				const double lo = std::max(pl.c0, c_lo), hi = std::min(pl.c1, c_hi), L = std::max(pl.c1 - pl.c0, 1e-6);
				const auto f_of = [&](double c) { return float((c - ca) / (cb - ca)); };
				const auto c_of = [&](float f) { return ca + (cb - ca) * double(f); };
				const float f_lo = std::min(f_of(lo), f_of(hi)), f_hi = std::max(f_of(lo), f_of(hi));
				// this piece runs with the run's distance or against it: the platform's sides are told along the run
				const float with = cb >= ca ? 1.f : -1.f;
				if (e.kind == 1)
				{
					// Down in a tunnel: no model, but what the game paints of the station's
					// concrete on the ground above is taken off it, as it is for the tunnel.
					slab = stretch(f_lo, f_hi);
					for (float side : { -1.f, 1.f })
					{
						const float mid = side * 1.5f * float(o.unit);
						for (size_t i = 0; i + 1 < slab.size(); ++i)
						{
							const Section &P = slab[i], &Q = slab[i + 1];
							const uint32_t mv = uint32_t(m.mask.size());
							m.mask.push_back({ P.x + P.px * mid, P.y + P.py * mid, P.px, P.py, -1, 1.f, 1.5f }); m.mask.push_back({ P.x + P.px * mid, P.y + P.py * mid, P.px, P.py, 1, 1.f, 1.5f });
							m.mask.push_back({ Q.x + Q.px * mid, Q.y + Q.py * mid, Q.px, Q.py, -1, 1.f, 1.5f }); m.mask.push_back({ Q.x + Q.px * mid, Q.y + Q.py * mid, Q.px, Q.py, 1, 1.f, 1.5f });
							m.mask_idx.insert(m.mask_idx.end(), { mv, mv + 1, mv + 2, mv + 2, mv + 1, mv + 3 });
						}
					}
					continue;
				}
				const PlatSide *sides = sides_of(pi);
				const float base = e.kind == 0 ? -0.06f : kDeckLift - 0.14f, top = 0.52f;
				const bool ground_level = e.kind == 0;
				const float slot = name_slot(pl.station);
				const double len_u = L / o.unit;
				slab = stretch(f_lo, f_hi);
				for (int si = 0; si < 2; ++si)
				{
					const PlatSide &ps = sides[si];
					if (!ps.built)
						continue;
					if (!plat_counted[pi])
					{
						plat_counted[pi] = 1;
						++m.platforms;
					}
					const float s = (si == 0 ? 1.f : -1.f) * with; // the side, as this piece sees it
					const auto reach_c = [&](double c) { return ps.reach0 + (ps.reach1 - ps.reach0) * float(std::min(1.0, std::max(0.0, (c - pl.c0) / L))); };
					const auto reach_at = [&](float f) { return reach_c(c_of(f)); };
					const float in = s * 1.05f;
					auto& claim=continuous_claims[pi*2+size_t(si)];
					if(o.continuous_platforms) {
						claim.station=pl.station; claim.run=pl.run; claim.side=si; claim.kind=pl.kind;
						claim.c0=pl.c0; claim.c1=pl.c1; claim.reach0=ps.reach0; claim.reach1=ps.reach1;
						claim.coverage.push_back({lo,hi});
						for(size_t j=0;j<slab.size();++j) {
							const auto& S=slab[j]; const double f=along(slab,j);
							const double gz=ground[size_t(e.a)]+(ground[size_t(e.b)]-ground[size_t(e.a)])*f;
							claim.samples.push_back({c_of(float(f)),S.x,S.y,gz,S.off});
						}
					}
					const size_t legacy_body_begin=m.idx.size();
					// the platform itself: its top, its edge towards the track, its back, its underside
					for (size_t i = 0; i + 1 < slab.size(); ++i)
					{
						const Section &P = slab[i], &Q = slab[i + 1];
						const float rp = reach_at(along(slab, i)), rq = reach_at(along(slab, i + 1));
						const float ins[2] = { in, in }, outs[2] = { s * rp, s * rq }, tops[2] = { top, top }, bases[2] = { base, base }, wide[2] = { rp - 1.05f, rq - 1.05f }, none[2] = { 0, 0 };
						taper(P, Q, ins, tops, outs, tops, s, mat::platform, 0, wide);
						band(m.verts, m.idx, P, Q, in, base, in, top, s, mat::platform_side, 0, 0, ground_level, false);
						// its back: always (an island's two halves meet there and hide it, but where they do
						// not quite meet, or only one half is built, it closes the platform)
						taper(P, Q, outs, bases, outs, tops, -s, mat::platform_side, 0, none, ground_level);
						if (!ground_level)
							taper(P, Q, ins, bases, outs, bases, -s, mat::platform_side, 0, none);
						// marked on the mask along its middle: what the map has standing there makes room for it
						const float mp = s * (1.05f + rp) * 0.5f * float(o.unit), mq = s * (1.05f + rq) * 0.5f * float(o.unit);
						const float wp = std::max(0.2f, (rp - 1.05f) * 0.5f) + 0.15f, wq = std::max(0.2f, (rq - 1.05f) * 0.5f) + 0.15f;
						const uint32_t mv = uint32_t(m.mask.size());
						m.mask.push_back({ P.x + P.px * mp, P.y + P.py * mp, P.px, P.py, -1, 0.20f, wp }); m.mask.push_back({ P.x + P.px * mp, P.y + P.py * mp, P.px, P.py, 1, 0.20f, wp });
						m.mask.push_back({ Q.x + Q.px * mq, Q.y + Q.py * mq, Q.px, Q.py, -1, 0.20f, wq }); m.mask.push_back({ Q.x + Q.px * mq, Q.y + Q.py * mq, Q.px, Q.py, 1, 0.20f, wq });
						m.mask_idx.insert(m.mask_idx.end(), { mv, mv + 1, mv + 2, mv + 2, mv + 1, mv + 3 });
					}
					// its ends: a ramp down to the level of the track
					for (int end = 0; end < 2; ++end)
					{
						const double ce = end == 0 ? pl.c0 : pl.c1;
						if (ce < c_lo - 1e-6 || ce > c_hi + 1e-6)
							continue;
						const Section S = at(f_of(ce));
						// outwards along the track, away from the platform
						const float way = (end == 0 ? -1.f : 1.f) * with;
						const float tx = S.py * way, ty = -S.px * way;
						const float r_end = reach_c(ce), lo_l = std::min(in, s * r_end), hi_l = std::max(in, s * r_end), run_out = 1.6f;
						const uint32_t v = uint32_t(m.verts.size());
						const float rise = top - base, nl = std::sqrt(run_out * run_out + rise * rise), na = rise / nl, nh = run_out / nl;
						const float kp = float(mat::platform), kb = float(mat::platform_side + (ground_level ? mat::pinned : 0));
						m.verts.push_back({ S.x, S.y, S.px * lo_l, S.py * lo_l, S.off, top, tx * na, ty * na, nh, kp, 0, 0 });
						m.verts.push_back({ S.x, S.y, S.px * hi_l, S.py * hi_l, S.off, top, tx * na, ty * na, nh, kp, 0, 0 });
						m.verts.push_back({ S.x, S.y, S.px * lo_l + tx * run_out, S.py * lo_l + ty * run_out, S.off, base, tx * na, ty * na, nh, kp, 0, 0 });
						m.verts.push_back({ S.x, S.y, S.px * hi_l + tx * run_out, S.py * hi_l + ty * run_out, S.off, base, tx * na, ty * na, nh, kp, 0, 0 });
						m.idx.insert(m.idx.end(), { v, v + 1, v + 2, v + 2, v + 1, v + 3 });
						// and its two sides
						for (const float l : { lo_l, hi_l })
						{
							const uint32_t w = uint32_t(m.verts.size());
							const float nx = S.px * (l == lo_l ? -1.f : 1.f), ny = S.py * (l == lo_l ? -1.f : 1.f);
							m.verts.push_back({ S.x, S.y, S.px * l, S.py * l, S.off, top, nx, ny, 0, float(mat::platform_side), 0, 0 });
							m.verts.push_back({ S.x, S.y, S.px * l, S.py * l, S.off, base, nx, ny, 0, kb, 0, 0 });
							m.verts.push_back({ S.x, S.y, S.px * l + tx * run_out, S.py * l + ty * run_out, S.off, base, nx, ny, 0, kb, 0, 0 });
							m.idx.insert(m.idx.end(), { w, w + 1, w + 2 });
						}
					}
					if(o.continuous_platforms) claim.ranges.push_back({legacy_body_begin,m.idx.size()});
					// the canopy, over the middle six tenths
					const bool roofed = len_u >= 7.0 && std::min(ps.reach0, ps.reach1) >= 1.7f;
					const double k0 = pl.c0 + 0.2 * L, k1 = pl.c1 - 0.2 * L;
					const auto post_at = [&](double c) { return s * std::min(1.80f, reach_c(c) - 0.12f); };
					// (in two parts where a footbridge's stair comes down through it)
					double spans[2][2] = { { k0, k1 }, { 0, -1 } };
					if (bridge_gap[pi * 2 + 1] > bridge_gap[pi * 2] && bridge_gap[pi * 2 + 1] > k0 && bridge_gap[pi * 2] < k1)
					{
						spans[0][1] = bridge_gap[pi * 2];
						spans[1][0] = bridge_gap[pi * 2 + 1];
						spans[1][1] = k1;
					}
					for (const auto &span : spans)
					if (roofed && span[1] - span[0] > 2.0 * mpm && std::min(span[1], c_hi) > std::max(span[0], c_lo))
					{
						const double k0 = span[0], k1 = span[1];
						const float r0 = s * 1.12f;
						const auto edge_c = [&](double c) { return ps.island ? reach_c(c) : reach_c(c) - 0.05f; };
						const auto drop_c = [&](double c) { return 0.10f * (edge_c(c) - 1.12f) / 1.38f; };
						const double rk0 = std::max(k0, c_lo), rk1 = std::min(k1, c_hi);
						roof_part = stretch(std::min(f_of(rk0), f_of(rk1)), std::max(f_of(rk0), f_of(rk1)));
						for (size_t i = 0; i + 1 < roof_part.size(); ++i)
						{
							const Section &P = roof_part[i], &Q = roof_part[i + 1];
							const double cp = c_of(along(roof_part, i)), cq = c_of(along(roof_part, i + 1));
							const float inner[2] = { r0, r0 }, outer[2] = { s * edge_c(cp), s * edge_c(cq) }, one[2] = { 1, 1 }, none[2] = { 0, 0 };
							const float hi_in[2] = { 2.02f, 2.02f }, lo_in[2] = { 1.94f, 1.94f }, hi_out[2] = { 2.02f - drop_c(cp), 2.02f - drop_c(cq) }, lo_out[2] = { 1.90f - drop_c(cp), 1.90f - drop_c(cq) };
							taper(P, Q, inner, hi_in, outer, hi_out, s, mat::roof, 0, one);
							taper(P, Q, inner, lo_in, outer, lo_out, -s, mat::roof_under, 0, one);
							// a fascia along the track side, deeper than the roof
							band(m.verts, m.idx, P, Q, r0, 1.86f, r0, 2.04f, s, mat::roof, 0, 0);
							if (!ps.island)
								taper(P, Q, outer, lo_out, outer, hi_out, -s, mat::roof, 0, none);
						}
						for (int end = 0; end < 2; ++end)
						{
							const double ce = end == 0 ? k0 : k1;
							if (ce < c_lo - 1e-6 || ce > c_hi + 1e-6)
								continue;
							const Section C = at(f_of(ce));
							const float way = (end == 0 ? -1.f : 1.f) * with;
							const float ex = edge_c(ce) * s;
							wall(C, C.py * way, -C.px * way, std::min(r0, ex), std::max(r0, ex), 1.86f - drop_c(ce), 2.04f, mat::roof, false);
						}
						// the posts, with a bracket under the roof towards the track
						for (double d = std::ceil(rk0 / post_step) * post_step; d < rk1; d += post_step)
						{
							const Section S = at(f_of(d));
							const float post_l = post_at(d), ax = S.py, ay = -S.px;
							box(S.x, S.y, S.off, 0, ax, ay, S.px, S.py, -0.05f, 0.05f, post_l - 0.05f, post_l + 0.05f, top, 1.90f, mat::steel, false, false);
							const float tip = s * 1.25f;
							box(S.x, S.y, S.off, 0, ax, ay, S.px, S.py, -0.03f, 0.03f, std::min(tip, post_l), std::max(tip, post_l), 1.80f, 1.86f, mat::steel, false, true);
						}
						// the lamps under the roof (its underside is what shows them lit), between the posts
						if (!plan)
							for (double d = (std::floor(rk0 / post_step) + 0.5) * post_step; d < rk1; d += post_step)
							{
								if (d < rk0)
									continue;
								const Section S = at(f_of(d));
								const float l = 0.5f * (r0 + s * edge_c(d));
								m.lamps.push_back({ S.x, S.y, S.px * l, S.py * l, S.off, 1.90f, 0, 0, -1, float(mat::lamp_head), S.u, 0 });
							}
					}
					if (!o.furniture || std::min(ps.reach0, ps.reach1) < 1.7f || slab.empty() || !o.within(m.ox + slab[slab.size() / 2].x, m.oy + slab[slab.size() / 2].y, o.d_furniture))
						continue;
					// ---- what stands on the platform
					// its station's name, on boards that can be read from the train and from the platform
					const auto board = [&](double c) {
						const Section S = at(f_of(c));
						const float board_l = s * (1.05f + (reach_c(c) - 1.05f) * 0.66f);
						const float ax = S.py, ay = -S.px, hb = 0.62f, v0 = top + 0.76f, v1 = top + 1.07f;
						for (float a : { -hb, hb })
							box(S.x, S.y, S.off, 0, ax, ay, S.px, S.py, a - 0.03f, a + 0.03f, board_l - 0.03f, board_l + 0.03f, top, v1, mat::steel, false, false);
						for (float face : { -1.f, 1.f })
						{
							// seen from the side this face looks to, the name runs from the reader's left to right
							const float lf = board_l + face * 0.035f, a_left = face * hb, a_right = -face * hb;
							const float u0 = slot + 0.004f, u1 = slot + 0.996f, kb = float(mat::name_board), nx = S.px * face, ny = S.py * face;
							const uint32_t v = uint32_t(m.verts.size());
							m.verts.push_back({ S.x, S.y, S.px * lf + ax * a_left, S.py * lf + ay * a_left, S.off, v0, nx, ny, 0, kb, u0, 1 });
							m.verts.push_back({ S.x, S.y, S.px * lf + ax * a_right, S.py * lf + ay * a_right, S.off, v0, nx, ny, 0, kb, u1, 1 });
							m.verts.push_back({ S.x, S.y, S.px * lf + ax * a_left, S.py * lf + ay * a_left, S.off, v1, nx, ny, 0, kb, u0, 0 });
							m.verts.push_back({ S.x, S.y, S.px * lf + ax * a_right, S.py * lf + ay * a_right, S.off, v1, nx, ny, 0, kb, u1, 0 });
							m.idx.insert(m.idx.end(), { v, v + 1, v + 2, v + 2, v + 1, v + 3 });
						}
						++m.boards;
					};
					const auto inside = [&](double c) { return c >= c_lo && c < c_hi && !near_bridge(pi, c); };
					if (len_u >= 30.0)
					{
						for (double t : { 0.28, 0.72 })
							if (inside(pl.c0 + t * L))
								board(pl.c0 + t * L);
					}
					else if (len_u >= 3.0 && inside(pl.c0 + 0.5 * L))
						board(pl.c0 + 0.5 * L);
					// a stair down (or up) to the way out: one to a platform, a third of the way along;
					// an island's is in its middle and built by one of its two tracks
					const double stair_c = pl.c0 + 0.36 * L;
					const float stair_room = std::min(ps.reach0, ps.reach1) - 1.05f;
					if (len_u >= 30.0 && inside(stair_c) && bridge_c[pi] < -1e299 && ((ps.island && ps.owner) || (!ps.island && stair_room >= 1.5f)))
					{
						const Section S = at(f_of(stair_c));
						const float r_here = reach_c(stair_c);
						const float mid = ps.island ? r_here : 1.05f + (r_here - 1.05f) * 0.60f;
						const float l0 = s * (mid - 0.46f), l1 = s * (mid + 0.46f);
						box(S.x, S.y, S.off, 0, S.py, -S.px, S.px, S.py, -1.40f, 1.40f, std::min(l0, l1), std::max(l0, l1), top, top + 0.86f, mat::stair, false, false);
						box(S.x, S.y, S.off, 0, S.py, -S.px, S.px, S.py, -1.45f, 1.45f, std::min(l0, l1) - 0.04f, std::max(l0, l1) + 0.04f, top + 0.86f, top + 0.92f, mat::roof, false, true);
					}
					// benches with their backs to the outer edge, every dozen metres or so (not by the stair); lamps where no canopy lights the platform
					const double bench_step = pattern_step(5.0 * o.unit), lamp_step = pattern_step(7.0 * o.unit), rail_step = pattern_step(1.2 * o.unit);
					for (double d = (std::floor(pl.c0 / bench_step) + 0.5) * bench_step; d < pl.c1; d += bench_step)
					{
						if (!inside(d) || d < pl.c0 + 0.8 * o.unit || d > pl.c1 - 0.8 * o.unit || std::fabs(d - stair_c) < 2.6 * o.unit)
							continue;
						const Section S = at(f_of(d));
						const float ax = S.py, ay = -S.px, bench_l = s * (1.05f + (reach_c(d) - 1.05f) * 0.84f);
						box(S.x, S.y, S.off, 0, ax, ay, S.px, S.py, -0.34f, 0.34f, bench_l - 0.07f, bench_l + 0.07f, top + 0.12f, top + 0.17f, mat::furniture, false, true);
						const float back = bench_l + s * 0.07f;
						box(S.x, S.y, S.off, 0, ax, ay, S.px, S.py, -0.34f, 0.34f, back - 0.012f, back + 0.012f, top + 0.17f, top + 0.33f, mat::furniture, false, true);
						for (float a : { -0.28f, 0.28f })
							box(S.x, S.y, S.off, 0, ax, ay, S.px, S.py, a - 0.02f, a + 0.02f, bench_l - 0.06f, bench_l + 0.06f, top, top + 0.12f, mat::steel, false, false);
					}
					for (double d = std::ceil(pl.c0 / lamp_step) * lamp_step; d < pl.c1; d += lamp_step)
					{
						if (!inside(d) || (roofed && d >= k0 && d <= k1))
							continue;
						const Section S = at(f_of(d));
						const float ax = S.py, ay = -S.px, post_l = post_at(d);
						box(S.x, S.y, S.off, 0, ax, ay, S.px, S.py, -0.022f, 0.022f, post_l - 0.022f, post_l + 0.022f, top, top + 1.50f, mat::steel, false, false);
						// the lamp reaches out over the platform towards the track
						const float tip = post_l - s * 0.26f;
						box(S.x, S.y, S.off, 0, ax, ay, S.px, S.py, -0.07f, 0.07f, std::min(tip, post_l), std::max(tip, post_l), top + 1.46f, top + 1.50f, mat::lamp_head, false, true);
						if (!plan)
						{
							const float l = 0.5f * (tip + post_l);
							m.lamps.push_back({ S.x, S.y, S.px * l, S.py * l, S.off, top + 1.46f, 0, 0, -1, float(mat::lamp_head), S.u, 0 });
						}
					}
					// a railing along the back of a platform that has nothing beyond it
					if (!ps.island)
					{
						for (size_t i = 0; i + 1 < slab.size(); ++i)
						{
							const Section &P = slab[i], &Q = slab[i + 1];
							const float lp = s * (reach_at(along(slab, i)) - 0.06f), lq = s * (reach_at(along(slab, i + 1)) - 0.06f);
							const float ls[2] = { lp, lq }, lo_r[2] = { top + 0.38f, top + 0.38f }, hi_r[2] = { top + 0.43f, top + 0.43f }, none[2] = { 0, 0 };
							taper(P, Q, ls, lo_r, ls, hi_r, -s, mat::railing, 0, none);
						}
						for (double d = std::ceil(lo / rail_step) * rail_step; d < hi; d += rail_step)
						{
							const Section S = at(f_of(d));
							const float l = s * (reach_c(d) - 0.06f);
							box(S.x, S.y, S.off, 0, S.py, -S.px, S.px, S.py, -0.015f, 0.015f, l - 0.015f, l + 0.015f, top, top + 0.42f, mat::railing, false, false);
						}
					}
				}
			}
		}

		// ---- the stations' foundations and footbridges, in each station's own frame
		{
			const float vu_m = float(o.vunit);
			// a vertex at (a, b) of a station's frame, `z` (as `ground`) and `v` vertical units above that
			const auto put = [&](const StationZone &zn, double a, double b, float z, float v, float nx, float ny, float nz, int kind) {
				double x, y;
				zn.place(a, b, x, y);
				m.verts.push_back({ float(x - m.ox), float(y - m.oy), 0, 0, z - zn.land(a, b), v, nx, ny, nz, float(kind), 0, 1 });
			};
			// a quad: corners (a, b, v), 0-1 one edge and 2-3 the other; `pin`: corners 0 and 1 go down into the ground
			struct C3 { double a, b; float v; };
			const auto quad = [&](const StationZone &zn, const C3 (&c)[4], float z, float nx, float ny, float nz, int kind, bool pin = false) {
				const uint32_t v = uint32_t(m.verts.size());
				for (int k = 0; k < 4; ++k)
					put(zn, c[k].a, c[k].b, z, c[k].v, nx, ny, nz, kind + (pin && k < 2 ? mat::pinned : 0));
				m.idx.insert(m.idx.end(), { v, v + 1, v + 2, v + 2, v + 1, v + 3 });
			};
			// an upright block, a0..a1 along, b0..b1 across, v0..v1 up; `ends`: its faces at b0 and b1
			const auto block = [&](const StationZone &zn, double a0, double a1, double b0, double b1, float v0, float v1, float z, int top, int sides, bool under, bool ends = true) {
				const float bx = float(-zn.ay), by = float(zn.ax), ax = float(zn.ax), ay = float(zn.ay);
				quad(zn, { { a0, b0, v1 }, { a1, b0, v1 }, { a0, b1, v1 }, { a1, b1, v1 } }, z, 0, 0, 1, top);
				if (under)
					quad(zn, { { a0, b0, v0 }, { a1, b0, v0 }, { a0, b1, v0 }, { a1, b1, v0 } }, z, 0, 0, -1, sides);
				quad(zn, { { a0, b0, v0 }, { a0, b1, v0 }, { a0, b0, v1 }, { a0, b1, v1 } }, z, -ax, -ay, 0, sides);
				quad(zn, { { a1, b0, v0 }, { a1, b1, v0 }, { a1, b0, v1 }, { a1, b1, v1 } }, z, ax, ay, 0, sides);
				if (ends)
				{
					quad(zn, { { a0, b0, v0 }, { a1, b0, v0 }, { a0, b0, v1 }, { a1, b0, v1 } }, z, -bx, -by, 0, sides);
					quad(zn, { { a0, b1, v0 }, { a1, b1, v0 }, { a0, b1, v1 }, { a1, b1, v1 } }, z, bx, by, 0, sides);
				}
			};
			// A levelled station stands on a slab of concrete as large as its box, walled round down into the land.
			for (const StationZone &zn : zones)
			{
				if (!zn.base || zn.cx < o.x0 || zn.cx > o.x1 || zn.cy < o.y0 || zn.cy > o.y1)
					continue;
				float low = 1e30f;
				for (const float gv : zn.g)
					low = std::min(low, gv);
				if (zn.z - low < 0.25f)
					continue; // nothing of it would show above the land
				const float top = -0.12f;
				const float bx = float(-zn.ay), by = float(zn.ax), ax = float(zn.ax), ay = float(zn.ay);
				const auto A = [&](int i) { return zn.a0 + (zn.a1 - zn.a0) * i / (zn.gn - 1); };
				const auto B = [&](int j) { return zn.b0 + (zn.b1 - zn.b0) * j / (zn.gm - 1); };
				for (int j = 0; j + 1 < zn.gm; ++j)
					for (int i = 0; i + 1 < zn.gn; ++i)
						quad(zn, { { A(i), B(j), top }, { A(i + 1), B(j), top }, { A(i), B(j + 1), top }, { A(i + 1), B(j + 1), top } }, zn.z, 0, 0, 1, mat::concrete);
				for (int i = 0; i + 1 < zn.gn; ++i)
				{
					quad(zn, { { A(i), zn.b0, top }, { A(i + 1), zn.b0, top }, { A(i), zn.b0, top }, { A(i + 1), zn.b0, top } }, zn.z, -bx, -by, 0, mat::concrete, true);
					quad(zn, { { A(i), zn.b1, top }, { A(i + 1), zn.b1, top }, { A(i), zn.b1, top }, { A(i + 1), zn.b1, top } }, zn.z, bx, by, 0, mat::concrete, true);
				}
				for (int j = 0; j + 1 < zn.gm; ++j)
				{
					quad(zn, { { zn.a0, B(j), top }, { zn.a0, B(j + 1), top }, { zn.a0, B(j), top }, { zn.a0, B(j + 1), top } }, zn.z, -ax, -ay, 0, mat::concrete, true);
					quad(zn, { { zn.a1, B(j), top }, { zn.a1, B(j + 1), top }, { zn.a1, B(j), top }, { zn.a1, B(j + 1), top } }, zn.z, ax, ay, 0, mat::concrete, true);
				}
				++m.foundations;
			}
			// A footbridge across the platforms: a deck clear of the trains, railings along it, a column at
			// either end and one on each platform, and a stair down to each platform (railed on both sides).
			const float deck_lo = 2.42f, deck_hi = 2.62f, rail_h = 0.42f;
			for (const BridgePlan &bp : bridges)
			{
				const StationZone &zn = zones[bp.zone];
				double lo = 1e300, hi = -1e300;
				for (const BridgeFace &f : bp.faces)
				{
					lo = std::min(lo, f.b_lo);
					hi = std::max(hi, f.b_hi);
				}
				lo -= 1.2 * mpm;
				hi += 1.2 * mpm;
				const double w = 1.5 * mpm, a0 = bp.a - w, a1 = bp.a + w;
				// the deck, in pieces (each corner is levelled on its own land)
				const int n = std::max(1, int(std::ceil((hi - lo) / (6.0 * mpm))));
				for (int k = 0; k < n; ++k)
				{
					const double p0 = lo + (hi - lo) * k / n, p1 = lo + (hi - lo) * (k + 1) / n;
					block(zn, a0, a1, p0, p1, deck_lo, deck_hi, bp.z, mat::platform, mat::concrete, true, false);
					// its railings: a hand rail and a rail half way down, along either side
					for (const double ra : { a0 + 0.05 * mpm, a1 - 0.05 * mpm })
					{
						block(zn, ra - 0.03 * mpm, ra + 0.03 * mpm, p0, p1, deck_hi + rail_h - 0.04f, deck_hi + rail_h, bp.z, mat::railing, mat::railing, true, false);
						block(zn, ra - 0.02 * mpm, ra + 0.02 * mpm, p0, p1, deck_hi + 0.20f, deck_hi + 0.22f, bp.z, mat::railing, mat::railing, false, false);
					}
				}
				// the deck's two ends, closed by a railing
				const float bx = float(-zn.ay), by = float(zn.ax);
				quad(zn, { { a0, lo, deck_lo }, { a1, lo, deck_lo }, { a0, lo, deck_hi }, { a1, lo, deck_hi } }, bp.z, -bx, -by, 0, mat::concrete);
				quad(zn, { { a0, hi, deck_lo }, { a1, hi, deck_lo }, { a0, hi, deck_hi }, { a1, hi, deck_hi } }, bp.z, bx, by, 0, mat::concrete);
				for (const double e : { lo + 0.05 * mpm, hi - 0.05 * mpm })
					block(zn, a0, a1, e - 0.03 * mpm, e + 0.03 * mpm, deck_hi + rail_h - 0.04f, deck_hi + rail_h, bp.z, mat::railing, mat::railing, true);
				// posts of the railings
				const int posts = std::max(2, int((hi - lo) / (1.6 * mpm)));
				for (int k = 0; k <= posts; ++k)
				{
					const double b = lo + (hi - lo) * k / posts;
					for (const double ra : { a0 + 0.05 * mpm, a1 - 0.05 * mpm })
						block(zn, ra - 0.035 * mpm, ra + 0.035 * mpm, b - 0.035 * mpm, b + 0.035 * mpm, deck_hi, deck_hi + rail_h, bp.z, mat::railing, mat::railing, false);
				}
				// a column at either end, down into the land
				for (const double e : { lo + 0.5 * mpm, hi - 0.5 * mpm })
				{
					const double c0 = e - 0.3 * mpm, c1 = e + 0.3 * mpm, q0 = bp.a - 0.3 * mpm, q1 = bp.a + 0.3 * mpm;
					const float ax = float(zn.ax), ay = float(zn.ay);
					quad(zn, { { q0, c0, 0 }, { q0, c1, 0 }, { q0, c0, deck_lo }, { q0, c1, deck_lo } }, bp.z, -ax, -ay, 0, mat::concrete, true);
					quad(zn, { { q1, c0, 0 }, { q1, c1, 0 }, { q1, c0, deck_lo }, { q1, c1, deck_lo } }, bp.z, ax, ay, 0, mat::concrete, true);
					quad(zn, { { q0, c0, 0 }, { q1, c0, 0 }, { q0, c0, deck_lo }, { q1, c0, deck_lo } }, bp.z, -bx, -by, 0, mat::concrete, true);
					quad(zn, { { q0, c1, 0 }, { q1, c1, 0 }, { q0, c1, deck_lo }, { q1, c1, deck_lo } }, bp.z, bx, by, 0, mat::concrete, true);
				}
				// on each platform: a column under the deck, and the stair
				for (const BridgeFace &f : bp.faces)
				{
					const double width = f.b_hi - f.b_lo;
					const float up = deck_hi + (bp.z - f.z) / vu_m; // the deck, as seen from this platform's track
					const double bc = (f.b_lo + f.b_hi) * 0.5;
					{
						const double ca = bp.a - double(f.dir) * (w - 0.35 * mpm);
						block(zn, ca - 0.22 * mpm, ca + 0.22 * mpm, bc - 0.22 * mpm, bc + 0.22 * mpm, 0.52f, up - (deck_hi - deck_lo), f.z, mat::concrete, mat::concrete, false);
					}
					if (width < 2.6 * mpm)
						continue;
					const double half = std::min(1.0 * mpm, (width - 0.8 * mpm) * 0.5), s0 = bc - half, s1 = bc + half;
					const float bottom = 0.52f;
					const int steps = std::max(4, int(std::lround((up - bottom) * vu_m / 0.18f)));
					const double tread = 0.29 * mpm, start = bp.a + double(f.dir) * w;
					const float ax = float(zn.ax) * f.dir, ay = float(zn.ay) * f.dir; // down the stair
					for (int k = 0; k < steps; ++k)
					{
						const double q0 = start + double(f.dir) * tread * k, q1 = start + double(f.dir) * tread * (k + 1);
						const double lo_a = std::min(q0, q1), hi_a = std::max(q0, q1);
						const float hk = up - (up - bottom) * float(k + 1) / float(steps), hp = up - (up - bottom) * float(k) / float(steps);
						if (k + 1 < steps)
							quad(zn, { { lo_a, s0, hk }, { hi_a, s0, hk }, { lo_a, s1, hk }, { hi_a, s1, hk } }, f.z, 0, 0, 1, mat::platform);
						quad(zn, { { q0, s0, hk }, { q0, s1, hk }, { q0, s0, hp }, { q0, s1, hp } }, f.z, ax, ay, 0, mat::concrete);
						quad(zn, { { lo_a, s0, bottom }, { hi_a, s0, bottom }, { lo_a, s0, hp }, { hi_a, s0, hp } }, f.z, -bx, -by, 0, mat::concrete);
						quad(zn, { { lo_a, s1, bottom }, { hi_a, s1, bottom }, { lo_a, s1, hp }, { hi_a, s1, hp } }, f.z, bx, by, 0, mat::concrete);
					}
					// its railings: a hand rail down either side, on posts
					const double end = start + double(f.dir) * tread * steps;
					for (const double rb : { s0 + 0.04 * mpm, s1 - 0.04 * mpm })
					{
						for (const float side : { -1.f, 1.f })
						{
							const double bq = rb + double(side) * 0.025 * mpm;
							quad(zn, { { start, bq, up + rail_h - 0.05f }, { end, bq, bottom + rail_h - 0.05f }, { start, bq, up + rail_h }, { end, bq, bottom + rail_h } }, f.z, bx * side, by * side, 0, mat::railing);
						}
						for (int k = 0; k <= steps; k += 4)
						{
							const double pa = start + double(f.dir) * tread * (k + 0.5);
							const float ph = up - (up - bottom) * float(std::min(k + 1, steps)) / float(steps);
							block(zn, pa - 0.03 * mpm, pa + 0.03 * mpm, rb - 0.03 * mpm, rb + 0.03 * mpm, ph, ph + rail_h, f.z, mat::railing, mat::railing, false);
						}
					}
				}
			}
		}

		if (o.signals)
			for (const TrackSignal &s : signals)
			{
				if (s.edge < 0 || s.x < o.x0 || s.x > o.x1 || s.y < o.y0 || s.y > o.y1 || !o.within(s.x, s.y, o.d_signals))
					continue;
				const TrackEdge &e = edges[size_t(s.edge)];
				if (e.kind != 0 && !(e.kind == 2 && o.decks && o.within(s.x, s.y, o.d_decks)))
					continue;
				float dx = s.dx, dy = s.dy;
				const float dl = std::sqrt(dx * dx + dy * dy);
				if (dl < 0.5f)
					continue;
				dx /= dl; dy /= dl;
				const float rx = dy, ry = -dx; // to the right of the direction of travel
				const float cx = float(s.x - m.ox), cy = float(s.y - m.oy);
				const float off = offset[size_t(e.a)] + (offset[size_t(e.b)] - offset[size_t(e.a)]) * s.t;
				const float side = 1.28f, mast = s.kind == 0 ? 2.1f : 0.75f, hw = 0.11f, hh = s.kind == 0 ? 0.50f : 0.34f;
				// a signal on planned track is a blueprint too, as the track is: into the planned
				// triangles, its vertices' kinds marked (it was drawn solid on the see-through track)
				const uint8_t plan = planned(e);
				const size_t v_first = m.verts.size();
				if (plan)
					std::swap(m.idx, plan_idx);
				// the mast, then the head; the face with the lamps looks back along the track at the driver
				box(cx, cy, off, 0, dx, dy, rx, ry, -0.025f, 0.025f, side - 0.025f, side + 0.025f, e.kind == 0 ? -0.06f : kDeckLift, mast - hh, mat::steel, false, false);
				box(cx, cy, off, 0, dx, dy, rx, ry, -0.05f, 0.05f, side - hw, side + hw, mast - hh, mast, mat::signal_head, false, true);
				const uint32_t v = uint32_t(m.verts.size());
				const float qa = -0.052f;
				const float lit = float(s.kind);
				m.verts.push_back({ cx, cy, rx * (side - hw) + dx * qa, ry * (side - hw) + dy * qa, off, mast - hh, -dx, -dy, 0, float(mat::signal_face) + lit * 0.01f, -1, 0 });
				m.verts.push_back({ cx, cy, rx * (side + hw) + dx * qa, ry * (side + hw) + dy * qa, off, mast - hh, -dx, -dy, 0, float(mat::signal_face) + lit * 0.01f, 1, 0 });
				m.verts.push_back({ cx, cy, rx * (side - hw) + dx * qa, ry * (side - hw) + dy * qa, off, mast, -dx, -dy, 0, float(mat::signal_face) + lit * 0.01f, -1, 1 });
				m.verts.push_back({ cx, cy, rx * (side + hw) + dx * qa, ry * (side + hw) + dy * qa, off, mast, -dx, -dy, 0, float(mat::signal_face) + lit * 0.01f, 1, 1 });
				m.idx.insert(m.idx.end(), { v, v + 1, v + 2, v + 2, v + 1, v + 3 });
				if (plan)
				{
					std::swap(m.idx, plan_idx);
					for (size_t q = v_first; q < m.verts.size(); ++q)
						m.verts[q].kind += 1000.0f * float(plan);
				}
				++m.signals;
			}

		if(o.continuous_platforms) continuous::commit(continuous_claims,o,m);
		m.idx_solid = uint32_t(m.idx.size());
		m.idx.insert(m.idx.end(), plan_idx.begin(), plan_idx.end());
		m.idx_planned = uint32_t(m.idx.size());
		const uint32_t base = uint32_t(m.verts.size());
		m.verts.insert(m.verts.end(), ghost_v.begin(), ghost_v.end());
		for (uint32_t i : ghost_i)
			m.idx.push_back(base + i);
		if(!m.continuous_claims.empty()) {
			std::vector<uint32_t> remap(m.verts.size(),UINT32_MAX);
			size_t count=0;
			for(auto i:m.idx) remap[i]=0;
			for(size_t i=0;i<m.verts.size();++i) if(remap[i]!=UINT32_MAX) {
				remap[i]=uint32_t(count);m.verts[count++]=m.verts[i];
			}
			for(auto& i:m.idx) i=remap[i];
			m.verts.resize(count);
		}
	}

	// Every track above ground in the rectangle as a plain ribbon, for the land beyond the
	// game's image. `step`: a track is bent to the terrain at least this often.
	void build_far(const Dem &dem, double exaggeration, double x0, double y0, double x1, double y1, double step, FarMesh &m) const
	{
		m.verts.clear(); m.idx.clear();
		m.ox = (x0 + x1) * 0.5; m.oy = (y0 + y1) * 0.5;
		m.x0 = x0; m.y0 = y0; m.x1 = x1; m.y1 = y1;
		m.profile_stamp = stamp;
		m.valid = true;
		std::vector<PathPoint> pts;
		for (const TrackEdge &e : edges)
		{
			const TrackNode &A = nodes[size_t(e.a)], &B = nodes[size_t(e.b)];
			const double slack = 0.3 * double(e.length);
			if (std::max(A.x, B.x) + slack < x0 || std::min(A.x, B.x) - slack > x1 || std::max(A.y, B.y) + slack < y0 || std::min(A.y, B.y) - slack > y1 || e.length < 0.01f || e.kind == 1)
				continue;
			edge_path(e, 4.0, step, pts);
			const float kind = e.kind == 2 ? 2.f : 0.f;
			const float oa = e.kind == 3 ? 0.f : offset[size_t(e.a)], ob = e.kind == 3 ? 0.f : offset[size_t(e.b)];
			// a viaduct is a deck, with its two sides hanging down from the top (kind 3: the bottom edge of a side)
			const bool deck = e.kind == 2;
			const uint32_t stride = deck ? 4 : 2;
			for (size_t s = 0; s < pts.size(); ++s)
			{
				const PathPoint &q = pts[s];
				const float z = float(double(dem.sample(q.x, q.y, 8)) * exaggeration);
				const float qx = float(-q.ty), qy = float(q.tx);
				const float off = oa + (ob - oa) * float(q.f), u = float(double(e.length) * q.f);
				const uint32_t v = uint32_t(m.verts.size());
				m.verts.push_back({ float(q.x - m.ox), float(q.y - m.oy), z, -qx, -qy, off, kind, u });
				m.verts.push_back({ float(q.x - m.ox), float(q.y - m.oy), z, qx, qy, off, kind, u });
				if (deck)
				{
					m.verts.push_back({ float(q.x - m.ox), float(q.y - m.oy), z, -qx, -qy, off, 3.f, u });
					m.verts.push_back({ float(q.x - m.ox), float(q.y - m.oy), z, qx, qy, off, 3.f, u });
				}
				if (s > 0)
				{
					const uint32_t w = v - stride;
					m.idx.insert(m.idx.end(), { w, w + 1, v, v, w + 1, v + 1 });
					if (deck)
						m.idx.insert(m.idx.end(), { w, w + 2, v, v, w + 2, v + 2, w + 1, v + 1, w + 3, w + 3, v + 1, v + 3 });
				}
			}
		}
	}
};

// A piece of track as a line of points with one level: what both sources of track are turned into.
struct PolySeg
{
	uint8_t level = 0;      // as TrackNode::level
	uint8_t plan = 0;       // as TrackNode::plan
	std::vector<double> xy; // x, y pairs, Web-Mercator metres
};

struct PlatformSpan { double ax, ay, bx, by; };

// The save's track in a rectangle, as segments. The game lays its track node by node: the
// piece that belongs to a node runs from the middle of one of its edges, round the node, to
// the middle of the other, and has the node's level all the way. So every edge is cut in two
// at its middle, and each half goes with its own end. `skip(i)`: leave out the pieces of node i
// (the game's own data has them).
template <class Skip> inline void segments_from_save(const TrackGraph &save, double x0, double y0, double x1, double y1, Skip skip, std::vector<PolySeg> &out)
{
	std::vector<uint8_t> seen(save.edges.size(), 0);
	std::vector<TrackGraph::PathPoint> pts;
	const int64_t cx0 = int64_t(std::floor(x0 / TrackGraph::kCell)), cx1 = int64_t(std::floor(x1 / TrackGraph::kCell));
	const int64_t cy0 = int64_t(std::floor(y0 / TrackGraph::kCell)), cy1 = int64_t(std::floor(y1 / TrackGraph::kCell));
	if (cx1 - cx0 > 4000 || cy1 - cy0 > 4000)
		return;
	for (int64_t cy = cy0; cy <= cy1; ++cy)
		for (int64_t cx = cx0; cx <= cx1; ++cx)
		{
			const auto it = save.grid.find(TrackGraph::cell_key(cx, cy));
			if (it == save.grid.end())
				continue;
			for (uint32_t k : it->second)
			{
				if (seen[k])
					continue;
				seen[k] = 1;
				const TrackEdge &e = save.edges[k];
				if (e.length < 0.01f || e.platform == 2)
					continue;
				const bool want_a = !skip(e.a), want_b = !skip(e.b);
				if (!want_a && !want_b)
					continue;
				save.edge_path(e, 2.5, 0.0, pts);
				if (pts.size() < 2)
					continue;
				const TrackNode &A = save.nodes[size_t(e.a)], &B = save.nodes[size_t(e.b)];
				const double mx = (A.x + B.x) * 0.5, my = (A.y + B.y) * 0.5;
				PolySeg first, second;
				first.level = A.level; second.level = B.level;
				first.plan = second.plan = save.planned(e);
				for (const TrackGraph::PathPoint &q : pts)
					if (q.f < 0.5 - 1e-6) { first.xy.push_back(q.x); first.xy.push_back(q.y); }
				first.xy.push_back(mx); first.xy.push_back(my);
				second.xy.push_back(mx); second.xy.push_back(my);
				for (const TrackGraph::PathPoint &q : pts)
					if (q.f > 0.5 + 1e-6) { second.xy.push_back(q.x); second.xy.push_back(q.y); }
				if (want_a && first.xy.size() >= 4) out.push_back(std::move(first));
				if (want_b && second.xy.size() >= 4) out.push_back(std::move(second));
			}
		}
}

// One graph from segments: `g` gets a node for every point, the segments are joined end to end
// where their ends coincide, and build() is run. Points further apart than `max_step` get
// points put between them, so that the heights can follow the ground. Where two segments of
// different kinds meet (ground and viaduct, viaduct and tunnel) the node they share is level 0:
// that is where the structure starts. The same segment given twice (two map tiles both have
// it) is taken once. `g.signals` are kept; platforms are added afterwards (add_platform).
// `tolerance`: points a segment can lose without its line moving by more than this are
// dropped (the game gives a curve some twenty points however gentle it is).
inline void build_region(std::vector<PolySeg> &segs, double max_step, double tolerance, TrackGraph &g)
{
	g.nodes.clear(); g.platforms.clear(); g.flags.clear(); g.attach.clear();
	// (and what a graph built before had of its own: its planned pieces, platforms, stations and the
	// game's node numbers, which are not this graph's)
	g.edge_plan.clear(); g.platform_runs.clear(); g.zones.clear(); g.game_index.clear();
	g.polyline = true;
	const auto cell = [](double x, double y) { return (uint64_t(uint32_t(int64_t(std::floor(x)))) << 32) | uint32_t(int64_t(std::floor(y))); };
	const auto cls = [](uint8_t level) { return level == 0 ? 0 : (is_tunnel(level) ? 1 : 2); };

	// tidy every segment, and drop the ones that are there twice
	std::unordered_map<uint64_t, std::vector<uint32_t>> by_middle;
	std::vector<uint8_t> keep(segs.size(), 0);
	std::vector<double> tidy, kept;
	std::vector<uint8_t> stay;
	std::vector<std::pair<uint32_t, uint32_t>> spans;
	for (size_t k = 0; k < segs.size(); ++k)
	{
		std::vector<double> &p = segs[k].xy;
		if (tolerance > 0 && p.size() > 4)
		{
			// keep the points that matter: the two ends, and of the rest those further than the
			// tolerance from the line through the kept points on either side
			const uint32_t n = uint32_t(p.size() / 2);
			stay.assign(n, 0);
			stay[0] = stay[n - 1] = 1;
			spans.clear();
			spans.push_back({ 0, n - 1 });
			while (!spans.empty())
			{
				const uint32_t a = spans.back().first, b = spans.back().second;
				spans.pop_back();
				const double ax = p[2 * a], ay = p[2 * a + 1], ex = p[2 * b] - ax, ey = p[2 * b + 1] - ay, l2 = ex * ex + ey * ey;
				double worst = tolerance;
				uint32_t at = 0;
				for (uint32_t i = a + 1; i < b; ++i)
				{
					double t = l2 > 0 ? ((p[2 * i] - ax) * ex + (p[2 * i + 1] - ay) * ey) / l2 : 0;
					t = t < 0 ? 0 : (t > 1 ? 1 : t);
					const double d = std::sqrt((ax + ex * t - p[2 * i]) * (ax + ex * t - p[2 * i]) + (ay + ey * t - p[2 * i + 1]) * (ay + ey * t - p[2 * i + 1]));
					if (d > worst) { worst = d; at = i; }
				}
				if (at != 0)
				{
					stay[at] = 1;
					spans.push_back({ a, at });
					spans.push_back({ at, b });
				}
			}
			kept.clear();
			for (uint32_t i = 0; i < n; ++i)
				if (stay[i]) { kept.push_back(p[2 * i]); kept.push_back(p[2 * i + 1]); }
			p = kept;
		}
		tidy.clear();
		for (size_t i = 0; i + 1 < p.size(); i += 2)
		{
			if (!std::isfinite(p[i]) || !std::isfinite(p[i + 1]))
				continue;
			if (tidy.size() >= 2)
			{
				const double dx = p[i] - tidy[tidy.size() - 2], dy = p[i + 1] - tidy[tidy.size() - 1], d = std::sqrt(dx * dx + dy * dy);
				if (d < 0.05)
					continue;
				// a long straight piece is cut up
				const int parts = max_step > 0 ? int(std::ceil(d / max_step)) : 1;
				const double fx = tidy[tidy.size() - 2], fy = tidy[tidy.size() - 1];
				for (int q = 1; q < parts && q < 400; ++q)
				{
					tidy.push_back(fx + dx * q / parts);
					tidy.push_back(fy + dy * q / parts);
				}
			}
			tidy.push_back(p[i]);
			tidy.push_back(p[i + 1]);
		}
		if (tidy.size() == 4)
		{
			// at least one point between the ends, to carry the segment's own level when both ends are shared
			const double ax = tidy[0], ay = tidy[1], bx = tidy[2], by = tidy[3];
			tidy = { ax, ay, (ax + bx) * 0.5, (ay + by) * 0.5, bx, by };
		}
		if (tidy.size() < 6)
			continue;
		p = tidy;
		const size_t n = p.size();
		const double mx = (p[0] + p[n - 2]) * 0.5, my = (p[1] + p[n - 1]) * 0.5;
		bool twice = false;
		for (int dy = -1; dy <= 1 && !twice; ++dy)
			for (int dx = -1; dx <= 1 && !twice; ++dx)
			{
				const auto it = by_middle.find(cell(mx + dx, my + dy));
				if (it == by_middle.end())
					continue;
				for (uint32_t o : it->second)
				{
					const std::vector<double> &q = segs[o].xy;
					const size_t m = q.size();
					if (segs[o].level != segs[k].level || segs[o].plan != segs[k].plan)
						continue;
					const auto close = [](double ax, double ay, double bx, double by) { return std::fabs(ax - bx) < 0.3 && std::fabs(ay - by) < 0.3; };
					if ((close(p[0], p[1], q[0], q[1]) && close(p[n - 2], p[n - 1], q[m - 2], q[m - 1])) ||
						(close(p[0], p[1], q[m - 2], q[m - 1]) && close(p[n - 2], p[n - 1], q[0], q[1])))
					{
						twice = true;
						break;
					}
				}
			}
		if (twice)
			continue;
		keep[k] = 1;
		by_middle[cell(mx, my)].push_back(uint32_t(k));
	}

	// which ends meet: each end joins the end of another segment that lies on it and carries
	// straight on (at a switch three ends lie together: the two most in line join)
	struct End { uint32_t seg; uint8_t which; double x, y, tx, ty; int32_t mate = -1; int32_t node = -1; };
	std::vector<End> ends;
	std::unordered_map<uint64_t, std::vector<uint32_t>> at;
	for (size_t k = 0; k < segs.size(); ++k)
	{
		if (!keep[k])
			continue;
		const std::vector<double> &p = segs[k].xy;
		const size_t n = p.size();
		for (int w = 0; w < 2; ++w)
		{
			End e;
			e.seg = uint32_t(k); e.which = uint8_t(w);
			e.x = w == 0 ? p[0] : p[n - 2]; e.y = w == 0 ? p[1] : p[n - 1];
			// pointing out of the segment
			double tx = w == 0 ? p[0] - p[2] : p[n - 2] - p[n - 4], ty = w == 0 ? p[1] - p[3] : p[n - 1] - p[n - 3];
			const double tl = std::sqrt(tx * tx + ty * ty);
			e.tx = tl > 0 ? tx / tl : 0; e.ty = tl > 0 ? ty / tl : 0;
			at[cell(e.x, e.y)].push_back(uint32_t(ends.size()));
			ends.push_back(e);
		}
	}
	const auto around = [&](const End &e, double reach, auto &&visit) {
		for (int dy = -1; dy <= 1; ++dy)
			for (int dx = -1; dx <= 1; ++dx)
			{
				const auto it = at.find(cell(e.x + dx, e.y + dy));
				if (it == at.end())
					continue;
				for (uint32_t o : it->second)
					if (ends[o].seg != e.seg && std::fabs(ends[o].x - e.x) < reach && std::fabs(ends[o].y - e.y) < reach)
						visit(o);
			}
	};
	for (size_t i = 0; i < ends.size(); ++i)
	{
		End &e = ends[i];
		if (e.mate >= 0)
			continue;
		int32_t best = -1;
		double best_dot = -0.3;
		around(e, 0.6, [&](uint32_t o) {
			if (ends[o].mate >= 0)
				return;
			const double dot = e.tx * ends[o].tx + e.ty * ends[o].ty;
			if (dot < best_dot) { best_dot = dot; best = int32_t(o); }
		});
		if (best >= 0)
		{
			e.mate = best;
			ends[size_t(best)].mate = int32_t(i);
		}
	}

	// the nodes
	size_t end_at = 0;
	for (size_t k = 0; k < segs.size(); ++k)
	{
		if (!keep[k])
			continue;
		const std::vector<double> &p = segs[k].xy;
		const size_t n = p.size() / 2;
		int32_t prev = -1;
		for (size_t i = 0; i < n; ++i)
		{
			int32_t id = -1;
			End *e = i == 0 ? &ends[end_at] : (i == n - 1 ? &ends[end_at + 1] : nullptr);
			if (e != nullptr && e->mate >= 0 && ends[size_t(e->mate)].node >= 0)
			{
				// the other segment made this node already: it is shared
				id = ends[size_t(e->mate)].node;
				TrackNode &shared = g.nodes[size_t(id)];
				const uint8_t other = segs[ends[size_t(e->mate)].seg].level, mine = segs[k].level;
				shared.level = cls(other) == cls(mine) ? std::min(other, mine) : uint8_t(0);
				shared.plan = std::min(shared.plan, segs[k].plan); // where planned track meets built track, the point is built
			}
			else
			{
				id = int32_t(g.nodes.size());
				TrackNode node;
				node.x = p[2 * i]; node.y = p[2 * i + 1];
				node.level = segs[k].level;
				node.plan = segs[k].plan;
				g.nodes.push_back(node);
			}
			if (e != nullptr)
				e->node = id;
			if (prev >= 0 && prev != id)
			{
				TrackNode &P = g.nodes[size_t(prev)], &Q = g.nodes[size_t(id)];
				if (P.a < 0) P.a = id; else if (P.b < 0) P.b = id;
				if (Q.a < 0) Q.a = prev; else if (Q.b < 0) Q.b = prev;
				// (only planned pieces need it: a built piece's nodes are built, and so its edges)
				if (segs[k].plan != 0)
				{
					const uint64_t lo = uint64_t(std::min(prev, id)), hi = uint64_t(std::max(prev, id));
					g.edge_plan[(lo << 32) | hi] = segs[k].plan;
				}
			}
			prev = id;
		}
		end_at += 2;
	}
	// an end that joined nothing but lies on another segment's end branches off there
	g.attach.assign(g.nodes.size(), -1);
	for (const End &e : ends)
	{
		if (e.mate >= 0 || e.node < 0)
			continue;
		around(e, 0.6, [&](uint32_t o) {
			if (ends[o].node >= 0 && ends[o].node != e.node)
				g.attach[size_t(e.node)] = ends[o].node;
		});
	}
	g.build();
	// The usual switch: the branch's last piece starts at a node that lies on the other track,
	// which runs straight through there with no end of its own. So an end that still joins
	// nothing is looked for on the other tracks' edges: where it lies on one (within a pace,
	// and heading its way) it branches off there, at the nearer end of that edge.
	for (const End &e : ends)
	{
		if (e.mate >= 0 || e.node < 0 || g.attach[size_t(e.node)] >= 0)
			continue;
		const int64_t cx = int64_t(std::floor(e.x / TrackGraph::kCell)), cy = int64_t(std::floor(e.y / TrackGraph::kCell));
		double best = 0.9 * 0.9;
		int32_t found = -1;
		for (int64_t dy = -1; dy <= 1; ++dy)
			for (int64_t dx = -1; dx <= 1; ++dx)
			{
				const auto it = g.grid.find(TrackGraph::cell_key(cx + dx, cy + dy));
				if (it == g.grid.end())
					continue;
				for (uint32_t k : it->second)
				{
					const TrackEdge &f = g.edges[k];
					if (f.a == e.node || f.b == e.node || f.length < 0.05f || f.platform == 2)
						continue;
					const TrackNode &A = g.nodes[size_t(f.a)], &B = g.nodes[size_t(f.b)];
					if (std::max(A.plan, B.plan) != g.nodes[size_t(e.node)].plan)
						continue;
					// not the end's own track a little further on
					if (g.run[size_t(f.a)] == g.run[size_t(e.node)] && std::fabs(g.chain[size_t(f.a)] - g.chain[size_t(e.node)]) < 60.0)
						continue;
					double t = 0;
					const double d2 = g.edge_distance2(f, e.x, e.y, t);
					const double ex = (B.x - A.x) / double(f.length), ey = (B.y - A.y) / double(f.length);
					if (d2 >= best || std::fabs(ex * e.tx + ey * e.ty) < 0.9)
						continue;
					best = d2;
					found = t < 0.5 ? f.a : f.b;
				}
			}
		if (found >= 0)
			g.attach[size_t(e.node)] = found;
	}
}

// How wide the game paints a track's line colour, in logical pixels, at a map scale.
// Measured on captured frames: 5.3 px at 0.051 px/m, 7.3 at 0.170, 8.0 at 0.233; drawn to
// scale once that is wider.
inline double painted_width_px(double scale)
{
	const double symbolic = 8.0 * std::pow(scale / 0.2326, 0.27), real = 4.2 * 1.43 * scale;
	return symbolic > real ? symbolic : real;
}
} // namespace n3d
