// The shader-pack backend inside the add-on: the game's process, its render thread.
//
// The add-on draws its 3D scene with Direct3D 11 into the game's picture. With a shader pack chosen
// it hands the scene to the pack instead: every triangle its own vertex shaders place is written
// once more, by geometry shaders, into a buffer as Minecraft vertices (CapVertex: Minecraft's axes,
// a cell of the pack's atlas, the block id the pack knows the material by), and the land's colours
// into a picture of their own. This side has an OpenGL context on the same thread and the same
// adapter, sees that buffer and that picture through WGL_NV_DX_interop2 without a copy, runs the
// pack over them, and leaves the pack's picture in a third shared texture, which the add-on lays
// over the game's.
//
// Anything here may fail (no interop, another adapter, a pack that does not compile, too little
// memory): open() and frame() then say why, and the add-on draws the scene itself as before. That
// includes an exception (a pack's input that asks for more memory than there is, say): every public
// entry point catches it and returns a failure, since it would otherwise unwind through the game's
// render thread and end the game.
#pragma once
#include <chrono>
#include <cstdlib>
#include <d3d11.h>
#include <exception>
#include <string>
#include <vector>

#include "d3d_share.h"
#include "gl.h"
#include "pack.h"
#include "runtime.h"
#include "scene.h"
#include "surfaces.h"
#include "../foliage_texture.h"

namespace n3d::iris
{
// A vertex as the add-on's capture writes it (stream output: eleven 32-bit words)
struct CapVertex
{
	float pos[3];       // Minecraft's axes (x east, y up, z south), real metres from the scene origin
	uint32_t normal;    // x, y, z as signed bytes (and a 0)
	uint32_t color;     // r, g, b, a as bytes: the vertex colour (the material's colour, sRGB)
	uint32_t uv;        // u, v as halves: in the atlas, or in the land's picture
	uint32_t light;     // block light, sky light as shorts (0..240)
	uint32_t entity;    // the block id, the render type as shorts
	uint32_t mid_uv;    // the middle of the material's cell, as halves
	uint32_t tangent;   // x, y, z, w as signed bytes
	uint32_t mid_block; // to the block's middle x 64 (x, y, z) and the light it gives (w), signed bytes
};
static_assert(sizeof(CapVertex) == 44, "the capture's vertex is eleven words");

// The add-on's materials: a cell of the atlas each, white (the vertex colour is the colour) with
// its own LabPBR specular, known to the pack by the blocks named (SceneAdapter looks them up)
enum CapMaterial : int
{
	kCapStone,        // concrete, ballast, walls, roofs, asphalt
	kCapMetal,        // rails, railings, masts
	kCapLeaves,       // trees
	kCapWater,
	kCapGlass,
	kCapLamp,         // gives light
	kCapVehicle,      // painted; drawn as an entity
	kCapVehicleMetal, // bare metal; drawn as an entity
	kCapMaterials
};
// For the add-on's geometry shaders, per material: its cell (xy the corner, z the size, w the
// block id) and (xy the cell's middle, z the block light it is lit with 0..240, w the light it
// gives 0..15)
struct CapCell
{
	float cell[4];
	float mid[4];
};

// The capture's buffers, one for each way the pack draws what is in it
enum CapSlot : int
{
	kSlotLand,        // the land (its colours from the land's picture, not the atlas)
	kSlotSolid,       // the railway, buildings, roads, trees
	kSlotEntities,    // trains, the traffic, boats
	kSlotTranslucent, // water, glass
	kSlotBuildings,   // buildings: their walls' windows from the facade's textures, which repeat
	kSlotTrack,       // the tops of the railway's beds and decks: their sleepers from the track's texture, which repeats
	kSlotFoliage,     // the trees: their branch cards cut out (the leaves' cell of the atlas holds the branch atlas)
	// the buildings' other families of faces (buildings.h bfam; kSlotBuildings: the rendered walls), each
	// with its own textures (surfaces.h)
	kSlotBrick,       // brick walls
	kSlotGlassWalls,  // the walls of glass towers
	kSlotRoofs,       // flat roofs
	kSlotPitched,     // tiled roofs
	kCapSlots
};
// What to draw of a capture buffer: its first `count` vertices (those past what was written are
// zeros: triangles of no size)
struct CapRange
{
	int slot = kSlotSolid;
	uint32_t count = 0;
};

class Bridge
{
public:
	~Bridge() { close(); } // (close() lets nothing out)
	std::vector<std::string> notes; // what happened, for the add-on's log (it takes them)
	std::string pack_name;
	double open_ms = 0;   // reading and building the pack
	double frame_ms = 0;  // the last frame, on the CPU
	int facade_variant = 0; // the facade's textures drawn with last: 0 by day, 1-3 more windows lit
	// the add-on's textures (textures.h), for the buildings' surfaces (surfaces.h): set before open();
	// none, the walls get the drawn facade of before and the other families its plain wall
	const TextureLibrary *textures = nullptr;
	int surfaces_made = 0;
	double step_ms[4] = {}; // ... of it: taking the capture from Direct3D, the pack's passes, handing the capture back, its picture to Direct3D
	bool measure = false; // time the pack's passes on the card (waits for it: for tests)
	std::vector<PassTime> times;

	bool ready() const { return ready_; }
	int width() const { return w_; }
	int height() const { return h_; }
	const CapCell *cells() const { return cells_; }
	const ShaderPack &pack() const { return pack_; }
	const Runtime &runtime() const { return rt_; }
	const GlCaps &caps() const { return gl_.caps(); }

