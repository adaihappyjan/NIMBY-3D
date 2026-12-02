// What the player's railway takes of the city's buildings, worked out once per building when its
// tile is read (buildings.h), not per vertex on the graphics card: the railway as corridors with
// the room it needs, each with the band of heights it fills (a track on the ground from the ground
// to the top of a train and its wires, a platform wider, a viaduct's deck and the train on it), and
// a building's outline cut by the corridors whose band meets the heights it spans. Cut, an outline
// is put up again as a whole building (walls along its new edges, its roof over what is left), the
// way every outline is. Polygon arithmetic by Clipper2 (third_party/clipper2, Boost licence).
// Pure C++.
#pragma once
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

#include "clipper2/clipper.h"
#include "camera_core.h"
#include "roads.h"

namespace n3d
{
// The room a piece of track needs, real metres: half its width, and the band of heights it fills
// above the ground under it.
struct RailRoom { float half, z0, z1; };
inline RailRoom rail_room_ground() { return { 2.8f, -1.0f, 7.0f }; }          // a bed, a train, its wires
inline RailRoom rail_room_platform() { return { 9.0f, -1.0f, 7.0f }; }        // platforms either side, their canopies
inline RailRoom rail_room_viaduct(float deck_lo, float deck_hi)                 // a deck at these heights (a ramp: from the lower end to the higher)
{
	return { 3.4f, std::max(-1.0f, deck_lo - 2.5f), deck_hi + 6.0f };
}

// The pieces of the railway that reach into a tile, in the tile's own units (x right, y down, 4096
// across): each as the rectangle of the room it needs (its ends squared off half its width beyond
// it, so pieces meeting at an angle leave no notch), with its band of heights, found by a grid of
// 128-unit cells.
struct RailCuts
{
	struct Piece
	{
		Clipper2Lib::PathD rect;
		double x0, y0, x1, y1; // its box
		float z0, z1;
		bool ground; // on the ground (track, platforms): a tower may stand on a deck over it
	};
	std::vector<Piece> pieces;
	std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
	static constexpr double kCell = 128.0;
	static uint64_t cell(int64_t cx, int64_t cy) { return (uint64_t(uint32_t(int32_t(cx))) << 32) | uint32_t(int32_t(cy)); }
	bool any() const { return !pieces.empty(); }
	// the pieces whose box meets a box, and whose band meets heights base..top (only the ground's, or all)
	template <typename F>
	void nearby(double x0, double y0, double x1, double y1, double base, double top, bool ground_only, F &&f) const
	{
		static thread_local std::vector<uint32_t> stamp;
		static thread_local uint32_t mark = 0;
		if (stamp.size() < pieces.size())
			stamp.assign(pieces.size(), 0);
		if (++mark == 0)
		{
			std::fill(stamp.begin(), stamp.end(), 0);
			mark = 1;
		}
		for (int64_t cy = int64_t(std::floor(y0 / kCell)); cy <= int64_t(std::floor(y1 / kCell)); ++cy)
			for (int64_t cx = int64_t(std::floor(x0 / kCell)); cx <= int64_t(std::floor(x1 / kCell)); ++cx)
			{
				const auto it = cells.find(cell(cx, cy));
				if (it == cells.end())
					continue;
				for (uint32_t k : it->second)
				{
					if (stamp[k] == mark)
						continue;
					stamp[k] = mark;
					const Piece &p = pieces[k];
					if ((ground_only && !p.ground) || base >= double(p.z1) || top <= double(p.z0))
						continue;
					if (p.x1 < x0 || p.x0 > x1 || p.y1 < y0 || p.y0 > y1)
						continue;
					f(p);
				}
			}
	}
};

// The pieces of the railway that reach into tile (tx, ty) of zoom 14, `margin` units beyond its
// edge (a tile's data reaches 64 units beyond it). `metres_per_unit`: real metres per tile unit there.
inline RailCuts rail_cuts_for_tile(const RailIndex &rails, uint32_t tx, uint32_t ty, double metres_per_unit, double margin = 160.0)
{
	RailCuts out;
	if (rails.segs.empty() || metres_per_unit <= 0)
		return out;
	const double W = kWorld, T = W / 16384.0, k = 4096.0 / T;
	const double X0 = double(tx) * T - W * 0.5, Y0 = W * 0.5 - double(ty) * T;
	const double mx0 = X0 - margin / k - 40.0, mx1 = X0 + T + margin / k + 40.0, my0 = Y0 - T - margin / k - 40.0, my1 = Y0 + margin / k + 40.0;
	std::vector<uint8_t> seen(rails.segs.size(), 0);
	const int64_t cx0 = int64_t(std::floor(mx0 / RailIndex::kCell)), cx1 = int64_t(std::floor(mx1 / RailIndex::kCell));
	const int64_t cy0 = int64_t(std::floor(my0 / RailIndex::kCell)), cy1 = int64_t(std::floor(my1 / RailIndex::kCell));
	for (int64_t cy = cy0; cy <= cy1; ++cy)
		for (int64_t cx = cx0; cx <= cx1; ++cx)
		{
			const auto it = rails.cells.find(RailIndex::cell(cx, cy));
			if (it == rails.cells.end())
				continue;
			for (uint32_t s : it->second)
			{
				if (seen[s])
					continue;
				seen[s] = 1;
				const RailIndex::Seg &g = rails.segs[s];
				if (g.half <= 0 || std::max(g.x0, g.x1) < mx0 || std::min(g.x0, g.x1) > mx1 || std::max(g.y0, g.y1) < my0 || std::min(g.y0, g.y1) > my1)
					continue;
				const double ax = (g.x0 - X0) * k, ay = (Y0 - g.y0) * k, bx = (g.x1 - X0) * k, by = (Y0 - g.y1) * k;
				double dx = bx - ax, dy = by - ay;
				const double len = std::sqrt(dx * dx + dy * dy);
				if (len < 1e-6)
					continue;
				const double h = double(g.half) / metres_per_unit;
				dx /= len; dy /= len;
				const double px = -dy * h, py = dx * h, ex = dx * h, ey = dy * h; // across, and the squared-off ends
				RailCuts::Piece p;
				p.rect = Clipper2Lib::MakePathD({ ax - ex + px, ay - ey + py, bx + ex + px, by + ey + py, bx + ex - px, by + ey - py, ax - ex - px, ay - ey - py });
				p.x0 = std::min(ax, bx) - 1.5 * h; p.x1 = std::max(ax, bx) + 1.5 * h;
				p.y0 = std::min(ay, by) - 1.5 * h; p.y1 = std::max(ay, by) + 1.5 * h;
				p.z0 = g.z0; p.z1 = g.z1;
				p.ground = g.kind != 2;
				const uint32_t idx = uint32_t(out.pieces.size());
				for (int64_t qy = int64_t(std::floor(p.y0 / RailCuts::kCell)); qy <= int64_t(std::floor(p.y1 / RailCuts::kCell)); ++qy)
					for (int64_t qx = int64_t(std::floor(p.x0 / RailCuts::kCell)); qx <= int64_t(std::floor(p.x1 / RailCuts::kCell)); ++qx)
						out.cells[RailCuts::cell(qx, qy)].push_back(idx);
				out.pieces.push_back(std::move(p));
			}
		}
	return out;
}

// An outline as rings (outer first, then its courtyards), tile units.
struct CutRing { std::vector<double> xy; };
using CutPoly = std::vector<CutRing>;

inline Clipper2Lib::PathsD rail_cut_paths(const CutPoly &p)
{
	Clipper2Lib::PathsD out;
	for (const CutRing &r : p)
	{
		Clipper2Lib::PathD path;
		for (size_t i = 0; i + 1 < r.xy.size(); i += 2)
			path.push_back({ r.xy[i], r.xy[i + 1] });
		if (path.size() >= 3)
			out.push_back(std::move(path));
	}
	return out;
}

// The rooms of the railway that matter to an outline spanning heights base..top (only those on
// the ground, or all): the rectangles of the pieces near it (their union is taken by the fill rule).
inline Clipper2Lib::PathsD rail_cut_clip(const RailCuts &cuts, const Clipper2Lib::PathsD &subject, double base, double top, bool ground_only)
{
	double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
	for (const Clipper2Lib::PathD &p : subject)
		for (const Clipper2Lib::PointD &q : p)
		{
			x0 = std::min(x0, q.x); x1 = std::max(x1, q.x);
			y0 = std::min(y0, q.y); y1 = std::max(y1, q.y);
		}
	Clipper2Lib::PathsD clip;
	cuts.nearby(x0, y0, x1, y1, base, top, ground_only, [&](const RailCuts::Piece &p) {
		Clipper2Lib::PathD r = p.rect;
		if (!Clipper2Lib::IsPositive(r))
			std::reverse(r.begin(), r.end()); // (all one way round, for the non-zero rule)
		clip.push_back(std::move(r));
	});
	return clip;
}

// whether any piece is near a box at heights base..top (most buildings: far from any track)
inline bool rail_cut_near(const RailCuts &cuts, double x0, double y0, double x1, double y1, double base, double top)
{
	bool any = false;
	cuts.nearby(x0, y0, x1, y1, base, top, false, [&](const RailCuts::Piece &) { any = true; });
	return any;
}

// How much of an outline (0..1) the rooms of the railway on the ground cover.
inline double rail_ground_share(const RailCuts &cuts, const CutPoly &poly)
{
	const Clipper2Lib::PathsD subject = rail_cut_paths(poly);
	const Clipper2Lib::PathsD clip = rail_cut_clip(cuts, subject, -0.5, 0.5, true);
	if (clip.empty())
		return 0.0;
	const double whole = std::fabs(Clipper2Lib::Area(Clipper2Lib::Union(subject, Clipper2Lib::FillRule::EvenOdd, 2)));
	if (whole <= 1e-9)
		return 0.0;
	const Clipper2Lib::PathsD in = Clipper2Lib::Intersect(subject, Clipper2Lib::Union(clip, Clipper2Lib::FillRule::NonZero, 2), Clipper2Lib::FillRule::EvenOdd, 2);
	return std::fabs(Clipper2Lib::Area(in)) / whole;
}

// An outline spanning heights base..top less the rooms whose band meets those heights.
// Returns 0 when nothing touches it (`out` untouched), 1 when it was cut (`out`: what is left, as
// outlines with their courtyards; empty when nothing is), and `share` how much of it went.
// `least`: less than this much area taken (tile units squared) is a touch along an edge, no cut.
inline int rail_cut_outline(const RailCuts &cuts, const CutPoly &poly, double base, double top, std::vector<CutPoly> &out, double &share, double least = 1.0)
{
	share = 0;
	const Clipper2Lib::PathsD subject = rail_cut_paths(poly);
	if (subject.empty())
		return 0;
	const Clipper2Lib::PathsD clip = rail_cut_clip(cuts, subject, base, top, false);
	if (clip.empty())
		return 0;
	const double whole = std::fabs(Clipper2Lib::Area(Clipper2Lib::Union(subject, Clipper2Lib::FillRule::EvenOdd, 2)));
	Clipper2Lib::ClipperD c(2);
	c.AddSubject(subject);
	c.AddClip(Clipper2Lib::Union(clip, Clipper2Lib::FillRule::NonZero, 2));
	Clipper2Lib::PolyTreeD tree;
	c.Execute(Clipper2Lib::ClipType::Difference, Clipper2Lib::FillRule::EvenOdd, tree);
	// what is left, outline by outline
	std::vector<CutPoly> pieces;
	double left = 0;
	const auto ring_of = [](const Clipper2Lib::PathD &p) {
		CutRing r;
		r.xy.reserve(p.size() * 2);
		for (const Clipper2Lib::PointD &q : p)
		{
			r.xy.push_back(q.x);
			r.xy.push_back(q.y);
		}
		return r;
	};
	std::vector<const Clipper2Lib::PolyPathD *> stack;
	for (const auto &child : tree)
		stack.push_back(child.get());
	while (!stack.empty())
	{
		const Clipper2Lib::PolyPathD *outer = stack.back();
		stack.pop_back();
		CutPoly p;
		p.push_back(ring_of(outer->Polygon()));
		double a = std::fabs(Clipper2Lib::Area(outer->Polygon()));
		for (const auto &hole : *outer)
		{
			p.push_back(ring_of(hole->Polygon()));
			a -= std::fabs(Clipper2Lib::Area(hole->Polygon()));
			for (const auto &island : *hole) // an outline standing in a courtyard
				stack.push_back(island.get());
		}
		left += a;
		pieces.push_back(std::move(p));
	}
	if (whole > 1e-9 && whole - left < least)
		return 0; // touched along an edge only
	share = whole > 1e-9 ? std::clamp(1.0 - left / whole, 0.0, 1.0) : 1.0;
	out = std::move(pieces);
	return 1;
}

// Places for the columns a tower lifted over the railway stands on: a grid inside its outline,
// clear of the rooms on the ground by `clear` units. Grid step `step` units; at most `most`.
inline std::vector<std::pair<double, double>> rail_cut_columns(const RailCuts &cuts, const CutPoly &poly, double step, double clear, size_t most)
{
	std::vector<std::pair<double, double>> at;
	const Clipper2Lib::PathsD subject = rail_cut_paths(poly);
	if (subject.empty() || step <= 0)
		return at;
	Clipper2Lib::PathsD clip = rail_cut_clip(cuts, subject, -0.5, 0.5, true);
	Clipper2Lib::PathsD room = Clipper2Lib::Union(subject, Clipper2Lib::FillRule::EvenOdd, 2);
	room = Clipper2Lib::InflatePaths(room, -clear, Clipper2Lib::JoinType::Miter, Clipper2Lib::EndType::Polygon, 2.0, 2); // not at its very edge
	if (!clip.empty())
		room = Clipper2Lib::Difference(room, Clipper2Lib::InflatePaths(Clipper2Lib::Union(clip, Clipper2Lib::FillRule::NonZero, 2), clear, Clipper2Lib::JoinType::Miter, Clipper2Lib::EndType::Polygon, 2.0, 2),
			Clipper2Lib::FillRule::NonZero, 2);
	if (room.empty())
		return at;
	double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
	for (const Clipper2Lib::PathD &p : room)
		for (const Clipper2Lib::PointD &q : p)
		{
			x0 = std::min(x0, q.x); x1 = std::max(x1, q.x);
			y0 = std::min(y0, q.y); y1 = std::max(y1, q.y);
		}
	for (double y = std::ceil(y0 / step) * step; y <= y1 && at.size() < most; y += step)
		for (double x = std::ceil(x0 / step) * step; x <= x1 && at.size() < most; x += step)
		{
			int inside = 0;
			for (const Clipper2Lib::PathD &p : room)
			{
				const Clipper2Lib::PointInPolygonResult r = Clipper2Lib::PointInPolygon(Clipper2Lib::PointD(x, y), p);
				if (r == Clipper2Lib::PointInPolygonResult::IsInside)
					inside += Clipper2Lib::IsPositive(p) ? 1 : -1;
			}
			if (inside > 0)
				at.push_back({ x, y });
		}
	return at;
}
// The room a viaduct's edge of a track graph (tracks.h) takes: its deck from the height of its
// lower end to that of its higher. The heights are the graph's profile as worked out
// (update_profiles: a deck pushed up over a valley to keep its grade, one lifted another level over a
// viaduct it crosses), where it has one; before that (every offset still 0), its ends' levels' own
// clearance. (The levels' clearance alone had the buildings make room for a deck where it would
// stand on flat ground: one carried higher over a valley ran through the buildings above that band,
// and cut away those below it that it passes over.)
template <typename Graph, typename Edge>
inline RailRoom rail_room_of_viaduct(const Graph &tg, const Edge &e)
{
	const auto viaduct = [](uint8_t level) { return level != 0 && (level & 1) == 0; };
	const auto &A = tg.nodes[size_t(e.a)], &B = tg.nodes[size_t(e.b)];
	float ha = viaduct(A.level) ? float(Graph::clearance(A.level)) : 0.f;
	float hb = viaduct(B.level) ? float(Graph::clearance(B.level)) : 0.f;
	if (tg.offset.size() == tg.nodes.size())
	{
		const float oa = tg.offset[size_t(e.a)], ob = tg.offset[size_t(e.b)];
		if (std::isfinite(oa) && std::isfinite(ob) && (oa != 0.f || ob != 0.f)) // (worked out: a viaduct's end stands above the ground)
		{
			ha = std::max(0.f, oa);
			hb = std::max(0.f, ob);
		}
	}
	return rail_room_viaduct(std::min(ha, hb), std::max(ha, hb));
}

// Whether the band of heights of any viaduct differs by more than `tolerance` metres between two
// indexes made by rail_index_from_graph from one graph (before and after its profiles were worked
// out, or worked out again on more of the terrain); `moved(seg)` is called with each such piece of
// `now`, for the tiles it lies in to be read again. Pieces are matched by their place in the index
// and their ends; returns how many moved.
template <typename F>
inline size_t rail_bands_moved(const RailIndex &before, const RailIndex &now, float tolerance, F &&moved)
{
	size_t count = 0;
	for (size_t k = 0; k < now.segs.size(); ++k)
	{
		const RailIndex::Seg &s = now.segs[k];
		if (s.kind != 2)
			continue;
		const bool same = k < before.segs.size() && before.segs[k].kind == 2 && before.segs[k].x0 == s.x0 && before.segs[k].y0 == s.y0 && before.segs[k].x1 == s.x1 &&
			before.segs[k].y1 == s.y1 && std::fabs(before.segs[k].z0 - s.z0) <= tolerance && std::fabs(before.segs[k].z1 - s.z1) <= tolerance;
		if (!same)
		{
			moved(s);
			++count;
		}
	}
	return count;
}

// The railway of a save's track graph (tracks.h) for the index: its track on the ground as it runs
// (through the middle of each edge, round each node on a quadratic curve), as wide as a platform
// where trains stop; its viaducts with the room their decks take at the height of their profile
// (rail_room_of_viaduct: their levels' clearance until the profiles are worked out, so the index is
// to be made again after update_profiles); its platforms that carry no track. `any`: every edge, as
// it is (for telling the save's track from new).
// (A template so that this header need not know the graph's own header.)
template <typename Graph>
inline void rail_index_from_graph(const Graph &tg, RailIndex &rails, RailIndex &any)
{
	const auto ground = [&](const auto &e) { return e.kind == 0 && e.platform != 2 && tg.planned(e) == 0; };
	const RailRoom track_room = rail_room_ground(), plat_room = rail_room_platform();
	std::vector<std::vector<uint32_t>> at(tg.nodes.size());
	for (uint32_t k = 0; k < tg.edges.size(); ++k)
	{
		const auto &e = tg.edges[k];
		at[size_t(e.a)].push_back(k);
		at[size_t(e.b)].push_back(k);
		const auto &A = tg.nodes[size_t(e.a)], &B = tg.nodes[size_t(e.b)];
		any.add(A.x, A.y, B.x, B.y);
	}
	const auto mid = [&](uint32_t k, double &x, double &y) {
		const auto &e = tg.edges[k];
		const auto &A = tg.nodes[size_t(e.a)], &B = tg.nodes[size_t(e.b)];
		x = (A.x + B.x) * 0.5; y = (A.y + B.y) * 0.5;
	};
	for (size_t n = 0; n < tg.nodes.size(); ++n)
	{
		std::vector<uint32_t> g;
		for (uint32_t k : at[n])
			if (ground(tg.edges[k]))
				g.push_back(k);
		const auto &N = tg.nodes[n];
		if (g.size() == 2)
		{
			double x0, y0, x1, y1;
			mid(g[0], x0, y0);
			mid(g[1], x1, y1);
			const RailRoom room = (tg.edges[g[0]].platform == 1 || tg.edges[g[1]].platform == 1) ? plat_room : track_room;
			double px = x0, py = y0;
			for (int s2 = 1; s2 <= 4; ++s2)
			{
				const double t = s2 / 4.0, u = 1.0 - t;
				const double qx = u * u * x0 + 2 * u * t * N.x + t * t * x1, qy = u * u * y0 + 2 * u * t * N.y + t * t * y1;
				rails.add(px, py, qx, qy, 0, room.half, room.z0, room.z1);
				px = qx; py = qy;
			}
		}
		else
			for (uint32_t k : g)
			{
				double x, y;
				mid(k, x, y);
				const RailRoom room = tg.edges[k].platform == 1 ? plat_room : track_room;
				rails.add(N.x, N.y, x, y, 0, room.half, room.z0, room.z1);
			}
	}
	for (const auto &e : tg.edges)
	{
		if (tg.planned(e) != 0)
			continue;
		const auto &A = tg.nodes[size_t(e.a)], &B = tg.nodes[size_t(e.b)];
		if (e.platform == 2)
			rails.add(A.x, A.y, B.x, B.y, 4, plat_room.half, plat_room.z0, plat_room.z1);
		else if (e.kind == 2)
		{
			const RailRoom room = rail_room_of_viaduct(tg, e);
			rails.add(A.x, A.y, B.x, B.y, 2, room.half, room.z0, room.z1);
		}
	}
}
} // namespace n3d
