// Camera recovery for NIMBY Rails from the game's own vertex-shader constants.
// Pure C++, no Windows or graphics dependencies, so it can be tested offline against
// captured frames. Layout facts come from _research/frame_capture/README.md.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace n3d
{
constexpr double kEarthRadius = 6378137.0;
constexpr double kWorld = 2.0 * 3.14159265358979323846 * kEarthRadius; // Web-Mercator world width, metres
constexpr float kCell = 2.0f;                                          // mask cell size, logical px

struct Vec2d { double x, y; };

struct WorldData
{
	std::vector<Vec2d> stations; // Web-Mercator metres, y north-up
	std::vector<Vec2d> nodes;    // built track nodes, same space
};

// File layout: "N3D1", u32 station count, u32 node count, then (x, y) doubles.
inline bool load_world_data(FILE *f, WorldData &out)
{
	char magic[4];
	uint32_t ns = 0, nn = 0;
	if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "N3D1", 4) != 0)
		return false;
	if (fread(&ns, 4, 1, f) != 1 || fread(&nn, 4, 1, f) != 1 || ns > 10000000 || nn > 100000000)
		return false;
	out.stations.resize(ns);
	out.nodes.resize(nn);
	if (ns && fread(out.stations.data(), sizeof(Vec2d), ns, f) != ns)
		return false;
	if (nn && fread(out.nodes.data(), sizeof(Vec2d), nn, f) != nn)
		return false;
	return true;
}

enum class CbKind { other, world, ui };

// Interface passes upload a lone 4x4 orthographic matrix mapping pixels to clip space.
// f[0] is 2/width: the map-label pass uses the logical width, window UI the physical width.
inline bool is_ui_ortho(const float *f)
{
	return f[0] > 0 && f[5] < 0 && f[12] == -1.0f && f[13] == 1.0f && f[15] == 1.0f &&
		f[1] == 0 && f[2] == 0 && f[3] == 0 && f[4] == 0;
}

// Collects what one frame's constant-buffer uploads say about the map view.
struct FrameCollector
{
	static constexpr int kMaxTiles = 96;
	float W = 0, H = 0, s = 0;
	int world_updates = 0;
	int ntiles = 0;
	float tx[kMaxTiles], ty[kMaxTiles];

	void reset() { W = H = s = 0; world_updates = 0; ntiles = 0; }

	// `f` points at the start of an uploaded constant buffer of `size` bytes.
	CbKind feed(const float *f, uint64_t size)
	{
		if (size < 64)
			return CbKind::other;
		if (size == 64 && is_ui_ortho(f))
			return CbKind::ui;
		// World pass: (W, H, 1/W, 1/H) then a 2D affine [s 0; 0 s; tx ty] in logical pixels.
		if (!(f[0] >= 320 && f[0] <= 16384 && f[1] >= 200 && f[1] <= 16384))
			return CbKind::other;
		if (std::fabs(f[2] * f[0] - 1.0f) > 1e-3f || std::fabs(f[3] * f[1] - 1.0f) > 1e-3f)
			return CbKind::other;
		const float sc = f[4];
		if (!(sc > 0) || f[5] != 0 || f[6] != 0 || f[7] != 0 || f[8] != 0 || f[10] != 0 || f[11] != 0 ||
			std::fabs(f[9] - sc) > 1e-6f * sc || f[14] != 1.0f || f[15] != 0)
			return CbKind::other;
		W = f[0]; H = f[1]; s = sc;
		++world_updates;
		// Per-tile draws use the large constant block and carry the tile's bottom-left corner.
		if (size > 80 && (std::fabs(f[12] - W * 0.5f) > 1e-3f || std::fabs(f[13] - H * 0.5f) > 1e-3f))
		{
			bool seen = false;
			for (int i = 0; i < ntiles && !seen; ++i)
				seen = std::fabs(tx[i] - f[12]) < 0.01f && std::fabs(ty[i] - f[13]) < 0.01f;
			if (!seen && ntiles < kMaxTiles)
			{
				tx[ntiles] = f[12]; ty[ntiles] = f[13]; ++ntiles;
			}
		}
		return CbKind::world;
	}
};

struct Camera
{
	bool valid = false;  // scale and tile lattice known for this frame
	bool locked = false; // absolute centre known
	double W = 0, H = 0, s = 0;
	double T = 0;        // tile size in metres
	int z = -1;          // tile zoom level
	double offx = 0, offy = 0; // tile corner minus screen centre, metres
	double Xc = 0, Yc = 0;     // screen centre, Web-Mercator metres (y north-up)
	float rate = 0;      // last measured track hit rate
	int n = 0;           // track nodes on screen at that measurement
};

