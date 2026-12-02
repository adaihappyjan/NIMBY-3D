// What the shader-pack backend is given to draw, and how it is handed to a pack.
//
// SceneSnapshot is the contract between NIMBY 3D and this backend: one revision of the scene with
// its own local origin (an epoch number changes when the origin moves, and history is dropped),
// the camera, sun, clock and weather, and meshes whose materials say what they are (opaque,
// cutout, glass, water, emissive), their linear albedo, roughness, metalness and emission, and
// which kind of Minecraft block a pack would know them as. Which train car is which is settled
// before this point; the backend draws what it is given.
//
// SceneAdapter turns a snapshot into what a pack's programs expect: Minecraft's axes (Y up), an
// atlas with the materials' colours and their LabPBR normal and specular maps, block ids looked up
// in the pack's own block.properties (a material whose blocks the pack does not list gets -1, as
// an unlisted block does), light levels, the sky dome and the sun and moon.
#pragma once
#include <cmath>
#include <map>
#include <string>
#include <vector>

#include "runtime.h"

namespace n3d::iris
{
enum class MaterialClass : uint8_t
{
	Opaque,
	Cutout,   // alpha-tested (foliage): the albedo's alpha is the mask
	Glass,    // translucent, drawn with the pack's water/translucent program
	Water,
	Emissive, // opaque, gives light
};

struct SceneMaterial
{
	std::string name;
	MaterialClass cls = MaterialClass::Opaque;
	float albedo[4] = { 0.5f, 0.5f, 0.5f, 1.0f }; // linear
	float roughness = 0.8f, metallic = 0.0f;
	float emission = 0.0f;         // 0..1: the share of full block light it gives
	std::vector<std::string> blocks; // Minecraft blocks it is like, first the pack lists wins
	bool vehicle = false;          // drawn as an entity (a train car)
	int pattern = 0;               // 0 plain; 1 leaves (holes in its alpha)
	Image8 image;                   // optional sRGB cutout atlas, source rows top first
};

struct SceneVertex
{
	float p[3];  // NIMBY axes: x east, y north, z up; metres from the snapshot's origin
	float n[3];
	float uv[2]; // 0..1 across the material
};

struct SceneMesh
{
	uint32_t material = 0;
	std::vector<SceneVertex> v;
	std::vector<uint32_t> idx;
	bool shadow = true;
	std::string label;
};

struct SceneSnapshot
{
	uint64_t revision = 0;
	unsigned origin_epoch = 0; // changes when the origin moves: what is remembered from before goes
	std::vector<SceneMaterial> materials;
	std::vector<SceneMesh> meshes;
	// the view (NIMBY axes, from the origin)
	double eye[3] = { 0, -30, 8 }, look_at[3] = { 0, 0, 2 };
	float fov_y = 60.0f, near_plane = 0.1f, far_plane = 1500.0f;
	float sun_dir[3] = { 0.3f, -0.5f, 0.8f }; // towards the sun
	int day = 0;
	double seconds = 0;
	float rain = 0, thunder = 0;
	// the point looked at on the ground (NIMBY axes, from the origin): the shadow map is centred there
	bool has_focus = false;
	double focus[3] = { 0, 0, 0 };
	// the sky's cover without rain (0 clear .. 1 overcast) and the ground's wetness (-1: as the rain)
	float overcast = 0, wet = -1;
};

// NIMBY (x east, y north, z up) -> Minecraft (x east, y up, z south)
inline void to_mc(const float in[3], float out[3])
{
	out[0] = in[0];
	out[1] = in[2];
	out[2] = -in[1];
}
inline void to_mc(const double in[3], double out[3])
{
	out[0] = in[0];
	out[1] = in[2];
	out[2] = -in[1];
}
inline float linear_to_srgb(float c)
{
	c = c < 0 ? 0 : (c > 1 ? 1 : c);
	return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

class SceneAdapter
{
public:
	~SceneAdapter() { release(); }
	std::vector<DrawBatch> batches; // the scene's, then the sky's
	SceneTextures textures;
	std::vector<std::string> notes;
	std::map<std::string, int> block_ids, entity_ids;
	std::vector<int> material_block; // per material: the mc_Entity id it was given

	static constexpr int kCell = 256, kAtlas = 1024; // 16 material slots, enough resolution for branch cutouts
	// where material `m`'s cell is in the atlas (texels)
	static void cell_origin(size_t m, int &cx, int &cy) { cell_of(m, cx, cy); }

	bool upload(const SceneSnapshot &s, const ShaderPack &pack, std::string &err)
	{
		release();
		if (s.materials.size() > size_t((kAtlas / kCell) * (kAtlas / kCell)))
		{
			err = "more materials than the atlas holds";
			return false;
		}
		block_ids.clear();
		entity_ids.clear();
		const bool blocks = pack.read_id_map("block.properties", "block", block_ids);
		pack.read_id_map("entity.properties", "entity", entity_ids);
		notes.push_back(blocks ? "block.properties: " + std::to_string(block_ids.size()) + " block names" : "the pack has no block.properties: every material is an unlisted block (-1)");
		material_block.clear();
		for (const SceneMaterial &m : s.materials)
		{
			int id = -1;
			std::string which;
			for (const std::string &b : m.blocks)
			{
				const auto it = block_ids.find(b);
				if (it != block_ids.end())
				{
					id = it->second;
					which = b;
					break;
				}
			}
			material_block.push_back(id);
			notes.push_back("material " + m.name + ": " + (id >= 0 ? "block " + std::to_string(id) + " (" + which + ")" : "no block the pack lists (-1)"));
		}
		make_atlas(s);
		for (const SceneMesh &mesh : s.meshes)
			add_mesh(s, mesh);
		add_sky();
		return true;
	}
	// the frame as the runtime wants it, and the sky's batches moved with the eye
	FrameInputs frame(const SceneSnapshot &s)
	{
		FrameInputs f;
		to_mc(s.eye, f.camera);
		double look[3] = { s.look_at[0] - s.eye[0], s.look_at[1] - s.eye[1], s.look_at[2] - s.eye[2] };
		to_mc(look, f.view_dir);
		f.fov_y = s.fov_y;
		f.near_plane = s.near_plane;
		f.far_plane = s.far_plane;
		to_mc(s.sun_dir, f.sun_dir);
		f.world_day = s.day;
		f.seconds = s.seconds;
		// Minecraft knows rain only: an overcast sky is told the pack as some rain (its clouds thicken, its
		// sky greys), the rain itself drawn only when it rains. Seen from high above, less of it: the
		// packs' rain fog is made for a player on the ground, and hid the whole city under it.
		const double eye_h = std::max(0.0, s.eye[2] - (s.has_focus ? s.focus[2] : 0.0));
		const double high = std::clamp((eye_h - 40.0) / 360.0, 0.0, 1.0);
		f.rain = float(std::clamp(std::max(double(s.rain) * (1.0 - 0.7 * high), 0.5 * double(s.overcast) * (1.0 - 0.5 * high)), 0.0, 1.0));
		f.thunder = s.thunder;
		f.wetness = s.wet;
		if (s.has_focus)
		{
			f.shadow_focus_set = true;
			to_mc(s.focus, f.shadow_focus);
		}
		f.camera_epoch = s.origin_epoch;
		// the sky's and the fog's colour from how high the sun is (a plain model; packs mostly make their own)
		const float sl = std::sqrt(s.sun_dir[0] * s.sun_dir[0] + s.sun_dir[1] * s.sun_dir[1] + s.sun_dir[2] * s.sun_dir[2]);
		const float day = std::clamp(s.sun_dir[2] / std::max(sl, 1e-6f) * 4.0f + 0.4f, 0.0f, 1.0f) * (1.0f - 0.6f * s.rain);
		const float sky[3] = { 0.47f, 0.65f, 1.0f }, fog[3] = { 0.72f, 0.82f, 1.0f };
		for (int i = 0; i < 3; ++i)
		{
			f.sky_color[i] = sky[i] * (0.02f + 0.98f * day);
			f.fog_color[i] = fog[i] * (0.03f + 0.97f * day);
		}
		// the sky dome and the sun and moon stand around the eye
		for (size_t i = sky_first_; i < batches.size(); ++i)
			batches[i].model = translation(float(f.camera[0]), float(f.camera[1]), float(f.camera[2]));
		// and are coloured as Minecraft colours them (packs take the sky's colour from the dome's
		// vertices): the dome above in the sky's colour, the one below in the fog's (each uploaded whole,
		// only when its colour changed: by day and by night it stays the same for hours)
		bool bound = false;
		for (size_t k = 0; k < sky_vbos_.size() && k < sky_cpu_.size() && k < 2; ++k)
		{
			const float *c = k == 0 ? f.sky_color : f.fog_color;
			if (sky_colored_[k] && sky_color_[k][0] == c[0] && sky_color_[k][1] == c[1] && sky_color_[k][2] == c[2])
				continue;
			for (McVertex &v : sky_cpu_[k])
			{
				v.color[0] = c[0];
				v.color[1] = c[1];
				v.color[2] = c[2];
				v.color[3] = 1.0f;
			}
			glBindBuffer(GL_ARRAY_BUFFER, sky_vbos_[k]);
			glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(sky_cpu_[k].size() * sizeof(McVertex)), sky_cpu_[k].data());
			bound = true;
			for (int i = 0; i < 3; ++i)
				sky_color_[k][i] = c[i];
			sky_colored_[k] = true;
		}
		if (bound)
			glBindBuffer(GL_ARRAY_BUFFER, 0);
		return f;
	}
	// `gl`: the context is current (without it the names are only forgotten: deleting the context
	// frees them)
	void release(bool gl = true)
	{
		if (gl)
		{
			for (GLuint v : vaos_)
				glDeleteVertexArrays(1, &v);
			for (GLuint b : bufs_)
				glDeleteBuffers(1, &b);
			for (GLuint t : { textures.atlas, textures.normals, textures.specular, textures.lightmap, textures.sun, textures.moon })
				if (t)
					glDeleteTextures(1, &t);
		}
		vaos_.clear();
		bufs_.clear();
		sky_vbos_.clear();
		sky_counts_.clear();
		sky_cpu_.clear();
		sky_colored_[0] = sky_colored_[1] = false;
		textures = SceneTextures();
		batches.clear();
		notes.clear();
	}

private:
	std::vector<GLuint> vaos_, bufs_;
	size_t sky_first_ = 0;
	std::vector<GLuint> sky_vbos_;
	std::vector<size_t> sky_counts_;
	std::vector<std::vector<McVertex>> sky_cpu_; // the domes' vertices, to colour each frame
	float sky_color_[2][3] = {};                  // the colour each dome has on the card
	bool sky_colored_[2] = { false, false };

	static void cell_of(size_t m, int &cx, int &cy)
	{
		cx = int(m % size_t(kAtlas / kCell)) * kCell;
		cy = int(m / size_t(kAtlas / kCell)) * kCell;
	}
	GLuint texture(const std::vector<uint8_t> &rgba, int w, int h, bool mips)
	{
		GLuint t = 0;
		glGenTextures(1, &t);
		glBindTexture(GL_TEXTURE_2D, t);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
		if (mips)
			glGenerateMipmap(GL_TEXTURE_2D);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mips ? GL_NEAREST_MIPMAP_LINEAR : GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mips ? GL_NEAREST : GL_LINEAR);
		return t;
	}
	void make_atlas(const SceneSnapshot &s)
	{
		std::vector<uint8_t> albedo(size_t(kAtlas) * kAtlas * 4, 0), normals(albedo.size(), 0), specular(albedo.size(), 0);
		for (size_t m = 0; m < s.materials.size(); ++m)
		{
			const SceneMaterial &mat = s.materials[m];
			int cx, cy;
			cell_of(m, cx, cy);
			// LabPBR: red smoothness (1 - sqrt(roughness)), green F0 (255: a metal, its albedo the F0), alpha emission
			const uint8_t smooth = uint8_t(std::lround((1.0f - std::sqrt(std::clamp(mat.roughness, 0.0f, 1.0f))) * 255.0f));
			const uint8_t f0 = mat.metallic > 0.5f ? 255 : 10;
			const uint8_t emit = mat.emission > 0 ? uint8_t(std::lround(std::clamp(mat.emission, 0.0f, 1.0f) * 254.0f)) : 255;
			for (int y = 0; y < kCell; ++y)
				for (int x = 0; x < kCell; ++x)
				{
					const size_t o = (size_t(cy + y) * kAtlas + size_t(cx + x)) * 4;
					bool hole = false;
					if (mat.pattern == 1)
					{
						// leaves: a fixed scatter of holes
						const unsigned h = unsigned(x * 73856093u) ^ unsigned(y * 19349663u);
						hole = (h % 7u) < 2u;
					}
					for (int c = 0; c < 3; ++c)
						albedo[o + size_t(c)] = uint8_t(std::lround(linear_to_srgb(mat.albedo[c]) * 255.0f));
					albedo[o + 3] = hole ? 0 : uint8_t(std::lround(std::clamp(mat.albedo[3], 0.0f, 1.0f) * 255.0f));
					if(mat.image.w>0 && mat.image.h>0 && mat.image.rgba.size()==size_t(mat.image.w)*mat.image.h*4) {
						// Alpha-weighted area sampling, not nearest: thin twigs survive the cell reduction.
						unsigned sum[3]={},alpha=0,count=0;
						for(int sy=y*mat.image.h/kCell;sy<std::max(y*mat.image.h/kCell+1,(y+1)*mat.image.h/kCell);++sy)
							for(int sx=x*mat.image.w/kCell;sx<std::max(x*mat.image.w/kCell+1,(x+1)*mat.image.w/kCell);++sx) {
								size_t p=(size_t(sy)*mat.image.w+sx)*4;unsigned a=mat.image.rgba[p+3];alpha+=a;++count;
								for(int c=0;c<3;++c)sum[c]+=unsigned(mat.image.rgba[p+c])*a;
							}
						for(int c=0;c<3;++c)albedo[o+c]=alpha?uint8_t(sum[c]/alpha):0;
						albedo[o+3]=uint8_t(alpha/std::max(1u,count));
					}
					normals[o + 0] = 128;
					normals[o + 1] = 128;
					normals[o + 2] = 255; // no occlusion
					normals[o + 3] = 255; // height: the top
					specular[o + 0] = smooth;
					specular[o + 1] = f0;
					specular[o + 2] = 0;
					specular[o + 3] = emit;
				}
		}
		textures.atlas = texture(albedo, kAtlas, kAtlas, true);
		textures.normals = texture(normals, kAtlas, kAtlas, true);
		textures.specular = texture(specular, kAtlas, kAtlas, true);
		textures.atlas_size[0] = textures.atlas_size[1] = kAtlas;
		// the lightmap: block light warm, sky light cool-white
		std::vector<uint8_t> lm(16 * 16 * 4);
		for (int sy = 0; sy < 16; ++sy)
			for (int bx = 0; bx < 16; ++bx)
			{
				const float b = bx / 15.0f, k = sy / 15.0f;
				const float r = std::min(1.0f, 0.05f + k * 0.95f + b * 1.0f), g = std::min(1.0f, 0.05f + k * 0.95f + b * 0.8f), bl = std::min(1.0f, 0.08f + k * 1.0f + b * 0.55f);
				const size_t o = (size_t(sy) * 16 + size_t(bx)) * 4;
				lm[o] = uint8_t(r * 255);
				lm[o + 1] = uint8_t(g * 255);
				lm[o + 2] = uint8_t(bl * 255);
				lm[o + 3] = 255;
			}
		textures.lightmap = texture(lm, 16, 16, false);
		// a sun and a moon: discs
		std::vector<uint8_t> sun(32 * 32 * 4), moon(32 * 32 * 4);
		for (int y = 0; y < 32; ++y)
			for (int x = 0; x < 32; ++x)
			{
				const float d = std::hypot(x - 15.5f, y - 15.5f) / 15.5f;
				const uint8_t a = d < 0.5f ? 255 : 0;
				const size_t o = (size_t(y) * 32 + size_t(x)) * 4;
				sun[o] = 255; sun[o + 1] = 245; sun[o + 2] = 200; sun[o + 3] = a;
				moon[o] = 200; moon[o + 1] = 210; moon[o + 2] = 230; moon[o + 3] = a;
			}
		textures.sun = texture(sun, 32, 32, false);
		textures.moon = texture(moon, 32, 32, false);
	}
	void atlas_uv(size_t m, const float uv[2], float out[2], float mid[2]) const
	{
		int cx, cy;
		cell_of(m, cx, cy);
		const float u = std::clamp(uv[0], 0.0f, 1.0f), v = std::clamp(uv[1], 0.0f, 1.0f);
		out[0] = (cx + 0.5f + u * (kCell - 1)) / kAtlas;
		out[1] = (cy + 0.5f + v * (kCell - 1)) / kAtlas;
		mid[0] = (cx + kCell * 0.5f) / kAtlas;
		mid[1] = (cy + kCell * 0.5f) / kAtlas;
	}
	GLuint upload_vao(const std::vector<McVertex> &v, const std::vector<uint32_t> &idx)
	{
		GLuint vao = 0, vb = 0, ib = 0;
		glGenVertexArrays(1, &vao);
		glBindVertexArray(vao);
		glGenBuffers(1, &vb);
		glBindBuffer(GL_ARRAY_BUFFER, vb);
		glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(v.size() * sizeof(McVertex)), v.data(), GL_STATIC_DRAW);
		glGenBuffers(1, &ib);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib);
		glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(idx.size() * sizeof(uint32_t)), idx.data(), GL_STATIC_DRAW);
		const GLsizei st = sizeof(McVertex);
		const auto off = [](size_t o) { return reinterpret_cast<void *>(o); };
		// the built-ins, as the compatibility profile feeds them
		glEnableClientState(GL_VERTEX_ARRAY);
		glVertexPointer(3, GL_FLOAT, st, off(offsetof(McVertex, pos)));
		glEnableClientState(GL_NORMAL_ARRAY);
		glNormalPointer(GL_FLOAT, st, off(offsetof(McVertex, normal)));
		glEnableClientState(GL_COLOR_ARRAY);
		glColorPointer(4, GL_FLOAT, st, off(offsetof(McVertex, color)));
		glClientActiveTexture(GL_TEXTURE0);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glTexCoordPointer(2, GL_FLOAT, st, off(offsetof(McVertex, uv)));
		glClientActiveTexture(GL_TEXTURE1);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glTexCoordPointer(2, GL_FLOAT, st, off(offsetof(McVertex, light)));
		glClientActiveTexture(GL_TEXTURE0);
		// the format's named attributes (runtime.h binds these locations)
		const auto attr = [&](GLuint loc, int n, size_t o) {
			glEnableVertexAttribArray(loc);
			glVertexAttribPointer(loc, n, GL_FLOAT, GL_FALSE, st, off(o));
		};
		attr(10, 4, offsetof(McVertex, entity));
		attr(11, 4, offsetof(McVertex, mid_uv));
		attr(12, 4, offsetof(McVertex, tangent));
		attr(13, 4, offsetof(McVertex, mid_block));
		glVertexAttrib4f(14, 0, 0, 0, 0); // at_velocity: nothing here moves between frames by its vertices
		// and the core-profile names Iris uses
		attr(1, 3, offsetof(McVertex, pos));
		attr(4, 4, offsetof(McVertex, color));
		attr(5, 2, offsetof(McVertex, uv));
		attr(7, 3, offsetof(McVertex, normal));
		// (Iris declares the lightmap and overlay coordinates as ivec2)
		glEnableVertexAttribArray(6);
		glVertexAttribIPointer(6, 2, GL_INT, st, off(offsetof(McVertex, light_i)));
		glEnableVertexAttribArray(15);
		glVertexAttribIPointer(15, 2, GL_INT, st, off(offsetof(McVertex, overlay_i)));
		glBindVertexArray(0);
		vaos_.push_back(vao);
		bufs_.push_back(vb);
		bufs_.push_back(ib);
		return vao;
	}
	// Packs bend their shadow map's coordinates (finer near the eye) vertex by vertex, and sway
	// leaves and water by vertex too: they are written for Minecraft, where no face is wider than a
	// block. A face many metres across is cut into triangles no longer than `max_edge` on a side,
	// or what lies inside it is placed in the shadow map along straight lines that the pack's
	// lookups bend: half of a large ground quad came out in its own shadow.
	static SceneMesh tessellate(const SceneMesh &in, float max_edge)
	{
		SceneMesh out;
		out.material = in.material;
		out.shadow = in.shadow;
		out.label = in.label;
		const auto lerp = [](const SceneVertex &a, const SceneVertex &b, const SceneVertex &c, float u, float v) {
			SceneVertex r;
			const float w = 1.0f - u - v;
			for (int k = 0; k < 3; ++k)
			{
				r.p[k] = a.p[k] * w + b.p[k] * u + c.p[k] * v;
				r.n[k] = a.n[k] * w + b.n[k] * u + c.n[k] * v;
			}
			for (int k = 0; k < 2; ++k)
				r.uv[k] = a.uv[k] * w + b.uv[k] * u + c.uv[k] * v;
			return r;
		};
		for (size_t t = 0; t + 2 < in.idx.size(); t += 3)
		{
			const SceneVertex &a = in.v[in.idx[t]], &b = in.v[in.idx[t + 1]], &c = in.v[in.idx[t + 2]];
			const auto len = [](const SceneVertex &p, const SceneVertex &q) {
				return std::sqrt((p.p[0] - q.p[0]) * (p.p[0] - q.p[0]) + (p.p[1] - q.p[1]) * (p.p[1] - q.p[1]) + (p.p[2] - q.p[2]) * (p.p[2] - q.p[2]));
			};
			const float longest = std::max({ len(a, b), len(b, c), len(c, a) });
			const int n = std::clamp(int(std::ceil(longest / max_edge)), 1, 256);
			const uint32_t base = uint32_t(out.v.size());
			// a triangular grid of n x n small triangles
			for (int i = 0; i <= n; ++i)
				for (int j = 0; j <= n - i; ++j)
					out.v.push_back(lerp(a, b, c, float(i) / n, float(j) / n));
			const auto at = [&](int i, int j) { return base + uint32_t(i * (n + 1) - i * (i - 1) / 2 + j); };
			for (int i = 0; i < n; ++i)
				for (int j = 0; j < n - i; ++j)
				{
					out.idx.insert(out.idx.end(), { at(i, j), at(i + 1, j), at(i, j + 1) });
					if (j + 1 < n - i)
						out.idx.insert(out.idx.end(), { at(i + 1, j), at(i + 1, j + 1), at(i, j + 1) });
				}
		}
		return out;
	}
	void add_mesh(const SceneSnapshot &s, const SceneMesh &source)
	{
		const SceneMesh mesh = tessellate(source, 4.0f);
		const SceneMaterial &mat = s.materials[mesh.material];
		std::vector<McVertex> v(mesh.v.size());
		for (size_t i = 0; i < mesh.v.size(); ++i)
		{
			const SceneVertex &a = mesh.v[i];
			McVertex &o = v[i];
			to_mc(a.p, o.pos);
			to_mc(a.n, o.normal);
			for (float &c : o.color)
				c = 1.0f;
			float mid[2];
			atlas_uv(mesh.material, a.uv, o.uv, mid);
			o.light[0] = mat.emission > 0 ? 240.0f * std::min(1.0f, mat.emission) : 0.0f;
			o.light[1] = 240.0f;
			o.light_i[0] = int(o.light[0]);
			o.light_i[1] = int(o.light[1]);
			o.overlay_i[0] = 0;
			o.overlay_i[1] = 10;
			o.entity[0] = float(material_block[mesh.material]);
			o.entity[1] = mat.cls == MaterialClass::Cutout ? 1.0f : 0.0f;
			o.entity[2] = o.entity[3] = 0;
			o.mid_uv[0] = mid[0];
			o.mid_uv[1] = mid[1];
			o.mid_uv[2] = o.mid_uv[3] = 0;
			// a tangent across the normal (the materials have no direction of their own)
			const float *n = o.normal;
			float t[3] = { -n[2], 0, n[0] };
			if (std::fabs(n[1]) > 0.9f)
			{
				t[0] = 1;
				t[1] = t[2] = 0;
			}
			const float tl = std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
			for (int k = 0; k < 3; ++k)
				o.tangent[k] = t[k] / std::max(tl, 1e-6f);
			o.tangent[3] = 1;
			o.mid_block[0] = o.mid_block[1] = o.mid_block[2] = 0;
			o.mid_block[3] = mat.emission > 0 ? 15.0f * std::min(1.0f, mat.emission) : 0.0f;
		}
		DrawBatch b;
		b.vao = upload_vao(v, mesh.idx);
		b.count = GLsizei(mesh.idx.size());
		b.shadow = mesh.shadow;
		b.label = mesh.label;
		switch (mat.cls)
		{
		case MaterialClass::Cutout: b.kind = DrawKind::Cutout; break;
		case MaterialClass::Glass: case MaterialClass::Water: b.kind = DrawKind::Translucent; break;
		default: b.kind = mat.vehicle ? DrawKind::Entity : DrawKind::Solid; break;
		}
		if (mat.vehicle)
		{
			const auto it = entity_ids.find("minecart");
			b.entity_id = it != entity_ids.end() ? it->second : -1;
		}
		batches.push_back(b);
	}
	// The sky: a sphere round the eye (Minecraft's two discs, one above and a dark one below, left a
	// band round the horizon that nothing was drawn in: where the land ends short of the horizon a
	// strip of the clear colour showed), its upper part down to a little below the horizon in the sky's
	// colour, the rest in the fog's; the sun and the moon as quads 100 m out
	void add_sky()
	{
		sky_first_ = batches.size();
		const auto dome = [&](float el0, float el1, const char *label) {
			std::vector<McVertex> v;
			std::vector<uint32_t> idx;
			McVertex c{};
			for (float &x : c.color)
				x = 1;
			c.light[1] = 240;
			c.light_i[1] = 240;
			c.overlay_i[1] = 10;
			c.entity[0] = -1;
			const int rings = 12, segs = 48;
			for (int r = 0; r <= rings; ++r)
			{
				const float el = el0 + (el1 - el0) * float(r) / float(rings);
				for (int k = 0; k <= segs; ++k)
				{
					const float az = float(k) / float(segs) * 6.2831853f;
					McVertex e = c;
					e.pos[0] = 512.0f * std::cos(el) * std::cos(az);
					e.pos[1] = 512.0f * std::sin(el);
					e.pos[2] = 512.0f * std::cos(el) * std::sin(az);
					e.normal[0] = -std::cos(el) * std::cos(az); // (facing the eye)
					e.normal[1] = -std::sin(el);
					e.normal[2] = -std::cos(el) * std::sin(az);
					v.push_back(e);
				}
			}
			for (int r = 0; r < rings; ++r)
				for (int k = 0; k < segs; ++k)
				{
					const uint32_t a = uint32_t(r * (segs + 1) + k), b = a + uint32_t(segs + 1);
					idx.insert(idx.end(), { a, b, a + 1, a + 1, b, b + 1 });
				}
			DrawBatch b;
			b.kind = DrawKind::SkyBasic;
			b.vao = upload_vao(v, idx);
			b.count = GLsizei(idx.size());
			b.shadow = false;
			b.label = label;
			batches.push_back(b);
			sky_vbos_.push_back(bufs_[bufs_.size() - 2]); // (the vertex buffer: upload_vao adds it, then the index buffer)
			sky_counts_.push_back(v.size());
			sky_cpu_.push_back(v);
		};
		const float down = -0.12f; // (some 7 degrees below the horizon: the sky's colour reaches past the land's edge)
		dome(down, 1.5707963f, "sky");
		dome(-1.5707963f, down, "void");
	}
};

