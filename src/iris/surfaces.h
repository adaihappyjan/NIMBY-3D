// The buildings' surfaces for a shader pack, from the add-on's textures (textures.h): for each family
// of their faces (buildings.h bfam: rendered walls, brick walls, glass walls, flat roofs, tiled roofs)
// a colour map, a normal map and a specular map in LabPBR's conventions, which repeat. The walls'
// windows framed, a sill under them, a room behind the glass (the far wall of one of the rooms the
// add-on has, textures.h), some with a blind drawn; by day, and with more of them lit. Pure C++, so
// that it can be tested offline; bridge.h puts them on the card.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "../textures.h"

namespace n3d::iris
{
struct SurfaceMaps
{
	int size = 0;
	int variants = 1; // colour and specular maps: by day, and with more windows lit (shares kLitShare)
	std::vector<uint8_t> albedo[4], specular[4], normals; // RGBA8, rows from the bottom (OpenGL's)
};
// the share of windows lit in each variant (bridge.h picks one by the time of day)
constexpr float kLitShare[4] = { 0.0f, 0.12f, 0.30f, 0.55f };
// What each family's map covers (the geometry shader, pack_hlsl.h, scales its faces to it): the walls'
// 8 x 8 cells, a bay of a storey each; the glass's one repeat of its facade, 36 m; the flat roofs' 6 m,
// the tiled roofs' 4 m.
constexpr int kSurfaceFamilies = 5;

namespace surface_detail
{
// a map at (u, v) in its repeats (v down the picture), bilinear, wrapping; level: its mip
inline void sample(const TexMap &t, int level, double u, double v, float o[4])
{
	level = std::clamp(level, 0, int(t.mips.size()) - 1);
	const int s = t.size >> level;
	const std::vector<uint8_t> &m = t.mips[size_t(level)];
	const double x = (u - std::floor(u)) * s - 0.5, y = (v - std::floor(v)) * s - 0.5;
	const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
	const float fx = float(x - x0), fy = float(y - y0);
	o[0] = o[1] = o[2] = o[3] = 0.0f;
	for (int j = 0; j < 2; ++j)
		for (int i = 0; i < 2; ++i)
		{
			const int xx = ((x0 + i) % s + s) % s, yy = ((y0 + j) % s + s) % s;
			const float w = (i ? fx : 1.0f - fx) * (j ? fy : 1.0f - fy);
			const uint8_t *p = &m[(size_t(yy) * size_t(s) + size_t(xx)) * 4];
			for (int c = 0; c < 4; ++c)
				o[c] += w * p[c];
		}
}
// the mip whose texels are about the size of the map's pixels, at so many pixels a repeat
inline int level_for(const TexMap &t, double px_per_repeat)
{
	int l = 0;
	while (l + 1 < int(t.mips.size()) && double(t.size >> (l + 1)) >= px_per_repeat)
		++l;
	return l;
}
inline uint32_t hash2(int x, int y, uint32_t salt)
{
	uint32_t h = uint32_t(x) * 73856093u ^ uint32_t(y) * 19349663u ^ salt * 83492791u ^ 0x9e3779b9u;
	h ^= h >> 15;
	h *= 0x2c1b3c6du;
	h ^= h >> 12;
	h *= 0x297a2d39u;
	h ^= h >> 15;
	return h;
}
inline uint8_t byte(float v) { return uint8_t(std::lround(std::clamp(v, 0.0f, 255.0f))); }
} // namespace surface_detail

// One family's maps (0 rendered walls, 1 brick, 2 glass, 3 flat roofs, 4 tiled roofs). False if the
// library lacks what it needs.
inline bool make_surface(const TextureLibrary &lib, int family, SurfaceMaps &out)
{
	using namespace surface_detail;
	if (int(lib.materials.size()) < mat_id::count)
		return false;
	const int mat = family == 0 ? mat_id::plaster : (family == 1 ? mat_id::brick_red : (family == 2 ? mat_id::curtain_wall : (family == 3 ? mat_id::gravel : mat_id::roof_grey)));
	const TextureLibrary::Material &M = lib.materials[size_t(mat)];
	const bool walls = family <= 1, glass_wall = family == 2;
	const int N = walls ? 1024 : 512;
	// metres the map covers, and so the repeats of the material across it (whole, so that it wraps)
	const double cover = walls ? 25.6 : (glass_wall ? 36.0 : (family == 3 ? 6.0 : 4.0));
	const int R = std::max(1, int(std::lround(cover / std::max(0.1, double(M.tile_m)))));
	const double ppr = double(N) / R;
	const int lv = level_for(M.colour, ppr);
	// the material's mean (its last mip), for making it a grain the vertex colour tints
	const std::vector<uint8_t> &last = M.colour.mips.back();
	const float mean_l = std::max(8.0f, 0.3f * last[0] + 0.5f * last[1] + 0.2f * last[2]);
	out = SurfaceMaps();
	out.size = N;
	out.variants = family <= 2 ? 4 : 1;
	for (int v = 0; v < out.variants; ++v)
	{
		out.albedo[v].assign(size_t(N) * N * 4, 0);
		out.specular[v].assign(size_t(N) * N * 4, 0);
	}
	out.normals.assign(size_t(N) * N * 4, 0);
	const int rooms = int(lib.rooms.size()), F = lib.face;
	const int C = N / 8; // a wall's cell
	for (int y = 0; y < N; ++y)
		for (int x = 0; x < N; ++x)
		{
			// the material here (the map's rows from the bottom: up the wall is up the picture)
			float c[4], n[4];
			const double u = double(x) / ppr, vv = -double(y + 1) / ppr;
			sample(M.colour, lv, u, vv, c);
			sample(M.normal, lv, u, vv, n);
			float a[3] = { c[0], c[1], c[2] };
			if (family == 0 || family >= 3)
			{
				// a grain: its light and shade, little of its own hue (the vertex colour is the colour)
				const float l = 0.3f * c[0] + 0.5f * c[1] + 0.2f * c[2];
				const float k = (family == 0 ? 0.90f : 0.85f) * 255.0f / mean_l;
				for (int i = 0; i < 3; ++i)
					a[i] = (l + (c[i] - l) * 0.35f) * k;
			}
			float spec[4] = { 255.0f - n[2], 10.0f, family == 2 ? 0.0f : 50.0f, 255.0f }; // smoothness, F0 0.04, porous (wet in rain), no light
			float nrm[4] = { n[0], n[1], n[3], c[3] };                                    // the normal, occlusion, height
			bool glass = false, lit_able = false;
			float room[3] = { 0, 0, 0 };
			uint32_t hw = 0;
			if (walls)
			{
				const int cx = x / C, cy = y / C;
				const float fx = (x % C + 0.5f) / C, fy = (y % C + 0.5f) / C;
				hw = hash2(cx, cy, uint32_t(family));
				const bool in_glass = fx > 0.22f && fx < 0.78f && fy > 0.30f && fy < 0.80f;
				const bool in_frame = !in_glass && fx > 0.19f && fx < 0.81f && fy > 0.27f && fy < 0.83f;
				const bool sill = !in_glass && !in_frame && fx > 0.17f && fx < 0.83f && fy > 0.235f && fy <= 0.27f;
				const float gx = (fx - 0.22f) / 0.56f, gy = (fy - 0.30f) / 0.50f;
				const bool bar = in_glass && (std::fabs(gx - 0.5f) < 0.025f || std::fabs(gy - 0.72f) < 0.025f); // a mullion, a transom
				if (in_frame || bar)
				{
					const float fc = family == 1 ? 228.0f : 238.0f;
					a[0] = fc; a[1] = fc * 0.99f; a[2] = fc * 0.96f;
					spec[0] = 140; spec[2] = 0;
					nrm[0] = nrm[1] = 128; nrm[2] = 245; nrm[3] = 250;
				}
				else if (sill)
				{
					a[0] = 205; a[1] = 200; a[2] = 190;
					spec[0] = 60;
					nrm[0] = nrm[1] = 128; nrm[2] = 255; nrm[3] = 255;
				}
				else if (in_glass)
				{
					glass = lit_able = true;
					// the room behind: the far wall of one of them, as seen through the window
					if (rooms > 0 && F > 0)
					{
						const int r = family == 0 ? int(hw % 8u) : int(hw % 6u);
						const std::vector<uint8_t> &f = lib.rooms[size_t(std::min(r, rooms - 1))].faces;
						const float px = (0.12f + 0.76f * gx) * F - 0.5f, py = (0.18f + 0.64f * (1.0f - gy)) * F - 0.5f;
						const int x0 = std::clamp(int(px), 0, F - 2), y0 = std::clamp(int(py), 0, F - 2);
						const float tx = std::clamp(px - x0, 0.0f, 1.0f), ty = std::clamp(py - y0, 0.0f, 1.0f);
						const size_t face4 = size_t(4) * F * F * 4; // +Z: the far wall
						for (int i = 0; i < 3; ++i)
						{
							const auto at = [&](int xx, int yy) { return float(f[face4 + (size_t(yy) * F + size_t(xx)) * 4 + size_t(i)]); };
							room[i] = (at(x0, y0) * (1 - tx) + at(x0 + 1, y0) * tx) * (1 - ty) + (at(x0, y0 + 1) * (1 - tx) + at(x0 + 1, y0 + 1) * tx) * ty;
						}
					}
					else
						room[0] = room[1] = room[2] = 90.0f;
					// a blind drawn part way down in some
					const float cover_b = (hw >> 8) % 4u == 0u ? 0.25f + 0.6f * float((hw >> 10) & 255u) / 255.0f : 0.0f;
					if (gy > 1.0f - cover_b)
					{
						const bool warm = (hw >> 18) & 1u;
						room[0] = warm ? 196.0f : 222.0f; room[1] = warm ? 172.0f : 218.0f; room[2] = warm ? 140.0f : 204.0f;
						lit_able = true;
					}
					// by day: the room darker than the street, the glass's own blue-grey over it
					a[0] = room[0] * 0.48f + 10.0f; a[1] = room[1] * 0.50f + 12.0f; a[2] = room[2] * 0.52f + 16.0f;
					spec[0] = 232; spec[1] = 10; spec[2] = 0;
					nrm[0] = nrm[1] = 128; nrm[2] = 215; nrm[3] = 225; // (set back)
				}
			}
			else if (glass_wall)
			{
				// the tower's own panes (16 x 10 to a repeat): glass where its facade map says so
				float fm[4];
				sample(M.facade, lv, u, vv, fm);
				const float g = std::clamp((fm[2] - 50.0f) / 120.0f, 0.0f, 1.0f);
				glass = g > 0.5f;
				lit_able = glass;
				const int px_ = int(double(x) / N * 16.0), py_ = int(double(y) / N * 10.0);
				hw = hash2(px_, py_, 7u);
				spec[0] = 255.0f - n[2] + (235.0f - (255.0f - n[2])) * g;
				spec[1] = fm[1] > 128.0f ? 230.0f : 10.0f; // its frames of metal
				for (int i = 0; i < 3; ++i)
					room[i] = a[i];
			}
			const size_t o = (size_t(y) * N + size_t(x)) * 4;
			for (int i = 0; i < 4; ++i)
				out.normals[o + size_t(i)] = byte(nrm[i]);
			const float rank = float(hw & 0xffffu) / 65535.0f;
			for (int v = 0; v < out.variants; ++v)
			{
				const bool lit = lit_able && rank < kLitShare[v];
				float al[3] = { a[0], a[1], a[2] };
				float sp3 = spec[3];
				if (lit)
				{
					// a lit room: its own colours under warm lamps; light of its own (packs make a lit window of
					// little more than that: a faint one did not show at night)
					for (int i = 0; i < 3; ++i)
						al[i] = std::min(255.0f, room[i] * 0.6f + (i == 0 ? 150.0f : (i == 1 ? 112.0f : 52.0f)));
					if (glass_wall)
					{
						al[0] = std::min(255.0f, a[0] * 0.4f + 150.0f); al[1] = std::min(255.0f, a[1] * 0.4f + 128.0f); al[2] = std::min(255.0f, a[2] * 0.4f + 90.0f);
					}
					sp3 = 200.0f;
				}
				uint8_t *A = &out.albedo[v][o], *S = &out.specular[v][o];
				A[0] = byte(al[0]); A[1] = byte(al[1]); A[2] = byte(al[2]); A[3] = 255;
				S[0] = byte(spec[0]); S[1] = byte(spec[1]); S[2] = byte(spec[2]); S[3] = byte(sp3);
			}
			(void)glass;
		}
	return true;
}
} // namespace n3d::iris
