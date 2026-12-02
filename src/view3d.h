// Elevation data and the 3D view built on top of the recovered 2D camera.
// Pure C++ so the maths can be tested offline.
//
// World space for rendering is camera-relative Web-Mercator metres: x east, y north, z up,
// origin on the map at the screen centre. Elevation is scaled by 1/cos(latitude) so that
// vertical and horizontal units match (Mercator stretches horizontal distances by that factor).
#pragma once
#include <array>
#include <memory>
#include <unordered_map>

#include "camera_core.h"

namespace n3d
{
// Elevation: square tiles of 16-bit heights in metres on the standard XYZ grid, at any mix of
// zoom levels. Tiles come from the file written by tools/export_data.py and, while the game
// runs, straight from the game's own elevation archive. A tile that is present but empty
// stands for "the archive has nothing here", which is open sea.
struct Dem
{
	typedef std::shared_ptr<const std::vector<uint16_t>> Tile;
	int zoom = 0; // finest level to sample; coarser loaded levels fill in where it is missing
	int px = 0;   // pixels along a tile's side; 0 = no elevation at all
	std::unordered_map<uint64_t, Tile> tiles;
	uint64_t generation = 0; // bumped whenever tiles change, so cached geometry can tell

	static uint64_t key(int z, int64_t x, int64_t y) { return (uint64_t(z) << 58) | (uint64_t(x & 0x1fffffff) << 29) | uint64_t(y & 0x1fffffff); }

	void put(int z, int64_t x, int64_t y, Tile t)
	{
		tiles[key(z, x, y)] = std::move(t);
		cache_.valid = false;
		++generation;
	}
	void erase(uint64_t k)
	{
		tiles.erase(k);
		cache_.valid = false;
	}

	bool load(FILE *f)
	{
		char magic[4];
		uint32_t z = 0, p = 0, count = 0;
		if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "N3DE", 4) != 0)
			return false;
		if (fread(&z, 4, 1, f) != 1 || fread(&p, 4, 1, f) != 1 || fread(&count, 4, 1, f) != 1)
			return false;
		if (z > 20 || p == 0 || p > 4096 || count > 100000)
			return false;
		zoom = int(z); px = int(p);
		for (uint32_t i = 0; i < count; ++i)
		{
			uint32_t xy[2];
			if (fread(xy, 4, 2, f) != 2)
				return false;
			auto t = std::make_shared<std::vector<uint16_t>>(size_t(px) * px);
			if (fread(t->data(), 2, t->size(), f) != t->size())
				return false;
			put(zoom, xy[0], xy[1], t);
		}
		return true;
	}

	// The tile of level z that holds tile coordinates (x, y), if loaded. `x` wraps around the
	// world, `y` is clamped to it.
	const Tile *find(int z, int64_t x, int64_t y) const
	{
		const int64_t n = int64_t(1) << z;
		x = ((x % n) + n) % n;
		y = y < 0 ? 0 : (y >= n ? n - 1 : y);
		const uint64_t k = key(z, x, y);
		if (!cache_.valid || k != cache_.key)
		{
			// neighbouring samples almost always hit the same tile; remember it
			const auto it = tiles.find(k);
			cache_.key = k;
			cache_.tile = it == tiles.end() ? nullptr : &it->second;
			cache_.valid = true;
		}
		return cache_.tile;
	}
	// (the tile last found points into this Dem's own map: a copy, such as the railway's builder thread
	// takes, starts without it, or it would look into the map of the one it was copied from while that one
	// changes on another thread)
	struct FindCache
	{
		uint64_t key = 0;
		const Tile *tile = nullptr;
		bool valid = false;
		FindCache() = default;
		FindCache(const FindCache &) {}
		FindCache &operator=(const FindCache &)
		{
			valid = false;
			return *this;
		}
	};
	mutable FindCache cache_;

	// Whether anything is known about this position at all (a sample of 0 otherwise means
	// "unknown", not "sea level").
	bool known(double X, double Y) const
	{
		if (px == 0)
			return false;
		for (int z = zoom; z >= 0; --z)
		{
			const double n = double(int64_t(1) << z);
			if (find(z, int64_t(std::floor((X + kWorld * 0.5) / kWorld * n)), int64_t(std::floor((kWorld * 0.5 - Y) / kWorld * n))) != nullptr)
				return true;
		}
		return false;
	}

	// Elevation in metres at a Web-Mercator position, from the finest loaded level that covers
	// it. `from` starts the search at a level other than `zoom` (for things that must not
	// change with the view's zoom).
	// The pixels are a quarter of a kilometre apart, and close in the view is far finer than
	// that: joined by straight lines (bilinear) the ground had a crease along every row and
	// column of pixels, which the sunlight showed up as a lattice of bands. So the surface is a
	// cubic B-spline through the pixels around the point: no creases, its slope changes
	// smoothly, and it never overshoots what the pixels say.
	float sample(double X, double Y, int from = -1, int *level = nullptr) const
	{
		if (level != nullptr)
			*level = -1;
		if (px == 0)
			return 0.f;
		for (int z = from < 0 ? zoom : from; z >= 0; --z)
		{
			const double n = double(int64_t(1) << z);
			const double tx = (X + kWorld * 0.5) / kWorld * n, ty = (kWorld * 0.5 - Y) / kWorld * n;
			const int64_t hx = int64_t(std::floor(tx)), hy = int64_t(std::floor(ty));
			const Tile *home = find(z, hx, hy);
			if (home == nullptr)
				continue;
			if (level != nullptr)
				*level = z;
			if (!*home || (*home)->empty())
				return 0.f;
			const uint16_t *hp = (*home)->data();
			// pixel coordinates relative to the home tile's corner
			const double fx = (tx - double(hx)) * px - 0.5, fy = (ty - double(hy)) * px - 0.5;
			const double x0 = std::floor(fx), y0 = std::floor(fy);
			const float ax = float(fx - x0), ay = float(fy - y0);
			const int ix = int(x0), iy = int(y0);
			float wx[4], wy[4];
			{
				const auto weights = [](float t, float *w) {
					const float u = 1 - t;
					w[0] = u * u * u / 6; w[1] = (3 * t * t * t - 6 * t * t + 4) / 6; w[2] = (3 * u * u * u - 6 * u * u + 4) / 6; w[3] = t * t * t / 6;
				};
				weights(ax, wx); weights(ay, wy);
			}
			if (ix >= 1 && iy >= 1 && ix + 2 < px && iy + 2 < px)
			{
				float sum = 0;
				for (int j = 0; j < 4; ++j)
				{
					const uint16_t *r = hp + size_t(iy - 1 + j) * px + (ix - 1);
					sum += wy[j] * (float(r[0]) * wx[0] + float(r[1]) * wx[1] + float(r[2]) * wx[2] + float(r[3]) * wx[3]);
				}
				return sum;
			}
			// on the tile's rim: reach into the neighbours, or stay on the rim where they are not loaded
			const auto at = [&](int x, int y) -> float {
				const int64_t dx = x < 0 ? -1 : (x >= px ? 1 : 0), dy = y < 0 ? -1 : (y >= px ? 1 : 0);
				if (dx == 0 && dy == 0)
					return float(hp[size_t(y) * px + x]);
				const auto it = tiles.find(key(z, (((hx + dx) % int64_t(n)) + int64_t(n)) % int64_t(n), hy + dy));
				if (hy + dy < 0 || hy + dy >= int64_t(n) || it == tiles.end())
					return float(hp[size_t(y < 0 ? 0 : (y >= px ? px - 1 : y)) * px + (x < 0 ? 0 : (x >= px ? px - 1 : x))]);
				if (!it->second || it->second->empty())
					return 0.f;
				return float((*it->second)[size_t(y - dy * px) * px + size_t(x - dx * px)]);
			};
			float sum = 0;
			for (int j = 0; j < 4; ++j)
				for (int i = 0; i < 4; ++i)
					sum += wy[j] * wx[i] * at(ix - 1 + i, iy - 1 + j);
			return sum;
		}
		return 0.f;
	}
};