// Scale and tile lattice from one frame. The centre is then known modulo T.
inline bool derive_camera(const FrameCollector &fc, Camera &cam, double last_T = 0)
{
	cam.valid = false;
	if (fc.world_updates == 0 || fc.ntiles == 0 || !(fc.s > 0))
		return false;
	// Tile spacing: the smallest gap between distinct tile columns (or rows).
	double step = 0;
	for (int axis = 0; axis < 2 && step == 0; ++axis)
	{
		const float *v = axis == 0 ? fc.tx : fc.ty;
		double best = 0;
		for (int i = 0; i < fc.ntiles; ++i)
			for (int j = i + 1; j < fc.ntiles; ++j)
			{
				const double d = std::fabs(double(v[i]) - double(v[j]));
				if (d > 1.0 && (best == 0 || d < best))
					best = d;
			}
		step = best;
	}
	double T = 0;
	int z = -1;
	if (step > 0)
	{
		z = int(std::lround(std::log2(kWorld / (step / fc.s))));
		if (z < 0 || z > 24)
			return false;
		T = kWorld / double(1u << z);
		if (std::fabs(step / fc.s - T) > 0.01 * T)
			return false; // spacing is not a power-of-two tile size: not the lattice we know
	}
	else if (last_T > 0)
	{
		T = last_T; // a single tile fills the screen; keep the previous level
		z = int(std::lround(std::log2(kWorld / T)));
	}
	else
		return false;
	cam.W = fc.W; cam.H = fc.H; cam.s = fc.s; cam.T = T; cam.z = z;
	// Pixel y in the game's matrix is measured up from the bottom edge.
	cam.offx = (double(fc.tx[0]) - cam.W * 0.5) / cam.s;
	cam.offy = (double(fc.ty[0]) - cam.H * 0.5) / cam.s;
	cam.valid = true;
	return true;
}

inline double centre_x(const Camera &c, int64_t i) { return -kWorld * 0.5 + double(i) * c.T - c.offx; }
inline double centre_y(const Camera &c, int64_t j) { return kWorld * 0.5 - double(j + 1) * c.T - c.offy; }

// Keep the absolute lock across frames: pick the tile whose implied centre is nearest
// to where the centre was. Holds while the view moves less than half a tile per frame.
// Returns how far the centre moved, as a fraction of a tile (0.5 = the choice was a coin
// flip); callers should re-check against the image when this gets large.
inline double follow(Camera &cam, double prevXc, double prevYc)
{
	const int64_t i = std::llround((prevXc + cam.offx + kWorld * 0.5) / cam.T);
	const int64_t j = std::llround((kWorld * 0.5 - cam.offy - prevYc) / cam.T) - 1;
	cam.Xc = centre_x(cam, i);
	cam.Yc = centre_y(cam, j);
	cam.locked = true;
	const double dx = std::fabs(cam.Xc - prevXc) / cam.T, dy = std::fabs(cam.Yc - prevYc) / cam.T;
	return dx > dy ? dx : dy;
}

// Logical pixel position, y measured down from the top edge.
inline void project(const Camera &c, const Vec2d &p, double &px, double &py)
{
	px = c.W * 0.5 + c.s * (p.x - c.Xc);
	py = c.H * 0.5 - c.s * (p.y - c.Yc);
}

inline void mercator_to_lonlat(double x, double y, double &lon, double &lat)
{
	const double rad = 57.29577951308232;
	lon = x / kEarthRadius * rad;
	lat = (2.0 * std::atan(std::exp(y / kEarthRadius)) - 1.5707963267948966) * rad;
}

// At world-scale zoom the map repeats on screen and the whole network fits in a few pixels,
// so neither matching nor following means anything. Wider than a quarter of the globe: no lock.
inline bool view_too_wide(const Camera &c) { return c.W / c.s > kWorld * 0.25; }

// Mercator position under a logical pixel (y measured down from the top edge).
inline Vec2d unproject(const Camera &c, double px, double py)
{
	return { c.Xc + (px - c.W * 0.5) / c.s, c.Yc - (py - c.H * 0.5) / c.s };
}

