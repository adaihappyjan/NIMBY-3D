// Polygons in the plane: a few measures, and triangulation of a polygon with holes by ear
// clipping. Shared by the buildings (buildings.h) and the roads' pavements and walls (roads.h).
// Also the cells of a grid a segment passes through, for the spatial grids of the track graph,
// the railway's index, the roads and the boats' water.
// Pure C++.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace n3d
{
// Calls f(cx, cy) once for every cell of a grid of squares `cell` wide (cell (cx, cy) spans
// cx * cell .. (cx + 1) * cell across) that the segment from (x0, y0) to (x1, y1) passes through,
// column by column: in each column the cells from where the segment enters it to where it leaves.
// A point on the line between two cells, or close enough to it that rounding could put it on either
// side, is given in both. A grid filled this way finds a segment from any point of its line, and a
// long one takes the cells along it rather than every cell of its box. Nothing for a segment with a
// coordinate that is not a number.
template <class F> inline void cells_on_segment(double x0, double y0, double x1, double y1, double cell, F &&f)
{
	if (!(std::isfinite(x0) && std::isfinite(y0) && std::isfinite(x1) && std::isfinite(y1)) || !(cell > 0))
		return;
	if (x1 < x0)
	{
		std::swap(x0, x1);
		std::swap(y0, y1);
	}
	const double slack = cell * 1e-9, dx = x1 - x0, dy = y1 - y0;
	const int64_t c0 = int64_t(std::floor((x0 - slack) / cell)), c1 = int64_t(std::floor((x1 + slack) / cell));
	for (int64_t cx = c0; cx <= c1; ++cx)
	{
		// the part of the segment in this column, and the heights it spans there
		const double xa = std::max(x0, double(cx) * cell - slack), xb = std::min(x1, double(cx + 1) * cell + slack);
		double ya = y0, yb = y1;
		if (dx > 0)
		{
			ya = y0 + dy * std::clamp((xa - x0) / dx, 0.0, 1.0);
			yb = y0 + dy * std::clamp((xb - x0) / dx, 0.0, 1.0);
		}
		if (ya > yb)
			std::swap(ya, yb);
		const int64_t r0 = int64_t(std::floor((ya - slack) / cell)), r1 = int64_t(std::floor((yb + slack) / cell));
		for (int64_t cy = r0; cy <= r1; ++cy)
			f(cx, cy);
	}
}

namespace detail
{
struct P2 { double x, y; };
inline double cross2(const P2 &a, const P2 &b, const P2 &c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }
inline double ring_area(const std::vector<P2> &p, size_t a, size_t b)
{
	double s = 0;
	for (size_t i = a; i < b; ++i)
	{
		const P2 &u = p[i], &v = p[i + 1 < b ? i + 1 : a];
		s += u.x * v.y - v.x * u.y;
	}
	return s * 0.5;
}
// do the open segments a-b and c-d cross at a single interior point?
inline bool segments_cross(const P2 &a, const P2 &b, const P2 &c, const P2 &d)
{
	const double d1 = cross2(a, b, c), d2 = cross2(a, b, d), d3 = cross2(c, d, a), d4 = cross2(c, d, b);
	return ((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) && ((d3 > 0 && d4 < 0) || (d3 < 0 && d4 > 0));
}
inline bool in_triangle(const P2 &p, const P2 &a, const P2 &b, const P2 &c)
{
	return cross2(a, b, p) >= 0 && cross2(b, c, p) >= 0 && cross2(c, a, p) >= 0;
}
} // namespace detail

// Triangulates a polygon with holes by ear clipping. `pts` holds the rings one after the
// other (the outer ring first), `start` the index of each ring's first point plus one final
// entry for the end. Rings may wind either way and are not closed. Returns triangles as
// indices into `pts`. A ring that cannot be joined or a corner that cannot be clipped is
// dropped rather than looped on, so the result can be short of the full area for broken input.
inline void triangulate(const std::vector<detail::P2> &pts, const std::vector<uint32_t> &start, std::vector<uint32_t> &tris)
{
	using detail::P2;
	tris.clear();
	if (start.size() < 2 || start[1] - start[0] < 3)
		return;
	// the outline as a list of point indices, anticlockwise (positive area)
	std::vector<uint32_t> poly;
	{
		const uint32_t a = start[0], b = start[1];
		const bool flip = detail::ring_area(pts, a, b) < 0;
		for (uint32_t i = a; i < b; ++i)
			poly.push_back(flip ? b - 1 - (i - a) : i);
	}
	// join each hole to the outline with a two-way bridge, rightmost hole first
	struct Hole { uint32_t a, b, right; double x; };
	std::vector<Hole> holes;
	for (size_t r = 1; r + 1 < start.size(); ++r)
	{
		const uint32_t a = start[r], b = start[r + 1];
		if (b - a < 3)
			continue;
		Hole h{ a, b, a, pts[a].x };
		for (uint32_t i = a; i < b; ++i)
			if (pts[i].x > h.x)
			{
				h.x = pts[i].x;
				h.right = i;
			}
		holes.push_back(h);
	}
	std::sort(holes.begin(), holes.end(), [](const Hole &p, const Hole &q) { return p.x > q.x; });
	for (size_t hi = 0; hi < holes.size(); ++hi)
	{
		const Hole &h = holes[hi];
		const P2 &m = pts[h.right];
		// candidate outline corners, nearest first
		std::vector<std::pair<double, size_t>> order;
		order.reserve(poly.size());
		for (size_t k = 0; k < poly.size(); ++k)
		{
			const P2 &q = pts[poly[k]];
			order.emplace_back((q.x - m.x) * (q.x - m.x) + (q.y - m.y) * (q.y - m.y), k);
		}
		std::sort(order.begin(), order.end());
		size_t found = poly.size();
		for (size_t c = 0; c < order.size() && c < 48 && found == poly.size(); ++c)
		{
			const size_t k = order[c].second;
			const P2 &q = pts[poly[k]];
			bool clear = true;
			for (size_t e = 0; e < poly.size() && clear; ++e)
				clear = !detail::segments_cross(m, q, pts[poly[e]], pts[poly[(e + 1) % poly.size()]]);
			for (size_t o = hi; o < holes.size() && clear; ++o)
				for (uint32_t i = holes[o].a; i < holes[o].b && clear; ++i)
					clear = !detail::segments_cross(m, q, pts[i], pts[i + 1 < holes[o].b ? i + 1 : holes[o].a]);
			if (clear)
				found = k;
		}
		if (found == poly.size())
			continue; // no clear line of sight: leave the hole roofed over
		// walk the hole clockwise (negative area) starting and ending at its rightmost point
		std::vector<uint32_t> ring;
		const uint32_t n = h.b - h.a;
		const bool flip = detail::ring_area(pts, h.a, h.b) > 0;
		for (uint32_t s = 0; s <= n; ++s)
		{
			const uint32_t off = (h.right - h.a + (flip ? n - s % n : s)) % n;
			ring.push_back(h.a + off);
		}
		ring.push_back(poly[found]);
		poly.insert(poly.begin() + long(found) + 1, ring.begin(), ring.end());
	}
	// clip ears
	const size_t n = poly.size();
	if (n < 3)
		return;
	std::vector<uint32_t> prev(n), next(n);
	for (size_t i = 0; i < n; ++i)
	{
		prev[i] = uint32_t((i + n - 1) % n);
		next[i] = uint32_t((i + 1) % n);
	}
	size_t left = n, i = 0, since_clip = 0;
	bool strict = true;
	while (left > 3)
	{
		const uint32_t a = prev[i], c = next[i];
		const P2 &pa = pts[poly[a]], &pb = pts[poly[i]], &pc = pts[poly[c]];
		const double area = detail::cross2(pa, pb, pc);
		bool ear = area > 1e-9;
		if (ear && strict)
			for (uint32_t k = next[c]; k != a && ear; k = next[k])
			{
				const P2 &q = pts[poly[k]];
				if ((q.x == pa.x && q.y == pa.y) || (q.x == pb.x && q.y == pb.y) || (q.x == pc.x && q.y == pc.y))
					continue; // bridge twins sit exactly on a corner
				ear = !detail::in_triangle(q, pa, pb, pc);
			}
		if (!strict && area <= 1e-9 && area >= -1e-9)
			ear = true; // a flat corner: drop it without a triangle
		if (ear)
		{
			if (area > 1e-9)
				tris.insert(tris.end(), { poly[a], poly[i], poly[c] });
			next[a] = c;
			prev[c] = a;
			--left;
			since_clip = 0;
			strict = true;
			i = a;
			continue;
		}
		i = c;
		if (++since_clip > left)
		{
			if (!strict)
				return; // nothing clips even with the checks relaxed: give up on the rest
			strict = false;
			since_clip = 0;
		}
	}
	const uint32_t a = prev[i], c = next[i];
	if (detail::cross2(pts[poly[a]], pts[poly[i]], pts[poly[c]]) > 1e-9)
		tris.insert(tris.end(), { poly[a], poly[i], poly[c] });
}
} // namespace n3d