struct Vec3 { double x, y, z; };
inline Vec3 operator+(Vec3 a, Vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Vec3 operator*(Vec3 a, double k) { return { a.x * k, a.y * k, a.z * k }; }
inline double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }

struct View3D
{
	// inputs
	double pitch_deg = 90; // 90 = straight down (identical to the game's 2D view), smaller = flatter
	double yaw_deg = 0;    // 0 = north up, positive turns the camera clockwise (the map appears to turn the other way)
	double fov_deg = 45;   // vertical field of view
	double exaggeration = 2.0;
	double shift_x = 0, shift_y = 0; // the point looked at, metres from the middle of the game's view (0, 0: that middle itself)
	bool first_person = false;       // the eye stands on the ground at that point instead, and looks about
	double look_deg = 0;             // ... this far up (negative: down) from level
	double eye_m = 1.7;              // ... this high above the ground, real metres
	double stand = 0;                // ... standing this high above the land (on a platform, in a car: scene units, as the terrain's heights)
	bool third_person = false;       // ... and seen from behind: the eye `tp_m` real metres back from the head along the view, looking at it
	double tp_m = 4.5;
	// derived
	Vec3 eye{}, right{}, up{}, fwd{};
	double tan_half = 0, aspect = 1, dist = 0, height = 0, zscale = 1, target_z = 0;
	float vp[16] = {}; // row-major, for column vectors: clip = vp * (x, y, z, 1)
	double half_w = 0, half_h = 0; // half extent of the 2D view on the ground, metres
	// what the 3D view's ranges and levels of detail are taken from (shadows, the railway model's
	// steps, clouds, ripples): the 2D view's half extent; in the first person a fixed one (60 m high),
	// whatever the game's zoom (the wheel zooms the eye there, not the game)
	double range_w = 0, range_h = 0;
	double reach = 0;              // half size of the surrounding terrain that gets drawn, metres
	double zn = 1, zf = 2;         // the near and far planes
	double fog_dist = 0;

