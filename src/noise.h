// A small tiling noise volume for clouds and water. Pure C++.
//   R: soft low-frequency noise (cloud shapes)      G: billowy cellular noise (cloud shapes)
//   B: fine cellular noise (cloud edge erosion)     A: smooth noise (water waves)
#pragma once
#include <cmath>
#include <cstdint>
#include <vector>

namespace n3d
{
inline uint32_t hash3(uint32_t x, uint32_t y, uint32_t z, uint32_t seed)
{
	uint32_t h = x * 0x8da6b343u ^ y * 0xd8163841u ^ z * 0xcb1ab31fu ^ seed * 0x9e3779b9u;
	h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; h *= 0x297a2d39u; h ^= h >> 15;
	return h;
}
inline float hash01(int x, int y, int z, int period, uint32_t seed)
{
	const auto wrap = [period](int v) { return uint32_t(((v % period) + period) % period); };
	return float(hash3(wrap(x), wrap(y), wrap(z), seed) & 0xffffff) / float(0x1000000);
}

// Smooth lattice noise that repeats every `period` cells; position in cells.
inline float value_noise(float x, float y, float z, int period, uint32_t seed)
{
	const int ix = int(std::floor(x)), iy = int(std::floor(y)), iz = int(std::floor(z));
	float fx = x - ix, fy = y - iy, fz = z - iz;
	fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy); fz = fz * fz * (3 - 2 * fz);
	float c[2][2][2];
	for (int k = 0; k < 2; ++k)
		for (int j = 0; j < 2; ++j)
			for (int i = 0; i < 2; ++i)
				c[k][j][i] = hash01(ix + i, iy + j, iz + k, period, seed);
	const auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
	return lerp(lerp(lerp(c[0][0][0], c[0][0][1], fx), lerp(c[0][1][0], c[0][1][1], fx), fy),
		lerp(lerp(c[1][0][0], c[1][0][1], fx), lerp(c[1][1][0], c[1][1][1], fx), fy), fz);
}

// 1 at a feature point, falling to 0 about one cell away; repeats every `period` cells.
inline float cell_noise(float x, float y, float z, int period, uint32_t seed)
{
	const int ix = int(std::floor(x)), iy = int(std::floor(y)), iz = int(std::floor(z));
	float best = 9.f;
	for (int k = -1; k <= 1; ++k)
		for (int j = -1; j <= 1; ++j)
			for (int i = -1; i <= 1; ++i)
			{
				const int cx = ix + i, cy = iy + j, cz = iz + k;
				const float px = cx + hash01(cx, cy, cz, period, seed), py = cy + hash01(cx, cy, cz, period, seed + 1), pz = cz + hash01(cx, cy, cz, period, seed + 2);
				const float d = (px - x) * (px - x) + (py - y) * (py - y) + (pz - z) * (pz - z);
				if (d < best) best = d;
			}
	const float v = 1.f - std::sqrt(best);
	return v < 0 ? 0 : v;
}

// Sixteen bits a channel: the clouds put a steep threshold on these values, and with eight
// bits the steps between neighbouring values showed in them as rings, like contour lines.
inline void build_noise_volume(int n, std::vector<uint16_t> &rgba)
{
	rgba.resize(size_t(n) * n * n * 4);
	const auto to8 = [](float v) { return uint16_t(v <= 0 ? 0 : (v >= 1 ? 65535 : int(v * 65535.f + 0.5f))); };
	for (int z = 0; z < n; ++z)
		for (int y = 0; y < n; ++y)
			for (int x = 0; x < n; ++x)
			{
				const float u = (x + 0.5f) / n, v = (y + 0.5f) / n, w = (z + 0.5f) / n;
				float soft = 0, amp = 0.5f, norm = 0;
				for (int p = 4; p <= 32; p *= 2)
				{
					soft += amp * value_noise(u * p, v * p, w * p, p, 11u + p);
					norm += amp; amp *= 0.5f;
				}
				soft /= norm;
				const float billow = 0.60f * cell_noise(u * 3, v * 3, w * 3, 3, 101) + 0.28f * cell_noise(u * 6, v * 6, w * 6, 6, 102) + 0.12f * cell_noise(u * 12, v * 12, w * 12, 12, 103);
				const float fine = 0.6f * cell_noise(u * 10, v * 10, w * 10, 10, 201) + 0.4f * cell_noise(u * 20, v * 20, w * 20, 20, 202);
				const float wave = 0.65f * value_noise(u * 8, v * 8, w * 8, 8, 301) + 0.35f * value_noise(u * 16, v * 16, w * 16, 16, 302);
				uint16_t *o = &rgba[(size_t(z) * n * n + size_t(y) * n + x) * 4];
				o[0] = to8(soft); o[1] = to8(billow); o[2] = to8(fine); o[3] = to8(wave);
			}
}
} // namespace n3d
