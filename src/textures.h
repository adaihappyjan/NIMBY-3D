// The surfaces' textures and the rooms seen through windows (nimby3d_textures.bin, made by
// tools/make_textures.py from CC0 materials of ambientCG and indoor panoramas of Poly Haven; see
// assets/textures/README.md). Read once; each material a colour map (sRGB, height in alpha) and a
// normal map (OpenGL x, y; roughness; occlusion), 512 x 512 with their mips made here; the facades
// also a third (emission, metal, glass); each room six faces of a cube. Pure C++.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "tiles.h" // inflate_any

namespace n3d
{
// The materials, in the order of the file and of the shaders (scene_hlsl.h, MAT_*)
namespace mat_id
{
enum : int
{
	grass, forest_floor, sand, snow, rock, soil, gravel, asphalt, paving, concrete_light,
	brick_red, stone_irregular, brick_old, stone_rubble, plaster, concrete_dark, siding, metal,
	curtain_wall, tower_brick, tower_office, roof_clay, roof_grey, count
};
inline const char *name(int m)
{
	static const char *const n[count] = { "grass", "forest_floor", "sand", "snow", "rock", "soil", "gravel", "asphalt", "paving", "concrete_light",
		"brick_red", "stone_irregular", "brick_old", "stone_rubble", "plaster", "concrete_dark", "siding", "metal",
		"curtain_wall", "tower_brick", "tower_office", "roof_clay", "roof_grey" };
	return m >= 0 && m < count ? n[m] : "?";
}
} // namespace mat_id

struct TexMap
{
	int size = 0;
	std::vector<std::vector<uint8_t>> mips; // RGBA8, the largest first
};

class TextureLibrary
{
public:
	struct Material
	{
		std::string name;
		float tile_m = 2.0f;           // metres one repeat covers
		float mean[3] = { 0.5f, 0.5f, 0.5f }; // the colour map's mean, linear
		TexMap colour, normal, facade;  // facade: empty unless the material is a facade
	};
	struct Room
	{
		std::string name;
		int face = 0;
		std::vector<uint8_t> faces; // six faces RGBA8, Direct3D's cube order
	};
	std::vector<Material> materials;
	std::vector<Room> rooms;
	int size = 0, face = 0;
	int facades = 0; // materials with a facade map

	bool load(const uint8_t *d, size_t n, std::string &err)
	{
		materials.clear();
		rooms.clear();
		size_t at = 0;
		const auto u32 = [&](uint32_t &v) {
			if (at + 4 > n)
				return false;
			memcpy(&v, d + at, 4);
			at += 4;
			return true;
		};
		if (n < 16 || memcmp(d, "N3DT", 4) != 0)
			return fail(err, "not a texture library");
		at = 4;
		uint32_t ver = 0, count = 0, sz = 0;
		if (!u32(ver) || !u32(count) || !u32(sz) || ver != 1 || sz == 0 || sz > 4096 || count > 64)
			return fail(err, "an unknown texture library");
		size = int(sz);
		for (uint32_t i = 0; i < count; ++i)
		{
			Material m;
			if (at + 52 > n)
				return fail(err, "cut short");
			char name[33] = {};
			memcpy(name, d + at, 32);
			m.name = name;
			float f[4];
			memcpy(f, d + at + 32, 16);
			m.tile_m = f[0];
			m.mean[0] = f[1]; m.mean[1] = f[2]; m.mean[2] = f[3];
			uint32_t flags;
			memcpy(&flags, d + at + 48, 4);
			at += 52;
			if (!map(d, n, at, m.colour, false, err) || !map(d, n, at, m.normal, true, err))
				return fail(err, m.name + ": " + err);
			if ((flags & 1) && !map(d, n, at, m.facade, false, err))
				return fail(err, m.name + ": " + err);
			materials.push_back(std::move(m));
		}
		for (int k = 0; k < mat_id::count; ++k)
			if (k >= int(materials.size()) || materials[size_t(k)].name != mat_id::name(k))
				return fail(err, std::string("the materials are not those the add-on knows (") + mat_id::name(k) + ")");
		facades = 0;
		for (const Material &m : materials)
			facades += m.facade.size > 0 ? 1 : 0;
		uint32_t nr = 0, fc = 0;
		if (!u32(nr) || !u32(fc) || nr > 64 || fc == 0 || fc > 1024)
			return fail(err, "no rooms");
		face = int(fc);
		for (uint32_t i = 0; i < nr; ++i)
		{
			Room r;
			if (at + 36 > n)
				return fail(err, "cut short");
			char name[33] = {};
			memcpy(name, d + at, 32);
			r.name = name;
			uint32_t bytes;
			memcpy(&bytes, d + at + 32, 4);
			at += 36;
			if (at + bytes > n || !inflate_any(d + at, bytes, r.faces) || r.faces.size() != size_t(fc) * fc * 4 * 6)
				return fail(err, r.name + ": its faces could not be read");
			at += bytes;
			r.face = int(fc);
			rooms.push_back(std::move(r));
		}
		return true;
	}