	// Framing: the map point at the centre of the 2D view stays at the centre of the screen, and
	// the bottom edge of the screen meets the ground a fixed distance `r` in front of it. At 90
	// degrees this is exactly the 2D view; tilting brings the camera down and in, so the
	// foreground is always the image the game has just drawn at full resolution.
	void setup(const Camera &cam, const Dem &dem)
	{
		const double rad = 0.017453292519943295;
		double lon, lat;
		mercator_to_lonlat(cam.Xc, cam.Yc, lon, lat);
		zscale = exaggeration / std::cos(lat * rad);
		half_w = cam.W / (2.0 * cam.s);
		half_h = cam.H / (2.0 * cam.s);
		range_w = half_w;
		range_h = half_h;
		aspect = cam.W / cam.H;
		const double phi = fov_deg * 0.5 * rad;
		tan_half = std::tan(phi);
		const double p = pitch_deg < 3 ? 3 : (pitch_deg > 90 ? 90 : pitch_deg);
		const double th = p * rad, ps = yaw_deg * rad;
		const double t = (p - 60.0) / 30.0;
		const double r = half_h * (0.8 + 0.2 * (t < 0 ? 0 : (t > 1 ? 1 : t)));
		const double cot_p = std::cos(th) / std::sin(th), cot_pp = std::cos(th + phi) / std::sin(th + phi);
		height = r / (cot_p - cot_pp);
		dist = height / std::sin(th);
		reach = 12.0 * half_w;
		fog_dist = 0.62 * reach;
		target_z = double(dem.sample(cam.Xc + shift_x, cam.Yc + shift_y)) * zscale;
		if (first_person)
		{
			// standing at the middle of the view: as high above the land as asked (above the highest of
			// it a few metres round, so as not to stand in a slope), looking out, up or down
			const double ls = zscale / (exaggeration > 1e-6 ? exaggeration : 1.0); // Mercator metres per real metre
			const double el = (look_deg < -85 ? -85 : (look_deg > 85 ? 85 : look_deg)) * rad;
			double land = target_z;
			for (int k = 0; k < 4; ++k)
				land = std::max(land, double(dem.sample(cam.Xc + shift_x + ((k & 1) ? 6.0 : -6.0) * ls, cam.Yc + shift_y + ((k & 2) ? 6.0 : -6.0) * ls)) * zscale);
			eye = { shift_x, shift_y, land + stand + eye_m * ls };
			fwd = { std::sin(ps) * std::cos(el), std::cos(ps) * std::cos(el), std::sin(el) };
			right = { std::cos(ps), -std::sin(ps), 0 };
			up = cross(right, fwd);
			if (third_person)
			{
				// behind the figure's head, along the view, a little above it; never under the land there
				const Vec3 head{ shift_x, shift_y, target_z + stand + 1.45 * ls };
				eye = head - fwd * (tp_m * ls) + Vec3{ 0, 0, (0.25 + 0.12 * std::max(0.0, tp_m - 4.5)) * ls }; // (further back, higher too)
				const double under = double(dem.sample(cam.Xc + eye.x, cam.Yc + eye.y)) * zscale + 0.6 * ls;
				if (eye.z < under)
					eye.z = under;
			}
			height = eye.z - target_z;
			range_h = 60.0 * ls;
			range_w = range_h * aspect;
			dist = range_h; // (how far off the rest takes the view to be)
			reach = std::max(12.0 * range_w, 20000.0 * ls);
			fog_dist = 0.62 * reach;
			zn = std::max(0.5, 0.25 * eye_m) * ls;
			zf = reach * 3.0;
			make_vp();
			return;
		}
		fwd = { std::sin(ps) * std::cos(th), std::cos(ps) * std::cos(th), -std::sin(th) };
		right = { std::cos(ps), -std::sin(ps), 0 };
		up = cross(right, fwd);
		const Vec3 target{ shift_x, shift_y, target_z };
		eye = target - fwd * dist;
		// Close in and low down the eye is only metres above the level of what it looks at, and
		// on a slope the ground where the eye stands is higher than that: the eye would be inside
		// the hill, looking at the land from underneath. So the eye is lifted until it is clear
		// of the ground under it and can see its target over the ground between, and looks down
		// at the target from there.
		{
			const double clear = std::max(2.5 * zscale, 0.03 * dist);
			double lift = 0;
			for (double t : { 0.0, 0.2, 0.4, 0.6, 0.8 })
			{
				const double gx = target.x + (eye.x - target.x) * (1 - t), gy = target.y + (eye.y - target.y) * (1 - t);
				const double ground = double(dem.sample(cam.Xc + gx, cam.Yc + gy)) * zscale + clear * (1 - t);
				const double line = eye.z + (target_z - eye.z) * t;
				if (ground > line)
					lift = std::max(lift, (ground - line) / (1 - t));
			}
			if (lift > 0)
			{
				eye.z += lift;
				const Vec3 d = target - eye;
				const double len = std::sqrt(dot(d, d));
				fwd = d * (1.0 / len);
				up = cross(right, fwd);
				dist = len;
				height = eye.z - target_z;
			}
		}
		// What the eye sees decides how far the land is drawn, not the 2D view's size alone: a low view
		// close in looks out to the horizon (as far as it is from that height, 8 to 40 km), and the land
		// reaches that far; looking down it is the 2D view's surroundings as before.
		reach = std::max(reach, 1.08 * sees_to(horizon()));
		fog_dist = 0.62 * reach;
		zn = dist * 0.05; zf = dist + reach * 3.0;
		make_vp();
	}
	// Mercator metres per real metre across the ground
	double ground_scale() const { return exaggeration > 1e-6 ? zscale / exaggeration : 1.0; }
	// How far (Mercator metres, across the ground from the eye) the horizon is from the eye's height
	// above what it looks at (a little further: the hills beyond rise over it), 8 to 40 km.
	double horizon() const
	{
		const double ls = ground_scale();
		const double h = std::max(2.0, (eye.z - target_z) / std::max(ls, 1e-9)); // real metres (the eye's height is not exaggerated with the land)
		const double d = 1.6 * std::sqrt(2.0 * 6371000.0 * h);
		return (d < 8000.0 ? 8000.0 : (d > 40000.0 ? 40000.0 : d)) * ls;
	}
	// How far from the middle of the view (across the ground, Mercator metres) the ground the eye
	// sees reaches: where the screen's corners and the middle of its top edge meet the ground (the
	// level of the point looked at), no further than `cap` from the eye across the ground (a ray that
	// meets it beyond that, or above the horizon, is taken that far).
	double sees_to(double cap) const
	{
		double most = std::sqrt(eye.x * eye.x + eye.y * eye.y);
		for (double sx : { -1.0, 0.0, 1.0 })
			for (double sy : { -1.0, 1.0 })
			{
				double gx, gy;
				ground_along(sx, sy, cap, gx, gy);
				most = std::max(most, std::sqrt(gx * gx + gy * gy));
			}
		return most;
	}
	// The ground the eye sees, as a box (relative to the middle of the view), no further than `cap`
	// from the eye across the ground; with the eye's own place in it.
	void ground_box(double cap, double &x0, double &y0, double &x1, double &y1) const
	{
		x0 = x1 = eye.x;
		y0 = y1 = eye.y;
		for (double sx : { -1.0, 0.0, 1.0 })
			for (double sy : { -1.0, 0.0, 1.0 })
			{
				double gx, gy;
				ground_along(sx, sy, cap, gx, gy);
				x0 = std::min(x0, gx); x1 = std::max(x1, gx);
				y0 = std::min(y0, gy); y1 = std::max(y1, gy);
			}
	}
	// where the ray through the screen at (sx, sy) (-1..1 each way) meets the ground, as far as `cap`
	void ground_along(double sx, double sy, double cap, double &gx, double &gy) const
	{
		const Vec3 d = fwd + right * (sx * aspect * tan_half) + up * (sy * tan_half);
		const double hl = std::sqrt(d.x * d.x + d.y * d.y);
		double t = hl > 1e-9 ? cap / hl : 0.0;
		// (the plane looked at, or one a metre under the eye when the eye is not above it: in the third person
		// the eye can stand lower than the spot it looks at, and a ray would meet that plane behind it)
		const double drop = std::max(eye.z - target_z, ground_scale());
		if (d.z < -1e-9)
			t = std::min(t, -drop / d.z);
		gx = eye.x + d.x * t;
		gy = eye.y + d.y * t;
	}
	// how far (across the ground) a spot (relative to the middle of the view) is from the eye
	double from_eye(double x, double y) const { return std::sqrt((x - eye.x) * (x - eye.x) + (y - eye.y) * (y - eye.y)); }
	// How far from the eye (across the ground, Mercator metres) the railway model and the buildings
	// are drawn: as far as the eye sees the ground, up to 12 km (the far ribbons go on beyond it);
	// looking straight down, the 2D view's corners and a little more. `lat_scale`: Mercator metres
	// per real metre. (Until the 3D camera was its own, it was three to four of the 2D view's half
	// widths from the view's middle, whatever the eye saw: close in and looking out over the land,
	// the railway ended a few hundred metres off, and a station there was gone as soon as the 2D
	// map was zoomed out a little.)
	double models_reach(double lat_scale) const
	{
		const double cap = 12000.0 * lat_scale;
		double seen = 1.25 * std::max(half_w, half_h);
		for (double sx : { -1.0, 0.0, 1.0 })
			for (double sy : { -1.0, 1.0 })
			{
				double gx, gy;
				ground_along(sx, sy, cap, gx, gy);
				seen = std::max(seen, from_eye(gx, gy));
			}
		return std::min(seen * 1.08, cap);
	}
	void make_vp()
	{
		// view rows: right, up, -fwd ; then a right-handed perspective with depth 0..1
		const double v[3][4] = {
			{ right.x, right.y, right.z, -dot(right, eye) },
			{ up.x, up.y, up.z, -dot(up, eye) },
			{ -fwd.x, -fwd.y, -fwd.z, dot(fwd, eye) } };
		const double px = 1.0 / (aspect * tan_half), py = 1.0 / tan_half;
		const double a = zf / (zn - zf), b = zn * zf / (zn - zf);
		for (int c = 0; c < 4; ++c)
		{
			vp[0 * 4 + c] = float(px * v[0][c]);
			vp[1 * 4 + c] = float(py * v[1][c]);
			vp[2 * 4 + c] = float(a * v[2][c] + (c == 3 ? b : 0));
			vp[3 * 4 + c] = float(-v[2][c]);
		}
	}