	// The context, the sharing with `dev`, and the pack at `path` (a zip or a folder, read where it
	// is) built for w x h. False, `err` saying why, if anything is missing: nothing is left open.
	bool open(ID3D11Device *dev, const std::string &path, const std::string &profile, int w, int h, std::string &err, const OptionValues &chosen = {})
	{
		// (the outer catch: only the words of a failure could still throw there)
		try
		{
			close();
			if (!load_opengl32(err))
				return false;
			Keep keep;
			try
			{
				return open_now(dev, path, profile, w, h, err, chosen);
			}
			catch (const std::exception &e)
			{
				say(err, "opening the pack", e.what());
			}
			catch (...)
			{
				say(err, "opening the pack", nullptr);
			}
			close_all();
		}
		catch (...)
		{
		}
		ready_ = false;
		return false;
	}
	void close() noexcept
	{
		if (opengl32_module() == nullptr)
			return;
		try
		{
			Keep keep;
			close_all();
		}
		catch (...)
		{
		}
	}
	// the pack built again for a new size of the game's picture (its programs kept)
	bool resize(int w, int h, std::string &err)
	{
		try
		{
			if (w == w_ && h == h_)
				return true;
			if (opengl32_module() == nullptr)
			{
				err = "the pack is not open";
				return false;
			}
			Keep keep;
			try
			{
				if (!gl_.current())
				{
					err = "the pack's OpenGL context could not be made current";
					ready_ = false;
					return false;
				}
				ready_ = build(w, h, err);
				return ready_;
			}
			catch (const std::exception &e)
			{
				say(err, "resizing the pack", e.what());
			}
			catch (...)
			{
				say(err, "resizing the pack", nullptr);
			}
		}
		catch (...)
		{
		}
		ready_ = false;
		return false;
	}
	// Capture buffer `slot`, with room for `vertices` at least (a new one, registered again, when it had
	// less). Null on failure.
	ID3D11Buffer *capture(int slot, uint32_t vertices, std::string &err)
	{
		try
		{
			if (slot < 0 || slot >= kCapSlots)
			{
				err = "no capture buffer " + std::to_string(slot);
				return nullptr;
			}
			Cap &c = cap_[slot];
			if (c.d3d != nullptr && c.room >= vertices)
				return c.d3d;
			if (opengl32_module() == nullptr || dev_ == nullptr)
			{
				err = "the pack is not open";
				return nullptr;
			}
			Keep keep;
			try
			{
				if (!gl_.current())
				{
					err = "the pack's OpenGL context could not be made current";
					return nullptr;
				}
				return capture_now(slot, vertices, err);
			}
			catch (const std::exception &e)
			{
				say(err, "a capture buffer", e.what());
			}
			catch (...)
			{
				say(err, "a capture buffer", nullptr);
			}
		}
		catch (...)
		{
		}
		return nullptr;
	}
	uint32_t capture_room(int slot) const { return slot >= 0 && slot < kCapSlots ? cap_[slot].room : 0; }
	// The land's picture: size x size, RGBA8 with all its mips, drawn by the add-on. Null on failure.
	ID3D11Texture2D *land(int size, std::string &err)
	{
		try
		{
			if (land_ != nullptr && land_size_ == size)
				return land_;
			if (opengl32_module() == nullptr || dev_ == nullptr)
			{
				err = "the pack is not open";
				return nullptr;
			}
			Keep keep;
			try
			{
				if (!gl_.current())
				{
					err = "the pack's OpenGL context could not be made current";
					return nullptr;
				}
				return land_now(size, err);
			}
			catch (const std::exception &e)
			{
				say(err, "the land's picture", e.what());
			}
			catch (...)
			{
				say(err, "the land's picture", nullptr);
			}
		}
		catch (...)
		{
		}
		return nullptr;
	}
	// the pack's picture, for the add-on to lay over the game's
	ID3D11ShaderResourceView *picture() const { return pic_srv_; }