	// the slot of a facade material among the facade maps, -1 none
	int facade_slot(int m) const
	{
		int k = 0;
		for (int i = 0; i < int(materials.size()); ++i)
			if (materials[size_t(i)].facade.size > 0)
			{
				if (i == m)
					return k;
				++k;
			}
		return -1;
	}

	// A map's mips: halved by averaging four texels (a normal map's x, y re-normalised with z, so that
	// far off its bumps fade rather than tilt)
	static void make_mips(TexMap &t, bool normal)
	{
		while (t.mips.size() < 16)
		{
			const int s = t.size >> (t.mips.size() - 1);
			if (s <= 1)
				break;
			const int h = s / 2;
			const std::vector<uint8_t> &a = t.mips.back();
			std::vector<uint8_t> b(size_t(h) * h * 4);
			for (int y = 0; y < h; ++y)
				for (int x = 0; x < h; ++x)
				{
					float acc[4] = {};
					float nz = 0;
					for (int j = 0; j < 2; ++j)
						for (int i = 0; i < 2; ++i)
						{
							const uint8_t *p = &a[(size_t(y * 2 + j) * s + size_t(x * 2 + i)) * 4];
							for (int c = 0; c < 4; ++c)
								acc[c] += p[c];
							if (normal)
							{
								const float nx = p[0] / 127.5f - 1.0f, ny = p[1] / 127.5f - 1.0f;
								nz += std::sqrt(std::max(0.0f, 1.0f - nx * nx - ny * ny));
							}
						}
					uint8_t *q = &b[(size_t(y) * h + size_t(x)) * 4];
					for (int c = 0; c < 4; ++c)
						q[c] = uint8_t(std::lround(acc[c] * 0.25f));
					if (normal)
					{
						float nx = acc[0] / 4.0f / 127.5f - 1.0f, ny = acc[1] / 4.0f / 127.5f - 1.0f, z = nz / 4.0f;
						const float l = std::sqrt(nx * nx + ny * ny + z * z);
						if (l > 1e-6f)
						{
							nx /= l;
							ny /= l;
						}
						q[0] = uint8_t(std::lround(std::clamp((nx + 1.0f) * 127.5f, 0.0f, 255.0f)));
						q[1] = uint8_t(std::lround(std::clamp((ny + 1.0f) * 127.5f, 0.0f, 255.0f)));
					}
				}
			t.mips.push_back(std::move(b));
		}
	}

private:
	static bool fail(std::string &err, const std::string &why)
	{
		err = why;
		return false;
	}
	bool map(const uint8_t *d, size_t n, size_t &at, TexMap &t, bool normal, std::string &err)
	{
		uint32_t bytes;
		if (at + 4 > n)
			return fail(err, "cut short");
		memcpy(&bytes, d + at, 4);
		at += 4;
		std::vector<uint8_t> px;
		if (at + bytes > n || !inflate_any(d + at, bytes, px) || px.size() != size_t(size) * size * 4)
			return fail(err, "a map could not be read");
		at += bytes;
		t.size = size;
		t.mips.clear();
		t.mips.push_back(std::move(px));
		make_mips(t, normal);
		return true;
	}
};
} // namespace n3d