	// Ground point (camera-relative x, y on the plane through the orbit target) under a logical
	// pixel, y measured down from the top. Rays at or above the horizon are sent far away along
	// their heading instead of to infinity.
	void screen_to_ground(double px, double py, double W, double H, double &gx, double &gy) const
	{
		const double nx = px / W * 2.0 - 1.0, ny = 1.0 - py / H * 2.0;
		Vec3 d = fwd + right * (nx * aspect * tan_half) + up * (ny * tan_half);
		const double horiz = std::sqrt(d.x * d.x + d.y * d.y);
		// (the plane looked at, or one a metre under the eye when the eye is not above it: below the plane, a ray
		// would meet it behind the eye)
		const double drop = std::max(eye.z - target_z, ground_scale());
		const double min_drop = horiz * (drop / (reach * 2.0)); // do not reach beyond twice the drawn terrain
		if (d.z > -min_drop)
			d.z = -min_drop > -1e-9 ? -1e-9 : -min_drop;
		const double t = -drop / d.z;
		gx = eye.x + d.x * t;
		gy = eye.y + d.y * t;
	}

	// The inverse of vp (row-major), for turning depth back into places.
	void inverse_vp(float out[16]) const
	{
		double m[16], inv[16];
		for (int i = 0; i < 16; ++i)
			m[i] = vp[i];
		inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
		inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
		inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
		inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
		inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
		inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
		inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
		inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
		inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
		inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
		inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
		inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
		inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
		inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
		inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
		inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
		double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
		det = std::fabs(det) > 1e-300 ? 1.0 / det : 0.0;
		for (int i = 0; i < 16; ++i)
			out[i] = float(inv[i] * det);
	}

	// Clip-space position of a camera-relative point. Returns false behind the camera.
	bool clip(const Vec3 &p, double out[4]) const
	{
		for (int r = 0; r < 4; ++r)
			out[r] = double(vp[r * 4 + 0]) * p.x + double(vp[r * 4 + 1]) * p.y + double(vp[r * 4 + 2]) * p.z + double(vp[r * 4 + 3]);
		return out[3] > 1e-6;
	}
};

// One of the shadow maps: a square of the scene seen from the sun, flat on (no perspective).
// `vp` takes a camera-relative point to the map's clip space (row-major, for column vectors);
// `rows` take it to the map's texture coordinates (u, v from 0 to 1, v down) and its depth
// (0 nearest the sun). `sun`: unit vector towards the sun. `centre`: the middle of the square,
// camera-relative; `abs_x`, `abs_y`: where the camera's origin is on the map, so that the
// square can be laid on a grid fixed to the world (a map that slides by fractions of a texel
// as the view moves makes every shadow edge crawl). `radius`: half the square's side.
// `depth`: how far towards and away from the sun the map reaches from the centre.
struct ShadowCascade
{
	float vp[16] = {};
	float rows[3][4] = {};
	float texel = 0; // the world size of one of its texels
};
inline ShadowCascade shadow_cascade(const Vec3 &sun, const Vec3 &centre, double abs_x, double abs_y, double radius, double depth, int size)
{
	ShadowCascade c;
	Vec3 X = cross(Vec3{ 0, 0, 1 }, sun);
	const double xl = std::sqrt(dot(X, X));
	X = xl > 1e-6 ? X * (1.0 / xl) : Vec3{ 1, 0, 0 };
	const Vec3 Y = cross(sun, X);
	const double texel = 2.0 * radius / double(size);
	// the centre, measured on the world's own grid of texels
	const Vec3 origin{ abs_x, abs_y, 0 };
	const double cu = std::round((dot(centre, X) + dot(origin, X)) / texel) * texel - dot(origin, X);
	const double cv = std::round((dot(centre, Y) + dot(origin, Y)) / texel) * texel - dot(origin, Y);
	const double cl = dot(centre, sun);
	const double r0[4] = { X.x / radius, X.y / radius, X.z / radius, -cu / radius };
	const double r1[4] = { Y.x / radius, Y.y / radius, Y.z / radius, -cv / radius };
	const double r2[4] = { -sun.x / (2 * depth), -sun.y / (2 * depth), -sun.z / (2 * depth), (depth + cl) / (2 * depth) };
	for (int i = 0; i < 4; ++i)
	{
		c.vp[i] = float(r0[i]); c.vp[4 + i] = float(r1[i]); c.vp[8 + i] = float(r2[i]); c.vp[12 + i] = i == 3 ? 1.f : 0.f;
		c.rows[0][i] = float(r0[i] * 0.5 + (i == 3 ? 0.5 : 0));
		c.rows[1][i] = float(-r1[i] * 0.5 + (i == 3 ? 0.5 : 0));
		c.rows[2][i] = float(r2[i]);
	}
	c.texel = float(texel);
	return c;
}

// For the ground under the 2D view `u, v` address the captured image. For the surrounding
// terrain `u` carries the raw elevation in metres (used to pick a fallback colour).
struct TerrainVertex { float x, y, z, u, v, nx, ny, nz; };

// A grid over a rectangle of ground centred on the camera, lifted by elevation.
// `warp` > 1 packs the grid lines towards the centre (finer near the view, coarser far away).
inline void build_grid(const Camera &cam, const Dem &dem, const View3D &view, double ext_x, double ext_y, int nx, int ny, bool image_uv, double warp, std::vector<TerrainVertex> &out)
{
	out.resize(size_t(nx + 1) * (ny + 1));
	std::vector<float> raw(out.size());
	std::vector<double> xs(size_t(nx) + 1), ys(size_t(ny) + 1);
	const auto place = [warp](double t) { const double a = t * 2 - 1; return (a < 0 ? -1.0 : 1.0) * std::pow(std::fabs(a), warp); };
	for (int i = 0; i <= nx; ++i) xs[size_t(i)] = place(double(i) / nx) * ext_x;
	for (int j = 0; j <= ny; ++j) ys[size_t(j)] = -place(double(j) / ny) * ext_y; // rows run north to south
	for (int j = 0; j <= ny; ++j)
		for (int i = 0; i <= nx; ++i)
			raw[size_t(j) * (nx + 1) + i] = dem.sample(cam.Xc + xs[size_t(i)], cam.Yc + ys[size_t(j)]);
	const double zs = view.zscale;
	for (int j = 0; j <= ny; ++j)
		for (int i = 0; i <= nx; ++i)
		{
			const size_t k = size_t(j) * (nx + 1) + i;
			const int i0 = i > 0 ? i - 1 : i, i1 = i < nx ? i + 1 : i, j0 = j > 0 ? j - 1 : j, j1 = j < ny ? j + 1 : j;
			// slope along +x (east) and +y (north)
			const double sx = (raw[size_t(j) * (nx + 1) + i1] - raw[size_t(j) * (nx + 1) + i0]) * zs / (xs[size_t(i1)] - xs[size_t(i0)]);
			const double sy = (raw[size_t(j0) * (nx + 1) + i] - raw[size_t(j1) * (nx + 1) + i]) * zs / (ys[size_t(j0)] - ys[size_t(j1)]);
			const double len = std::sqrt(sx * sx + sy * sy + 1);
			// surroundings carry the raw elevation for colouring; -1 marks "no data here"
			const float elev = dem.known(cam.Xc + xs[size_t(i)], cam.Yc + ys[size_t(j)]) ? raw[k] : -1.f;
			out[k] = { float(xs[size_t(i)]), float(ys[size_t(j)]), float(raw[k] * zs),
				image_uv ? float(double(i) / nx) : elev, image_uv ? float(double(j) / ny) : 0.f,
				float(-sx / len), float(-sy / len), float(1 / len) };
		}
}