	// One frame of the pack over the captured scene (`view`: the camera, the sun, the clock and the
	// weather; `up`: which way is up on the screen, Minecraft's axes; `lit_windows`: the share of the
	// buildings' windows lit, 0 by day)
	bool frame(const SceneSnapshot &view, const double up[3], const std::vector<CapRange> &ranges, float lit_windows, std::string &err,
		const std::vector<uint8_t> *boards = nullptr, uint64_t revision = 0)
	{
		try
		{
			if (!ready_)
			{
				err = "not ready";
				return false;
			}
			Keep keep;
			if (!gl_.current())
			{
				err = "the pack's OpenGL context could not be made current";
				ready_ = false;
				return false;
			}
			locked_n_ = 0;
			try
			{
				if (boards && revision != board_revision_ && !boards->empty())
				{
					static_assert(kCapMaterials == 8 && SceneAdapter::kAtlas == 1024 && SceneAdapter::kCell == 256);
					if (boards->size() <= 1024 * 512 * 4 && boards->size() % (1024 * 4) == 0)
					{
						glBindTexture(GL_TEXTURE_2D, scene_.textures.atlas);
						glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 512, 1024, GLsizei(boards->size() / 4096), GL_RGBA, GL_UNSIGNED_BYTE, boards->data());
						glGenerateMipmap(GL_TEXTURE_2D);
						glBindTexture(GL_TEXTURE_2D, 0);
						board_revision_ = revision;
					}
				}
				return frame_now(view, up, ranges, lit_windows, err);
			}
			catch (const std::exception &e)
			{
				say(err, "a frame of the pack", e.what());
			}
			catch (...)
			{
				say(err, "a frame of the pack", nullptr);
			}
			// (what was locked to OpenGL goes back to Direct3D 11, or the add-on's own drawing would wait on it)
			if (locked_n_ > 0)
				wglDXUnlockObjectsNV_(share_.device(), locked_n_, locked_);
			locked_n_ = 0;
		}
		catch (...)
		{
		}
		ready_ = false;
		return false;
	}

private:
	// what an exception says, as the failure's reason (and nothing thrown while saying it)
	static void say(std::string &err, const char *what, const char *why) noexcept
	{
		try
		{
			err = std::string(what) + " failed: " + (why != nullptr ? why : "an unknown exception");
		}
		catch (...)
		{
		}
	}
	bool open_now(ID3D11Device *dev, const std::string &path, const std::string &profile, int w, int h, std::string &err, const OptionValues &chosen)
	{
		const auto t0 = std::chrono::steady_clock::now();
		const char *dbg = getenv("N3D_PACK_DEBUG");
		if (!gl_.open(err, dbg != nullptr && *dbg == '1', true))
			return false;
		const GlCaps &c = gl_.caps();
		notes.push_back("OpenGL " + c.version + " on " + c.renderer + (c.compatibility ? " (compatibility profile)" : " (NOT the compatibility profile)"));
		if (!c.compatibility || !c.dx_interop)
		{
			err = !c.compatibility ? "the driver gives no OpenGL compatibility profile" : "the OpenGL driver cannot share with Direct3D 11 (no WGL_NV_DX_interop2)";
			close_all();
			return false;
		}
		dev_ = dev;
		dev_->AddRef();
		if (!share_.open(dev, err))
		{
			close_all();
			return false;
		}
		notes.push_back("Direct3D 11 on " + share_.adapter + (share_.luid_checked ? ", the same adapter as OpenGL (LUID)" : ""));
		pack_.nimby_scale = true;
		pack_.lenient_choices = true;
		if (!pack_.load(path, c, chosen, profile, err))
		{
			err = "the pack was not read: " + err;
			close_all();
			return false;
		}
		pack_name = path.substr(path.find_last_of("/\\") + 1);
		for (const std::string &n : pack_.report.warnings)
			notes.push_back("pack: " + n);
		for (const std::string &n : pack_.report.notes)
			if (n.rfind("option ", 0) == 0)
				notes.push_back("pack: " + n);
		if (!make_scene(err) || !build(w, h, err))
		{
			close_all();
			return false;
		}
		open_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		ready_ = true;
		return true;
	}
	ID3D11Buffer *capture_now(int slot, uint32_t vertices, std::string &err)
	{
		Cap &c = cap_[slot];
		D3D11_BUFFER_DESC bd = {};
		// (a buffer of more than 4 GiB is none D3D11 makes: the count held to what fits)
		vertices = std::min<uint32_t>(vertices, UINT32_MAX / uint32_t(sizeof(CapVertex)));
		bd.ByteWidth = UINT(vertices) * UINT(sizeof(CapVertex));
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_STREAM_OUTPUT;
		ID3D11Buffer *fresh = nullptr;
		if (FAILED(dev_->CreateBuffer(&bd, nullptr, &fresh)))
		{
			if (c.d3d != nullptr)
			{
				// (the one there is kept: what does not fit in it is left out, and the log says so)
				if (!grow_refused_[slot])
					notes.push_back("capture buffer " + std::to_string(slot) + ": no room on the card for " + std::to_string(bd.ByteWidth >> 20) + " MiB; the one of " +
						std::to_string(uint64_t(c.room) * sizeof(CapVertex) >> 20) + " MiB is kept");
				grow_refused_[slot] = true;
				return c.d3d;
			}
			err = "no room on the card for a capture buffer of " + std::to_string(bd.ByteWidth >> 20) + " MiB";
			return nullptr;
		}
		release_capture(slot);
		c.d3d = fresh;
		glGenBuffers(1, &c.gl);
		c.obj = wglDXRegisterObjectNV_(share_.device(), c.d3d, c.gl, GL_NONE, WGL_ACCESS_READ_ONLY_NV);
		if (c.obj == nullptr || !wglDXLockObjectsNV_(share_.device(), 1, &c.obj))
		{
			err = "the driver would not share a capture buffer with OpenGL";
			release_capture(slot);
			return nullptr;
		}
		// the vertex layout, as Minecraft's programs read it (the locations runtime.h binds)
		glGenVertexArrays(1, &c.vao);
		glBindVertexArray(c.vao);
		glBindBuffer(GL_ARRAY_BUFFER, c.gl);
		const GLsizei st = sizeof(CapVertex);
		const auto off = [](size_t o) { return reinterpret_cast<void *>(o); };
		glEnableClientState(GL_VERTEX_ARRAY);
		glVertexPointer(3, GL_FLOAT, st, off(offsetof(CapVertex, pos)));
		glEnableClientState(GL_NORMAL_ARRAY);
		glNormalPointer(GL_BYTE, st, off(offsetof(CapVertex, normal)));
		glEnableClientState(GL_COLOR_ARRAY);
		glColorPointer(4, GL_UNSIGNED_BYTE, st, off(offsetof(CapVertex, color)));
		glClientActiveTexture(GL_TEXTURE0);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glTexCoordPointer(2, GL_HALF_FLOAT, st, off(offsetof(CapVertex, uv)));
		glClientActiveTexture(GL_TEXTURE1);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glTexCoordPointer(2, GL_SHORT, st, off(offsetof(CapVertex, light)));
		glClientActiveTexture(GL_TEXTURE0);
		const auto attr = [&](GLuint loc, int n, GLenum type, bool norm, size_t o) {
			glEnableVertexAttribArray(loc);
			glVertexAttribPointer(loc, n, type, norm ? GL_TRUE : GL_FALSE, st, off(o));
		};
		attr(1, 3, GL_FLOAT, false, offsetof(CapVertex, pos));
		attr(4, 4, GL_UNSIGNED_BYTE, true, offsetof(CapVertex, color));
		attr(5, 2, GL_HALF_FLOAT, false, offsetof(CapVertex, uv));
		attr(7, 3, GL_BYTE, true, offsetof(CapVertex, normal));
		attr(10, 2, GL_SHORT, false, offsetof(CapVertex, entity));
		attr(11, 2, GL_HALF_FLOAT, false, offsetof(CapVertex, mid_uv));
		attr(12, 4, GL_BYTE, true, offsetof(CapVertex, tangent));
		attr(13, 4, GL_BYTE, false, offsetof(CapVertex, mid_block));
		glEnableVertexAttribArray(6); // Iris's ivec2 vaUV2: the lightmap coordinates again
		glVertexAttribIPointer(6, 2, GL_SHORT, st, off(offsetof(CapVertex, light)));
		glBindVertexArray(0);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		wglDXUnlockObjectsNV_(share_.device(), 1, &c.obj);
		c.room = vertices;
		notes.push_back("capture buffer " + std::to_string(slot) + ": room for " + std::to_string(vertices) + " vertices (" + std::to_string(bd.ByteWidth >> 20) + " MiB), shared with OpenGL");
		return c.d3d;
	}
	ID3D11Texture2D *land_now(int size, std::string &err)
	{
		release_land();
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = td.Height = UINT(size);
		td.MipLevels = 0;
		td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
		if (FAILED(dev_->CreateTexture2D(&td, nullptr, &land_)))
		{
			err = "no room on the card for the land's picture";
			return nullptr;
		}
		glGenTextures(1, &land_gl_);
		land_obj_ = wglDXRegisterObjectNV_(share_.device(), land_, land_gl_, GL_TEXTURE_2D, WGL_ACCESS_READ_ONLY_NV);
		if (land_obj_ == nullptr)
		{
			err = "the driver would not share the land's picture with OpenGL";
			release_land();
			return nullptr;
		}
		land_size_ = size;
		return land_;
	}
	bool frame_now(const SceneSnapshot &view, const double up[3], const std::vector<CapRange> &ranges, float lit_windows, std::string &err)
	{
		const auto t0 = std::chrono::steady_clock::now();
		HANDLE objs[kCapSlots + 1];
		GLint n_objs = 0;
		for (const Cap &c : cap_)
			if (c.obj != nullptr)
				objs[n_objs++] = c.obj;
		if (land_obj_ != nullptr)
			objs[n_objs++] = land_obj_;
		const auto ms_since = [](std::chrono::steady_clock::time_point a) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count(); };
		auto t = std::chrono::steady_clock::now();
		const bool locked = n_objs == 0 || wglDXLockObjectsNV_(share_.device(), n_objs, objs);
		step_ms[0] = ms_since(t);
		if (!locked)
		{
			err = "wglDXLockObjectsNV failed on the capture";
			return false;
		}
		// (remembered, to be unlocked if what follows throws)
		for (GLint i = 0; i < n_objs; ++i)
			locked_[i] = objs[i];
		locked_n_ = n_objs;
		FrameInputs in = scene_.frame(view);
		for (int i = 0; i < 3; ++i)
			in.up[i] = up[i];
		draws_.assign(scene_.batches.begin(), scene_.batches.end());
		for (const CapRange &r : ranges)
		{
			if (r.slot < 0 || r.slot >= kCapSlots)
				continue;
			const Cap &c = cap_[r.slot];
			if (r.count == 0 || c.vao == 0)
				continue;
			static const DrawKind kinds[kCapSlots] = { DrawKind::Solid, DrawKind::Solid, DrawKind::Entity, DrawKind::Translucent, DrawKind::Solid, DrawKind::Solid, DrawKind::Cutout,
				DrawKind::Solid, DrawKind::Solid, DrawKind::Solid, DrawKind::Solid };
			static const char *const labels[kCapSlots] = { "land", "solid", "entities", "translucent", "buildings", "track beds", "trees", "brick walls", "glass walls", "flat roofs", "tiled roofs" };
			DrawBatch b;
			b.kind = kinds[r.slot];
			b.vao = c.vao;
			b.indexed = false;
			b.count = GLsizei(std::min(r.count, c.room));
			b.label = labels[r.slot];
			if (r.slot == kSlotLand)
			{
				b.albedo = land_gl_;
				b.normals = flat_normals_;
				b.specular = land_specular_;
			}
			const int fam = r.slot == kSlotBuildings ? 0 : (r.slot == kSlotBrick ? 1 : (r.slot == kSlotGlassWalls ? 2 : (r.slot == kSlotRoofs ? 3 : (r.slot == kSlotPitched ? 4 : -1))));
			if (fam >= 0)
			{
				const Surface &f = surf_[fam];
				const int v = std::min(facade_variant, f.variants - 1);
				// (no textures of the add-on's: the drawn facade of before)
				b.albedo = f.normals ? f.albedo[v] : facade_albedo_[facade_variant];
				b.normals = f.normals ? f.normals : facade_normals_;
				b.specular = f.normals ? f.specular[v] : facade_specular_[facade_variant];
				b.repeat = true;
			}
			if (r.slot == kSlotTrack)
			{
				b.albedo = track_albedo_;
				b.normals = track_normals_;
				b.specular = land_specular_;
				b.repeat = true;
			}
			if (b.kind == DrawKind::Entity)
				b.entity_id = minecart_;
			draws_.push_back(b);
		}
		// rain, as Minecraft has it: sheets falling round the eye, for the pack's weather program
		if (view.rain > 0.01f && make_rain(in, view.rain, view.seconds))
		{
			DrawBatch b;
			b.kind = DrawKind::Weather;
			b.vao = rain_vao_;
			b.count = rain_count_;
			b.albedo = rain_tex_;
			b.normals = flat_normals_;
			b.specular = land_specular_;
			b.repeat = true;
			b.shadow = false;
			b.label = "rain";
			draws_.push_back(b);
		}
		rt_.measure = measure;
		// the facade's windows: none lit by day; after dark the textures with about that share lit
		facade_variant = lit_windows < 0.02f ? 0 : (lit_windows < 0.2f ? 1 : (lit_windows < 0.42f ? 2 : 3));
		if (const char *dump = getenv("N3D_PACK_DUMP"); dump != nullptr && *dump == '1' && dumped_ < 3)
		{
			// (debugging: what the buffers hold, and where the camera is)
			++dumped_;
			char b[256];
			snprintf(b, sizeof b, "dump: camera %.1f %.1f %.1f looking %.3f %.3f %.3f up %.2f %.2f %.2f, near %.2f far %.0f fov %.1f", in.camera[0], in.camera[1], in.camera[2], in.view_dir[0], in.view_dir[1],
				in.view_dir[2], in.up[0], in.up[1], in.up[2], in.near_plane, in.far_plane, in.fov_y);
			notes.push_back(b);
			for (const CapRange &r : ranges)
			{
				if (r.slot < 0 || r.slot >= kCapSlots)
					continue;
				const Cap &c = cap_[r.slot];
				if (c.gl == 0 || r.count == 0)
					continue;
				CapVertex v[6] = {};
				glBindBuffer(GL_COPY_READ_BUFFER, c.gl);
				glGetBufferSubData(GL_COPY_READ_BUFFER, 0, GLsizeiptr(sizeof v), v);
				glBindBuffer(GL_COPY_READ_BUFFER, 0);
				for (int i = 0; i < 6; i += 2)
				{
					snprintf(b, sizeof b, "dump: slot %d (%u vertices) vertex %d at %.2f %.2f %.2f normal %08x colour %08x uv %08x light %08x entity %08x", r.slot, r.count, i, v[i].pos[0], v[i].pos[1], v[i].pos[2], v[i].normal,
						v[i].color, v[i].uv, v[i].light, v[i].entity);
					notes.push_back(b);
				}
			}
		}
		t = std::chrono::steady_clock::now();
		const bool ok = rt_.frame(in, draws_, scene_.textures, err);
		step_ms[1] = ms_since(t);
		if (const char *dump = getenv("N3D_PACK_DUMP"); dump != nullptr && *dump == '1' && dumped_ <= 3 && ok && glGetTextureSubImage != nullptr)
		{
			// (debugging: how much of the picture the pack drew something in, and what its picture is like)
			std::vector<float> d(size_t(w_) * size_t(h_));
			glGetTextureSubImage(rt_.depthtex(0), 0, 0, 0, 0, w_, h_, 1, GL_DEPTH_COMPONENT, GL_FLOAT, GLsizei(d.size() * 4), d.data());
			size_t drawn = 0;
			float lo = 1, hi = 0;
			for (float z : d)
				if (z < 1.0f)
				{
					++drawn;
					lo = std::min(lo, z);
					hi = std::max(hi, z);
				}
			std::vector<uint8_t> px(size_t(w_) * size_t(h_) * 4);
			glGetTextureSubImage(rt_.output(), 0, 0, 0, 0, w_, h_, 1, GL_RGBA, GL_UNSIGNED_BYTE, GLsizei(px.size()), px.data());
			const size_t mid = (size_t(h_ / 2) * size_t(w_) + size_t(w_ / 2)) * 4;
			char b[256];
			snprintf(b, sizeof b, "dump: depth drawn in %.1f%% of the picture (%.6f to %.6f); its middle %u %u %u; GL error %x", 100.0 * double(drawn) / double(d.size()), lo, hi, px[mid], px[mid + 1], px[mid + 2], glGetError());
			notes.push_back(b);
		}
		if (n_objs > 0)
			wglDXUnlockObjectsNV_(share_.device(), n_objs, objs);
		locked_n_ = 0;
		step_ms[2] = ms_since(t) - step_ms[1];
		t = std::chrono::steady_clock::now();
		const bool published = !ok || share_.publish(rt_.output(), err);
		step_ms[3] = ms_since(t);
		if (!published)
			return false;
		times = rt_.times;
		for (const std::string &m : gl_.take_messages())
			if (notes.size() < 400)
				notes.push_back(m);
		frame_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		return ok;
	}