// Where strongly coloured pixels (line colours drawn on tracks) are, on a coarse grid.
struct Mask
{
	int gw = 0, gh = 0;
	std::vector<uint8_t> m; // dilated by one cell
	mutable std::vector<uint32_t> stamp; // scratch for counting distinct cells
	mutable uint32_t generation = 0;
	float chance = 0;       // fraction of set cells
	bool at(double px, double py) const
	{
		const int cx = int(px / kCell), cy = int(py / kCell);
		return cx >= 0 && cy >= 0 && cx < gw && cy < gh && m[size_t(cy) * gw + cx] != 0;
	}
};

// The row of the image (physical pixels, `h` of them) a row of the mask's cells looks at.
inline int mask_row(int cy, int h, double H)
{
	const int y = int((cy + 0.5) * kCell * (double(h) / H));
	return y >= h ? h - 1 : y;
}
// The rows build_mask looks at, as `row(cy)` gives them (the image's row mask_row(cy) for each row of cells)
template <class Row> inline void build_mask_from(Row row, int w, double W, double H, Mask &out)
{
	out.gw = int(W / kCell);
	out.gh = int(H / kCell);
	std::vector<uint8_t> raw(size_t(out.gw) * out.gh, 0);
	const double kx = double(w) / W;
	for (int cy = 0; cy < out.gh; ++cy)
	{
		const uint8_t *row_px = row(cy);
		for (int cx = 0; cx < out.gw; ++cx)
		{
			int x = int((cx + 0.5) * kCell * kx);
			if (x >= w) x = w - 1;
			const uint8_t *p = row_px + size_t(x) * 4;
			const int mx = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
			const int mn = p[0] < p[1] ? (p[0] < p[2] ? p[0] : p[2]) : (p[1] < p[2] ? p[1] : p[2]);
			raw[size_t(cy) * out.gw + cx] = (mx > 120 && (mx - mn) * 100 > 55 * mx) ? 1 : 0;
		}
	}
	out.m.assign(raw.size(), 0);
	size_t set = 0;
	for (int cy = 0; cy < out.gh; ++cy)
		for (int cx = 0; cx < out.gw; ++cx)
		{
			uint8_t v = 0;
			for (int dy = -1; dy <= 1 && !v; ++dy)
				for (int dx = -1; dx <= 1 && !v; ++dx)
				{
					const int x = cx + dx, y = cy + dy;
					if (x >= 0 && y >= 0 && x < out.gw && y < out.gh)
						v = raw[size_t(y) * out.gw + x];
				}
			out.m[size_t(cy) * out.gw + cx] = v;
			set += v;
		}
	out.chance = raw.empty() ? 0.f : float(set) / float(raw.size());
}
// `pixels` is the world-only image, 4 bytes per pixel (channel order does not matter),
// `w` x `h` physical pixels for a view that is W x H logical pixels.
inline void build_mask(const uint8_t *pixels, int w, int h, int row_pitch, double W, double H, Mask &out)
{
	build_mask_from([&](int cy) { return pixels + size_t(mask_row(cy, h, H)) * row_pitch; }, w, W, H, out);
}
// The same from only the rows it looks at: row `cy` of `rows` is the image's row mask_row(cy)
inline void build_mask_rows(const uint8_t *rows, int w, int row_pitch, double W, double H, Mask &out)
{
	build_mask_from([&](int cy) { return rows + size_t(cy) * row_pitch; }, w, W, H, out);
}

inline float excess_of(int hit, int n, float chance)
{
	return float(hit) - chance * n - 3.0f * std::sqrt(chance * n);
}

// How well does a lock agree with the image? `cells` counts the distinct grid cells the
// on-screen nodes fall in: a handful of cells cannot confirm or refute anything.
struct Measure
{
	int n = 0, hit = 0, cells = 0;
	float rate() const { return n ? float(hit) / float(n) : 0.f; }
	bool usable() const { return n >= 15 && cells >= 8; }
	// A lock that is off by a tile scores about chance: `chance` is the share of the image
	// that is coloured, a fraction of a percent in open country and up to a tenth in a city.
	// A right lock where most tracks carry no line colour can score as low as 0.15, far above
	// chance out there. So a low rate only counts against the lock when it is not clearly
	// above what landing anywhere would give.
	bool confirms() const { return usable() && rate() >= 0.5f; }
	bool refutes(float chance) const
	{
		if (!usable() || rate() >= 0.25f)
			return false;
		return rate() < 0.08f || rate() < 3.0f * chance || excess_of(hit, n, chance) < 2.0f;
	}
};