// Ground heights (metres of elevation) on a uniform n x n grid over [-ext, ext]^2 around the
// map point (X, Y) (row 0 = north), for shadow tracing in the pixel shader. Returns the highest.
inline float build_height_field(const Dem &dem, double X, double Y, double ext, int n, std::vector<float> &out)
{
	out.resize(size_t(n) * n);
	float top = -1e30f;
	for (int j = 0; j < n; ++j)
		for (int i = 0; i < n; ++i)
		{
			const double x = ((i + 0.5) / n * 2 - 1) * ext, y = (1 - (j + 0.5) / n * 2) * ext;
			const float h = dem.sample(X + x, Y + y);
			out[size_t(j) * n + i] = h;
			if (h > top) top = h;
		}
	return top;
}

// The ground the 2D view shows, textured with the image the game drew for it.
inline void build_terrain(const Camera &cam, const Dem &dem, const View3D &view, int nx, int ny, std::vector<TerrainVertex> &out)
{
	build_grid(cam, dem, view, view.half_w, view.half_h, nx, ny, true, 1.0, out);
}

// The terrain around it, out to `view.reach`.
inline void build_surroundings(const Camera &cam, const Dem &dem, const View3D &view, int n, std::vector<TerrainVertex> &out)
{
	build_grid(cam, dem, view, view.reach, view.reach, n, n, false, 1.7, out);
}

inline void build_grid_indices(int nx, int ny, std::vector<uint32_t> &out)
{
	out.clear();
	out.reserve(size_t(nx) * ny * 6);
	for (int j = 0; j < ny; ++j)
		for (int i = 0; i < nx; ++i)
		{
			const uint32_t a = uint32_t(j * (nx + 1) + i), b = a + 1, c = a + uint32_t(nx + 1), d = c + 1;
			out.insert(out.end(), { a, c, b, b, c, d });
		}
}

// A square patch of ground remembered at low resolution: every frame the game's image is
// stamped into it, so places the player has looked at stay visible around the live view.
// Several of these are kept at different sizes (a fine one hugging the view, coarser ones
// reaching far out), so the ground next to the live image stays nearly as sharp as the image.
struct MemoryRegion
{
	bool valid = false;
	double Xa = 0, Ya = 0; // centre, Web-Mercator metres
	double L = 0;          // side length, metres
	double span = 6.0;     // side length in view widths

	double wanted_size(const Camera &cam) const { return span * cam.W / cam.s; }

	// Re-centre when the view has wandered off the middle or the zoom no longer suits the patch.
	bool stale(const Camera &cam) const
	{
		if (!valid)
			return true;
		const double ratio = wanted_size(cam) / L;
		return ratio < 0.6 || ratio > 1.7 || std::fabs(cam.Xc - Xa) > L / 6 || std::fabs(cam.Yc - Ya) > L / 6;
	}
	void recentre(const Camera &cam)
	{
		Xa = cam.Xc; Ya = cam.Yc; L = wanted_size(cam); valid = true;
	}
	// Pixel rectangle (x, y, width, height; y down) that a ground rectangle occupies in an
	// n-pixel-square texture of this region. `west`/`north` are the rectangle's top-left corner.
	void rect(double west, double north, double w, double h, int n, float out[4]) const
	{
		out[0] = float((west - (Xa - L * 0.5)) / L * n);
		out[1] = float(((Ya + L * 0.5) - north) / L * n);
		out[2] = float(w / L * n);
		out[3] = float(h / L * n);
	}
};

// World-anchored patterns (clouds, waves, trees) come in sizes that double from level to
// level. For a given zoom this picks the two neighbouring levels and how far the picture has
// moved from the first to the second. `unit` is the size at a view half-height of 1 km.
struct LodPair { double size_a = 0, size_b = 0, blend = 0, phase = 0; };
inline LodPair lod_pair(double half_h, double unit, double from = 0.3, double to = 0.7)
{
	LodPair r;
	const double l = std::log2(half_h / 1000.0), k = std::floor(l);
	r.phase = l - k;
	r.size_a = unit * std::pow(2.0, k);
	r.size_b = r.size_a * 2.0;
	const double t = (r.phase - from) / (to - from), c = t < 0 ? 0 : (t > 1 ? 1 : t);
	r.blend = c * c * (3 - 2 * c);
	return r;
}

// Zoomed out to the scale of a continent there is no relief left to see and nothing to fill
// the surroundings from, so the view eases back to the flat map: 0 below a half-width of
// 400 km, 1 (flat) from 1600 km on.
inline double flatten_for_width(double half_w)
{
	const double t = std::log2((half_w > 1.0 ? half_w : 1.0) / 400000.0) / 2.0, c = t < 0 ? 0 : (t > 1 ? 1 : t);
	return c * c * (3 - 2 * c);
}

