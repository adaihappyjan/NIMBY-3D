// Trains, from the sprites the game draws for them; and what stands beside the track
// (signals, signs, balises), from the icons it draws for those.
//
// The game draws every car as one textured rectangle: four 28-byte vertices whose positions
// are logical pixels from the top left corner of the view (y down), with texture corners in
// the order (0, 0), (u, 0), (0, v), (u, v): the first edge runs along the car, the other across
// it. The vertex shader of that draw is given nothing but the view size. A vertex is
//   float x, y; three bytes naming texture arrays; int16 u, v; int16 layer[4]; two colours
// (the arrays and layers: the sprite's base first, then its other pictures, the unit's tex_top and
// tex_decors: in a capture, the MPM-10 mod's three units, all of one base, differ in the second)
// and the two colours (16 bits each: 5 of red in the low bits, 6 of green, 5 of blue) are the
// car's livery: the game tints two layers of the sprite with them. From those rectangles this
// builds what the 3D view draws instead of the flat sprite: a car per car, in its own colours.
//
// An icon is a rectangle too, of 24-byte vertices:
//   float x, y (metres from the centre of the view, y north); int16 x 2; int16 u, v (/16384);
//   byte layer, layer >> 8, 2 more; a colour
// always sixteen pixels across whatever the zoom, turned to lie along its track. Which icon it
// is, is which picture of the game's icon array it shows. Pure C++.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace n3d
{
struct Car
{
	float cx, cy;     // centre, metres from the view centre (x east, y north)
	float ax, ay;     // half the length, as a vector along the car
	float bx, by;     // half the width, as a vector across it
	bool head = false, tail = false; // the first and last car of a train
	uint32_t c1 = 0xFFFFFFFFu, c2 = 0xFFFFFFFFu; // its two livery colours, red in the low byte
	uint8_t group = 255;             // which level the game drew it with: 0 in a tunnel, 1 on the ground, 2 on a viaduct, 255 not known
	uint8_t door_l = 0, door_r = 0;  // how far the doors on its left and right (seen along +a) are open, 0..255
	bool pantograph = false;         // a carriage with a pantograph on its roof
	// which vehicle it is (rollingstock.h, vehicle_models.h): how much of its sprite's picture it
	// shows along it (16384ths: the unit's length / the picture's width in metres), the picture
	// itself (the texture array and layer of its base), which train of the frame it is in, and
	// which way its front is: a unit's picture has its front at u = 0, so the front is towards
	// +a when u runs down along +a
	uint16_t span = 0;
	uint16_t layer = 0;
	uint8_t array = 0;
	// the sprite's other two pictures (the unit's tex_top and tex_decors): units can share a base (the
	// three units of the MPM-10 mod one empty.png; nine mods' units a blank Gen_Blank.png) and differ
	// only in these (rollingstock.h, picture_of)
	uint16_t layer1 = 0, layer2 = 0;
	uint8_t array1 = 0, array2 = 0;
	bool front_at_a = false;
	uint16_t train = 0;
	int32_t unit = -1;               // the unit it was found to be (RollingStock::units), -1 not known
	int32_t model = -1;              // a model of its own to draw it with (vehicle_models.h), -1 the generic one
	// how its unit was told (see unit_from), and the record's car it is bound to, once that is sure
	// (the train's index in the game's records, and the car's number in it)
	uint8_t unit_src = 0;
	uint32_t bind_train = 0;
	uint16_t bind_index = 0xFFFF;
	int32_t prev = -1;   // which car of the frame before it is (car_identity.h, match_cars), -1 none
	uint8_t why = 0;     // why it has no model of its own (car_identity.h, car_why)
	uint64_t hash = 0;   // the unit hash of the record's car it was lined up with (0: none)
	int32_t run = -1;    // the run of track under it (-1: not known), and whether near an end of the run
	bool run_end = false;
};

// How a car's unit was told, surest first. A car whose train's record is matched with an end of
// the train in view is bound to that record's car (record); bound, it keeps that unit from frame
// to frame while it is followed (kept_bound), and nothing less sure undoes it.
namespace unit_from
{
enum : uint8_t
{
	none = 0,
	sprite = 1,     // its picture, or a length no other unit has
	record = 3,     // its train's record, counted car by car from an end of the train in view
	kept_bound = 4, // a car bound so in an earlier frame, followed since
	guess = 2,      // from the other cars of its train (their mod, a cab at an end)
	placed = 5,     // its train's record, by where the record's cars lie (no end in view)
	kept = 6,       // what it was in the frame before, by any of the less sure ways
};
}

// One of the game's 16-bit colours as 8 bits a channel, red in the low byte.
inline uint32_t colour565(uint16_t c)
{
	const uint32_t r = c & 31u, g = (c >> 5) & 63u, b = (c >> 11) & 31u;
	return ((r * 255u + 15u) / 31u) | (((g * 255u + 31u) / 63u) << 8) | (((b * 255u + 15u) / 31u) << 16) | 0xFF000000u;
}

// `v`: the sprite vertices of one draw; `scale`: logical pixels per metre of the map;
// `view_w`, `view_h`: the size of the view in logical pixels. Appends to `out`. Rectangles
// that are not car-sized are left out.
inline void cars_from_sprites(const uint8_t *v, size_t nbytes, double scale, double view_w, double view_h, std::vector<Car> &out)
{
	const size_t n = nbytes / 28, first = out.size();
	if (scale <= 0)
		return;
	const float k = float(1.0 / scale), half_w = float(view_w * 0.5), half_h = float(view_h * 0.5);
	for (size_t i = 0; i + 4 <= n; i += 4)
	{
		float p[4][3];
		int16_t uv[4][2];
		for (int c = 0; c < 4; ++c)
		{
			memcpy(p[c], v + (i + size_t(c)) * 28, 12);
			memcpy(uv[c], v + (i + size_t(c)) * 28 + 12, 4);
		}
		bool finite = true;
		for (int c = 0; c < 4; ++c)
			finite = finite && std::isfinite(p[c][0]) && std::isfinite(p[c][1]);
		// the corner order the game uses: u runs along the first edge (either way: a car facing
		// backwards has its sprite mirrored), v along the other
		if (!finite || uv[0][0] != uv[2][0] || uv[1][0] != uv[3][0] || uv[0][1] != uv[1][1] || uv[2][1] != uv[3][1] || uv[0][0] == uv[1][0] || uv[0][1] == uv[2][1])
			continue;
		Car c;
		// the view's y runs down the screen, the map's north runs up it
		c.cx = ((p[0][0] + p[1][0] + p[2][0] + p[3][0]) * 0.25f - half_w) * k;
		c.cy = (half_h - (p[0][1] + p[1][1] + p[2][1] + p[3][1]) * 0.25f) * k;
		c.ax = (p[1][0] - p[0][0]) * 0.5f * k; c.ay = -(p[1][1] - p[0][1]) * 0.5f * k;
		c.bx = (p[2][0] - p[0][0]) * 0.5f * k; c.by = -(p[2][1] - p[0][1]) * 0.5f * k;
		uint16_t col[2];
		memcpy(col, v + i * 28 + 24, 4);
		c.c1 = colour565(col[0]);
		c.c2 = colour565(col[1]);
		c.span = uint16_t(std::abs(int(uv[1][0]) - int(uv[0][0])));
		c.front_at_a = uv[1][0] < uv[0][0];
		c.array = v[i * 28 + 8];
		c.array1 = v[i * 28 + 9];
		c.array2 = v[i * 28 + 10];
		memcpy(&c.layer, v + i * 28 + 16, 2);
		memcpy(&c.layer1, v + i * 28 + 18, 2);
		memcpy(&c.layer2, v + i * 28 + 20, 2);
		const float len = 2 * std::sqrt(c.ax * c.ax + c.ay * c.ay), wid = 2 * std::sqrt(c.bx * c.bx + c.by * c.by);
		if (len < 4 || len > 200 || wid < 1 || wid > 40 || len < 1.8f * wid)
			continue; // not a vehicle: the icons of signals and stops are square
		out.push_back(c);
	}
	// cars that meet end to end form a train; mark each train's two ends
	for (size_t i = first; i < out.size(); ++i)
	{
		const Car &c = out[i];
		const auto touches = [&](const Car &o, float sign) {
			const float ex = c.cx + sign * c.ax, ey = c.cy + sign * c.ay; // this car's end
			const float d0 = std::hypot(o.cx - o.ax - ex, o.cy - o.ay - ey), d1 = std::hypot(o.cx + o.ax - ex, o.cy + o.ay - ey);
			const float tol = 0.25f * 2 * std::sqrt(c.ax * c.ax + c.ay * c.ay);
			return d0 < tol || d1 < tol;
		};
		bool before = false, after = false;
		// neighbours in a train are neighbours in the list
		for (size_t j = (i > first + 1 ? i - 2 : first); j < out.size() && j <= i + 2; ++j)
		{
			if (j == i)
				continue;
			before = before || touches(out[j], -1);
			after = after || touches(out[j], 1);
		}
		out[i].head = !after;
		out[i].tail = !before;
	}
	// which train each car is in: neighbours in a train are neighbours in the list, and meet end to end
	uint16_t train = first == 0 ? 0 : uint16_t(out[first - 1].train + 1);
	for (size_t i = first; i < out.size(); ++i)
	{
		if (i > first)
		{
			const Car &a = out[i - 1], &b = out[i];
			const float tol = 0.25f * 2 * std::sqrt(b.ax * b.ax + b.ay * b.ay);
			bool meet = false;
			for (float sa : { -1.f, 1.f })
				for (float sb : { -1.f, 1.f })
					meet = meet || std::hypot(a.cx + sa * a.ax - (b.cx + sb * b.ax), a.cy + sa * a.ay - (b.cy + sb * b.ay)) < tol;
			if (!meet)
				++train;
		}
		out[i].train = train;
	}
}

// A train the game drew in two draws (its cars on two levels: running onto a viaduct, into a
// tunnel) is two trains as cars_from_sprites finds them, one per draw. Here an end car of one
// meets an end car of another drawn by another draw (end to end, lying the same way): they are
// one train, put side by side in the list (in order along it, as a train's cars are), the two
// cars where it was cut no longer its ends. `draw`: which draw each car is from. Returns how
// many cuts were joined.
inline size_t join_trains(std::vector<Car> &cars, const std::vector<uint16_t> &draw)
{
	if (draw.size() != cars.size() || cars.size() < 2)
		return 0;
	struct Range { size_t first, end; };
	std::vector<Range> trains;
	for (size_t i = 0; i < cars.size();)
	{
		size_t j = i + 1;
		while (j < cars.size() && cars[j].train == cars[i].train && draw[j] == draw[i])
			++j;
		trains.push_back({ i, j });
		i = j;
	}
	if (trains.size() < 2)
		return 0;
	// each train's two ends: the car (its index) and which of its ends (-1, 1) is free
	struct End { size_t car; float sign; float x, y; };
	const auto end_of = [&](const Range &r, int which) {
		const size_t k = which == 0 ? r.first : r.end - 1;
		const Car &c = cars[k];
		float s = which == 0 ? -1.f : 1.f;
		if (r.end - r.first > 1)
		{
			// the end further from its neighbour in the train
			const Car &n = cars[which == 0 ? k + 1 : k - 1];
			const float dp = std::hypot(c.cx + c.ax - n.cx, c.cy + c.ay - n.cy), dm = std::hypot(c.cx - c.ax - n.cx, c.cy - c.ay - n.cy);
			s = dp > dm ? 1.f : -1.f;
		}
		return End{ k, s, c.cx + s * c.ax, c.cy + s * c.ay };
	};
	std::vector<End> ends(trains.size() * 2);
	for (size_t t = 0; t < trains.size(); ++t)
		for (int w = 0; w < 2; ++w)
			ends[t * 2 + size_t(w)] = end_of(trains[t], w);
	// each end's best partner: an end of a train of another draw
	std::vector<int64_t> link(ends.size(), -1);
	std::vector<float> link_d(ends.size(), 1e30f);
	for (size_t p = 0; p < ends.size(); ++p)
		for (size_t q = p + 1; q < ends.size(); ++q)
		{
			if (p / 2 == q / 2 || draw[ends[p].car] == draw[ends[q].car])
				continue;
			const Car &a = cars[ends[p].car], &b = cars[ends[q].car];
			const float la = std::hypot(a.ax, a.ay), lb = std::hypot(b.ax, b.ay);
			if (la < 1e-4f || lb < 1e-4f)
				continue;
			const float d = std::hypot(ends[p].x - ends[q].x, ends[p].y - ends[q].y);
			const float tol = 0.25f * 2 * std::min(la, lb);
			if (d >= tol || std::fabs(a.ax * b.ax + a.ay * b.ay) < 0.8f * la * lb)
				continue;
			// and the two cars lie on either side of where they meet, not over each other
			const float mx = (ends[p].x + ends[q].x) * 0.5f, my = (ends[p].y + ends[q].y) * 0.5f;
			if ((a.cx - mx) * (b.cx - mx) + (a.cy - my) * (b.cy - my) > 0)
				continue;
			if (d < link_d[p] && d < link_d[q])
			{
				if (link[p] >= 0) { link[size_t(link[p])] = -1; link_d[size_t(link[p])] = 1e30f; }
				if (link[q] >= 0) { link[size_t(link[q])] = -1; link_d[size_t(link[q])] = 1e30f; }
				link[p] = int64_t(q); link[q] = int64_t(p);
				link_d[p] = link_d[q] = d;
			}
		}
	size_t joins = 0;
	for (size_t p = 0; p < ends.size(); ++p)
		joins += link[p] > int64_t(p) ? 1 : 0;
	if (joins == 0)
		return 0;
	// the new list: train by train, each chain of joined trains one train
	std::vector<Car> out;
	out.reserve(cars.size());
	std::vector<uint8_t> done(trains.size(), 0);
	uint16_t number = 0;
	const auto chain_from = [&](size_t t, int exit_end) {
		// `t` is put first, its end `exit_end` last; then whatever is joined there, and so on
		for (;;)
		{
			done[t] = 1;
			const Range &r = trains[t];
			if (exit_end == 1)
				for (size_t k = r.first; k < r.end; ++k) out.push_back(cars[k]);
			else
				for (size_t k = r.end; k-- > r.first;) out.push_back(cars[k]);
			const int64_t q = link[t * 2 + size_t(exit_end)];
			if (q < 0 || done[size_t(q) / 2])
				break;
			// the cut, on both sides: no longer an end of the train
			Car &last = out.back();
			(ends[t * 2 + size_t(exit_end)].sign > 0 ? last.head : last.tail) = false;
			const size_t next = size_t(q) / 2;
			const int enter = int(size_t(q) % 2);
			Car &first = cars[ends[size_t(q)].car];
			(ends[size_t(q)].sign > 0 ? first.head : first.tail) = false;
			t = next;
			exit_end = 1 - enter;
		}
	};
	for (int pass = 0; pass < 2; ++pass)
		for (size_t t = 0; t < trains.size(); ++t)
		{
			if (done[t])
				continue;
			// first the chains' free ends; then (pass 1) whatever is left, a ring, from anywhere
			const bool free0 = link[t * 2] < 0, free1 = link[t * 2 + 1] < 0;
			if (pass == 0 && !free0 && !free1)
				continue;
			const size_t from = out.size();
			chain_from(t, free0 ? 1 : 0);
			for (size_t k = from; k < out.size(); ++k)
				out[k].train = number;
			++number;
		}
	cars.swap(out);
	return joins;
}

// A car that has a model of its own (Car::model) is not built here: where it stands is handed
// back to be drawn with its model, as this.
struct CarPlacement
{
	uint32_t car;      // its index in the list of cars
	float ox, oy;      // its middle, on its track (metres from the view centre)
	float lift, slope; // as `place` gives them
};

// What is drawn for the cars and for what stands by the track. Positions are metres from the
// view centre; `h` is height above the rail in real metres; the anchor is where the ground
// height is looked up (a car's centre, a signal's foot).
struct CarVertex
{
	float x, y, h;
	float ax, ay;     // anchor
	float lift;       // height of the rails above the ground there, metres stretched like the terrain
	float nx, ny, nz;
	float u, v;       // what the surface wants, see the kinds
	float kind;       // see car_mat
	uint32_t c1, c2;  // a car's two livery colours; a lamp's colour; for a sign, c2 = the number of its picture
};

// What a surface of a car (or of something beside the track) is. `u`, `v`:
namespace car_mat
{
enum : int
{
	roof = 0,        // along in real metres, across -1..1
	side = 1,        // along in real metres, up 0 (the sole bar) .. 1 (the cant rail)
	end = 2,         // across -1..1, up 0..1: the end of a car, with the gangway (2.25: the front of a train, with its lamps)
	glow = 3,        // the light of its lamps on the track
	under = 4,       // bogies and what hangs under the floor
	windscreen = 5,  // across -1..1, down the screen 0..1
	body = 6,        // plain body colour: the nose under the screen
	wheel = 7,       // -1..1 both ways across the disc
	roof_box = 8,    // what sits on the roof
	mast = 10,       // posts and brackets of signals and signs
	lamp_case = 11,  // the dark head of a signal
	lamp = 12,       // a lamp: -1..1 both ways; lit in the colour c1 if c1's alpha is not 0
	sign = 13,       // a board that shows one of the game's icons: u, v across the picture, its number in c2
	sign_back = 14,
	balise = 15,
};
}

constexpr size_t kCarVertices = 620, kCarIndices = 1100; // at most, per car
constexpr size_t kPropVertices = 140, kPropIndices = 210; // at most, per signal or sign

// Something the game draws an icon for beside or on a track.
struct Prop
{
	float x, y;      // where its icon is, metres from the view centre
	float dx, dy;    // unit vector: the way its icon points (for a signal: the way the trains it speaks to are going)
	float size;      // the icon's side, metres (sixteen pixels at any zoom)
	uint8_t kind;    // see prop_kind
	uint8_t aspect = 0; // of a signal: what it shows, see prop_aspect (0: what its picture says)
	uint16_t layer;  // which picture of the icon array
	float quad[8];   // the icon's four corners, for taking it off the flat picture
};
namespace prop_kind { enum : uint8_t { unknown = 0, signal_go = 1, signal_stop = 2, balise = 3, sign = 4 }; }
// What a signal shows. The game's two signal pictures are two kinds of signal, not two states
// (the amber one is the ordinary signal, the red one never lets a train by), so what an
// ordinary signal shows is worked out from where the trains are (TrackGraph::signals_clear).
namespace prop_aspect { enum : uint8_t { by_kind = 0, clear = 1, caution = 2, danger = 3 }; }

// What an icon is, from its picture (w x h RGBA): a signal has a coloured lens on a black
// disc, amber for the ordinary signal and red for the one no train may pass; a balise is a
// small grey square; anything else is a sign to be shown as it is.
inline uint8_t classify_icon(const uint8_t *rgba, int w, int h)
{
	if (rgba == nullptr || w <= 0 || h <= 0)
		return prop_kind::unknown;
	double n = 0, coloured = 0, r = 0, g = 0, b = 0, black = 0, grey = 0;
	for (int i = 0; i < w * h; ++i)
	{
		const uint8_t *p = rgba + size_t(i) * 4;
		if (p[3] < 128)
			continue;
		++n;
		const int mx = std::max(p[0], std::max(p[1], p[2])), mn = std::min(p[0], std::min(p[1], p[2]));
		if (mx - mn > 90 && mx > 128) { ++coloured; r += p[0]; g += p[1]; b += p[2]; }
		else if (mx < 70) ++black;
		else if (mx > 150 && mx < 232) ++grey;
	}
	if (n < 0.02 * w * h)
		return prop_kind::unknown; // an empty picture
	if (coloured > 0.12 * n && black > 0.2 * n)
	{
		r /= coloured; g /= coloured; b /= coloured;
		if (r > 180 && g < 110 && b < 110)
			return prop_kind::signal_stop;
		if (r > 180 && g > 140 && g < 0.9 * r && b < 90)
			return prop_kind::signal_go;
		return prop_kind::sign;
	}
	if (n < 0.45 * w * h && grey > 0.45 * n)
		return prop_kind::balise;
	return prop_kind::sign;
}

// The icons of one draw. `kind_of(layer)`: what that picture is (prop_kind); icons whose
// picture is not known are left out (they stay flat). Appends to `out`.
template <class KindOf> inline void props_from_icons(const uint8_t *v, size_t nbytes, KindOf kind_of, std::vector<Prop> &out)
{
	for (size_t i = 0; i + 96 <= nbytes; i += 96)
	{
		float p[4][2];
		int16_t uv[4][2];
		for (int c = 0; c < 4; ++c)
		{
			memcpy(p[c], v + i + size_t(c) * 24, 8);
			memcpy(uv[c], v + i + size_t(c) * 24 + 12, 4);
		}
		bool finite = true;
		for (int c = 0; c < 4; ++c)
			finite = finite && std::isfinite(p[c][0]) && std::isfinite(p[c][1]) && std::fabs(p[c][0]) < 1e7f && std::fabs(p[c][1]) < 1e7f;
		if (!finite)
			continue;
		// which way the picture's own "right" points on the map: from the corners with u = 0 to those with u = 1
		float ux = 0, uy = 0, cx = 0, cy = 0;
		int16_t u_lo = uv[0][0], u_hi = uv[0][0];
		for (int c = 1; c < 4; ++c) { u_lo = std::min(u_lo, uv[c][0]); u_hi = std::max(u_hi, uv[c][0]); }
		if (u_lo == u_hi)
			continue;
		for (int c = 0; c < 4; ++c)
		{
			const float sgn = uv[c][0] == u_hi ? 0.5f : -0.5f;
			ux += sgn * p[c][0]; uy += sgn * p[c][1];
			cx += 0.25f * p[c][0]; cy += 0.25f * p[c][1];
		}
		const float size = std::sqrt(ux * ux + uy * uy);
		const float side2 = std::hypot(p[1][0] - p[0][0], p[1][1] - p[0][1]);
		if (size < 1e-3f || std::fabs(side2 - size) > 0.2f * size)
			continue; // not a square: not an icon
		Prop pr;
		pr.x = cx; pr.y = cy; pr.dx = ux / size; pr.dy = uy / size; pr.size = size;
		pr.layer = uint16_t(v[i + 16] | (uint16_t(v[i + 17]) << 8));
		pr.kind = kind_of(pr.layer);
		if (pr.kind == prop_kind::unknown)
			continue;
		for (int c = 0; c < 4; ++c) { pr.quad[c * 2] = p[c][0]; pr.quad[c * 2 + 1] = p[c][1]; }
		out.push_back(pr);
	}
}

// The game draws some icons twice (once in each of two passes over a level): one model each.
inline void dedupe_props(std::vector<Prop> &props)
{
	const auto key = [](const Prop &p) { return (uint64_t(p.layer) << 48) ^ (uint64_t(uint32_t(int32_t(std::lround(p.x * 4.0f))) & 0xFFFFFFu) << 24) ^ uint64_t(uint32_t(int32_t(std::lround(p.y * 4.0f))) & 0xFFFFFFu); };
	std::stable_sort(props.begin(), props.end(), [&](const Prop &a, const Prop &b) { return key(a) < key(b); });
	props.erase(std::unique(props.begin(), props.end(), [&](const Prop &a, const Prop &b) { return key(a) == key(b); }), props.end());
}

// The outline of a car body, seen from its end, from the sole bar on one side over the roof
// to the sole bar on the other: across in half widths, up in car heights.
constexpr int kCarRing = 11;
inline void car_ring(float out_b[kCarRing], float out_h[kCarRing])
{
	static const float half[6][2] = { { 0.95f, 0.27f }, { 1.00f, 0.43f }, { 0.965f, 0.80f }, { 0.84f, 0.905f }, { 0.52f, 0.978f }, { 0.0f, 1.0f } };
	for (int k = 0; k < kCarRing; ++k)
	{
		const int j = k <= 5 ? k : 10 - k;
		out_b[k] = k <= 5 ? -half[j][0] : half[j][0];
		out_h[k] = half[j][1];
	}
}

// Builds the cars. This is the model every vehicle gets until it has one of its own: a body
// with tumblehome sides and an arched roof, the first and last car of a train drawn in to a
// nose with a raked windscreen, on two bogies with their wheels, equipment under the floor and
// on the roof. Its place, length and width come from the game's sprite, its colours are the
// two the game tints that sprite with.
// `lat_scale`: Mercator metres per real metre. `max_half_w`: half the width of a car body at
// most, Mercator metres (the sprite is wider than that far out). `height_m`: how tall a car
// is. `place(car, lift, slope, sx, sy)`: where the car stands: the height of the rails above
// the ground under its middle, how much that rises per Mercator metre along the car towards
// its +a end (a car on a ramp is tilted: each bogie is on the rail), and how far the car is
// to be moved sideways to stand on the centre line of its track; false if it is not to be
// drawn (in a tunnel). `built_cars`, if given, gets the cars that were built, moved onto their
// tracks. Returns how many cars were built. The light of the lamps goes to `glow`.
template <class Place> inline size_t build_car_mesh(const std::vector<Car> &cars, double lat_scale, double max_half_w, double height_m, Place place, std::vector<CarVertex> &verts, std::vector<uint32_t> &idx,
	std::vector<CarVertex> &glow, size_t max_cars = 600, std::vector<Car> *built_cars = nullptr, std::vector<CarPlacement> *with_models = nullptr)
{
	size_t built = 0;
	const float H = float(height_m), lat = float(lat_scale), to_real = float(1.0 / lat_scale);
	const float kscale = H / 3.8f; // how much larger than life the cars are drawn
	float ring_b[kCarRing], ring_h[kCarRing];
	car_ring(ring_b, ring_h);
	for (const Car &c : cars)
	{
		if (built >= max_cars)
			break;
		const float la = std::sqrt(c.ax * c.ax + c.ay * c.ay), lb = std::sqrt(c.bx * c.bx + c.by * c.by);
		if (la < 1e-3f || lb < 1e-3f)
			continue;
		// the sprite is drawn with some air around the body: a real car is about 3 m wide and a little shorter than its rectangle
		const float w = std::fmin(lb * 0.6f, float(max_half_w)), half_l = la * 0.965f;
		const float dx = c.ax / la, dy = c.ay / la, px = c.bx / lb, py = c.by / lb;
		float lift = 0, slope = 0, sx = 0, sy = 0;
		if (!place(c, lift, slope, sx, sy))
			continue; // in a tunnel
		++built;
		const float ox = c.cx + sx, oy = c.cy + sy; // the car's middle, on its track
		if (built_cars != nullptr)
		{
			Car moved = c;
			moved.cx = ox; moved.cy = oy;
			built_cars->push_back(moved);
		}
		if (c.model >= 0 && with_models != nullptr)
		{
			// drawn with its own model: where it stands, and the light its lamps throw ahead
			with_models->push_back({ uint32_t(&c - cars.data()), ox, oy, lift, slope });
			for (float e : { -1.f, 1.f })
			{
				if (!(e > 0 ? c.head : c.tail))
					continue;
				const float reach = 45.0f * lat, wide_g = 9.0f * lat, at = e * half_l;
				const float gx = ox + dx * at, gy = oy + dy * at, gl = lift + slope * at;
				const float fx = dx * e * reach, fy = dy * e * reach;
				glow.push_back({ gx - px * wide_g * 0.4f, gy - py * wide_g * 0.4f, 0.1f * H, ox, oy, gl, 0, 0, 1, -1, -1, float(car_mat::glow), c.c1, c.c2 });
				glow.push_back({ gx + px * wide_g * 0.4f, gy + py * wide_g * 0.4f, 0.1f * H, ox, oy, gl, 0, 0, 1, 1, -1, float(car_mat::glow), c.c1, c.c2 });
				glow.push_back({ gx + fx - px * wide_g, gy + fy - py * wide_g, 0.1f * H, ox, oy, gl, 0, 0, 1, -1, 1, float(car_mat::glow), c.c1, c.c2 });
				glow.push_back({ gx + fx + px * wide_g, gy + fy + py * wide_g, 0.1f * H, ox, oy, gl, 0, 0, 1, 1, 1, float(car_mat::glow), c.c1, c.c2 });
			}
			continue;
		}
		// a point of the car: `a` along it and `b` across it from its centre (Mercator metres), `h` above the rail;
		// its normal as (along, across, up). A point of a side carries in its first colour's
		// alpha how far that side's doors are open.
		const float left_is_b = dx * py - dy * px; // > 0: +b is to the left of +a
		const uint32_t car_metres = uint32_t(std::min(255.f, std::max(1.f, 2.f * half_l * to_real + 0.5f)));
		const auto P = [&](float a, float b, float h, float na, float nb, float nh, float u, float v, float kind) {
			uint32_t c1 = c.c1, c2 = c.c2;
			if (kind == float(car_mat::side))
			{
				c1 = (c1 & 0x00FFFFFFu) | (uint32_t((b * left_is_b > 0) ? c.door_l : c.door_r) << 24);
				c2 = (c2 & 0x00FFFFFFu) | (car_metres << 24); // where its doors are follows from how long it is
			}
			verts.push_back({ ox + dx * a + px * b, oy + dy * a + py * b, h, ox, oy, lift + slope * a, dx * na + px * nb, dy * na + py * nb, nh, u, v, kind, c1, c2 });
		};
		const auto quad = [&]() {
			const uint32_t b = uint32_t(verts.size()) - 4;
			idx.insert(idx.end(), { b, b + 1, b + 2, b + 2, b + 1, b + 3 });
		};
		// a box: a0..a1 along, b0..b1 across, h0..h1 up; its four sides and its top
		const auto box = [&](float a0, float a1, float b0, float b1, float h0, float h1, float kind, bool top) {
			P(a0, b0, h0, 0, -1, 0, 0, 0, kind); P(a1, b0, h0, 0, -1, 0, 1, 0, kind); P(a0, b0, h1, 0, -1, 0, 0, 1, kind); P(a1, b0, h1, 0, -1, 0, 1, 1, kind); quad();
			P(a0, b1, h0, 0, 1, 0, 0, 0, kind); P(a1, b1, h0, 0, 1, 0, 1, 0, kind); P(a0, b1, h1, 0, 1, 0, 0, 1, kind); P(a1, b1, h1, 0, 1, 0, 1, 1, kind); quad();
			P(a0, b0, h0, -1, 0, 0, 0, 0, kind); P(a0, b1, h0, -1, 0, 0, 1, 0, kind); P(a0, b0, h1, -1, 0, 0, 0, 1, kind); P(a0, b1, h1, -1, 0, 0, 1, 1, kind); quad();
			P(a1, b0, h0, 1, 0, 0, 0, 0, kind); P(a1, b1, h0, 1, 0, 0, 1, 0, kind); P(a1, b0, h1, 1, 0, 0, 0, 1, kind); P(a1, b1, h1, 1, 0, 0, 1, 1, kind); quad();
			if (top)
			{
				P(a0, b0, h1, 0, 0, 1, 0, 0, kind); P(a1, b0, h1, 0, 0, 1, 1, 0, kind); P(a0, b1, h1, 0, 0, 1, 0, 1, kind); P(a1, b1, h1, 0, 0, 1, 1, 1, kind); quad();
			}
		};

		// the outline at this car's size, with the normal at each of its points (across, up)
		float rb[kCarRing], rh[kCarRing], rnb[kCarRing], rnh[kCarRing];
		for (int k = 0; k < kCarRing; ++k)
		{
			rb[k] = ring_b[k] * w;
			rh[k] = ring_h[k] * H;
		}
		for (int k = 0; k < kCarRing; ++k)
		{
			const int k0 = k > 0 ? k - 1 : k, k1 = k < kCarRing - 1 ? k + 1 : k;
			const float db = (rb[k1] - rb[k0]) * to_real, dh = rh[k1] - rh[k0], dl = std::sqrt(db * db + dh * dh);
			rnb[k] = -dh / dl; rnh[k] = db / dl;
		}
		// what each stretch of the outline is: the lower side, the windows, the shoulder of the roof, the roof
		const auto ring_kind = [](int seg) { return (seg <= 1 || seg >= 8) ? float(car_mat::side) : float(car_mat::roof); };
		const float side_span = ring_h[2] - ring_h[0];
		const auto ring_v = [&](int k, float kind) {
			if (kind == float(car_mat::side))
				return (ring_h[k] - ring_h[0]) / side_span;
			return ring_b[k]; // across the roof
		};

		// a nose takes up the outer part of a car at an end of the train
		float nose = half_l * 0.46f;
		if (nose > 5.2f * kscale * lat)
			nose = 5.2f * kscale * lat;
		const float a0 = -half_l + (c.tail ? nose : 0), a1 = half_l - (c.head ? nose : 0);

		// the body: the outline drawn out from one end to the other
		for (int seg = 0; seg < kCarRing - 1; ++seg)
		{
			const float kind = ring_kind(seg);
			const float u0 = (a0 + half_l) * to_real, u1 = (a1 + half_l) * to_real;
			P(a0, rb[seg], rh[seg], 0, rnb[seg], rnh[seg], u0, ring_v(seg, kind), kind); P(a1, rb[seg], rh[seg], 0, rnb[seg], rnh[seg], u1, ring_v(seg, kind), kind);
			P(a0, rb[seg + 1], rh[seg + 1], 0, rnb[seg + 1], rnh[seg + 1], u0, ring_v(seg + 1, kind), kind); P(a1, rb[seg + 1], rh[seg + 1], 0, rnb[seg + 1], rnh[seg + 1], u1, ring_v(seg + 1, kind), kind); quad();
		}
		// the floor, seen from below and through the gaps
		P(a0, rb[0], rh[0], 0, 0, -1, 0, 0, car_mat::under); P(a1, rb[0], rh[0], 0, 0, -1, 0, 0, car_mat::under);
		P(a0, rb[10], rh[10], 0, 0, -1, 0, 0, car_mat::under); P(a1, rb[10], rh[10], 0, 0, -1, 0, 0, car_mat::under); quad();

		// its two ends
		for (float e : { -1.f, 1.f })
		{
			const bool front = e > 0 ? c.head : c.tail;
			const float ab = e > 0 ? a1 : a0; // where the body ends on this side
			if (!front)
			{
				// towards the next car: a flat end with the gangway in it, as a fan round its middle
				const uint32_t centre = uint32_t(verts.size());
				P(ab, 0, rh[0] + (H - rh[0]) * 0.5f, e, 0, 0, 0, 0.5f, car_mat::end);
				for (int k = 0; k < kCarRing; ++k)
					P(ab, rb[k], rh[k], e, 0, 0, ring_b[k], (ring_h[k] - ring_h[0]) / (1 - ring_h[0]), car_mat::end);
				for (int k = 0; k + 1 < kCarRing; ++k)
					idx.insert(idx.end(), { centre, centre + 1 + uint32_t(k), centre + 2 + uint32_t(k) });
				// and across the bottom, from one side's foot to the other's
				idx.insert(idx.end(), { centre, centre + uint32_t(kCarRing), centre + 1 });
				continue;
			}
			// The nose: the outline carried forward in three steps, each narrower and lower than
			// the one before, the upper part of the last two the windscreen.
			static const float at_t[4] = { 0, 0.38f, 0.74f, 1.0f }, wide[4] = { 1, 0.97f, 0.84f, 0.56f }, top[4] = { 1, 0.99f, 0.86f, 0.60f }, sole[4] = { 0.27f, 0.265f, 0.24f, 0.22f };
			float sb[4][kCarRing], sh[4][kCarRing], sa[4];
			for (int s = 0; s < 4; ++s)
			{
				sa[s] = ab + e * nose * at_t[s];
				for (int k = 0; k < kCarRing; ++k)
				{
					sb[s][k] = ring_b[k] * w * wide[s];
					sh[s][k] = (sole[s] + (ring_h[k] - ring_h[0]) / (1 - ring_h[0]) * (top[s] - sole[s])) * H;
				}
			}
			for (int s = 0; s < 3; ++s)
				for (int seg = 0; seg < kCarRing - 1; ++seg)
				{
					// the normal of this facet: across its two edges, pointing out
					const float e1a = (sa[s + 1] - sa[s]) * to_real, e1b = (sb[s + 1][seg] - sb[s][seg]) * to_real, e1h = sh[s + 1][seg] - sh[s][seg];
					const float e2a = 0, e2b = (sb[s][seg + 1] - sb[s][seg]) * to_real, e2h = sh[s][seg + 1] - sh[s][seg];
					float na = e1b * e2h - e1h * e2b, nb = e1h * e2a - e1a * e2h, nh = e1a * e2b - e1b * e2a;
					const float nl = std::sqrt(na * na + nb * nb + nh * nh);
					if (nl < 1e-9f)
						continue;
					// outwards: away from the car's axis, or upwards on the roof
					const float mid_b = sb[s][seg] + sb[s][seg + 1], out_sign = (nb * mid_b + nh * 0.3f * w) >= 0 ? 1.f : -1.f;
					na *= out_sign / nl; nb *= out_sign / nl; nh *= out_sign / nl;
					const bool upper = seg >= 2 && seg <= 7, band = seg == 1 || seg == 8;
					float kind = car_mat::body;
					if (upper)
						kind = s == 0 ? float(car_mat::roof) : float(car_mat::windscreen);
					else if (band && s == 0)
						kind = car_mat::side;
					const auto UV = [&](int ss, int k, float &u, float &v) {
						if (kind == float(car_mat::windscreen)) { u = ring_b[k]; v = (at_t[ss] - at_t[1]) / (1 - at_t[1]); }
						else if (kind == float(car_mat::side)) { u = (sa[ss] + half_l) * to_real; v = (ring_h[k] - ring_h[0]) / side_span; }
						else if (kind == float(car_mat::roof)) { u = (sa[ss] + half_l) * to_real; v = ring_b[k]; }
						else { u = ring_b[k]; v = at_t[ss]; }
					};
					float u, v;
					UV(s, seg, u, v); P(sa[s], sb[s][seg], sh[s][seg], na, nb, nh, u, v, kind);
					UV(s + 1, seg, u, v); P(sa[s + 1], sb[s + 1][seg], sh[s + 1][seg], na, nb, nh, u, v, kind);
					UV(s, seg + 1, u, v); P(sa[s], sb[s][seg + 1], sh[s][seg + 1], na, nb, nh, u, v, kind);
					UV(s + 1, seg + 1, u, v); P(sa[s + 1], sb[s + 1][seg + 1], sh[s + 1][seg + 1], na, nb, nh, u, v, kind);
					quad();
				}
			{
				// the front itself, with the lamps
				const uint32_t centre = uint32_t(verts.size());
				const float lo = sole[3] * H, hi = top[3] * H;
				P(sa[3], 0, (lo + hi) * 0.5f, e, 0, 0, 0, 0.5f, 2.25f);
				for (int k = 0; k < kCarRing; ++k)
					P(sa[3], sb[3][k], sh[3][k], e, 0, 0, ring_b[k], (sh[3][k] - lo) / (hi - lo), 2.25f);
				for (int k = 0; k + 1 < kCarRing; ++k)
					idx.insert(idx.end(), { centre, centre + 1 + uint32_t(k), centre + 2 + uint32_t(k) });
				idx.insert(idx.end(), { centre, centre + uint32_t(kCarRing), centre + 1 });
				// below the front: a skirt with the coupler, down to just over the rails
				box(sa[3] - e * 0.25f * kscale * lat, sa[3] + e * 0.05f * kscale * lat, -0.70f * w * wide[3], 0.70f * w * wide[3], 0.07f * H, lo, car_mat::under, false);
			}
			// light thrown on the track ahead: a patch reaching about 45 m out
			const float reach = 45.0f * lat, wide_g = 9.0f * lat, at = sa[3];
			const float gx = ox + dx * at, gy = oy + dy * at, gl = lift + slope * at;
			const float fx = dx * e * reach, fy = dy * e * reach;
			glow.push_back({ gx - px * wide_g * 0.4f, gy - py * wide_g * 0.4f, 0.1f * H, ox, oy, gl, 0, 0, 1, -1, -1, float(car_mat::glow), c.c1, c.c2 });
			glow.push_back({ gx + px * wide_g * 0.4f, gy + py * wide_g * 0.4f, 0.1f * H, ox, oy, gl, 0, 0, 1, 1, -1, float(car_mat::glow), c.c1, c.c2 });
			glow.push_back({ gx + fx - px * wide_g, gy + fy - py * wide_g, 0.1f * H, ox, oy, gl, 0, 0, 1, -1, 1, float(car_mat::glow), c.c1, c.c2 });
			glow.push_back({ gx + fx + px * wide_g, gy + fy + py * wide_g, 0.1f * H, ox, oy, gl, 0, 0, 1, 1, 1, float(car_mat::glow), c.c1, c.c2 });
		}

		// under the floor: two bogies with their wheels, and the equipment between them
		const float floor_h = ring_h[0] * H;
		float bogie_at = 0.60f * half_l, bl = std::fmin(0.17f * half_l, 1.9f * kscale * lat);
		if (bogie_at + bl > half_l * 0.93f)
			bogie_at = half_l * 0.93f - bl;
		const float wheel_r = 0.118f * H, axle = std::fmin(bl * 0.62f, 1.25f * kscale * lat);
		for (float at : { -bogie_at, bogie_at })
		{
			box(at - bl, at + bl, -0.80f * w, 0.80f * w, 0.085f * H, floor_h, car_mat::under, false);
			for (float s : { -1.f, 1.f })
				for (float wa : { at - axle, at + axle })
				{
					// a wheel: a disc on the outside of the frame
					const uint32_t centre = uint32_t(verts.size());
					P(wa, s * 0.83f * w, wheel_r, 0, s, 0, 0, 0, car_mat::wheel);
					for (int q = 0; q <= 10; ++q)
					{
						const float ang = float(q) * 0.6283185f, ca = std::cos(ang), sa2 = std::sin(ang);
						P(wa + ca * wheel_r * lat, s * 0.83f * w, wheel_r + sa2 * wheel_r, 0, s, 0, ca, sa2, car_mat::wheel);
					}
					for (int q = 0; q < 10; ++q)
						idx.insert(idx.end(), { centre, centre + 1 + uint32_t(q), centre + 2 + uint32_t(q) });
				}
		}
		if (bogie_at - bl > 0.12f * half_l)
			box(-(bogie_at - bl) * 0.82f, (bogie_at - bl) * 0.82f, -0.72f * w, 0.72f * w, 0.115f * H, floor_h, car_mat::under, false);
		// on the roof: the boxes of the air conditioning
		{
			const float bx_l = std::fmin(1.5f * kscale * lat, 0.16f * (a1 - a0)), top_h = H * 1.045f, low_h = H * 0.975f;
			if (c.head || c.tail)
				box((a0 + a1) * 0.5f - bx_l, (a0 + a1) * 0.5f + bx_l, -0.44f * w, 0.44f * w, low_h, top_h, car_mat::roof_box, true);
			else
			{
				for (float at : { -0.42f * half_l, 0.42f * half_l })
					box(at - bx_l, at + bx_l, -0.44f * w, 0.44f * w, low_h, top_h, car_mat::roof_box, true);
				// a pantograph on some carriages (which ones the caller says, by the car's identity)
				if (c.pantograph)
				{
					const float pa = 0.10f * half_l, ph = H * 1.30f, bar = 0.06f * kscale * lat;
					box(pa - 3.0f * bar, pa + 3.0f * bar, -0.30f * w, 0.30f * w, H * 0.99f, H * 1.03f, car_mat::under, true); // its base
					box(pa - bar, pa + bar, -0.04f * w, 0.04f * w, H * 1.03f, ph, car_mat::under, false);                // its arm
					box(pa - bar, pa + bar, -0.55f * w, 0.55f * w, ph, ph + 0.02f * H, car_mat::under, true);           // the head on the wire
				}
			}
		}
	}
	return built;
}

// Builds what stands by the track. `ku`: how many Mercator metres a real metre across is drawn
// as (things are as much larger than life as the track is at this zoom), `kv`: the same
// upwards, in real metres. `locate(prop, x, y, lift, tx, ty, side)`: the point of the track the
// prop belongs to (metres from the view centre), how high its rails are above the ground
// there, the track's direction, and which side of it the icon lies on (+1 to the left of the
// way the icon points along the track, -1 to the right); false if no track is near (the prop
// then stands where its icon is). It may also return 2: the track is in a tunnel, and `lift` is
// how far under the ground; the prop then stands down there, and its triangles go to `under`
// (if given) to be drawn seen through the ground, like the tunnel itself.
// `half_track`: how far from the centre line a post stands, Mercator metres.
template <class Locate> inline size_t build_prop_mesh(const std::vector<Prop> &props, float ku, float kv, float half_track, Locate locate, std::vector<CarVertex> &verts, std::vector<uint32_t> &surface, size_t max_props = 1500, std::vector<uint32_t> *under = nullptr)
{
	size_t built = 0;
	for (const Prop &pr : props)
	{
		if (built >= max_props)
			break;
		float tx_ = pr.x, ty_ = pr.y, lift = 0, tdx = pr.dx, tdy = pr.dy, side = 1;
		const int found = int(locate(pr, tx_, ty_, lift, tdx, tdy, side));
		const bool on_track = found != 0;
		std::vector<uint32_t> &idx = found == 2 && under != nullptr ? *under : surface;
		// along the way the icon points, as near the track's own direction as that is
		float dx = pr.dx, dy = pr.dy;
		if (on_track)
		{
			const float along = pr.dx * tdx + pr.dy * tdy;
			const float sgn = along >= 0 ? 1.f : -1.f;
			if (std::fabs(along) > 0.5f) { dx = tdx * sgn; dy = tdy * sgn; }
		}
		const float lx = -dy, ly = dx; // to the left of that
		++built;
		float ax = tx_, ay = ty_;     // the anchor: where the ground height is looked up
		// a point: `a` along, `b` to the left (Mercator metres) from (cx, cy); `h` up in real metres
		float cx = tx_, cy = ty_;
		const auto P = [&](float a, float b, float h, float na, float nb, float nh, float u, float v, float kind, uint32_t c1, uint32_t c2) {
			verts.push_back({ cx + dx * a + lx * b, cy + dy * a + ly * b, h, ax, ay, lift, dx * na + lx * nb, dy * na + ly * nb, nh, u, v, kind, c1, c2 });
		};
		const auto quad = [&]() {
			const uint32_t b = uint32_t(verts.size()) - 4;
			idx.insert(idx.end(), { b, b + 1, b + 2, b + 2, b + 1, b + 3 });
		};
		const auto box = [&](float a0, float a1, float b0, float b1, float h0, float h1, float kind, bool top, uint32_t col) {
			P(a0, b0, h0, 0, -1, 0, 0, 0, kind, col, 0); P(a1, b0, h0, 0, -1, 0, 1, 0, kind, col, 0); P(a0, b0, h1, 0, -1, 0, 0, 1, kind, col, 0); P(a1, b0, h1, 0, -1, 0, 1, 1, kind, col, 0); quad();
			P(a0, b1, h0, 0, 1, 0, 0, 0, kind, col, 0); P(a1, b1, h0, 0, 1, 0, 1, 0, kind, col, 0); P(a0, b1, h1, 0, 1, 0, 0, 1, kind, col, 0); P(a1, b1, h1, 0, 1, 0, 1, 1, kind, col, 0); quad();
			P(a0, b0, h0, -1, 0, 0, 0, 0, kind, col, 0); P(a0, b1, h0, -1, 0, 0, 1, 0, kind, col, 0); P(a0, b0, h1, -1, 0, 0, 0, 1, kind, col, 0); P(a0, b1, h1, -1, 0, 0, 1, 1, kind, col, 0); quad();
			P(a1, b0, h0, 1, 0, 0, 0, 0, kind, col, 0); P(a1, b1, h0, 1, 0, 0, 1, 0, kind, col, 0); P(a1, b0, h1, 1, 0, 0, 0, 1, kind, col, 0); P(a1, b1, h1, 1, 0, 0, 1, 1, kind, col, 0); quad();
			if (top)
			{
				P(a0, b0, h1, 0, 0, 1, 0, 0, kind, col, 0); P(a1, b0, h1, 0, 0, 1, 1, 0, kind, col, 0); P(a0, b1, h1, 0, 0, 1, 0, 1, kind, col, 0); P(a1, b1, h1, 0, 0, 1, 1, 1, kind, col, 0); quad();
			}
		};
		const float m = ku; // Mercator metres per real metre across
		if (pr.kind == prop_kind::balise)
		{
			// a flat box between the rails
			box(-0.30f * m, 0.30f * m, -0.20f * m, 0.20f * m, 0.02f * kv, 0.13f * kv, car_mat::balise, true, 0);
			continue;
		}
		// everything else stands on a post beside the track, on the side its icon is
		const float off = on_track ? side * half_track : 0;
		cx = tx_ + lx * off; cy = ty_ + ly * off;
		ax = cx; ay = cy;
		if (pr.kind == prop_kind::signal_go || pr.kind == prop_kind::signal_stop)
		{
			// A colour-light signal: a mast with a ladder-thin back plate, a head with three
			// lamps under hoods, facing the trains that come towards it (they travel along +a).
			const float mast_h = 5.6f * kv, pw = 0.07f * m, head_w = 0.34f * m, head_d = 0.16f * m, head_h = 1.45f * kv;
			box(-pw, pw, -pw, pw, 0, mast_h - head_h, car_mat::mast, false, 0);
			box(-0.22f * m, 0.22f * m, -0.22f * m, 0.22f * m, 0, 0.18f * kv, car_mat::mast, true, 0); // its foot
			box(-head_d, head_d, -head_w, head_w, mast_h - head_h, mast_h, car_mat::lamp_case, true, 0);
			// the backing board round the head, as seen by the driver
			P(-head_d * 1.05f, -head_w * 1.5f, mast_h - head_h * 1.12f, -1, 0, 0, 0, 0, car_mat::lamp_case, 0, 0); P(-head_d * 1.05f, head_w * 1.5f, mast_h - head_h * 1.12f, -1, 0, 0, 0, 0, car_mat::lamp_case, 0, 0);
			P(-head_d * 1.05f, -head_w * 1.5f, mast_h + head_h * 0.12f, -1, 0, 0, 0, 0, car_mat::lamp_case, 0, 0); P(-head_d * 1.05f, head_w * 1.5f, mast_h + head_h * 0.12f, -1, 0, 0, 0, 0, car_mat::lamp_case, 0, 0); quad();
			// green over amber over red; the one that is lit carries its colour, the others are dark
			const uint8_t aspect = pr.kind == prop_kind::signal_stop ? uint8_t(prop_aspect::danger) : (pr.aspect != prop_aspect::by_kind ? pr.aspect : uint8_t(prop_aspect::clear));
			const uint32_t lit[3] = { aspect == prop_aspect::clear ? 0xFF50FF40u : 0u, aspect == prop_aspect::caution ? 0xFF20B4FFu : 0u, aspect == prop_aspect::danger ? 0xFF2020FFu : 0u };
			const uint32_t dark[3] = { 0x00143C14u, 0x00303C14u, 0x0014143Cu };
			for (int l = 0; l < 3; ++l)
			{
				const float hc = mast_h - head_h * (0.20f + 0.30f * float(l)), r = 0.19f * kv, rb = 0.19f * m;
				const uint32_t col = lit[l] != 0 ? lit[l] : dark[l];
				P(-head_d * 1.12f, -rb, hc - r, -1, 0, 0, -1, -1, car_mat::lamp, col, 0); P(-head_d * 1.12f, rb, hc - r, -1, 0, 0, 1, -1, car_mat::lamp, col, 0);
				P(-head_d * 1.12f, -rb, hc + r, -1, 0, 0, -1, 1, car_mat::lamp, col, 0); P(-head_d * 1.12f, rb, hc + r, -1, 0, 0, 1, 1, car_mat::lamp, col, 0); quad();
				// a hood over it
				P(-head_d * 1.9f, -rb, hc + r, 0, 0, 1, 0, 0, car_mat::lamp_case, 0, 0); P(-head_d * 1.9f, rb, hc + r, 0, 0, 1, 0, 0, car_mat::lamp_case, 0, 0);
				P(-head_d, -rb, hc + r * 1.1f, 0, 0, 1, 0, 0, car_mat::lamp_case, 0, 0); P(-head_d, rb, hc + r * 1.1f, 0, 0, 1, 0, 0, car_mat::lamp_case, 0, 0); quad();
			}
			continue;
		}
		// a sign: a board that shows the icon, standing along the track so that what points
		// along the track in the icon still does, on a short post
		{
			const float post_h = 1.5f * kv, half = 0.62f, pw = 0.05f * m;
			box(-pw, pw, -pw, pw, 0, post_h, car_mat::mast, false, 0);
			const float b0 = 0.035f * m;
			for (float face : { -1.f, 1.f })
			{
				const float kind = car_mat::sign;
				const float bb = face * b0;
				// u runs along +a on both faces: the picture is seen mirrored from behind, and still points the same way
				P(-half * m, bb, post_h, 0, face, 0, 0, 1, kind, 0xFFFFFFFFu, pr.layer); P(half * m, bb, post_h, 0, face, 0, 1, 1, kind, 0xFFFFFFFFu, pr.layer);
				P(-half * m, bb, post_h + 2 * half * kv, 0, face, 0, 0, 0, kind, 0xFFFFFFFFu, pr.layer); P(half * m, bb, post_h + 2 * half * kv, 0, face, 0, 1, 0, kind, 0xFFFFFFFFu, pr.layer); quad();
			}
		}
	}
	return built;
}
} // namespace n3d