inline Measure measure(const Camera &cam, const Mask &mask, const std::vector<Vec2d> &nodes)
{
	Measure r;
	if (mask.stamp.size() != size_t(mask.gw) * mask.gh)
		mask.stamp.assign(size_t(mask.gw) * mask.gh, 0);
	const uint32_t gen = ++mask.generation;
	for (const Vec2d &p : nodes)
	{
		double px, py;
		project(cam, p, px, py);
		if (px < 0 || py < 0 || px >= cam.W || py >= cam.H)
			continue;
		++r.n;
		r.hit += mask.at(px, py) ? 1 : 0;
		const int cx = int(px / kCell), cy = int(py / kCell);
		if (cx < mask.gw && cy < mask.gh)
		{
			uint32_t &st = mask.stamp[size_t(cy) * mask.gw + cx];
			if (st != gen)
			{
				st = gen;
				++r.cells;
			}
		}
	}
	return r;
}

struct MatchResult
{
	bool ok = false;
	double Xc = 0, Yc = 0;
	float rate = 0, excess = 0, second = 0;
	int n = 0, candidates = 0;
};

// Resolve the whole-tile ambiguity: among all centres consistent with the tile lattice,
// find the one where the save's track nodes land on coloured track pixels.
inline MatchResult match(const Camera &cam, const Mask &mask, const std::vector<Vec2d> &nodes)
{
	struct Acc { int n = 0, hit = 0; };
	// (kept from call to call: its table of buckets is made once, not for every search)
	static thread_local std::unordered_map<uint64_t, Acc> acc;
	acc.clear();
	acc.reserve(1 << 16);
	const double halfx = cam.W / (2.0 * cam.s * cam.T), halfy = cam.H / (2.0 * cam.s * cam.T);
	for (const Vec2d &p : nodes)
	{
		const double a = (p.x + cam.offx + kWorld * 0.5) / cam.T;
		const double b = (kWorld * 0.5 - cam.offy - p.y) / cam.T;
		const int64_t i0 = int64_t(std::ceil(a - halfx)), i1 = int64_t(std::floor(a + halfx));
		const int64_t j0 = int64_t(std::ceil(b - halfy)) - 1, j1 = int64_t(std::floor(b + halfy)) - 1;
		for (int64_t i = i0; i <= i1; ++i)
		{
			const double px = cam.W * 0.5 + cam.s * (p.x - centre_x(cam, i));
			if (px < 0 || px >= cam.W)
				continue;
			for (int64_t j = j0; j <= j1; ++j)
			{
				const double py = cam.H * 0.5 - cam.s * (p.y - centre_y(cam, j));
				if (py < 0 || py >= cam.H)
					continue;
				Acc &e = acc[(uint64_t(uint32_t(i)) << 32) | uint32_t(j)];
				++e.n;
				e.hit += mask.at(px, py) ? 1 : 0;
			}
		}
	}
	MatchResult r;
	r.candidates = int(acc.size());
	uint64_t best_key = 0;
	bool have = false;
	float best = -1e30f, second = -1e30f;
	int best_n = 0, best_hit = 0;
	for (const auto &kv : acc)
	{
		if (kv.second.n < 15)
			continue;
		const float ex = excess_of(kv.second.hit, kv.second.n, mask.chance);
		if (ex > best)
		{
			second = best; best = ex; best_key = kv.first; best_n = kv.second.n; best_hit = kv.second.hit; have = true;
		}
		else if (ex > second)
			second = ex;
	}
	if (!have)
		return r;
	r.n = best_n;
	r.rate = float(best_hit) / float(best_n);
	r.excess = best;
	r.second = second > -1e29f ? second : 0;
	r.Xc = centre_x(cam, int64_t(int32_t(uint32_t(best_key >> 32))));
	r.Yc = centre_y(cam, int64_t(int32_t(uint32_t(best_key))));
	const float runner_up = r.second > 0 ? r.second : 0;
	r.ok = best > 0 && ((r.rate >= 0.5f && best >= 2.0f * runner_up) ||
		(r.rate >= 0.25f && r.n >= 40 && best >= 4.0f * runner_up));
	if (r.ok)
	{
		// the winner must be spread over the screen, not a clump landing on one coloured blob
		Camera probe = cam;
		probe.Xc = r.Xc; probe.Yc = r.Yc;
		r.ok = measure(probe, mask, nodes).usable();
	}
	return r;
}
} // namespace n3d