// A low-poly tree in unit size: a four-sided trunk, an eighty-faced round crown (kind 1) and
// a conifer's three stacked cones (kind 2); the vertex shader keeps one of the two crowns.
// kind 0 = trunk. After the indices of that tree (`near_count` of them) come those of a simpler
// one for trees further off (the twenty-faced crown, one cone), in the same vertex buffer.
struct TreeVertex { float x, y, z, nx, ny, nz, kind; float u=0,v=0; };
#include "foliage_mesh.h"
inline void build_tree_mesh(std::vector<TreeVertex> &verts, std::vector<uint16_t> &idx, size_t *near_count = nullptr)
{
	build_leaf_tree_mesh(verts,idx,near_count);
}
inline void build_tree_mesh_legacy(std::vector<TreeVertex> &verts, std::vector<uint16_t> &idx, size_t *near_count = nullptr)
{
	verts.clear(); idx.clear();
	const float hw = 0.045f, top = 0.42f;
	const float cx[4] = { -hw, hw, hw, -hw }, cy[4] = { -hw, -hw, hw, hw };
	for (int i = 0; i < 4; ++i)
	{
		const float len = std::sqrt(cx[i] * cx[i] + cy[i] * cy[i]);
		verts.push_back({ cx[i], cy[i], 0.f, cx[i] / len, cy[i] / len, 0.f, 0.f });
		verts.push_back({ cx[i], cy[i], top, cx[i] / len, cy[i] / len, 0.f, 0.f });
	}
	for (uint16_t i = 0; i < 4; ++i)
	{
		const uint16_t a = uint16_t(i * 2), b = uint16_t(((i + 1) % 4) * 2);
		idx.insert(idx.end(), { a, b, uint16_t(a + 1), b, uint16_t(b + 1), uint16_t(a + 1) });
	}
	const float p = 1.618034f;
	const float ico[12][3] = { { -1, p, 0 }, { 1, p, 0 }, { -1, -p, 0 }, { 1, -p, 0 }, { 0, -1, p }, { 0, 1, p },
		{ 0, -1, -p }, { 0, 1, -p }, { p, 0, -1 }, { p, 0, 1 }, { -p, 0, -1 }, { -p, 0, 1 } };
	const uint16_t faces[20][3] = { { 0, 11, 5 }, { 0, 5, 1 }, { 0, 1, 7 }, { 0, 7, 10 }, { 0, 10, 11 }, { 1, 5, 9 }, { 5, 11, 4 },
		{ 11, 10, 2 }, { 10, 7, 6 }, { 7, 1, 8 }, { 3, 9, 4 }, { 3, 4, 2 }, { 3, 2, 6 }, { 3, 6, 8 }, { 3, 8, 9 },
		{ 4, 9, 5 }, { 2, 4, 11 }, { 6, 2, 10 }, { 8, 6, 7 }, { 9, 8, 1 } };
	// the round crown: the icosahedron with every face split in four, its corners on the sphere
	std::vector<std::array<float, 3>> pts;
	for (const auto &v : ico)
	{
		const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
		pts.push_back({ v[0] / len, v[1] / len, v[2] / len });
	}
	std::vector<std::array<uint16_t, 3>> tri;
	std::unordered_map<uint32_t, uint16_t> mid;
	const auto middle = [&](uint16_t a, uint16_t b) {
		const uint32_t key = a < b ? (uint32_t(a) << 16 | b) : (uint32_t(b) << 16 | a);
		const auto it = mid.find(key);
		if (it != mid.end())
			return it->second;
		float m[3] = { pts[a][0] + pts[b][0], pts[a][1] + pts[b][1], pts[a][2] + pts[b][2] };
		const float len = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
		pts.push_back({ m[0] / len, m[1] / len, m[2] / len });
		mid[key] = uint16_t(pts.size() - 1);
		return uint16_t(pts.size() - 1);
	};
	for (const auto &f : faces)
	{
		const uint16_t ab = middle(f[0], f[1]), bc = middle(f[1], f[2]), ca = middle(f[2], f[0]);
		tri.push_back({ f[0], ab, ca }); tri.push_back({ f[1], bc, ab }); tri.push_back({ f[2], ca, bc }); tri.push_back({ ab, bc, ca });
	}
	// The crown is a cluster of round lumps, one large and three smaller around and below it:
	// its outline is the bumpy cloud of a painted tree rather than a ball. Normals are the
	// lumps' own (smooth), so the light falls across it in soft shapes.
	static const float lumps[4][4] = { { 0.00f, 0.00f, 0.84f, 0.30f }, { 0.19f, 0.06f, 0.66f, 0.22f }, { -0.13f, 0.15f, 0.68f, 0.21f }, { -0.06f, -0.18f, 0.64f, 0.21f } };
	for (const auto &L : lumps)
	{
		const uint16_t base = uint16_t(verts.size());
		for (const auto &v : pts)
		{
			const float lump = 1.0f + 0.06f * std::sin(v[0] * 7.1f + v[1] * 3.3f + L[0] * 9.0f) * std::cos(v[2] * 5.7f + v[0] * 2.1f);
			verts.push_back({ L[0] + v[0] * L[3] * lump, L[1] + v[1] * L[3] * lump, L[2] + v[2] * L[3] * 1.12f * lump, v[0], v[1], v[2], 1.f });
		}
		for (const auto &t : tri)
			idx.insert(idx.end(), { uint16_t(base + t[0]), uint16_t(base + t[1]), uint16_t(base + t[2]) });
	}
	// the conifer: three cones, each narrower and higher than the one below
	for (int tier = 0; tier < 3; ++tier)
	{
		const float zb = 0.26f + 0.25f * tier, zt = zb + 0.46f, r = 0.30f - 0.075f * tier, h = zt - zb;
		const uint16_t ring = uint16_t(verts.size());
		const int seg = 9;
		const float nl = std::sqrt(h * h + r * r);
		for (int k = 0; k < seg; ++k)
		{
			const float a = 6.2831853f * k / seg, ca2 = std::cos(a), sa = std::sin(a);
			verts.push_back({ ca2 * r, sa * r, zb, ca2 * h / nl, sa * h / nl, r / nl, 2.f });
		}
		const uint16_t apex = uint16_t(verts.size());
		verts.push_back({ 0.f, 0.f, zt, 0.f, 0.f, 1.f, 2.f });
		const uint16_t under = uint16_t(verts.size());
		verts.push_back({ 0.f, 0.f, zb, 0.f, 0.f, -1.f, 2.f });
		for (int k = 0; k < seg; ++k)
		{
			const uint16_t a = uint16_t(ring + k), b = uint16_t(ring + (k + 1) % seg);
			idx.insert(idx.end(), { a, b, apex, b, a, under });
		}
	}
	if (near_count != nullptr)
		*near_count = idx.size();
	// the simpler tree: the same trunk, the icosahedron's own twelve corners, one cone
	for (uint16_t i = 0; i < 4; ++i)
	{
		const uint16_t a = uint16_t(i * 2), b = uint16_t(((i + 1) % 4) * 2);
		idx.insert(idx.end(), { a, b, uint16_t(a + 1), b, uint16_t(b + 1), uint16_t(a + 1) });
	}
	for (const auto &L : lumps)
	{
		// the lumps as bare icosahedra
		const uint16_t base = uint16_t(verts.size());
		for (int k = 0; k < 12; ++k)
			verts.push_back({ L[0] + pts[size_t(k)][0] * L[3], L[1] + pts[size_t(k)][1] * L[3], L[2] + pts[size_t(k)][2] * L[3] * 1.12f, pts[size_t(k)][0], pts[size_t(k)][1], pts[size_t(k)][2], 1.f });
		for (const auto &f : faces)
			idx.insert(idx.end(), { uint16_t(base + f[0]), uint16_t(base + f[1]), uint16_t(base + f[2]) });
	}
	{
		const float zb = 0.26f, zt = 1.20f, r = 0.30f, h = zt - zb, nl = std::sqrt(h * h + r * r);
		const uint16_t ring = uint16_t(verts.size());
		const int seg = 7;
		for (int k = 0; k < seg; ++k)
		{
			const float a = 6.2831853f * k / seg, ca2 = std::cos(a), sa = std::sin(a);
			verts.push_back({ ca2 * r, sa * r, zb, ca2 * h / nl, sa * h / nl, r / nl, 2.f });
		}
		const uint16_t apex = uint16_t(verts.size());
		verts.push_back({ 0.f, 0.f, zt, 0.f, 0.f, 1.f, 2.f });
		for (int k = 0; k < seg; ++k)
			idx.insert(idx.end(), { uint16_t(ring + k), uint16_t(ring + (k + 1) % seg), apex });
	}
}

// The grid of tree cells covering the live image at one level, anchored to the world.
struct TreeGrid
{
	double cell = 0;              // cell size, metres
	double origin_x = 0, origin_y = 0; // first cell's corner relative to the camera centre
	int cols = 0, rows = 0;
	float hash_x = 0, hash_y = 0; // the first cell's index, wrapped to the pattern period
	float period = 0;             // cells after which the pattern of trees repeats
};

