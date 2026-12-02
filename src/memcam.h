// Where the view is, from the game's own camera.
//
// The constants the game gives its shaders say where the view's centre is only up to a whole
// number of map tiles (camera_core.h). Which tile it is was first worked out from the save's
// track showing up in the image, then from the ends of the track the game draws; both need
// track of the player's own in view, so neither works over open country, or anywhere at all
// before there is a network. The game itself knows, of course: its camera is an object in its
// memory that holds
//     double x, y      the view's centre, Web-Mercator metres (y north)
//     double zoom      256 * 2^zoom pixels span the world
//     ...              (0x38 on: the view's size as two floats, the scale as a double, its
//                      matrix and the inverse)
// found in the running game on 2026-10-02 by looking for the centre the track had given. The
// add-on runs inside the game's process, so it can read that object: this file finds it and
// reads it. Nothing is ever written there.
//
// Finding it: the scale the shaders get this frame fixes what `zoom` must be to seven digits;
// every readable, writable private page of the process is searched for a double of that value
// with two doubles before it that could be a place on the map. That leaves a handful of
// candidates (the camera, and copies of it on the stack or in animation state). Each frame a
// candidate must agree with the constants: its zoom with the scale, its centre with the tile
// lattice, to within a pixel or so. A copy that is not the live camera fails the moment the
// view moves, and is dropped; a place that survives is the camera. If the game ever lays its
// camera out differently nothing is found and the older ways of locating the view carry on.
//
// The pure part (what a block of memory holds) is here for the tests; the search through the
// process and the thread it runs on are in addon.cpp.
#pragma once
#include <algorithm>
#include "camera_core.h"

namespace n3d
{
// What `zoom` is at a map scale (logical pixels per Web-Mercator metre).
inline double zoom_of_scale(double s) { return std::log2(s * kWorld / 256.0); }

struct MemCamHit
{
	uintptr_t address = 0;
	double x = 0, y = 0, zoom = 0;
	bool whole = false; // the view's size and the scale follow where the camera object has them
};

constexpr double kZoomTolerance = 4e-6; // the scale comes as a float: seven digits

inline bool plausible_centre(double x, double y)
{
	// the map wraps east to west, and the game lets the centre run on past the edge for a while
	return std::isfinite(x) && std::isfinite(y) && std::fabs(x) <= kWorld * 1.6 && std::fabs(y) <= kWorld * 0.52 && (x != 0 || y != 0);
}

// Looks through `bytes` of memory that were read from `base` for the camera's three doubles.
// `view_w`, `view_h`, `scale`: this frame's view, to tell the camera object itself from copies
// of its first three fields. Only aligned places are looked at. Appends to `out`.
inline void scan_block(const uint8_t *data, size_t bytes, uintptr_t base, double zoom, float view_w, float view_h, double scale, std::vector<MemCamHit> &out, size_t limit = 64)
{
	if (bytes < 24)
		return;
	const size_t n = bytes / 8;
	const double lo = zoom - kZoomTolerance, hi = zoom + kZoomTolerance;
	for (size_t i = 2; i < n; ++i)
	{
		double z;
		memcpy(&z, data + i * 8, 8);
		if (!(z >= lo && z <= hi))
			continue;
		double xy[2];
		memcpy(xy, data + (i - 2) * 8, 16);
		if (!plausible_centre(xy[0], xy[1]))
			continue;
		MemCamHit h;
		h.address = base + (i - 2) * 8;
		h.x = xy[0]; h.y = xy[1]; h.zoom = z;
		if ((i - 2) * 8 + 0x48 <= bytes)
		{
			float wh[2];
			double s;
			memcpy(wh, data + (i - 2) * 8 + 0x38, 8);
			memcpy(&s, data + (i - 2) * 8 + 0x40, 8);
			h.whole = wh[0] == view_w && wh[1] == view_h && std::fabs(s - scale) <= 2e-6 * scale;
		}
		if (out.size() < limit)
			out.push_back(h);
	}
}

// Whether a centre read from memory is the view the constants describe: on the tile lattice
// to within `slack` logical pixels (and never worse than half a metre). On success `cam` has
// the lattice's own value for that centre, which is what everything drawn from the tiles
// agrees with exactly.
inline bool centre_on_lattice(Camera &cam, double x, double y, double slack = 1.5)
{
	if (!cam.valid || !(cam.T > 0))
		return false;
	Camera probe = cam;
	follow(probe, x, y);
	const double tol = std::max(0.5, slack / cam.s);
	if (std::fabs(probe.Xc - x) > tol || std::fabs(probe.Yc - y) > tol)
		return false;
	cam.Xc = probe.Xc; cam.Yc = probe.Yc; cam.locked = true;
	return true;
}
} // namespace n3d
