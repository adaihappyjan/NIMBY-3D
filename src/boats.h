// Boats on the map's water. Pure C++ so it can be tested offline; the input is a decoded vector
// tile (tiles.h), the zoom-14 tiles the buildings come from.
//
// Where the map has a lake, a river, a bay or a basin, a grid over the tile picks spots on the
// water: out on open water a boat cruising a course of its own (two straight runs joined by
// turns, kept clear of every shore, so it never runs aground), near a shore boats lying at their
// moorings. Like the cars, where a cruising boat is at any moment comes from the clock alone.
// Kinds: a motorboat, a sailing yacht, a ferry (or tour boat), a barge.
//
// Coordinates are the tile's own (y down), in quarter units, like the buildings.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "polytri.h"
#include "tiles.h"

namespace n3d
{
struct BoatSpot
{
	float x, y;          // the middle of its course (or where it lies), quarter units
	float dx, dy;        // the way the course runs (unit)
	float half;          // half the length of the course's straight runs, metres (0: at its mooring)
	float r;             // the radius of its turns, metres
	float speed;         // metres a second
	float phase;         // where on its course it is at time 0, metres
	uint8_t kind;        // 0 motorboat, 1 sailing yacht, 2 ferry, 3 barge
	uint8_t colour;
	uint16_t pad;
};
namespace boatkind { enum : uint8_t { motor = 0, sail = 1, ferry = 2, barge = 3 }; }
inline float boat_length(uint8_t kind) { static const float L[4] = { 7.0f, 10.0f, 30.0f, 60.0f }; return L[kind & 3]; }

// Where a boat is at time `t` (seconds): its place (quarter units) and heading (unit).
inline void boat_at(const BoatSpot &b, double t, double metres_per_quarter, float &x, float &y, float &hx, float &hy)
{
	x = b.x; y = b.y; hx = b.dx; hy = b.dy;
	if (b.half <= 0.f || b.speed <= 0.f)
		return;
	const double P = 4.0 * b.half + 2.0 * 3.14159265358979 * b.r; // round the course
	double s = std::fmod(t * b.speed + b.phase, P);
	if (s < 0) s += P;
	// across the course: the left of (dx, dy) with y down is (dy, -dx)
	const double lx = b.dy, ly = -b.dx;
	double ax, ay, hdx, hdy; // metres from the middle, along and across; heading in those axes
	const double run = 2.0 * b.half, turn = 3.14159265358979 * b.r;
	if (s < run) { ax = -b.half + s; ay = -b.r; hdx = 1; hdy = 0; }
	else if (s < run + turn)
	{
		const double a = (s - run) / b.r; // round the far end
		ax = b.half + b.r * std::sin(a); ay = -b.r * std::cos(a); hdx = std::cos(a); hdy = std::sin(a);
	}
	else if (s < 2.0 * run + turn) { ax = b.half - (s - run - turn); ay = b.r; hdx = -1; hdy = 0; }
	else
	{
		const double a = (s - 2.0 * run - turn) / b.r; // round the near end
		ax = -b.half - b.r * std::sin(a); ay = b.r * std::cos(a); hdx = -std::cos(a); hdy = -std::sin(a);
	}
	const double q = 1.0 / metres_per_quarter;
	x = float(b.x + (b.dx * ax + lx * ay) * q);
	y = float(b.y + (b.dy * ax + ly * ay) * q);
	hx = float(b.dx * hdx + lx * hdy);
	hy = float(b.dy * hdx + ly * hdy);
}

namespace bdetail
{
inline uint32_t mix(uint32_t h)
{
	h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
	return h;
}
struct Seg { float x0, y0, x1, y1; bool shore; };
} // namespace bdetail

// `metres_per_unit`: real metres per tile unit (4096 to the tile); `tx`, `ty`: the tile, so the
// boats of a place are the same whatever loads them.
inline void build_tile_boats(const std::vector<VtLayer> &layers, double metres_per_unit, uint32_t tx, uint32_t ty, std::vector<BoatSpot> &out)
{
	out.clear();
	const double mpq = metres_per_unit / 4.0, qpm = 1.0 / mpq;
	// every ring of the water that boats may use, as segments (quarter units); the edges made by
	// cutting the water at the tile's border are not shores
	std::vector<bdetail::Seg> segs;
	for (const VtLayer &L : layers)
	{
		if (L.name != "water")
			continue;
		const double to = 4.0 * 4096.0 / double(L.extent ? L.extent : 4096);
		const int32_t ext = int32_t(L.extent ? L.extent : 4096);
		for (size_t f = 0; f < L.features.size(); ++f)
		{
			const VtFeature &F = L.features[f];
			if (F.type != 2 && F.type != 5)
				continue;
			const char *cls = L.text(f, "class");
			if (!std::strcmp(cls, "swimming_pool") || !std::strcmp(cls, "pond") || L.number(f, "intermittent", 0) > 0.5)
				continue;
			for (size_t r = 0; r < F.part.size(); ++r)
			{
				const size_t a = F.part[r], b = r + 1 < F.part.size() ? F.part[r + 1] : F.xy.size() / 2;
				for (size_t k = a; k < b; ++k)
				{
					const size_t k1 = k + 1 < b ? k + 1 : a;
					const int32_t x0 = F.xy[k * 2], y0 = F.xy[k * 2 + 1], x1 = F.xy[k1 * 2], y1 = F.xy[k1 * 2 + 1];
					const bool cut = (x0 == x1 && (x0 <= 0 || x0 >= ext)) || (y0 == y1 && (y0 <= 0 || y0 >= ext));
					segs.push_back({ float(x0 * to), float(y0 * to), float(x1 * to), float(y1 * to), !cut });
				}
			}
		}
	}
	if (segs.empty())
		return;
	// Both questions below are asked many thousands of times a tile, and a coast has thousands of
	// segments: they are sorted once into rows (for the water) and cells (for the shores), and each
	// question looks at a few of them. The answers are the same as from every segment in turn.
	// The rows: each segment in every row of 128 quarter units its heights span.
	float ylo = 1e30f, yhi = -1e30f;
	for (const bdetail::Seg &s : segs)
	{
		ylo = std::min(ylo, std::min(s.y0, s.y1));
		yhi = std::max(yhi, std::max(s.y0, s.y1));
	}
	const float row_h = 128.f;
	const int rows = std::clamp(int(std::floor((yhi - ylo) / row_h)) + 1, 1, 4096);
	const auto row_of = [&](float y) { return std::clamp(int(std::floor((y - ylo) / row_h)), 0, rows - 1); };
	std::vector<std::vector<uint32_t>> by_row(static_cast<size_t>(rows));
	for (uint32_t i = 0; i < uint32_t(segs.size()); ++i)
	{
		const bdetail::Seg &s = segs[i];
		for (int r = row_of(std::min(s.y0, s.y1)); r <= row_of(std::max(s.y0, s.y1)); ++r)
			by_row[size_t(r)].push_back(i);
	}
	// The shores: each in every cell (square, `shore_cell` quarter units) it passes through.
	double sx0 = 1e30, sy0 = 1e30, sx1 = -1e30, sy1 = -1e30;
	for (const bdetail::Seg &s : segs)
		if (s.shore)
		{
			sx0 = std::min(sx0, double(std::min(s.x0, s.x1))); sx1 = std::max(sx1, double(std::max(s.x0, s.x1)));
			sy0 = std::min(sy0, double(std::min(s.y0, s.y1))); sy1 = std::max(sy1, double(std::max(s.y0, s.y1)));
		}
	const bool any_shore = sx1 >= sx0;
	const double shore_cell = any_shore ? std::max(256.0, std::max(sx1 - sx0, sy1 - sy0) / 256.0) : 256.0;
	const int64_t ncx = any_shore ? int64_t(std::floor((sx1 - sx0) / shore_cell)) + 1 : 0, ncy = any_shore ? int64_t(std::floor((sy1 - sy0) / shore_cell)) + 1 : 0;
	std::vector<std::vector<uint32_t>> by_cell(size_t(ncx * ncy));
	for (uint32_t i = 0; i < uint32_t(segs.size()); ++i)
	{
		const bdetail::Seg &s = segs[i];
		if (!s.shore)
			continue;
		cells_on_segment(double(s.x0) - sx0, double(s.y0) - sy0, double(s.x1) - sx0, double(s.y1) - sy0, shore_cell, [&](int64_t cx, int64_t cy) {
			if (cx >= 0 && cy >= 0 && cx < ncx && cy < ncy)
				by_cell[size_t(cy * ncx + cx)].push_back(i);
		});
	}
	// on the water (even-odd over every ring: the segments of the point's row are all that can cross its line)
	const auto wet = [&](float px, float py) {
		bool in = false;
		if (!(py >= ylo && py <= yhi))
			return in; // (no segment spans this height)
		for (const uint32_t i : by_row[size_t(row_of(py))])
		{
			const bdetail::Seg &s = segs[i];
			if ((s.y0 > py) != (s.y1 > py) && px < s.x0 + (py - s.y0) * (s.x1 - s.x0) / (s.y1 - s.y0))
				in = !in;
		}
		return in;
	};
	// How far from the nearest shore (metres), and which way it runs (`ex`, `ey`): the cells looked
	// through ring by ring outwards from the point's own, until no shore in a further ring could be
	// nearer than the nearest found (or, with `upto`, metres, further than that: the answer is then
	// only known to be more than it). Of shores as near, the first listed, as before.
	const auto shore_dist = [&](float px, float py, float *ex = nullptr, float *ey = nullptr, float upto = 1e30f) {
		float best = 1e30f;
		uint32_t best_i = UINT32_MAX;
		if (any_shore)
		{
			const double fx = std::clamp((double(px) - sx0) / shore_cell, -1e6, 1e6), fy = std::clamp((double(py) - sy0) / shore_cell, -1e6, 1e6);
			const int64_t pcx = int64_t(std::floor(fx)), pcy = int64_t(std::floor(fy));
			const double reach = double(upto) * qpm + 1.0;
			const int64_t all = std::max({ pcx, ncx - 1 - pcx, pcy, ncy - 1 - pcy, int64_t(0) }); // a ring this far takes in the whole grid
			const auto visit = [&](int64_t cx, int64_t cy) {
				if (cx < 0 || cy < 0 || cx >= ncx || cy >= ncy)
					return;
				for (const uint32_t i : by_cell[size_t(cy * ncx + cx)])
				{
					const bdetail::Seg &s = segs[i];
					const float dx = s.x1 - s.x0, dy = s.y1 - s.y0, l2 = dx * dx + dy * dy;
					const float t = l2 > 1e-9f ? std::clamp(((px - s.x0) * dx + (py - s.y0) * dy) / l2, 0.f, 1.f) : 0.f;
					const float d = std::hypot(px - (s.x0 + dx * t), py - (s.y0 + dy * t));
					if (d < best || (d == best && i < best_i))
					{
						best = d;
						best_i = i;
					}
				}
			};
			for (int64_t r = 0; r <= all; ++r)
			{
				// every cell of ring r is at least (r - 1) cells from the point (with half a unit for rounding)
				if (r >= 1 && double(r - 1) * shore_cell > std::min(double(best), reach) + 0.5)
					break;
				if (r == 0)
				{
					visit(pcx, pcy);
					continue;
				}
				for (int64_t cx = std::max(pcx - r, int64_t(0)); cx <= std::min(pcx + r, ncx - 1); ++cx)
				{
					visit(cx, pcy - r);
					visit(cx, pcy + r);
				}
				for (int64_t cy = std::max(pcy - r + 1, int64_t(0)); cy <= std::min(pcy + r - 1, ncy - 1); ++cy)
				{
					visit(pcx - r, cy);
					visit(pcx + r, cy);
				}
			}
		}
		if (ex && best_i != UINT32_MAX)
		{
			const bdetail::Seg &s = segs[best_i];
			const float dx = s.x1 - s.x0, dy = s.y1 - s.y0, l2 = dx * dx + dy * dy;
			const float l = std::sqrt(std::max(l2, 1e-9f));
			*ex = dx / l;
			*ey = dy / l;
		}
		return best * float(mpq);
	};
	// is a straight run from (px, py) along (dx, dy) for `len` metres on water, `clear` metres from any shore?
	const auto clear_run = [&](float px, float py, float dx, float dy, float len, float clear) {
		for (float m = 0; m <= len; m += 12.f)
		{
			const float x = px + dx * m * float(qpm), y = py + dy * m * float(qpm);
			if (!wet(x, y) || shore_dist(x, y, nullptr, nullptr, clear) < clear)
				return false;
		}
		return true;
	};
	const uint32_t tile_seed = bdetail::mix(tx * 73856093u ^ ty * 19349663u);
	// Out on the water: a spot in a cell of about 250 m now and then, most often a few hundred
	// metres off a shore and seldom far out (open sea is mostly empty).
	const float cell_q = float(250.0 * qpm);
	const int cells = std::max(1, int(16384.f / cell_q));
	for (int cy = 0; cy < cells; ++cy)
		for (int cx = 0; cx < cells; ++cx)
		{
			if (out.size() >= 60)
				break;
			const uint32_t h = bdetail::mix(tile_seed ^ uint32_t(cx * 2654435761u) ^ uint32_t(cy * 40503u + 17u));
			const float px = (cx + 0.15f + 0.7f * ((h >> 8) & 255u) / 255.f) * 16384.f / cells;
			const float py = (cy + 0.15f + 0.7f * ((h >> 16) & 255u) / 255.f) * 16384.f / cells;
			if (!wet(px, py))
				continue;
			const float d = shore_dist(px, py);
			if (d < 45.f)
				continue;
			const float chance = 0.28f * std::exp(-(d - 60.f) / 350.f) + 0.02f;
			if (float(h & 1023u) / 1023.f >= chance)
				continue;
			BoatSpot b{};
			const uint32_t h2 = bdetail::mix(h ^ 0x9e3779b9u);
			const uint32_t pick = h2 & 255u;
			b.kind = pick < 110 ? boatkind::motor : (pick < 200 ? boatkind::sail : (pick < 236 ? boatkind::ferry : boatkind::barge));
			if (b.kind == boatkind::barge && d < 120.f) b.kind = boatkind::ferry;
			if (b.kind == boatkind::ferry && d < 80.f) b.kind = boatkind::motor;
			b.colour = uint8_t((h2 >> 8) & 255u);
			const float ang = float(((h2 >> 16) & 1023u) / 1023.0 * 6.283185307);
			b.dx = std::cos(ang); b.dy = std::sin(ang);
			b.speed = b.kind == boatkind::motor ? 7.0f : (b.kind == boatkind::sail ? 3.5f : (b.kind == boatkind::ferry ? 5.0f : 3.0f));
			b.r = b.kind >= boatkind::ferry ? 70.f : 30.f;
			const float clear = b.kind >= boatkind::ferry ? 35.f : 15.f;
			// the longest course that keeps clear of the shores, up to 450 m each way
			const float lx = b.dy, ly = -b.dx;
			float half = 0;
			for (float try_half : { 450.f, 300.f, 200.f, 120.f, 60.f })
			{
				bool ok = true;
				for (float side : { -1.f, 1.f })
				{
					const float sx = px + lx * side * b.r * float(qpm) - b.dx * try_half * float(qpm), sy = py + ly * side * b.r * float(qpm) - b.dy * try_half * float(qpm);
					if (!clear_run(sx, sy, b.dx, b.dy, 2.f * try_half, clear)) { ok = false; break; }
				}
				// and the turns at its ends
				for (float end : { -1.f, 1.f })
					for (int k = 0; k <= 6 && ok; ++k)
					{
						const float a = float(k) / 6.f * 3.14159265f;
						const float al = end * (try_half + b.r * std::sin(a)), ac = -b.r * std::cos(a);
						const float x = px + (b.dx * al + lx * ac) * float(qpm), y = py + (b.dy * al + ly * ac) * float(qpm);
						ok = wet(x, y) && shore_dist(x, y, nullptr, nullptr, clear) >= clear;
					}
				if (ok) { half = try_half; break; }
			}
			b.x = px; b.y = py;
			if (half <= 0.f)
			{
				// no room for a course: it lies at anchor, swinging to its chain
				b.half = 0; b.speed = 0;
				if (b.kind >= boatkind::ferry) b.kind = boatkind::motor;
			}
			else
				b.half = half;
			b.phase = float(((h2 >> 26) & 63u) / 63.0 * (4.0 * b.half + 6.3 * b.r));
			out.push_back(b);
		}
	// Along the shores: boats at their moorings, a spot every 30 m or so where the water is deep
	// enough; crowded along some stretches of shore (like a marina), few along others.
	const float fine_q = float(30.0 * qpm);
	const int fine = std::max(1, int(16384.f / fine_q));
	for (int cy = 0; cy < fine && out.size() < 340; ++cy)
		for (int cx = 0; cx < fine && out.size() < 340; ++cx)
		{
			const uint32_t h = bdetail::mix(tile_seed ^ uint32_t(cx * 2246822519u) ^ uint32_t(cy * 3266489917u + 5u));
			const uint32_t stretch = bdetail::mix(tile_seed ^ uint32_t((cx / 14) * 374761393u) ^ uint32_t((cy / 14) * 668265263u + 9u));
			const float crowd = float(stretch & 255u) / 255.f;
			if (float(h & 1023u) / 1023.f >= 0.08f + 0.72f * crowd * crowd)
				continue;
			const float px = (cx + 0.2f + 0.6f * ((h >> 8) & 255u) / 255.f) * 16384.f / fine;
			const float py = (cy + 0.2f + 0.6f * ((h >> 16) & 255u) / 255.f) * 16384.f / fine;
			if (!wet(px, py))
				continue;
			float ex = 1, ey = 0;
			const float d = shore_dist(px, py, &ex, &ey, 26.f);
			if (d < 7.f || d > 26.f)
				continue;
			BoatSpot b{};
			b.x = px; b.y = py;
			b.dx = ex; b.dy = ey; // lying along the shore
			if ((h >> 24) & 1u) { b.dx = -b.dx; b.dy = -b.dy; }
			b.kind = ((h >> 25) & 3u) == 0 ? boatkind::sail : boatkind::motor;
			b.colour = uint8_t((h >> 3) & 255u);
			out.push_back(b);
		}
}

// The boats' models, in metres: x along (bow +), y across, z up from the waterline. `kind` of a
// vertex: 0 hull, 1 deck, 2 cabin (windows painted by the shader), 3 glass, 4 sail, 5 mast and
// rails, 6 funnel, 7 cargo. Each kind of boat is a range of the index buffer.
struct BoatModelVertex { float x, y, z, nx, ny, nz, kind; };
struct BoatMeshes
{
	std::vector<BoatModelVertex> v;
	std::vector<uint16_t> idx;
	uint32_t first[4] = {}, count[4] = {};
};
namespace bdetail
{
inline void solid(std::vector<BoatModelVertex> &v, std::vector<uint16_t> &idx, const float c[8][3], float kind)
{
	const int faces[6][4] = { { 0, 1, 5, 4 }, { 1, 2, 6, 5 }, { 2, 3, 7, 6 }, { 3, 0, 4, 7 }, { 4, 5, 6, 7 }, { 3, 2, 1, 0 } };
	for (int f = 0; f < 6; ++f)
	{
		const float *a = c[faces[f][0]], *b = c[faces[f][1]], *d = c[faces[f][3]], *e = c[faces[f][2]];
		// the normal from the face's diagonals (its corners need not lie in one plane)
		const float ux = e[0] - a[0], uy = e[1] - a[1], uz = e[2] - a[2], wx = d[0] - b[0], wy = d[1] - b[1], wz = d[2] - b[2];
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
inline void box(std::vector<BoatModelVertex> &v, std::vector<uint16_t> &idx, float x0, float x1, float y0, float y1, float z0, float z1, float kind)
{
	const float c[8][3] = { { x0, y0, z0 }, { x1, y0, z0 }, { x1, y1, z0 }, { x0, y1, z0 }, { x0, y0, z1 }, { x1, y0, z1 }, { x1, y1, z1 }, { x0, y1, z1 } };
	solid(v, idx, c, kind);
}
// a hull from `stern` to `bow`: flared sides, a flat bottom below the water, a pointed bow
inline void hull(std::vector<BoatModelVertex> &v, std::vector<uint16_t> &idx, float stern, float bow, float beam, float draught, float freeboard)
{
	const float shoulder = bow - std::min(beam * 1.4f, (bow - stern) * 0.3f);
	const float hb = beam * 0.5f, kb = hb * 0.55f;
	{
		const float c[8][3] = { { stern, -kb, -draught }, { shoulder, -kb, -draught }, { shoulder, kb, -draught }, { stern, kb, -draught },
			{ stern, -hb * 0.92f, freeboard }, { shoulder, -hb, freeboard }, { shoulder, hb, freeboard }, { stern, hb * 0.92f, freeboard } };
		solid(v, idx, c, 0);
	}
	{
		const float c[8][3] = { { shoulder, -kb, -draught }, { bow - 0.1f * (bow - shoulder), -0.03f, -draught * 0.2f }, { bow - 0.1f * (bow - shoulder), 0.03f, -draught * 0.2f }, { shoulder, kb, -draught },
			{ shoulder, -hb, freeboard }, { bow, -0.06f, freeboard + 0.25f }, { bow, 0.06f, freeboard + 0.25f }, { shoulder, hb, freeboard } };
		solid(v, idx, c, 0);
	}
	// the deck, just inside the sheer
	{
		const float c[8][3] = { { stern + 0.05f, -hb * 0.88f, freeboard - 0.05f }, { shoulder, -hb * 0.95f, freeboard - 0.05f }, { shoulder, hb * 0.95f, freeboard - 0.05f }, { stern + 0.05f, hb * 0.88f, freeboard - 0.05f },
			{ stern + 0.05f, -hb * 0.88f, freeboard + 0.02f }, { shoulder, -hb * 0.95f, freeboard + 0.02f }, { shoulder, hb * 0.95f, freeboard + 0.02f }, { stern + 0.05f, hb * 0.88f, freeboard + 0.02f } };
		solid(v, idx, c, 1);
	}
}
inline void sail(std::vector<BoatModelVertex> &v, std::vector<uint16_t> &idx, const float a[3], const float b[3], const float c[3])
{
	// a flat triangle, both faces
	const float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2], wx = c[0] - a[0], wy = c[1] - a[1], wz = c[2] - a[2];
	float nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx;
	const float l = std::sqrt(nx * nx + ny * ny + nz * nz);
	if (l < 1e-9f)
		return;
	nx /= l; ny /= l; nz /= l;
	for (int side = 0; side < 2; ++side)
	{
		const float s = side ? -1.f : 1.f;
		const uint16_t base = uint16_t(v.size());
		v.push_back({ a[0], a[1], a[2], nx * s, ny * s, nz * s, 4 });
		v.push_back({ b[0], b[1], b[2], nx * s, ny * s, nz * s, 4 });
		v.push_back({ c[0], c[1], c[2], nx * s, ny * s, nz * s, 4 });
		if (side == 0) idx.insert(idx.end(), { base, uint16_t(base + 1), uint16_t(base + 2) });
		else idx.insert(idx.end(), { base, uint16_t(base + 2), uint16_t(base + 1) });
	}
}
} // namespace bdetail
inline void build_boat_meshes(BoatMeshes &m)
{
	m = BoatMeshes();
	std::vector<BoatModelVertex> &v = m.v;
	std::vector<uint16_t> &I = m.idx;
	const auto begin = [&](int k) { m.first[k] = uint32_t(I.size()); };
	const auto end = [&](int k) { m.count[k] = uint32_t(I.size()) - m.first[k]; };
	// a motorboat, 7 m: a cabin with a raked windscreen forward of the cockpit
	begin(0);
	bdetail::hull(v, I, -3.5f, 3.5f, 2.5f, 0.35f, 0.75f);
	{
		const float c[8][3] = { { -0.6f, -0.95f, 0.75f }, { 1.4f, -0.95f, 0.75f }, { 1.4f, 0.95f, 0.75f }, { -0.6f, 0.95f, 0.75f },
			{ -0.4f, -0.8f, 1.55f }, { 0.6f, -0.8f, 1.55f }, { 0.6f, 0.8f, 1.55f }, { -0.4f, 0.8f, 1.55f } };
		bdetail::solid(v, I, c, 2);
	}
	bdetail::box(v, I, -3.3f, -2.9f, -1.0f, 1.0f, 0.75f, 0.95f, 5); // a rail across the stern
	end(0);
	// a sailing yacht, 10 m: a low coachroof, a mast of 13 m, the mainsail and the jib
	begin(1);
	bdetail::hull(v, I, -5.0f, 5.0f, 3.2f, 0.5f, 0.85f);
	bdetail::box(v, I, -1.8f, 1.6f, -1.0f, 1.0f, 0.85f, 1.45f, 2);
	bdetail::box(v, I, 0.85f, 1.05f, -0.09f, 0.09f, 0.85f, 13.8f, 5);
	{
		const float a[3] = { 0.8f, 0.0f, 1.8f }, b[3] = { 0.8f, 0.0f, 13.2f }, c[3] = { -3.6f, 0.15f, 1.7f };
		bdetail::sail(v, I, a, b, c);
		const float d[3] = { 1.1f, 0.0f, 12.0f }, e[3] = { 4.8f, 0.0f, 1.2f }, f[3] = { 1.3f, -0.6f, 1.4f };
		bdetail::sail(v, I, d, e, f);
	}
	end(1);
	// a ferry or tour boat, 30 m: two decks of cabins, a wheelhouse, a funnel
	begin(2);
	bdetail::hull(v, I, -15.0f, 15.0f, 8.0f, 1.6f, 2.0f);
	bdetail::box(v, I, -12.5f, 9.0f, -3.6f, 3.6f, 2.0f, 4.6f, 2);
	bdetail::box(v, I, -9.0f, 5.5f, -3.2f, 3.2f, 4.6f, 7.0f, 2);
	bdetail::box(v, I, 3.0f, 6.0f, -2.0f, 2.0f, 7.0f, 8.6f, 2);
	bdetail::box(v, I, -5.0f, -3.2f, -0.8f, 0.8f, 7.0f, 9.8f, 6);
	bdetail::box(v, I, -12.8f, -12.6f, -3.9f, 3.9f, 4.6f, 5.6f, 5);
	end(2);
	// a barge pushing cargo, 60 m: holds of containers, a deckhouse aft
	begin(3);
	bdetail::hull(v, I, -30.0f, 30.0f, 11.0f, 2.6f, 2.4f);
	bdetail::box(v, I, -28.5f, -21.0f, -4.6f, 4.6f, 2.4f, 10.5f, 2);
	bdetail::box(v, I, -27.0f, -23.0f, -3.4f, 3.4f, 10.5f, 12.4f, 2);
	for (int c = 0; c < 6; ++c)
	{
		const float x0 = -19.0f + c * 7.4f;
		bdetail::box(v, I, x0, x0 + 6.8f, -4.8f, -0.1f, 2.4f, 2.4f + 2.6f * float(1 + (c * 5 % 3 == 0)), 7);
		bdetail::box(v, I, x0, x0 + 6.8f, 0.1f, 4.8f, 2.4f, 2.4f + 2.6f * float(1 + (c * 7 % 4 == 1)), 7);
	}
	end(3);
}
} // namespace n3d