// Tree cells subdivide the map's own tile grid: the nearest power-of-two fraction of a
// zoom-14 tile to the size asked for.
inline double tree_cell(double wanted)
{
	const double tile = kWorld / 16384.0;
	const double n = std::pow(2.0, std::round(std::log2(tile / wanted)));
	return tile / (n < 8.0 ? 8.0 : n);
}
// Which trees are drawn at a zoom. A real tree is `real_px` tall on screen; when that is
// less than `want_px`, one tree in four is drawn at twice the size, then one in sixteen, and
// so on (`level`), with `blend` 0..1 on the way to the next level. Past `max_level` nothing
// grows any more and `fade` takes the trees out over one more level.
struct TreeLevel { int level = 0; double blend = 0, fade = 1; };
inline TreeLevel tree_level(double real_px, double want_px, int max_level)
{
	TreeLevel r;
	double l = real_px > 1e-9 ? std::log2(want_px / real_px) : double(max_level + 1);
	if (l <= 0)
		return r;
	if (l >= max_level)
	{
		const double t = l - max_level, c = t > 1 ? 1 : t;
		r.level = max_level;
		r.fade = 1.0 - c * c * (3 - 2 * c);
		return r;
	}
	r.level = int(std::floor(l));
	r.blend = l - r.level;
	return r;
}

// `period`: cells after which the pattern repeats (kept even, so a cell's quarter in the next
// coarser grid does not depend on where the wrap falls).
inline TreeGrid tree_grid(const Camera &cam, double half_w, double half_h, double cell, double period)
{
	TreeGrid g;
	g.cell = cell;
	g.period = float(period);
	const double ix = std::floor((cam.Xc - half_w) / cell), iy = std::floor((cam.Yc - half_h) / cell);
	g.origin_x = ix * cell - cam.Xc;
	g.origin_y = iy * cell - cam.Yc;
	g.cols = int(std::ceil(2 * half_w / cell)) + 2;
	g.rows = int(std::ceil(2 * half_h / cell)) + 2;
	g.hash_x = float(ix - std::floor(ix / g.period) * g.period);
	g.hash_y = float(iy - std::floor(iy / g.period) * g.period);
	return g;
}

// Trees by distance from the eye (step 18): around the eye's spot on the ground, rings. In the
// first, out to where a real tree is `want_px` pixels tall, every tree at its real size; in the
// next, out to twice that, one in four at twice the size; and so on up to `max_level`, whose
// ring reaches twice as far and fades the trees out. So a tree's size on screen hardly depends
// on the zoom, the foreground of a low view has real trees, and the trees reach as far as the
// land is seen (the grid used to cover only the game's own picture).
// A ring's grid is the part of the level's world-fixed grid that covers the ring's square and
// the visible ground: at most `budget` cells, and no more than its square root along a side
// (the field the cells are worked out in is that many texels square).
// A ring reaches only as far as its cells do: where the visible ground in its square is wider
// than that, its band ends sooner, and the next level (cells twice as large) takes over from
// there. (Until step 31 a ring too big for its cells was cut down to the part nearest the eye,
// which for every level but the first lay inside the band of the levels before it: those
// levels drew nothing, the farthest, fading one included, and between the first ring and the
// woods painted on the land there was no level at all.)
struct TreeRing
{
	int level = 0;
	double cell = 0, origin_x = 0, origin_y = 0; // the first cell's south-west corner, relative to the camera
	int cols = 0, rows = 0;
	float hash_x = 0, hash_y = 0, period = 2;    // the first cell's index, wrapped to the pattern period
	double r_in = 0, r_out = 0;
	bool last = false;
};
inline int tree_rings(const Camera &cam, const View3D &view, double merc, double px_at, double want_px, int max_level, int budget, TreeRing *out)
{
	// the visible ground's bounding box
	double bx0 = 1e30, by0 = 1e30, bx1 = -1e30, by1 = -1e30;
	for (int j = 0; j <= 8; ++j)
		for (int i = 0; i <= 8; ++i)
		{
			double gx = 0, gy = 0;
			view.screen_to_ground(cam.W * i / 8.0, cam.H * j / 8.0, cam.W, cam.H, gx, gy);
			bx0 = std::min(bx0, gx); bx1 = std::max(bx1, gx); by0 = std::min(by0, gy); by1 = std::max(by1, gy);
		}
	const double ex = view.eye.x, ey = view.eye.y;
	const int side = std::max(1, int(std::floor(std::sqrt(double(budget)))));
	// the cells of a level's grid over the visible ground within `R` of the eye
	const auto span = [&](double R, double cell, int64_t &ix0, int64_t &ix1, int64_t &iy0, int64_t &iy1) {
		const double x0 = std::max(bx0, ex - R), x1 = std::min(bx1, ex + R), y0 = std::max(by0, ey - R), y1 = std::min(by1, ey + R);
		if (x1 <= x0 || y1 <= y0)
			return false;
		ix0 = int64_t(std::floor((cam.Xc + x0) / cell)); ix1 = int64_t(std::ceil((cam.Xc + x1) / cell));
		iy0 = int64_t(std::floor((cam.Yc + y0) / cell)); iy1 = int64_t(std::ceil((cam.Yc + y1) / cell));
		return true;
	};
	const auto fits = [&](double R, double cell) {
		int64_t ix0, ix1, iy0, iy1;
		if (!span(R, cell, ix0, ix1, iy0, iy1))
			return true;
		return ix1 - ix0 <= side && iy1 - iy0 <= side && (ix1 - ix0) * (iy1 - iy0) <= budget;
	};
	int n = 0;
	double reached = 0; // where the rings so far end
	for (int l = 0; l <= max_level; ++l)
	{
		const double d = 11.0 * std::ldexp(1.0, l) * merc * px_at / want_px;
		TreeRing r;
		r.level = l;
		r.last = l == max_level;
		r.cell = tree_cell(13.0 * merc) * std::ldexp(1.0, l);
		r.r_in = reached;
		// as far as the level is meant to reach, or as far as its cells cover the visible ground
		double R = std::max(r.r_in, r.last ? 2.0 * d : d);
		if (!fits(R, r.cell))
		{
			double lo = r.r_in, hi = R;
			for (int it = 0; it < 40; ++it)
			{
				const double m = 0.5 * (lo + hi);
				(fits(m, r.cell) ? lo : hi) = m;
			}
			R = lo;
		}
		r.r_out = R;
		reached = R;
		int64_t ix0, ix1, iy0, iy1;
		if (r.r_out <= r.r_in || !span(r.r_out, r.cell, ix0, ix1, iy0, iy1))
			continue;
		// (a guard only: the band was chosen to fit)
		const auto trim = [&](int64_t &a0, int64_t &a1, double e, int64_t keep) {
			if (a1 - a0 <= keep)
				return;
			int64_t st = int64_t(std::floor(e - keep * 0.5));
			st = std::max(a0, std::min(st, a1 - keep));
			a0 = st;
			a1 = st + keep;
		};
		trim(ix0, ix1, (cam.Xc + ex) / r.cell, side);
		trim(iy0, iy1, (cam.Yc + ey) / r.cell, std::min<int64_t>(side, std::max<int64_t>(1, budget / std::max<int64_t>(1, ix1 - ix0))));
		r.cols = int(ix1 - ix0);
		r.rows = int(iy1 - iy0);
		if (r.cols <= 0 || r.rows <= 0)
			continue;
		r.origin_x = double(ix0) * r.cell - cam.Xc;
		r.origin_y = double(iy0) * r.cell - cam.Yc;
		r.period = float(4096.0 / std::ldexp(1.0, l));
		r.hash_x = float(double(ix0) - std::floor(double(ix0) / r.period) * r.period);
		r.hash_y = float(double(iy0) - std::floor(double(iy0) / r.period) * r.period);
		out[n++] = r;
	}
	return n;
}