private:
	// this context current for a while; what was current before (on this thread) again after
	struct Keep
	{
		HDC dc = wglGetCurrentDC();
		HGLRC rc = wglGetCurrentContext();
		~Keep() { wglMakeCurrent(dc, rc); }
	};

	GlContext gl_;
	D3DShare share_;
	ShaderPack pack_;
	Runtime rt_;
	SceneAdapter scene_;
	uint64_t board_revision_ = ~uint64_t(0);
	ID3D11Device *dev_ = nullptr;
	bool ready_ = false;
	int w_ = 0, h_ = 0;
	CapCell cells_[kCapMaterials] = {};
	int minecart_ = -1;
	GLuint flat_normals_ = 0, land_specular_ = 0;
	// a facade: 8 x 8 windows of a wall, its colour the vertex's; by day, and with more windows lit
	GLuint facade_albedo_[4] = {}, facade_specular_[4] = {}, facade_normals_ = 0;
	// the buildings' families of faces, from the add-on's textures (surfaces.h): 0 rendered walls, 1 brick,
	// 2 glass, 3 flat roofs, 4 tiled roofs
	struct Surface
	{
		GLuint albedo[4] = {}, specular[4] = {}, normals = 0;
		int variants = 1;
	};
	Surface surf_[kSurfaceFamilies];
	// the track's bed: its ballast, sleepers and rails
	GLuint track_albedo_ = 0, track_normals_ = 0;
	// rain: its streaks, and the sheets round the eye (made each frame it rains)
	GLuint rain_tex_ = 0, rain_vao_ = 0, rain_vb_ = 0, rain_ib_ = 0;
	// what frame() has locked to OpenGL (unlocked again if it throws)
	HANDLE locked_[kCapSlots + 1] = {};
	GLint locked_n_ = 0;
	GLsizei rain_count_ = 0;
	std::vector<McVertex> rain_v_;
	std::vector<uint32_t> rain_i_;
	std::vector<DrawBatch> draws_;
	int dumped_ = 0;
	// the capture buffers
	struct Cap
	{
		ID3D11Buffer *d3d = nullptr;
		GLuint gl = 0, vao = 0;
		HANDLE obj = nullptr;
		uint32_t room = 0;
	};
	Cap cap_[kCapSlots];
	bool grow_refused_[kCapSlots] = {};
	// the land's picture
	ID3D11Texture2D *land_ = nullptr;
	GLuint land_gl_ = 0;
	HANDLE land_obj_ = nullptr;
	int land_size_ = 0;
	// the pack's picture, as the add-on reads it
	ID3D11ShaderResourceView *pic_srv_ = nullptr;

	// the materials, the atlas made from them, and the block ids the pack gives them
	bool make_scene(std::string &err)
	{
		SceneSnapshot s;
		const auto mat = [&](const char *name, MaterialClass cls, float alpha, float rough, float metal, float emit, std::vector<std::string> blocks, bool vehicle) {
			SceneMaterial m;
			m.name = name;
			m.cls = cls;
			m.albedo[0] = m.albedo[1] = m.albedo[2] = 1.0f; // white: the vertex colour is the colour
			m.albedo[3] = alpha;
			m.roughness = rough;
			m.metallic = metal;
			m.emission = emit;
			m.blocks = std::move(blocks);
			m.vehicle = vehicle;
			s.materials.push_back(m);
		};
		// (in the order of CapMaterial)
		mat("stone", MaterialClass::Opaque, 1, 0.85f, 0, 0, { "minecraft:smooth_stone", "minecraft:stone", "stone" }, false);
		mat("metal", MaterialClass::Opaque, 1, 0.35f, 1, 0, { "minecraft:iron_block", "iron_block" }, false);
		// (the trees' branch cards: the branch atlas, alpha-tested; foliage_texture.h)
		mat("leaves", MaterialClass::Cutout, 1, 0.7f, 0, 0, { "minecraft:oak_leaves", "oak_leaves", "minecraft:leaves" }, false);
		if (!n3d::leaf_image(s.materials.back().image, err))
			return false;
		mat("water", MaterialClass::Water, 0.72f, 0.02f, 0, 0, { "minecraft:water", "water", "minecraft:flowing_water" }, false);
		mat("glass", MaterialClass::Glass, 0.38f, 0.05f, 0, 0, { "minecraft:glass", "glass", "minecraft:glass_pane" }, false);
		// (what shines is drawn shining, moderately; it is not given the id of a block that gives light:
		// packs with coloured light spread such a block's light over everything round it, and the
		// station went red from its signals, the track yellow, a train's headlight a white blot)
		mat("lamp", MaterialClass::Emissive, 1, 0.5f, 0, 0.42f, {}, false);
		mat("vehicle paint", MaterialClass::Opaque, 1, 0.4f, 0, 0, {}, true);
		mat("vehicle metal", MaterialClass::Opaque, 1, 0.3f, 1, 0, {}, true);
		// Reserve the last two rows for station boards, with flat normals and a matte finish.
		for (int i = 0; i < 8; ++i)
			mat("station board", MaterialClass::Opaque, 1, 0.85f, 0, 0, {}, false);
		board_revision_ = ~uint64_t(0);
		if (!scene_.upload(s, pack_, err))
			return false;
		for (const std::string &n : scene_.notes)
			notes.push_back("scene: " + n);
		const float A = float(SceneAdapter::kAtlas), C = float(SceneAdapter::kCell);
		for (int m = 0; m < kCapMaterials; ++m)
		{
			int cx = 0, cy = 0;
			SceneAdapter::cell_origin(size_t(m), cx, cy);
			CapCell &c = cells_[m];
			c.cell[0] = (cx + 0.5f) / A;
			c.cell[1] = (cy + 0.5f) / A;
			c.cell[2] = (C - 1.0f) / A;
			c.cell[3] = float(m < int(scene_.material_block.size()) ? scene_.material_block[size_t(m)] : -1);
			c.mid[0] = (cx + C * 0.5f) / A;
			c.mid[1] = (cy + C * 0.5f) / A;
			c.mid[2] = 0.0f; // (no block light of its own: the street lamps' light is cap_lamps')
			c.mid[3] = 0.0f; // (and no light level: a pack would make it a light source)
		}
		minecart_ = -1;
		{
			std::map<std::string, int> ent;
			pack_.read_id_map("entity.properties", "entity", ent);
			const auto it = ent.find("minecraft:minecart") != ent.end() ? ent.find("minecraft:minecart") : ent.find("minecart");
			if (it != ent.end())
				minecart_ = it->second;
		}
		// the land's own normals (flat) and specular (rough, not a metal, no light of its own)
		const auto one = [](uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
			GLuint t = 0;
			const uint8_t px[4] = { r, g, b, a };
			glGenTextures(1, &t);
			glBindTexture(GL_TEXTURE_2D, t);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
			glBindTexture(GL_TEXTURE_2D, 0);
			return t;
		};
		flat_normals_ = one(128, 128, 255, 255);
		land_specular_ = one(20, 10, 0, 255);
		make_facades();
		make_surfaces();
		make_rain_texture();
		make_track_texture();
		return true;
	}
	// The track's bed from above, a sleeper's spacing long: across it (u) the bed from edge to edge,
	// the sleeper over the middle half of it, the two rails 0.29 of the half width out (where the
	// model has no rails of its own, these show; where it has, they stand on them); a pale ballast
	// with grain, the sleeper dark (the vertex colour is the bed's); its normals give the ballast its
	// grain and the sleeper its edges.
	void make_track_texture()
	{
		const int W = 128, H = 64;
		std::vector<uint8_t> alb(size_t(W) * H * 4), nrm(size_t(W) * H * 4);
		uint32_t seed = 977u;
		const auto rnd = [&seed] { seed = seed * 1664525u + 1013904223u; return float((seed >> 8) & 0xffff) / 65535.0f; };
		for (int y = 0; y < H; ++y)
			for (int x = 0; x < W; ++x)
			{
				const float u = (x + 0.5f) / W, v = (y + 0.5f) / H;
				const float across = std::fabs(u * 2.0f - 1.0f); // 0 the middle, 1 the bed's edge
				const bool sleeper = across < 0.5f && std::fabs(v - 0.5f) < 0.19f;
				const bool rail = std::fabs(across - 0.29f) < 0.022f;
				const float grain = 0.86f + 0.22f * rnd();
				float r, g, b;
				if (rail)
					r = g = b = 0.62f;
				else if (sleeper)
				{
					r = 0.60f * (0.94f + 0.08f * rnd());
					g = 0.47f * (0.94f + 0.08f * rnd());
					b = 0.36f * (0.94f + 0.08f * rnd());
				}
				else
					r = g = b = std::min(1.0f, grain);
				const size_t o = (size_t(y) * W + size_t(x)) * 4;
				alb[o] = uint8_t(std::lround(std::min(1.0f, r) * 255.f));
				alb[o + 1] = uint8_t(std::lround(std::min(1.0f, g) * 255.f));
				alb[o + 2] = uint8_t(std::lround(std::min(1.0f, b) * 255.f));
				alb[o + 3] = 255;
				nrm[o] = uint8_t(sleeper || rail ? 128 : 112 + int(rnd() * 32));
				nrm[o + 1] = uint8_t(sleeper || rail ? 128 : 112 + int(rnd() * 32));
				nrm[o + 2] = uint8_t(sleeper ? 255 : 228);   // occlusion: a little among the stones
				nrm[o + 3] = uint8_t(sleeper || rail ? 255 : 236); // height: the ballast a little below the sleepers
			}
		track_albedo_ = texture_of(alb, W, H);
		track_normals_ = texture_of(nrm, W, H);
	}
	// A texture of 512 x 512 from bytes (rows from the bottom), with its mips
	static GLuint texture_of(const std::vector<uint8_t> &px, int w, int h)
	{
		GLuint t = 0;
		glGenTextures(1, &t);
		glBindTexture(GL_TEXTURE_2D, t);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
		glGenerateMipmap(GL_TEXTURE_2D);
		glBindTexture(GL_TEXTURE_2D, 0);
		return t;
	}
	// The facade: 8 x 8 cells, a bay of a storey each (the geometry shader scales them to the
	// building's style), the window in the middle of each with a light frame round it. Its colour is
	// white where the wall is (the vertex colour, the wall's material, is the colour) and a pale glass
	// blue in the window; LabPBR: the wall rough, the glass smooth and set a little back (height), and
	// after dark a share of the windows giving a warm light (alpha of the specular map; their glass
	// warm in the colour map too).
	void make_facades()
	{
		const int N = 512, C = 64;
		std::vector<uint8_t> nrm(size_t(N) * N * 4);
		std::vector<uint8_t> alb[4], spec[4];
		for (int v = 0; v < 4; ++v)
		{
			alb[v].assign(size_t(N) * N * 4, 0);
			spec[v].assign(size_t(N) * N * 4, 0);
		}
		static const float share[4] = { 0.0f, 0.12f, 0.30f, 0.55f };
		for (int y = 0; y < N; ++y)
			for (int x = 0; x < N; ++x)
			{
				const int cx = x / C, cy = y / C;
				const float fx = (x % C + 0.5f) / C, fy = (y % C + 0.5f) / C;
				const bool glass = fx > 0.22f && fx < 0.78f && fy > 0.30f && fy < 0.80f;
				const bool frame = !glass && fx > 0.19f && fx < 0.81f && fy > 0.27f && fy < 0.83f;
				uint32_t h = uint32_t(cx * 73856093) ^ uint32_t(cy * 19349663) ^ 0x9e3779b9u;
				h ^= h >> 15;
				h *= 0x2c1b3c6du;
				h ^= h >> 12;
				const float rank = float(h & 0xffff) / 65535.0f;
				const size_t o = (size_t(y) * N + size_t(x)) * 4;
				nrm[o] = 128;
				nrm[o + 1] = 128;
				nrm[o + 2] = glass ? 215 : (frame ? 240 : 255); // occlusion: a little in the window's recess
				nrm[o + 3] = glass ? 225 : 255;                 // height: the glass set back
				for (int v = 0; v < 4; ++v)
				{
					const bool lit = glass && rank < share[v];
					uint8_t *a = &alb[v][o], *s = &spec[v][o];
					if (glass)
					{
						a[0] = lit ? 255 : 104;
						a[1] = lit ? 214 : 120;
						a[2] = lit ? 150 : 140;
					}
					else
						a[0] = a[1] = a[2] = frame ? 236 : 255;
					a[3] = 255;
					s[0] = glass ? 230 : 34;    // smoothness
					s[1] = 10;                  // F0 0.04: neither is a metal
					s[2] = 0;
					s[3] = lit ? 120 : 255;     // its own light (255: none), moderate: a lit room, not a lamp
				}
			}
		facade_normals_ = texture_of(nrm, N, N);
		for (int v = 0; v < 4; ++v)
		{
			facade_albedo_[v] = texture_of(alb[v], N, N);
			facade_specular_[v] = texture_of(spec[v], N, N);
		}
	}
	// the buildings' surfaces from the add-on's textures (none: the drawn facade)
	void make_surfaces()
	{
		surfaces_made = 0;
		if (textures == nullptr)
			return;
		const auto t0 = std::chrono::steady_clock::now();
		for (int f = 0; f < kSurfaceFamilies; ++f)
		{
			SurfaceMaps m;
			if (!make_surface(*textures, f, m))
				continue;
			Surface &s = surf_[f];
			s.variants = m.variants;
			for (int v = 0; v < m.variants; ++v)
			{
				s.albedo[v] = texture_of(m.albedo[v], m.size, m.size);
				s.specular[v] = texture_of(m.specular[v], m.size, m.size);
			}
			s.normals = texture_of(m.normals, m.size, m.size);
			++surfaces_made;
		}
		char b[160];
		snprintf(b, sizeof b, "the buildings' surfaces from the add-on's textures: %d of %d families made in %.0f ms", surfaces_made, kSurfaceFamilies,
			std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
		notes.push_back(b);
	}
	// Streaks of rain scattered over a picture of 4 m by 32 m that does not repeat: each at its own
	// place, of its own length and brightness, opaque (packs take the rain's strength from the texture
	// alone, at a quarter of it or so). A sheet of rain shows a window of it of its own (make_rain), so
	// no two sheets line up and nothing tiles.
	void make_rain_texture()
	{
		const int W = 256, H = 2048;
		std::vector<uint8_t> px(size_t(W) * H * 4, 0);
		uint32_t seed = 12345u;
		const auto rnd = [&seed] { seed = seed * 1664525u + 1013904223u; return (seed >> 8) & 0xffffu; };
		for (int k = 0; k < 2600; ++k)
		{
			const int x = int(rnd() % W), y = int(rnd() % H), len = 24 + int(rnd() % 72), wide = rnd() % 4 == 0 ? 2 : 1;
			const float bright = 0.80f + 0.20f * float(rnd() % 256) / 255.0f, peak = 0.70f + 0.30f * float(rnd() % 256) / 255.0f;
			for (int j = 0; j < len; ++j)
			{
				// (a head at the bottom, the tail fading upwards)
				const float t = float(j) / float(len - 1);
				const float along = std::min(1.0f, t / 0.15f) * (1.0f - 0.8f * std::max(0.0f, (t - 0.35f) / 0.65f));
				for (int w = 0; w < wide; ++w)
				{
					const size_t o = (size_t((y + j) % H) * W + size_t((x + w) % W)) * 4;
					const uint8_t al = uint8_t(std::lround(255.0f * peak * along));
					if (al <= px[o + 3])
						continue;
					px[o] = uint8_t(std::lround(228.0f * bright));
					px[o + 1] = uint8_t(std::lround(236.0f * bright));
					px[o + 2] = uint8_t(std::lround(250.0f * bright));
					px[o + 3] = al;
				}
			}
		}
		rain_tex_ = texture_of(px, W, H);
	}
	// The rain: sheets standing across the line to the eye, as Minecraft has it, but each showing its
	// own window of the streaks (make_rain_texture), its own way across and its own speed, set in cells
	// fixed in the world: a metre apart within 10 m of the eye, 3 m apart out to 40 m; and from high up,
	// over the streets about the point looked at, from the ground up to 50 m, their cells some pixels
	// across where they are seen.
	bool make_rain(const FrameInputs &in, float rain, double seconds)
	{
		rain_v_.clear();
		rain_i_.clear();
		const double px_angle = 2.0 * std::tan(double(in.fov_y) * 0.5 * 3.14159265358979 / 180.0) / std::max(1, h_);
		const auto hash = [](int64_t x, int64_t z, uint32_t salt) {
			uint32_t h = uint32_t(x) * 73856093u ^ uint32_t(z) * 19349663u ^ salt * 83492791u ^ 0x9e3779b9u;
			h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; h *= 0x297a2d39u; h ^= h >> 15;
			return h;
		};
		const auto unit = [](uint32_t h, int shift) { return double((h >> shift) & 1023u) / 1023.0; };
		// a sheet `half` wide either side of (x, z), from y0 up to y1, its streaks falling at `speed` m/s
		const auto sheet = [&](double x, double z, double half, double y0, double y1, float alpha, uint32_t h) {
			const double rx = x - in.camera[0], rz = z - in.camera[2];
			const double l = std::max(std::sqrt(rx * rx + rz * rz), 1e-3);
			const float sx = float(-rz / l * half), sz = float(rx / l * half);
			const double speed = 7.0 + 3.0 * unit(h, 2);
			const float u0 = float(unit(h, 12)), u1 = u0 + float(2.0 * half / 4.0); // (4 m across the picture)
			const double v0 = unit(h, 22) + seconds * speed / 32.0;                    // (32 m up it)
			const uint32_t base = uint32_t(rain_v_.size());
			for (int c = 0; c < 4; ++c)
			{
				McVertex v = {};
				const bool right = c == 1 || c == 2, top = c >= 2;
				v.pos[0] = float(x) + (right ? sx : -sx);
				v.pos[1] = float(top ? y1 : y0);
				v.pos[2] = float(z) + (right ? sz : -sz);
				v.normal[1] = 1;
				v.color[0] = v.color[1] = v.color[2] = 1;
				v.color[3] = alpha;
				v.uv[0] = right ? u1 : u0;
				v.uv[1] = float((top ? y1 - y0 : 0.0) / 32.0 + v0); // (the picture's rows from the bottom: rising v goes up the sheet; it scrolls up, the streaks fall)
				v.light[0] = 0;
				v.light[1] = 240;
				v.light_i[1] = 240;
				v.overlay_i[1] = 10;
				v.entity[0] = -1;
				v.mid_uv[0] = 0.5f;
				v.mid_uv[1] = 0.5f;
				v.tangent[0] = 1;
				v.tangent[3] = 1;
				rain_v_.push_back(v);
			}
			rain_i_.insert(rain_i_.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
		};
		const float strength = std::min(1.0f, rain);
		// sheets in cells of `cell` metres within `R` of (cx, cz), each at its own place in its cell
		const auto ring = [&](double cx, double cz, double cell, double R, double inner, double y0, double y1, float alpha, uint32_t salt) {
			const int n = int(std::ceil(R / cell));
			const int64_t gx = int64_t(std::floor(cx / cell)), gz = int64_t(std::floor(cz / cell));
			for (int j = -n; j <= n; ++j)
				for (int i = -n; i <= n; ++i)
				{
					const int64_t ix = gx + i, iz = gz + j;
					const uint32_t h = hash(ix, iz, salt);
					if (unit(h, 0) > 0.35 + 0.65 * double(strength))
						continue; // (lighter rain: fewer sheets)
					const double x = (double(ix) + 0.15 + 0.7 * unit(h, 4)) * cell, z = (double(iz) + 0.15 + 0.7 * unit(h, 14)) * cell;
					const double d2 = (x - cx) * (x - cx) + (z - cz) * (z - cz);
					if (d2 > R * R || d2 < inner * inner)
						continue;
					const float a = alpha * float(1.0 - 0.6 * d2 / (R * R)) * strength;
					sheet(x, z, cell * (0.35 + 0.2 * unit(h, 20)), y0, y1, a, h);
				}
		};
		const double ey = in.camera[1];
		ring(in.camera[0], in.camera[2], 1.0, 10.0, 1.2, ey - 10.0, ey + 10.0, 0.9f, 1u);
		ring(in.camera[0], in.camera[2], 3.0, 40.0, 10.0, ey - 30.0, ey + 30.0, 0.9f, 2u);
		if (in.shadow_focus_set)
		{
			const double fx = in.shadow_focus[0], fy = in.shadow_focus[1], fz = in.shadow_focus[2];
			const double up = ey - fy;
			if (up > 60.0)
			{
				const double away = std::sqrt((fx - in.camera[0]) * (fx - in.camera[0]) + up * up + (fz - in.camera[2]) * (fz - in.camera[2]));
				const double cell = std::clamp(away * px_angle * 18.0, 2.0, 30.0);
				ring(fx, fz, cell, cell * 34.0, 0.0, fy - 2.0, fy + 50.0, 1.0f, 3u);
			}
		}
		if (rain_i_.empty())
			return false;
		if (rain_vao_ == 0)
		{
			glGenVertexArrays(1, &rain_vao_);
			glGenBuffers(1, &rain_vb_);
			glGenBuffers(1, &rain_ib_);
			glBindVertexArray(rain_vao_);
			glBindBuffer(GL_ARRAY_BUFFER, rain_vb_);
			glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, rain_ib_);
			const GLsizei st = sizeof(McVertex);
			const auto off = [](size_t o) { return reinterpret_cast<void *>(o); };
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
			const auto attr = [&](GLuint loc, int n, size_t o) {
				glEnableVertexAttribArray(loc);
				glVertexAttribPointer(loc, n, GL_FLOAT, GL_FALSE, st, off(o));
			};
			attr(10, 4, offsetof(McVertex, entity));
			attr(11, 4, offsetof(McVertex, mid_uv));
			attr(12, 4, offsetof(McVertex, tangent));
			attr(13, 4, offsetof(McVertex, mid_block));
			attr(1, 3, offsetof(McVertex, pos));
			attr(4, 4, offsetof(McVertex, color));
			attr(5, 2, offsetof(McVertex, uv));
			attr(7, 3, offsetof(McVertex, normal));
			glEnableVertexAttribArray(6);
			glVertexAttribIPointer(6, 2, GL_INT, st, off(offsetof(McVertex, light_i)));
			glEnableVertexAttribArray(15);
			glVertexAttribIPointer(15, 2, GL_INT, st, off(offsetof(McVertex, overlay_i)));
			glBindVertexArray(0);
		}
		glBindBuffer(GL_ARRAY_BUFFER, rain_vb_);
		glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(rain_v_.size() * sizeof(McVertex)), rain_v_.data(), GL_STREAM_DRAW);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, rain_ib_);
		glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(rain_i_.size() * sizeof(uint32_t)), rain_i_.data(), GL_STREAM_DRAW);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
		rain_count_ = GLsizei(rain_i_.size());
		return true;
	}
	// the pack's programs and buffers for w x h, and the shared picture of that size
	bool build(int w, int h, std::string &err)
	{
		if (pic_srv_ != nullptr)
		{
			pic_srv_->Release();
			pic_srv_ = nullptr;
		}
		w_ = h_ = 0;
		// (built before: only what depends on the size is made again, the programs are kept)
		const bool again = rt_.ready();
		if (again ? !rt_.resize(w, h, err) : !rt_.build(pack_, w, h, Budget(), err))
		{
			err = std::string(again ? "the pack does not fit at " + std::to_string(w) + "x" + std::to_string(h) : std::string("the pack does not build")) + ": " + err;
			return false;
		}
		for (const std::string &n : rt_.notes)
			if (n.find("KiB") == std::string::npos && notes.size() < 400)
				notes.push_back("runtime: " + n);
		rt_.notes.clear();
		if (!share_.resize(w, h, err))
			return false;
		D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
		sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		sd.Texture2D.MipLevels = 1;
		if (FAILED(dev_->CreateShaderResourceView(share_.texture(), &sd, &pic_srv_)))
		{
			err = "no view of the shared picture";
			return false;
		}
		w_ = w;
		h_ = h;
		notes.push_back("built for " + std::to_string(w) + "x" + std::to_string(h) + ": " + std::to_string(rt_.vram >> 20) + " MiB of the pack's buffers");
		return true;
	}
	// `gl`: the context is current. The D3D11 objects are released whatever happens; the GL and
	// interop calls are made only with the context (without it, deleting the context frees its side).
	void release_capture(int slot, bool gl = true)
	{
		Cap &c = cap_[slot];
		if (gl)
		{
			if (c.obj != nullptr)
				wglDXUnregisterObjectNV_(share_.device(), c.obj);
			if (c.vao)
				glDeleteVertexArrays(1, &c.vao);
			if (c.gl)
				glDeleteBuffers(1, &c.gl);
		}
		if (c.d3d != nullptr)
			c.d3d->Release();
		c = Cap();
	}
	void release_land(bool gl = true)
	{
		if (gl)
		{
			if (land_obj_ != nullptr)
				wglDXUnregisterObjectNV_(share_.device(), land_obj_);
			if (land_gl_)
				glDeleteTextures(1, &land_gl_);
		}
		land_obj_ = nullptr;
		land_gl_ = 0;
		if (land_ != nullptr)
			land_->Release();
		land_ = nullptr;
		land_size_ = 0;
	}
	void close_all()
	{
		ready_ = false;
		locked_n_ = 0;
		// (the context may be gone, or another thread's: then its names are only forgotten, and the
		// COM objects released all the same, never left holding the game's device)
		const bool gl = gl_.current();
		for (int k = 0; k < kCapSlots; ++k)
			release_capture(k, gl);
		release_land(gl);
		if (gl)
		{
			for (GLuint t : { flat_normals_, land_specular_, facade_normals_, rain_tex_, facade_albedo_[0], facade_albedo_[1], facade_albedo_[2], facade_albedo_[3], facade_specular_[0],
					 facade_specular_[1], facade_specular_[2], facade_specular_[3], track_albedo_, track_normals_ })
				if (t)
					glDeleteTextures(1, &t);
			for (Surface &f : surf_)
			{
				for (int v = 0; v < f.variants; ++v)
					for (GLuint t : { f.albedo[v], f.specular[v] })
						if (t)
							glDeleteTextures(1, &t);
				if (f.normals)
					glDeleteTextures(1, &f.normals);
			}
			if (rain_vao_)
				glDeleteVertexArrays(1, &rain_vao_);
			for (GLuint b : { rain_vb_, rain_ib_ })
				if (b)
					glDeleteBuffers(1, &b);
		}
		flat_normals_ = land_specular_ = facade_normals_ = rain_tex_ = track_albedo_ = track_normals_ = 0;
		for (int v = 0; v < 4; ++v)
			facade_albedo_[v] = facade_specular_[v] = 0;
		for (Surface &f : surf_)
			f = Surface();
		rain_vao_ = rain_vb_ = rain_ib_ = 0;
		rt_.release(gl);
		scene_.release(gl);
		share_.close(gl);
		if (pic_srv_ != nullptr)
			pic_srv_->Release();
		pic_srv_ = nullptr;
		if (dev_ != nullptr)
			dev_->Release();
		dev_ = nullptr;
		gl_.close();
		w_ = h_ = 0;
	}
};
} // namespace n3d::iris