// ---------------------------------------------------------------- a scene to test with (M0)
// A station on open ground: a platform, a metal train car with glass windows, a pond, trees with
// cut-out leaves, and a lamp that glows. Everything is placed so that the tests know where it is.
struct SyntheticScene
{
	SceneSnapshot snap;
	// what the tests look at (NIMBY axes)
	double train_side[3], window[3], water[3], ground[3], lamp[3], leaf_solid[3], platform_top[3];
	static uint32_t quad(SceneMesh &m, const float a[3], const float b[3], const float c[3], const float d[3], const float n[3])
	{
		const uint32_t base = uint32_t(m.v.size());
		const float uv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
		const float *p[4] = { a, b, c, d };
		for (int i = 0; i < 4; ++i)
		{
			SceneVertex v;
			for (int k = 0; k < 3; ++k)
			{
				v.p[k] = p[i][k];
				v.n[k] = n[k];
			}
			v.uv[0] = uv[i][0];
			v.uv[1] = uv[i][1];
			m.v.push_back(v);
		}
		m.idx.insert(m.idx.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
		return base;
	}
	static void box(SceneMesh &m, float x0, float y0, float z0, float x1, float y1, float z1)
	{
		const float n[6][3] = { { 0, 0, 1 }, { 0, 0, -1 }, { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 } };
		const float v[8][3] = { { x0, y0, z0 }, { x1, y0, z0 }, { x1, y1, z0 }, { x0, y1, z0 }, { x0, y0, z1 }, { x1, y0, z1 }, { x1, y1, z1 }, { x0, y1, z1 } };
		quad(m, v[4], v[5], v[6], v[7], n[0]);
		quad(m, v[3], v[2], v[1], v[0], n[1]);
		quad(m, v[1], v[2], v[6], v[5], n[2]);
		quad(m, v[3], v[0], v[4], v[7], n[3]);
		quad(m, v[2], v[3], v[7], v[6], n[4]);
		quad(m, v[0], v[1], v[5], v[4], n[5]);
	}
	SyntheticScene()
	{
		auto &mats = snap.materials;
		const auto mat = [&](const char *name, MaterialClass c, float r, float g, float b, float a, float rough, float metal, float emit, std::vector<std::string> blocks) {
			SceneMaterial m;
			m.name = name;
			m.cls = c;
			m.albedo[0] = r;
			m.albedo[1] = g;
			m.albedo[2] = b;
			m.albedo[3] = a;
			m.roughness = rough;
			m.metallic = metal;
			m.emission = emit;
			m.blocks = std::move(blocks);
			mats.push_back(m);
			return uint32_t(mats.size() - 1);
		};
		const uint32_t grass = mat("grass", MaterialClass::Opaque, 0.18f, 0.32f, 0.08f, 1, 0.9f, 0, 0, { "minecraft:grass_block", "grass_block" });
		const uint32_t concrete = mat("concrete", MaterialClass::Opaque, 0.55f, 0.54f, 0.50f, 1, 0.85f, 0, 0, { "minecraft:smooth_stone", "minecraft:stone", "stone" });
		const uint32_t metal = mat("train paint", MaterialClass::Opaque, 0.75f, 0.76f, 0.78f, 1, 0.3f, 1, 0, { "minecraft:iron_block" });
		mats[metal].vehicle = true;
		const uint32_t glass = mat("window glass", MaterialClass::Glass, 0.25f, 0.35f, 0.40f, 0.35f, 0.05f, 0, 0, { "minecraft:glass", "glass", "minecraft:glass_pane" });
		const uint32_t water = mat("water", MaterialClass::Water, 0.05f, 0.18f, 0.25f, 0.6f, 0.02f, 0, 0, { "minecraft:water", "water", "minecraft:flowing_water" });
		const uint32_t leaves = mat("leaves", MaterialClass::Cutout, 0.12f, 0.30f, 0.06f, 1, 0.7f, 0, 0, { "minecraft:oak_leaves", "oak_leaves", "minecraft:leaves" });
		mats[leaves].pattern = 1;
		const uint32_t lamp = mat("lamp", MaterialClass::Emissive, 1.0f, 0.85f, 0.55f, 1, 0.5f, 0, 1, { "minecraft:sea_lantern", "minecraft:glowstone", "glowstone", "minecraft:lantern" });
		const auto mesh = [&](uint32_t material, const char *label) {
			SceneMesh m;
			m.material = material;
			m.label = label;
			snap.meshes.push_back(m);
			return &snap.meshes.back();
		};
		snap.meshes.reserve(16);
		{
			SceneMesh *g = mesh(grass, "ground");
			const float a[3] = { -200, -200, 0 }, b[3] = { 200, -200, 0 }, c[3] = { 200, 200, 0 }, d[3] = { -200, 200, 0 }, n[3] = { 0, 0, 1 };
			quad(*g, a, b, c, d, n);
		}
		box(*mesh(concrete, "platform"), -20, -2, 0, 20, 2, 1.0f);
		box(*mesh(metal, "train"), -12, 3, 0.5f, 12, 6, 4.0f);
		{
			// windows on the south side of the car, 2 cm off its side
			SceneMesh *w = mesh(glass, "windows");
			const float n[3] = { 0, -1, 0 };
			for (int i = 0; i < 5; ++i)
			{
				const float x0 = -10.0f + i * 4.2f, x1 = x0 + 3.0f;
				const float a[3] = { x0, 2.98f, 2.2f }, b[3] = { x1, 2.98f, 2.2f }, c[3] = { x1, 2.98f, 3.4f }, d[3] = { x0, 2.98f, 3.4f };
				quad(*w, a, b, c, d, n);
			}
		}
		{
			SceneMesh *p = mesh(water, "pond");
			const float a[3] = { 16, 8, 0.4f }, b[3] = { 36, 8, 0.4f }, c[3] = { 36, 28, 0.4f }, d[3] = { 16, 28, 0.4f }, n[3] = { 0, 0, 1 };
			quad(*p, a, b, c, d, n);
		}
		{
			// trees: two crossed quads of leaves each, on a line north-west of the station
			SceneMesh *t = mesh(leaves, "trees");
			for (int i = 0; i < 6; ++i)
			{
				const float x = -30.0f - i * 6.0f, y = 17.0f + (i % 2) * 5.0f;
				const float a1[3] = { x - 3, y, 0 }, b1[3] = { x + 3, y, 0 }, c1[3] = { x + 3, y, 7 }, d1[3] = { x - 3, y, 7 }, n1[3] = { 0, -1, 0 };
				quad(*t, a1, b1, c1, d1, n1);
				const float a2[3] = { x, y - 3, 0 }, b2[3] = { x, y + 3, 0 }, c2[3] = { x, y + 3, 7 }, d2[3] = { x, y - 3, 7 }, n2[3] = { 1, 0, 0 };
				quad(*t, a2, b2, c2, d2, n2);
			}
		}
		box(*mesh(concrete, "lamp post"), 15.8f, -1.2f, 1.0f, 16.2f, -0.8f, 5.0f);
		box(*mesh(lamp, "lamp"), 15.4f, -1.4f, 5.0f, 16.6f, -0.2f, 5.8f);
		snap.meshes.back().shadow = false;
		snap.eye[0] = 0;
		snap.eye[1] = -34;
		snap.eye[2] = 9;
		snap.look_at[0] = 0;
		snap.look_at[1] = 2;
		snap.look_at[2] = 2;
		const double ts[3] = { 0.0, 2.999, 1.6 }, wi[3] = { -8.5, 2.97, 2.8 }, wa[3] = { 26.0, 18.0, 0.4 }, gr[3] = { -8.0, -14.0, 0.0 }, la[3] = { 16.0, -1.41, 5.4 },
			ls[3] = { -30.0, 17.0, 3.5 }, pt[3] = { 4.0, -1.0, 1.0 };
		for (int k = 0; k < 3; ++k)
		{
			train_side[k] = ts[k];
			window[k] = wi[k];
			this->water[k] = wa[k];
			ground[k] = gr[k];
			this->lamp[k] = la[k];
			leaf_solid[k] = ls[k];
			platform_top[k] = pt[k];
		}
	}
	// the sun for an hour of the day (NIMBY axes): rises in the east, south at noon, 50 degrees up at most
	static void sun_at(double hour, float out[3])
	{
		const double a = (hour - 6.0) / 12.0 * 3.14159265358979; // 0 at 6:00, pi at 18:00
		const double up = std::sin(a), across = std::cos(a);
		out[0] = float(across);
		out[1] = float(-0.64 * std::max(0.0, up) - 0.2);
		out[2] = float(up * 0.77);
	}
};
} // namespace n3d::iris