// Zoomed out, a low view shows the flat image laid out far into the distance, and what lies
// close in front is many times larger than the game drew it (labels become slabs of blurred
// letters). So the view is raised the further it is zoomed out: up to a half width of 1.5 km
// it is as the player set it, at 60 km it is at least 55 degrees.
inline double least_pitch_for_width(double half_w)
{
	const double t = (std::log10(half_w > 1.0 ? half_w : 1.0) - std::log10(1500.0)) / (std::log10(60000.0) - std::log10(1500.0));
	const double c = t < 0 ? 0 : (t > 1 ? 1 : t);
	return 55.0 * c * c * (3 - 2 * c);
}

// Camera-relative panning with a compass-only game. `held` is what the player holds, as
// screen directions: bit 0 forward, 1 back, 2 left, 3 right. The result is what the game
// should see as compass keys: bit 0 north, 1 south, 2 west, 3 east. In-between headings are
// made by holding the nearer compass key and tapping the other for a share of the frames;
// `duty` carries that share from frame to frame.
inline int compass_keys(int held, double yaw_deg, double &duty)
{
	const double ps = yaw_deg * 0.017453292519943295;
	const double fwd = ((held & 1) ? 1.0 : 0.0) - ((held & 2) ? 1.0 : 0.0);
	const double side = ((held & 8) ? 1.0 : 0.0) - ((held & 4) ? 1.0 : 0.0);
	const double e = fwd * std::sin(ps) + side * std::cos(ps), n = fwd * std::cos(ps) - side * std::sin(ps);
	const double ae = std::fabs(e), an = std::fabs(n);
	if (ae < 1e-6 && an < 1e-6)
		return 0;
	const int key_e = e > 0 ? 8 : 4, key_n = n > 0 ? 1 : 2;
	const double major = ae > an ? ae : an, minor = ae > an ? an : ae;
	int want = ae > an ? key_e : key_n;
	duty += minor / major;
	if (duty >= 1.0)
	{
		duty -= 1.0;
		want |= ae > an ? key_n : key_e;
	}
	return want;
}

// Sun direction for a clock time in hours: rises due east at 6, culminates in the south, sets at 18.
// (A plain day, kept for the tests and for when the place is not known.)
inline Vec3 sun_direction(double hours)
{
	const double a = (hours - 6.0) / 24.0 * 6.283185307179586;
	return { std::cos(a), -0.5 * std::sin(a), 0.866 * std::sin(a) };
}

// The local clock's offset from UTC at a place on a day of the year (1..366), as clocks there are
// set: the standard zone by the longitude (15 degrees an hour), and summer time where it is kept
// (North America and Europe from mid-March or late March to early November or late October; the
// south of Australia, New Zealand and the south of South America from October to early April).
inline double clock_offset_hours(double lat, double lon, int doy)
{
	double tz = std::round(lon / 15.0);
	// where the zones are not those of the longitude
	if (lat > 35.0 && lat < 72.0 && lon > -11.0 && lon < 40.0)
	{
		if ((lat > 49.8 && lon < 1.8) || lon < -6.2) tz = 0.0;           // Britain, Ireland, Portugal
		else if (lon < 22.5) tz = 1.0;                                    // central European time
		else tz = (lat < 42.5 && lon > 26.0) ? 3.0 : 2.0;               // eastern Europe; Turkey
	}
	else if (lat > 18.0 && lat < 54.0 && lon > 73.0 && lon < 135.0 && !(lat > 33.0 && lon > 124.0))
		tz = 8.0;                                                         // China
	else if (lat > 33.0 && lat < 43.0 && lon >= 124.0 && lon < 132.0)
		tz = 9.0;                                                         // Korea
	else if (lat > 6.0 && lat < 36.0 && lon > 68.0 && lon < 97.5)
		tz = 5.5;                                                         // India
	if (lat > 25.0 && lat < 72.0)
	{
		if (lon < -30.0)
			tz += (doy >= 70 && doy < 306) ? 1.0 : 0.0; // second Sunday of March .. first Sunday of November
		else if (lon < 45.0)
			tz += (doy >= 87 && doy < 301) ? 1.0 : 0.0; // last Sunday of March .. last Sunday of October
	}
	else if (lat < -25.0 && (lon > 110.0 || lon < -60.0))
		tz += (doy < 96 || doy >= 277) ? 1.0 : 0.0;
	return tz;
}

// Where the sun is at a clock time (hours, local civil time with `offset` hours from UTC) on a
// day of the year, from a place at `lat`, `lon` (degrees): x east, y north, z up. NOAA's formulas
// (the declination and the equation of time as Fourier series of the day), good to about a
// minute: so the sun rises and sets when it does there.
inline Vec3 sun_position(double hours, int doy, double lat, double lon, double offset)
{
	const double pi = 3.14159265358979323846;
	const double g = 2.0 * pi / 365.0 * (double(doy) - 1.0 + (hours - 12.0) / 24.0);
	const double eqt = 229.18 * (0.000075 + 0.001868 * std::cos(g) - 0.032077 * std::sin(g) - 0.014615 * std::cos(2 * g) - 0.040849 * std::sin(2 * g));
	const double decl = 0.006918 - 0.399912 * std::cos(g) + 0.070257 * std::sin(g) - 0.006758 * std::cos(2 * g) + 0.000907 * std::sin(2 * g) -
		0.002697 * std::cos(3 * g) + 0.00148 * std::sin(3 * g);
	const double solar_min = hours * 60.0 + eqt + 4.0 * lon - 60.0 * offset; // true solar time, minutes
	const double ha = (solar_min / 4.0 - 180.0) * pi / 180.0;                 // hour angle
	const double la = lat * pi / 180.0;
	const double east = -std::cos(decl) * std::sin(ha);
	const double north = std::cos(la) * std::sin(decl) - std::sin(la) * std::cos(decl) * std::cos(ha);
	const double up = std::sin(la) * std::sin(decl) + std::cos(la) * std::cos(decl) * std::cos(ha);
	const double l = std::sqrt(east * east + north * north + up * up);
	return { east / l, north / l, up / l };
}
} // namespace n3d
