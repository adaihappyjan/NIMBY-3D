// Running a shader pack: its buffers and textures (allocated against a memory budget, refused
// whole if they do not fit), its programs compiled and linked (a compile error reported at the
// pack's own file and line), and the frame in the order the format defines:
//   setup (once) -> begin -> shadow -> shadowcomp -> prepare -> opaque geometry -> deferred
//   -> translucent geometry -> composite -> final
// Full-screen passes read the current version of a buffer and write the other (ping-pong), the
// two swapping afterwards; geometry passes write the current version. Compute passes run before
// the full-screen pass of the same name, each followed by a memory barrier (and every other pass
// too, when the pack has images or storage buffers that its shaders may write).
//
// The geometry comes from the scene adapter (scene.h) as batches of McVertex in Minecraft's
// conventions (Y up, metres, positions relative to the camera's epoch origin); the runtime picks
// the program for each kind of batch, as the format's fallback chain says.
//
// Independently written for NIMBY 3D from the published description of the format.
#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "pack.h"

namespace n3d::iris
{
// ---------------------------------------------------------------- 4x4 matrices (column-major, as GL)
struct Mat4
{
	float m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	float &at(int col, int row) { return m[col * 4 + row]; }
	float at(int col, int row) const { return m[col * 4 + row]; }
};
inline Mat4 operator*(const Mat4 &a, const Mat4 &b)
{
	Mat4 r;
	for (int c = 0; c < 4; ++c)
		for (int rr = 0; rr < 4; ++rr)
		{
			float s = 0;
			for (int k = 0; k < 4; ++k)
				s += a.at(k, rr) * b.at(c, k);
			r.at(c, rr) = s;
		}
	return r;
}
inline void transform(const Mat4 &a, const double in[4], double out[4])
{
	for (int r = 0; r < 4; ++r)
		out[r] = a.at(0, r) * in[0] + a.at(1, r) * in[1] + a.at(2, r) * in[2] + a.at(3, r) * in[3];
}
inline Mat4 inverse(const Mat4 &a)
{
	const float *m = a.m;
	float inv[16];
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
	float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
	Mat4 r;
	if (std::fabs(det) < 1e-30f)
		return r;
	det = 1.0f / det;
	for (int i = 0; i < 16; ++i)
		r.m[i] = inv[i] * det;
	return r;
}
inline Mat4 translation(float x, float y, float z)
{
	Mat4 r;
	r.at(3, 0) = x;
	r.at(3, 1) = y;
	r.at(3, 2) = z;
	return r;
}
inline Mat4 ortho(float l, float r, float b, float t, float n, float f)
{
	Mat4 o;
	o.at(0, 0) = 2 / (r - l);
	o.at(1, 1) = 2 / (t - b);
	o.at(2, 2) = -2 / (f - n);
	o.at(3, 0) = -(r + l) / (r - l);
	o.at(3, 1) = -(t + b) / (t - b);
	o.at(3, 2) = -(f + n) / (f - n);
	return o;
}
inline Mat4 perspective(float fovy_deg, float aspect, float n, float f)
{
	const float t = 1.0f / std::tan(fovy_deg * 3.14159265f / 360.0f);
	Mat4 p;
	p.at(0, 0) = t / aspect;
	p.at(1, 1) = t;
	p.at(2, 2) = (f + n) / (n - f);
	p.at(2, 3) = -1;
	p.at(3, 2) = 2 * f * n / (n - f);
	p.at(3, 3) = 0;
	return p;
}
// a view matrix (rotation only) for an eye looking along `fwd` with `up` roughly up
inline Mat4 look_along(const double fwd[3], const double up_hint[3])
{
	double f[3] = { fwd[0], fwd[1], fwd[2] };
	double fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
	for (double &x : f)
		x /= fl;
	double s[3] = { f[1] * up_hint[2] - f[2] * up_hint[1], f[2] * up_hint[0] - f[0] * up_hint[2], f[0] * up_hint[1] - f[1] * up_hint[0] };
	double sl = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
	if (sl < 1e-9)
	{
		s[0] = 1;
		s[1] = s[2] = 0;
		sl = 1;
	}
	for (double &x : s)
		x /= sl;
	const double u[3] = { s[1] * f[2] - s[2] * f[1], s[2] * f[0] - s[0] * f[2], s[0] * f[1] - s[1] * f[0] };
	Mat4 r;
	for (int i = 0; i < 3; ++i)
	{
		r.at(i, 0) = float(s[i]);
		r.at(i, 1) = float(u[i]);
		r.at(i, 2) = float(-f[i]);
	}
	return r;
}

// ---------------------------------------------------------------- what the scene gives
// A vertex as the pack's programs read it (Minecraft's conventions).
struct McVertex
{
	float pos[3];       // x east, y up, z south; metres from the scene origin (the batch's model matrix moves it)
	float normal[3];
	float color[4];     // vertex colour (gl_Color), 0..1
	float uv[2];        // in the atlas (gl_MultiTexCoord0)
	float light[2];     // block light, sky light: 0..240 (gl_MultiTexCoord1, Minecraft's lightmap coordinates)
	float entity[4];    // mc_Entity: block id (-1: none in the pack's block.properties), render type
	float mid_uv[4];    // mc_midTexCoord: the middle of the material's cell in the atlas
	float tangent[4];   // at_tangent, w the handedness
	float mid_block[4]; // at_midBlock: to the block's middle (x64), and the light it gives (0..15)
	int32_t light_i[2]; // the lightmap coordinates again as integers (Iris's ivec2 vaUV2)
	int32_t overlay_i[2]; // the entity overlay (Iris's ivec2 vaUV1): (0, 10), none
};

enum class DrawKind : uint8_t
{
	SkyBasic,    // the sky dome (gbuffers_skybasic)
	SkyTextured, // sun and moon (gbuffers_skytextured)
	Solid,       // terrain, buildings, track (gbuffers_terrain)
	Cutout,      // foliage and the like, alpha-tested (gbuffers_terrain)
	Entity,      // vehicles (gbuffers_entities)
	Translucent, // water and glass (gbuffers_water)
	Weather,     // rain (gbuffers_weather)
};
struct DrawBatch
{
	DrawKind kind = DrawKind::Solid;
	GLuint vao = 0;
	GLsizei count = 0;  // indices (GL_UNSIGNED_INT), or vertices when not `indexed`
	GLint first = 0;    // the first vertex, when not `indexed`
	bool indexed = true;
	Mat4 model;         // scene origin space
	int entity_id = -1, block_entity_id = -1;
	bool shadow = true; // casts a shadow
	// textures of its own instead of the scene's atlas (0: the atlas'), sampled smoothly with mips
	// (the land's picture, not a block's texels)
	GLuint albedo = 0, normals = 0, specular = 0;
	bool repeat = false; // ... and they repeat (a facade's windows); otherwise they end at their edges
	std::string label;
};
// the scene's own textures: the atlas of its materials (albedo, LabPBR normals and specular), the
// lightmap, sun and moon
struct SceneTextures
{
	GLuint atlas = 0, normals = 0, specular = 0, lightmap = 0, sun = 0, moon = 0;
	int atlas_size[2] = { 1, 1 };
};

// What a frame is seen with, in Minecraft's terms; the runtime derives the rest.
struct FrameInputs
{
	double camera[3] = { 0, 64, 0 }; // MC world, metres from the scene origin (eye position)
	double view_dir[3] = { 0, 0, -1 };
	double up[3] = { 0, 1, 0 }; // which way is up on the screen (roughly): looking straight down, it says where north is
	float fov_y = 70.0f, near_plane = 0.05f, far_plane = 512.0f;
	float sun_dir[3] = { 0, 1, 0 }; // towards the sun, MC world axes
	int world_day = 0;
	double seconds = 0; // since the run began
	float rain = 0, thunder = 0;
	float sky_color[3] = { 0.47f, 0.65f, 1.0f }, fog_color[3] = { 0.7f, 0.8f, 1.0f };
	int moon_phase = 0;
	unsigned camera_epoch = 0; // when it changes (a teleport, a new origin), history is dropped
	int eye_block_light = 0, eye_sky_light = 15;
	// Where the shadow map is centred (MC world, from the scene origin), if not on the eye: Minecraft's
	// player stands on the ground, NIMBY's eye is often hundreds of metres above it, and a map centred on
	// the eye held little of what is seen (its edges laid on the city as long straight shadows)
	bool shadow_focus_set = false;
	double shadow_focus[3] = { 0, 0, 0 };
	float wetness = -1; // the ground's wetness, if the caller knows it (else it follows rainStrength)
};

struct Budget
{
	size_t vram_bytes = size_t(3) << 30;        // all the pack's buffers and textures together
	int max_texture_size = 16384;
	size_t max_buffer_object = size_t(512) << 20; // one storage buffer
	double max_dispatch_invocations = 1 << 28;    // one compute dispatch
};

struct PassTime
{
	std::string name;
	double ms = 0;
};

// bytes a texel takes in a GL internal format
inline int texel_bytes(GLenum internal)
{
	switch (internal)
	{
	case GL_R8: case GL_R8_SNORM: case GL_R8I: case GL_R8UI: case GL_R3_G3_B2: return 1;
	case GL_RG8: case GL_RG8_SNORM: case GL_R16: case GL_R16_SNORM: case GL_R16F: case GL_R16I: case GL_R16UI: case GL_RG8I: case GL_RG8UI: return 2;
	case GL_RGB8: case GL_RGB8_SNORM: case GL_SRGB8: return 3;
	case GL_RGB16: case GL_RGB16F: return 6;
	case GL_RG16: case GL_RG16_SNORM: case GL_RG16F: case GL_R32F: case GL_R32I: case GL_R32UI: case GL_RG16I: case GL_RG16UI: case GL_RGBA8: case GL_RGBA8_SNORM:
	case GL_RGBA8I: case GL_RGBA8UI: case GL_RGB10_A2: case GL_RGB10_A2UI: case GL_R11F_G11F_B10F: case GL_RGB9_E5: case GL_SRGB8_ALPHA8: case GL_RGB5_A1:
	case GL_DEPTH_COMPONENT32F: case GL_DEPTH_COMPONENT24: return 4;
	case GL_RGBA16: case GL_RGBA16_SNORM: case GL_RGBA16F: case GL_RG32F: case GL_RG32I: case GL_RG32UI: case GL_RGBA16I: case GL_RGBA16UI: return 8;
	case GL_RGB32F: return 12;
	case GL_RGBA32F: case GL_RGBA32I: case GL_RGBA32UI: return 16;
	default: return 4;
	}
}
inline bool integer_format(GLenum fmt) { return fmt == GL_RED_INTEGER || fmt == GL_RG_INTEGER || fmt == GL_RGB_INTEGER || fmt == GL_RGBA_INTEGER; }
// bytes a pixel takes in client memory as a pixel format and type give it (a raw texture's file);
// 0 for a pair that is not one
inline int pixel_bytes(GLenum fmt, GLenum type)
{
	int comps = 0;
	switch (fmt)
	{
	case GL_RED: case GL_RED_INTEGER: comps = 1; break;
	case GL_RG: case GL_RG_INTEGER: comps = 2; break;
	case GL_RGB: case GL_BGR: case GL_RGB_INTEGER: comps = 3; break;
	case GL_RGBA: case GL_BGRA: case GL_RGBA_INTEGER: comps = 4; break;
	default: return 0;
	}
	switch (type)
	{
	case GL_BYTE: case GL_UNSIGNED_BYTE: return comps;
	case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_HALF_FLOAT: return comps * 2;
	case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return comps * 4;
	case GL_UNSIGNED_INT_10F_11F_11F_REV: return comps == 3 ? 4 : 0;
	case GL_UNSIGNED_INT_2_10_10_10_REV: case GL_UNSIGNED_INT_8_8_8_8_REV: return comps == 4 ? 4 : 0;
	default: return 0;
	}
}
// the noise texture made when the pack ships none is at most this many texels on a side
constexpr int kMaxNoise = 2048;

class Runtime
{
public:
	Runtime() = default;
	Runtime(const Runtime &) = delete;
	~Runtime() { release(); }

	std::vector<std::string> notes;            // what was decided and why
	std::set<std::string> missing_uniforms;    // uniforms a program declares that the backend does not give
	std::vector<PassTime> times;               // the last frame, per pass
	size_t vram = 0;                           // bytes allocated
	bool measure = true;                       // GPU timer queries per pass
	int frame_counter = 0;
	int programs_built = 0;                    // times the pack's programs were compiled (a resize keeps them)

	// Compiles and allocates everything for `pack` at w x h. On any failure nothing is left
	// allocated and `err` says what and where; the caller's previous Runtime stays in use.
	bool build(const ShaderPack &pack, int w, int h, const Budget &budget, std::string &err)
	{
		release();
		pack_ = &pack;
		budget_ = budget;
		w_ = w;
		h_ = h;
		if (!estimate(err) || !allocate(err) || !compile_all(err))
		{
			release();
			return false;
		}
		make_builtins();
		ready_ = true;
		setup_done_ = false;
		return true;
	}
	// The same pack at another size: what depends on the size (the buffers that are a share of the
	// screen, depth, the output, images and storage buffers that are) allocated again and cleared,
	// the programs and everything else kept. Refused like build() (and then nothing is left).
	bool resize(int w, int h, std::string &err)
	{
		if (!ready_)
		{
			err = "the runtime has nothing built";
			return false;
		}
		if (w == w_ && h == h_)
			return true;
		free_sized();
		w_ = w;
		h_ = h;
		glGetError();
		if (!estimate(err) || !allocate_sized(false, err) || !gl_ok("allocating the pack's buffers at the new size", err))
		{
			release();
			return false;
		}
		vram = count_vram();
		if (rerun_setup_on_resize_)
			setup_done_ = false; // (storage buffers or images it may have filled are new)
		notes.push_back("resized to " + std::to_string(w) + "x" + std::to_string(h) + ": " + std::to_string(vram >> 20) + " MiB, the programs kept");
		return true;
	}
	// Everything deleted. `gl`: the context is current (without it the names are only forgotten:
	// deleting the context frees them).
	void release(bool gl = true)
	{
		if (pack_ == nullptr)
			return; // nothing built (also what keeps the reset below from recursing)
		if (gl)
		{
			for (Program &p : programs_)
				if (p.prog)
					glDeleteProgram(p.prog);
			programs_.clear();
			free_sized();
			std::vector<GLuint> t;
			for (int b = 0; b < kColorTex; ++b)
				for (GLuint x : color_[b].tex)
					if (x)
						t.push_back(x);
			for (int b = 0; b < kShadowColor; ++b)
				for (GLuint x : shadow_color_[b].tex)
					if (x)
						t.push_back(x);
			for (GLuint x : { shadow_depth_[0], shadow_depth_[1], noise_, blank_ })
				if (x)
					t.push_back(x);
			for (CustomTex &c : custom_)
				if (c.tex)
					t.push_back(c.tex);
			for (Image &im : images_)
				if (im.tex)
					t.push_back(im.tex);
			if (!t.empty())
				glDeleteTextures(GLsizei(t.size()), t.data());
			for (Ssbo &s : ssbos_)
				if (s.buf)
					glDeleteBuffers(1, &s.buf);
			if (fbo_)
				glDeleteFramebuffers(1, &fbo_);
			if (quad_vao_)
				glDeleteVertexArrays(1, &quad_vao_);
			if (quad_vbo_)
				glDeleteBuffers(1, &quad_vbo_);
			for (GLuint s : samplers_)
				if (s)
					glDeleteSamplers(1, &s);
			if (!queries_.empty())
				glDeleteQueries(GLsizei(queries_.size()), queries_.data());
			if (depth_pbo_[0])
				glDeleteBuffers(kDepthReads, depth_pbo_);
			for (GLsync f : depth_fence_)
				if (f != nullptr)
					glDeleteSync(f);
		}
		*this = Runtime(Keep{ measure });
	}
	bool ready() const { return ready_; }
	int width() const { return w_; }
	int height() const { return h_; }
	GLuint output() const { return output_; }
	GLuint colortex(int b) const { return b >= 0 && b < kColorTex ? color_[b].tex[color_[b].cur] : 0; }
	GLuint depthtex(int k) const { return k >= 0 && k < 3 ? depth_[k] : 0; }
	GLuint shadowtex(int k) const { return k >= 0 && k < 2 ? shadow_depth_[k] : 0; }
	GLuint image(const std::string &name) const
	{
		for (const Image &im : images_)
			if (im.def->name == name)
				return im.tex;
		return 0;
	}
	GLuint ssbo(int index) const
	{
		for (const Ssbo &s : ssbos_)
			if (s.def->index == index)
				return s.buf;
		return 0;
	}
	const Mat4 &shadow_model_view() const { return shadow_mv_; }
	const Mat4 &shadow_projection() const { return shadow_proj_; }
	const Mat4 &model_view() const { return view_; }
	const Mat4 &projection() const { return proj_; }

	// One frame of the pack over the scene's batches; the picture ends in output().
	bool frame(const FrameInputs &in, const std::vector<DrawBatch> &draws, const SceneTextures &tex, std::string &err)
	{
		if (!ready_)
		{
			err = "the runtime has nothing built";
			return false;
		}
		in_ = &in;
		tex_ = tex;
		times.clear();
		next_query_ = 0;
		update_frame_state(in);
		glDisable(GL_SCISSOR_TEST);
		glDisable(GL_CULL_FACE);
		glBindVertexArray(0);
		bind_ssbos();
		clear_images();
		if (!setup_done_)
		{
			// setup programs: once after the pack is built
			run_phase(Phase::Setup, err);
			setup_done_ = true;
		}
		if (!err.empty())
			return false;
		run_phase(Phase::Begin, err);
		clear_buffers();
		if (shadow_on_)
			shadow_pass(draws);
		run_phase(Phase::ShadowComp, err);
		run_phase(Phase::Prepare, err);
		geometry(draws, false);
		glCopyImageSubData(depth_[0], GL_TEXTURE_2D, 0, 0, 0, 0, depth_[1], GL_TEXTURE_2D, 0, 0, 0, 0, w_, h_, 1); // depthtex1: no translucent
		read_center_depth();
		run_phase(Phase::Deferred, err);
		geometry(draws, true);
		glCopyImageSubData(depth_[0], GL_TEXTURE_2D, 0, 0, 0, 0, depth_[2], GL_TEXTURE_2D, 0, 0, 0, 0, w_, h_, 1); // depthtex2: no hand (there is none)
		run_phase(Phase::Composite, err);
		run_phase(Phase::Final, err);
		if (!has_final_)
		{
			// no final program: what colortex0 holds is the picture (as the format has it); into the
			// output through a framebuffer made once with it
			glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_);
			glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
			glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colortex(0), 0);
			glReadBuffer(GL_COLOR_ATTACHMENT0);
			glBindFramebuffer(GL_DRAW_FRAMEBUFFER, out_fbo_);
			glBlitFramebuffer(0, 0, color_[0].w, color_[0].h, 0, 0, w_, h_, GL_COLOR_BUFFER_BIT, GL_LINEAR);
			glBindFramebuffer(GL_FRAMEBUFFER, 0);
		}
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glUseProgram(0);
		if (measure)
			collect_times();
		prev_view_ = view_;
		prev_proj_ = proj_;
		for (int i = 0; i < 3; ++i)
			prev_camera_[i] = camera_[i];
		++frame_counter;
		return err.empty();
	}

private:
	struct Keep
	{
		bool measure;
	};
	explicit Runtime(Keep k) : measure(k.measure) {}
	Runtime &operator=(Runtime &&) = default; // (release() resets every member this way)

	struct ColorBuffer
	{
		GLuint tex[2] = { 0, 0 };
		int cur = 0;
		GLenum internal = GL_RGBA8, fmt = GL_RGBA, type = GL_UNSIGNED_BYTE;
		int w = 0, h = 0, levels = 1;
		const BufferDef *def = nullptr;
		size_t bytes = 0;
		// its mips (levels > 1) no longer what level 0 holds: made again before anything samples it
		bool stale[2] = { false, false };
	};
	struct CustomTex
	{
		const TextureRef *def = nullptr;
		GLuint tex = 0;
		GLenum target = GL_TEXTURE_2D;
		size_t bytes = 0;
	};
	struct Image
	{
		const ImageDef *def = nullptr;
		GLuint tex = 0;
		GLenum target = GL_TEXTURE_2D;
		int dims[3] = { 1, 1, 1 };
		size_t bytes = 0;
	};
	struct Ssbo
	{
		const BufferObjectDef *def = nullptr;
		GLuint buf = 0;
		size_t bytes = 0;
	};
	enum class Src
	{
		Color, Depth, ShadowDepth, ShadowColor, Noise, Custom, ImageSampler, Atlas, Normals, Specular, Lightmap, Blank
	};
	struct SamplerBind
	{
		GLint unit = 0;
		Src src = Src::Blank;
		int index = 0;
		bool compare = false; // a shadow sampler (hardware comparison)
		GLenum target = GL_TEXTURE_2D;
		std::string name;
	};
	struct ImageBind
	{
		GLint unit = 0;
		int image = -1;    // into images_, or
		int colorimg = -1; // colortex as an image (colorimgN)
		std::string name;
	};
	struct UniformBind
	{
		GLint loc = -1;
		GLenum type = 0;
		int builtin = -1, custom = -1;
		bool per_draw = false;
	};
	struct Program
	{
		const ProgramDef *def = nullptr;
		GLuint prog = 0;
		std::vector<SamplerBind> samplers;
		std::vector<ImageBind> images;
		std::vector<UniformBind> uniforms;
	};
	struct Builtin
	{
		std::string name;
		std::function<Value()> get;
		bool per_draw = false;
	};

	const ShaderPack *pack_ = nullptr;
	Budget budget_;
	int w_ = 0, h_ = 0;
	bool ready_ = false, setup_done_ = false, shadow_on_ = false, has_final_ = false;
	bool has_setup_ = false;              // the pack has setup programs (they may fill images and storage buffers once)
	bool rerun_setup_on_resize_ = false;  // ... and some of those are a share of the screen
	bool barriers_ = false;               // its shaders may write images or storage buffers: a barrier after every pass
	ColorBuffer color_[kColorTex];
	ColorBuffer shadow_color_[kShadowColor];
	GLuint depth_[3] = { 0, 0, 0 }, shadow_depth_[2] = { 0, 0 }, noise_ = 0, output_ = 0, blank_ = 0;
	size_t fixed_bytes_ = 0, sized_bytes_ = 0; // the blank, noise and shadow depth; depth and the output
	GLint max_3d_ = 0;                         // the driver's limit for a 3D texture's side
	std::string over_budget_;                  // a picture of the pack's that does not fit (the build is refused)
	std::vector<CustomTex> custom_;
	std::vector<Image> images_;
	std::vector<Ssbo> ssbos_;
	std::vector<Program> programs_;
	GLuint fbo_ = 0, out_fbo_ = 0, quad_vao_ = 0, quad_vbo_ = 0;
	std::vector<GLuint> samplers_; // linear clamp, nearest clamp, linear repeat, mip linear clamp, compare, nearest repeat
	std::vector<GLuint> queries_;
	std::vector<std::string> query_names_;
	size_t next_query_ = 0;
	std::vector<Builtin> builtins_;
	std::unordered_map<std::string, int> builtin_index_;
	std::vector<Value> custom_values_;
	EvalContext eval_;
	// the pack's custom uniforms by name (indices in order; a name may be defined again later)
	std::unordered_map<std::string, std::vector<size_t>> custom_by_name_;
	size_t evaluating_ = 0; // the custom uniform being computed: those before it are this frame's

	// the frame's state
	const FrameInputs *in_ = nullptr;
	SceneTextures tex_;
	Mat4 view_, proj_, prev_view_, prev_proj_, shadow_mv_, shadow_proj_;
	Mat4 view_inv_, proj_inv_, shadow_mv_inv_, shadow_proj_inv_; // once a frame, not once a program
	Mat4 draw_mv_, draw_proj_;
	// what is derived from the draw's matrices, made when first asked for after they change
	Mat4 draw_mv_inv_, draw_proj_inv_, draw_normal_;
	bool draw_mv_inv_ok_ = false, draw_proj_inv_ok_ = false, draw_normal_ok_ = false;
	bool said_missing_[8] = {};          // "no program draws ..." said for this kind of geometry
	bool center_reset_ = false;          // a new camera epoch: the next depth read is taken as it is
	double camera_[3] = { 0, 0, 0 }, prev_camera_[3] = { 0, 0, 0 };
	unsigned epoch_ = ~0u;
	float sun_angle_ = 0.25f, shadow_angle_ = 0.25f, world_time_ = 6000, frame_time_ = 0;
	double frame_counter_time_ = 0, last_seconds_ = -1;
	float wetness_ = 0, eye_smooth_[2] = { 0, 240 }, center_depth_ = 1, center_depth_smooth_ = 1;
	static constexpr int kDepthReads = 3;
	GLuint depth_pbo_[kDepthReads] = {};
	GLsync depth_fence_[kDepthReads] = {};
	int depth_next_ = 0;
	int render_stage_ = 0, entity_id_ = -1, block_entity_id_ = -1;
	int blend_func_[4] = { 0, 0, 0, 0 }; // the blend a geometry program draws with (Iris's blendFunc), 0 when off
	double sun_view_[3] = { 0, 100, 0 }, moon_view_[3] = { 0, -100, 0 }, light_view_[3] = { 0, 100, 0 }, up_view_[3] = { 0, 100, 0 };
	float alpha_ref_ = 0.1f;

	enum Sampler
	{
		LinearClamp, NearestClamp, LinearRepeat, MipClamp, Compare, NearestRepeat, MipRepeat, CountSamplers
	};

	// ---------------------------------------------------------------- sizes and the budget
	// A texture's side from a size the pack gives (pixels, or a share of the screen times its side):
	// at least 1; past the texture limit the limit plus one, which estimate() refuses. (The plain
	// conversion of a huge or NaN float to int is undefined.)
	int side(double x) const
	{
		if (!(x >= 1.0))
			return 1; // (and not a number)
		if (x > double(budget_.max_texture_size))
			return budget_.max_texture_size + 1;
		return int(std::lround(x));
	}
	void buffer_size(const BufferDef &d, int &w, int &h) const
	{
		if (d.relative)
		{
			w = side(w_ * double(d.size[0]));
			h = side(h_ * double(d.size[1]));
		}
		else
		{
			w = side(std::floor(double(d.size[0])));
			h = side(std::floor(double(d.size[1])));
		}
	}
	static size_t tex_bytes(GLenum internal, int w, int h, int levels)
	{
		return size_t(std::max(1, w)) * size_t(std::max(1, h)) * size_t(texel_bytes(internal)) * (levels > 1 ? 4 : 3) / 3;
	}
	int noise_side() const { return std::clamp(pack_->noise_resolution, 1, kMaxNoise); }
	// a raw custom texture's bytes on the card as its line describes it (texels x the internal
	// format), 0 if its size is none or past the texture limit (it is then a grey stand-in)
	uint64_t raw_bytes(const TextureRef &t) const
	{
		const int nd = t.target == GL_TEXTURE_3D ? 3 : (t.target == GL_TEXTURE_1D ? 1 : 2);
		for (int k = 0; k < nd; ++k)
			if (t.dims[k] < 1 || t.dims[k] > budget_.max_texture_size)
				return 0;
		// (each side at most 16384, 16 bytes a texel: at most 2^46)
		return uint64_t(t.dims[0]) * uint64_t(nd > 1 ? t.dims[1] : 1) * uint64_t(nd > 2 ? t.dims[2] : 1) * uint64_t(texel_bytes(t.internal));
	}
	bool estimate(std::string &err)
	{
		uint64_t total = 0;
		const ShaderPack &p = *pack_;
		const auto add = [&](uint64_t bytes, const std::string &what) {
			total = total + bytes < total ? UINT64_MAX : total + bytes; // (a million image lines of 2^46 bytes each would wrap)
			notes.push_back(what + ": " + std::to_string(bytes >> 10) + " KiB");
		};
		for (int b = 0; b < kColorTex; ++b)
		{
			if (!p.buffers[b].used)
				continue;
			GLenum in = GL_RGBA8, f, t;
			if (!parse_gl_format(p.buffers[b].format, in, f, t))
			{
				// (OptiFine goes on with its default when a pack names a format there is not)
				notes.push_back("colortex" + std::to_string(b) + ": a format there is no such thing as (" + p.buffers[b].format + "): RGBA8 instead");
				in = GL_RGBA8;
			}
			int w, h;
			buffer_size(p.buffers[b], w, h);
			if (w > budget_.max_texture_size || h > budget_.max_texture_size)
			{
				err = "colortex" + std::to_string(b) + " would be " + std::to_string(w) + "x" + std::to_string(h) + " or more, over the " + std::to_string(budget_.max_texture_size) +
					" texture limit";
				return false;
			}
			add(uint64_t(w) * uint64_t(h) * uint64_t(texel_bytes(in)) * 2 * (p.buffers[b].mipmap ? 4 : 3) / 3, "colortex" + std::to_string(b) + " " + p.buffers[b].format + " x2");
		}
		add(uint64_t(w_) * uint64_t(h_) * 4 * 4, "depth (three copies) and the output");
		if (p.shadow.enabled)
		{
			const uint64_t r = uint64_t(std::max(1, p.shadow.resolution));
			if (p.shadow.resolution > budget_.max_texture_size)
			{
				err = "the shadow map would be " + std::to_string(r) + " px, over the texture limit";
				return false;
			}
			add(r * r * 4 * 2, "shadow depth (two copies)");
			for (int b = 0; b < kShadowColor; ++b)
				if (shadow_color_used(b))
				{
					GLenum in = GL_RGBA8, f, t;
					parse_gl_format(p.shadow.color[b].format, in, f, t);
					add(r * r * uint64_t(texel_bytes(in)) * 2 * (p.shadow.color[b].mipmap ? 4 : 3) / 3, "shadowcolor" + std::to_string(b));
				}
		}
		if (p.noise_path.empty())
			add(uint64_t(noise_side()) * uint64_t(noise_side()) * 4, "noise");
		if (!custom_.empty())
		{
			// (again at a new size: what the pack's textures took when they were read)
			uint64_t c = 0;
			for (const CustomTex &t : custom_)
				c += t.bytes;
			add(c, "custom textures");
		}
		else
			for (const TextureRef &t : p.textures)
				if (t.raw)
					add(raw_bytes(t), "texture " + t.stage + "." + t.sampler);
		for (const ImageDef &im : p.images)
		{
			int d[3];
			image_dims(im, d);
			for (int k = 0; k < 3; ++k)
				if (d[k] > budget_.max_texture_size)
				{
					err = "image " + im.name + " (shaders.properties:" + std::to_string(im.line) + ") would be " + std::to_string(d[k]) + " texels or more on a side, over the texture limit";
					return false;
				}
			add(uint64_t(d[0]) * uint64_t(d[1]) * uint64_t(d[2]) * uint64_t(texel_bytes(im.internal)), "image " + im.name);
		}
		for (const BufferObjectDef &b : p.buffer_objects)
		{
			const size_t bytes = ssbo_bytes(b);
			if (bytes > budget_.max_buffer_object)
			{
				err = "storage buffer " + std::to_string(b.index) + " (shaders.properties:" + std::to_string(b.line) + ") wants " +
					(bytes == SIZE_MAX ? std::string("more bytes than there are") : std::to_string(bytes >> 20) + " MiB") + ", over the " + std::to_string(budget_.max_buffer_object >> 20) +
					" MiB limit for one buffer";
				return false;
			}
			add(bytes, "storage buffer " + std::to_string(b.index));
		}
		if (total > budget_.vram_bytes)
		{
			err = "the pack's buffers and textures need " + std::to_string(total >> 20) + " MiB at " + std::to_string(w_) + "x" + std::to_string(h_) + ", over the " +
				std::to_string(budget_.vram_bytes >> 20) + " MiB budget";
			return false;
		}
		notes.push_back("estimated " + std::to_string(total >> 20) + " MiB of buffers and textures");
		return true;
	}
	void image_dims(const ImageDef &im, int d[3]) const
	{
		if (im.relative)
		{
			d[0] = side(w_ * double(im.size[0]));
			d[1] = side(h_ * double(im.size[1] > 0 ? im.size[1] : 1));
			d[2] = 1;
		}
		else
		{
			d[0] = side(std::floor(double(im.size[0])));
			d[1] = side(std::floor(double(im.size[1])));
			d[2] = side(std::floor(double(im.size[2])));
		}
	}
	// a storage buffer's bytes (per pixel times the screen's pixels when relative); SIZE_MAX when that
	// is more than 64 bits hold (estimate() refuses it)
	size_t ssbo_bytes(const BufferObjectDef &b) const
	{
		if (!b.relative || b.bytes == 0)
			return b.bytes;
		uint64_t n = 0;
		if (!untrusted_size({ uint64_t(b.bytes), uint64_t(side(w_ * double(b.scale[0]))), uint64_t(side(h_ * double(b.scale[1]))) }, uint64_t(SIZE_MAX), n))
			return SIZE_MAX;
		return size_t(n);
	}
	bool shadow_color_used(int b) const
	{
		const std::string n = "shadowcolor" + std::to_string(b);
		for (const ProgramDef &p : pack_->programs)
			if (p.enabled)
			{
				if (p.phase == Phase::Shadow)
					for (int d : p.draw_buffers)
						if (d == b)
							return true;
				for (int s = 0; s < 6; ++s)
					if (p.has[size_t(s)] && (p.stage[size_t(s)].text.find(n) != std::string::npos || (b == 0 && p.stage[size_t(s)].text.find("shadowcolor;") != std::string::npos)))
						return true;
			}
		return false;
	}
	size_t count_vram() const
	{
		size_t n = fixed_bytes_ + sized_bytes_;
		for (const ColorBuffer &c : color_)
			n += c.bytes;
		for (const ColorBuffer &c : shadow_color_)
			n += c.bytes;
		for (const CustomTex &c : custom_)
			n += c.bytes;
		for (const Image &im : images_)
			n += im.bytes;
		for (const Ssbo &s : ssbos_)
			n += s.bytes;
		return n;
	}

	// ---------------------------------------------------------------- allocation
	GLuint make_texture(GLenum internal, GLenum fmt, GLenum type, int w, int h, int levels)
	{
		GLuint t = 0;
		glGenTextures(1, &t);
		glBindTexture(GL_TEXTURE_2D, t);
		for (int l = 0; l < levels; ++l)
			glTexImage2D(GL_TEXTURE_2D, l, GLint(internal), std::max(1, w >> l), std::max(1, h >> l), 0, fmt, type, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, integer_format(fmt) ? GL_NEAREST : (levels > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR));
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, integer_format(fmt) ? GL_NEAREST : GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		return t;
	}
	bool gl_ok(const std::string &what, std::string &err)
	{
		const GLenum e = glGetError();
		if (e == GL_NO_ERROR)
			return true;
		err = what + ": OpenGL error 0x" + hex(e) + (e == GL_OUT_OF_MEMORY ? " (out of memory)" : "");
		return false;
	}
	static std::string hex(unsigned v)
	{
		char b[16];
		snprintf(b, sizeof b, "%04X", v);
		return b;
	}
	// what a buffer's texture is first, and after a new camera epoch when it keeps its contents: its
	// clear colour, or `fallback` (0: zeros)
	void clear_initial(ColorBuffer &c, const float *fallback)
	{
		const float *col = c.def != nullptr && c.def->clear_color_set ? c.def->clear_color : fallback;
		for (int k = 0; k < 2; ++k)
			if (c.tex[k])
			{
				clear_tex(c.tex[k], c.fmt, c.type, integer_format(c.fmt), col);
				c.stale[k] = c.levels > 1;
			}
	}
	// colortex b: its two textures, cleared (contents of a new texture are undefined)
	void allocate_color(int b)
	{
		const ShaderPack &p = *pack_;
		ColorBuffer &c = color_[b];
		c.def = &p.buffers[b];
		if (!p.buffers[b].used)
			return;
		if (!parse_gl_format(p.buffers[b].format, c.internal, c.fmt, c.type))
		{
			c.internal = GL_RGBA8;
			c.fmt = GL_RGBA;
			c.type = GL_UNSIGNED_BYTE;
		}
		buffer_size(p.buffers[b], c.w, c.h);
		// (an integer format has no mips: generating them is an error)
		c.levels = p.buffers[b].mipmap && !integer_format(c.fmt) ? int(std::floor(std::log2(std::max(c.w, c.h)))) + 1 : 1;
		for (GLuint &t : c.tex)
			t = make_texture(c.internal, c.fmt, c.type, c.w, c.h, c.levels);
		c.cur = 0;
		c.bytes = 2 * tex_bytes(c.internal, c.w, c.h, c.levels);
		clear_initial(c, nullptr);
	}
	bool allocate_image(Image &m, std::string &err)
	{
		const ImageDef &im = *m.def;
		image_dims(im, m.dims);
		m.target = im.size[2] > 0 && !im.relative ? GL_TEXTURE_3D : (im.size[1] > 0 || im.relative ? GL_TEXTURE_2D : GL_TEXTURE_1D);
		if (m.target == GL_TEXTURE_3D && max_3d_ > 0 && (m.dims[0] > max_3d_ || m.dims[1] > max_3d_ || m.dims[2] > max_3d_))
		{
			err = "image " + im.name + " (shaders.properties:" + std::to_string(im.line) + ") would be " + std::to_string(m.dims[0]) + "x" + std::to_string(m.dims[1]) + "x" +
				std::to_string(m.dims[2]) + ", over this driver's limit of " + std::to_string(max_3d_) + " for a 3D texture";
			return false;
		}
		glGenTextures(1, &m.tex);
		glBindTexture(m.target, m.tex);
		const GLenum f = im.format, ty = im.type, in = im.internal;
		if (m.target == GL_TEXTURE_3D)
			glTexImage3D(GL_TEXTURE_3D, 0, GLint(in), m.dims[0], m.dims[1], m.dims[2], 0, f, ty, nullptr);
		else if (m.target == GL_TEXTURE_2D)
			glTexImage2D(GL_TEXTURE_2D, 0, GLint(in), m.dims[0], m.dims[1], 0, f, ty, nullptr);
		else
			glTexImage1D(GL_TEXTURE_1D, 0, GLint(in), m.dims[0], 0, f, ty, nullptr);
		glTexParameteri(m.target, GL_TEXTURE_MIN_FILTER, integer_format(f) ? GL_NEAREST : GL_LINEAR);
		glTexParameteri(m.target, GL_TEXTURE_MAG_FILTER, integer_format(f) ? GL_NEAREST : GL_LINEAR);
		glTexParameteri(m.target, GL_TEXTURE_MAX_LEVEL, 0);
		clear_tex(m.tex, f, ty, integer_format(f), nullptr);
		m.bytes = size_t(m.dims[0]) * size_t(m.dims[1]) * size_t(m.dims[2]) * size_t(texel_bytes(in));
		return true;
	}
	void allocate_ssbo(Ssbo &s)
	{
		s.bytes = std::max<size_t>(16, ssbo_bytes(*s.def));
		glGenBuffers(1, &s.buf);
		glBindBuffer(GL_SHADER_STORAGE_BUFFER, s.buf);
		glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(s.bytes), nullptr, GL_DYNAMIC_COPY);
		const uint32_t zero = 0;
		glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
		glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
	}
	// What depends on the picture's size: depth, the output, the buffers, images and storage buffers
	// that are a share of the screen (`all`: the others too, the first time).
	bool allocate_sized(bool all, std::string &err)
	{
		gl_step = "allocating the buffers";
		for (int b = 0; b < kColorTex; ++b)
			if (all || pack_->buffers[b].relative)
				allocate_color(b);
		for (GLuint &d : depth_)
		{
			d = make_texture(GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, w_, h_, 1);
			const float one = 1.0f;
			glClearTexImage(d, 0, GL_DEPTH_COMPONENT, GL_FLOAT, &one);
		}
		output_ = make_texture(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w_, h_, 1);
		clear_tex(output_, GL_RGBA, GL_UNSIGNED_BYTE, false, nullptr);
		sized_bytes_ = size_t(w_) * size_t(h_) * 4 * 4;
		if (out_fbo_ == 0)
			glGenFramebuffers(1, &out_fbo_);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, out_fbo_);
		glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output_, 0);
		const GLenum att0 = GL_COLOR_ATTACHMENT0;
		glDrawBuffers(1, &att0);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
		for (Image &m : images_)
			if ((all || m.def->relative) && !allocate_image(m, err))
				return false;
		for (Ssbo &s : ssbos_)
			if (all || s.def->relative)
				allocate_ssbo(s);
		return true;
	}
	// ... and what is freed before it is allocated again at a new size
	void free_sized()
	{
		for (ColorBuffer &c : color_)
			if (c.tex[0] && c.def != nullptr && c.def->relative)
			{
				glDeleteTextures(2, c.tex);
				c.tex[0] = c.tex[1] = 0;
				c.bytes = 0;
			}
		for (GLuint &d : depth_)
			if (d)
			{
				glDeleteTextures(1, &d);
				d = 0;
			}
		if (output_)
			glDeleteTextures(1, &output_);
		output_ = 0;
		if (out_fbo_)
			glDeleteFramebuffers(1, &out_fbo_);
		out_fbo_ = 0;
		sized_bytes_ = 0;
		for (Image &m : images_)
			if (m.tex && m.def->relative)
			{
				glDeleteTextures(1, &m.tex);
				m.tex = 0;
				m.bytes = 0;
			}
		for (Ssbo &s : ssbos_)
			if (s.buf && s.def->relative)
			{
				glDeleteBuffers(1, &s.buf);
				s.buf = 0;
				s.bytes = 0;
			}
	}
	bool allocate(std::string &err)
	{
		const ShaderPack &p = *pack_;
		glGetError();
		gl_step = "allocating the buffers";
		glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &max_3d_);
		// what only some packs use, and only newer drivers have (the context's caps said so to the pack:
		// this is what keeps a pack that uses them anyway from calling a function that is not there)
		if (!p.images.empty() && glBindImageTexture == nullptr)
		{
			err = "the pack's images need OpenGL 4.2 (glBindImageTexture), which this driver does not give";
			return false;
		}
		if (!p.buffer_objects.empty() && (glClearBufferData == nullptr || glBindBufferBase == nullptr))
		{
			err = "the pack's storage buffers need OpenGL 4.3, which this driver does not give";
			return false;
		}
		if (!p.buffer_objects.empty())
		{
			// (bound every frame: an index past the driver's bindings is an error each time)
			GLint bindings = 0;
			glGetIntegerv(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, &bindings);
			for (const BufferObjectDef &b : p.buffer_objects)
				if (b.index >= bindings)
				{
					err = "storage buffer " + std::to_string(b.index) + " (shaders.properties:" + std::to_string(b.line) + "): this driver has " + std::to_string(bindings) +
						" storage buffer bindings";
					return false;
				}
		}
		for (const ImageDef &im : p.images)
		{
			Image m;
			m.def = &im;
			images_.push_back(m);
		}
		for (const BufferObjectDef &b : p.buffer_objects)
		{
			Ssbo s;
			s.def = &b;
			ssbos_.push_back(s);
		}
		if (!allocate_sized(true, err))
			return false;
		{
			const uint8_t grey[4] = { 128, 128, 128, 255 };
			glGenTextures(1, &blank_);
			glBindTexture(GL_TEXTURE_2D, blank_);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, grey);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			fixed_bytes_ = 4;
		}
		shadow_on_ = p.shadow.enabled;
		if (shadow_on_)
		{
			const int r = p.shadow.resolution;
			for (int k = 0; k < 2; ++k)
			{
				shadow_depth_[k] = make_texture(GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, r, r, 1);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
				const float one[4] = { 1, 1, 1, 1 };
				glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, one);
				glClearTexImage(shadow_depth_[k], 0, GL_DEPTH_COMPONENT, GL_FLOAT, one);
				fixed_bytes_ += size_t(r) * size_t(r) * 4;
			}
			for (int b = 0; b < kShadowColor; ++b)
			{
				if (!shadow_color_used(b))
					continue;
				ColorBuffer &c = shadow_color_[b];
				c.def = &p.shadow.color[b];
				parse_gl_format(p.shadow.color[b].format, c.internal, c.fmt, c.type);
				c.w = c.h = r;
				// (mipmapped, it is sampled with its mips: they are made after the shadow pass writes it)
				c.levels = p.shadow.color[b].mipmap && !integer_format(c.fmt) ? int(std::floor(std::log2(r))) + 1 : 1;
				for (GLuint &t : c.tex)
					t = make_texture(c.internal, c.fmt, c.type, r, r, c.levels);
				c.bytes = 2 * tex_bytes(c.internal, r, r, c.levels);
				const float ones[4] = { 1, 1, 1, 1 };
				clear_initial(c, ones);
			}
		}
		// noise: the pack's picture, or random colours
		{
			Image8 img;
			std::string e;
			std::vector<uint8_t> bytes;
			const bool from_pack = !p.noise_path.empty() && p.src.read(p.noise_path, bytes) && decode_png(bytes.data(), bytes.size(), img, e);
			if (!p.noise_path.empty() && !from_pack)
				notes.push_back("texture.noise " + p.noise_path + " could not be read" + (e.empty() ? "" : " (" + e + ")") + ": random noise instead");
			if (!from_pack)
			{
				if (p.noise_resolution > kMaxNoise)
					notes.push_back("noiseTextureResolution " + std::to_string(p.noise_resolution) + ": the noise made is " + std::to_string(kMaxNoise) + " texels across");
				img.w = img.h = noise_side();
				img.rgba.resize(size_t(img.w) * size_t(img.h) * 4);
				uint32_t s = 0x9E3779B9u;
				for (uint8_t &x : img.rgba)
				{
					s ^= s << 13;
					s ^= s >> 17;
					s ^= s << 5;
					x = uint8_t(s >> 24);
				}
			}
			glGenTextures(1, &noise_);
			glBindTexture(GL_TEXTURE_2D, noise_);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.w, img.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			fixed_bytes_ += size_t(img.w) * size_t(img.h) * 4;
		}
		for (const TextureRef &t : p.textures)
		{
			CustomTex c;
			c.def = &t;
			c.tex = load_custom(t, c.target, c.bytes);
			custom_.push_back(c);
		}
		glGenFramebuffers(1, &fbo_);
		// the full-screen quad: positions and texcoords 0..1, as the format's composite passes expect
		const float quad[] = { 0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1, 1 };
		glGenVertexArrays(1, &quad_vao_);
		glBindVertexArray(quad_vao_);
		glGenBuffers(1, &quad_vbo_);
		glBindBuffer(GL_ARRAY_BUFFER, quad_vbo_);
		glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
		glEnableClientState(GL_VERTEX_ARRAY);
		glVertexPointer(2, GL_FLOAT, 16, reinterpret_cast<void *>(0));
		glClientActiveTexture(GL_TEXTURE0);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glTexCoordPointer(2, GL_FLOAT, 16, reinterpret_cast<void *>(8));
		// generic attributes some packs declare for the quad too
		glEnableVertexAttribArray(1);
		glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, reinterpret_cast<void *>(0));
		glEnableVertexAttribArray(5);
		glVertexAttribPointer(5, 2, GL_FLOAT, GL_FALSE, 16, reinterpret_cast<void *>(8));
		glBindVertexArray(0);
		samplers_.resize(CountSamplers);
		glGenSamplers(GLsizei(samplers_.size()), samplers_.data());
		const auto sp = [&](int i, GLint minf, GLint magf, GLint wrap) {
			glSamplerParameteri(samplers_[size_t(i)], GL_TEXTURE_MIN_FILTER, minf);
			glSamplerParameteri(samplers_[size_t(i)], GL_TEXTURE_MAG_FILTER, magf);
			glSamplerParameteri(samplers_[size_t(i)], GL_TEXTURE_WRAP_S, wrap);
			glSamplerParameteri(samplers_[size_t(i)], GL_TEXTURE_WRAP_T, wrap);
			glSamplerParameteri(samplers_[size_t(i)], GL_TEXTURE_WRAP_R, wrap);
		};
		sp(LinearClamp, GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE);
		sp(NearestClamp, GL_NEAREST, GL_NEAREST, GL_CLAMP_TO_EDGE);
		sp(LinearRepeat, GL_LINEAR, GL_LINEAR, GL_REPEAT);
		sp(MipClamp, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE);
		sp(MipRepeat, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, GL_REPEAT);
		// (a batch's own textures are seen at grazing angles: the land, a facade)
		glSamplerParameteri(samplers_[MipClamp], 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, 8);
		glSamplerParameteri(samplers_[MipRepeat], 0x84FE, 8);
		glGetError(); // (a driver without anisotropy: plain mips)
		sp(Compare, GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_BORDER);
		glSamplerParameteri(samplers_[Compare], GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
		glSamplerParameteri(samplers_[Compare], GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
		sp(NearestRepeat, GL_NEAREST, GL_NEAREST, GL_REPEAT);
		if (measure)
		{
			queries_.resize(512);
			glGenQueries(GLsizei(queries_.size()), queries_.data());
			query_names_.resize(256);
		}
		if (!gl_ok("allocating the pack's buffers", err))
			return false;
		vram = count_vram();
		if (!over_budget_.empty())
		{
			err = over_budget_;
			return false;
		}
		// (the pack's pictures are known only once read: the budget again with them)
		if (vram > budget_.vram_bytes)
		{
			err = "the pack's buffers and textures take " + std::to_string(vram >> 20) + " MiB with its pictures read, over the " + std::to_string(budget_.vram_bytes >> 20) + " MiB budget";
			return false;
		}
		notes.push_back("allocated " + std::to_string(vram >> 20) + " MiB");
		return true;
	}
	void clear_tex(GLuint tex, GLenum fmt, GLenum type, bool integer, const float *color)
	{
		(void)type;
		if (integer)
		{
			const uint32_t z[4] = { color ? uint32_t(saturate_int(color[0], 0, INT32_MAX)) : 0u, color ? uint32_t(saturate_int(color[1], 0, INT32_MAX)) : 0u,
				color ? uint32_t(saturate_int(color[2], 0, INT32_MAX)) : 0u, color ? uint32_t(saturate_int(color[3], 0, INT32_MAX)) : 0u };
			glClearTexImage(tex, 0, fmt == GL_RED_INTEGER ? GL_RED_INTEGER : (fmt == GL_RG_INTEGER ? GL_RG_INTEGER : GL_RGBA_INTEGER), GL_UNSIGNED_INT, z);
		}
		else
		{
			const float z[4] = { color ? color[0] : 0.f, color ? color[1] : 0.f, color ? color[2] : 0.f, color ? color[3] : 0.f };
			glClearTexImage(tex, 0, GL_RGBA, GL_FLOAT, z);
		}
	}
	// a custom texture: the pack's PNG, or a raw file laid out as its line says; 0 (the grey stand-in)
	// when it is missing, unreadable, or not what its line says
	GLuint load_custom(const TextureRef &t, GLenum &target, size_t &bytes_out)
	{
		if (gl_step_on)
			gl_step = "custom texture " + t.stage + "." + t.sampler;
		const ShaderPack &p = *pack_;
		target = t.raw ? t.target : GL_TEXTURE_2D;
		bytes_out = 0;
		GLuint tex = 0;
		if (starts_with(t.path, "minecraft:"))
		{
			notes.push_back("texture " + t.stage + "." + t.sampler + " = " + t.path + ": a Minecraft resource, which this backend does not have (and may not ship): a grey stand-in");
			target = GL_TEXTURE_2D;
			return 0;
		}
		std::vector<uint8_t> bytes;
		std::string path;
		if (!normalize_path(t.path, path) || !p.src.read(path, bytes))
		{
			notes.push_back("texture " + t.stage + "." + t.sampler + " = " + t.path + ": not in the pack (or over " + std::to_string(kMaxPackEntry >> 20) + " MiB): a grey stand-in");
			target = GL_TEXTURE_2D;
			return 0;
		}
		const auto stand_in = [&](const std::string &why) {
			notes.push_back("texture " + t.stage + "." + t.sampler + " = " + t.path + ": " + why + ": a grey stand-in");
			target = GL_TEXTURE_2D;
			return GLuint(0);
		};
		Image8 img;
		size_t need = 0;
		if (t.raw)
		{
			// the file must hold every texel its line describes, at the size its pixel format and type
			// give, rows packed (unpack alignment 1)
			const int nd = target == GL_TEXTURE_3D ? 3 : (target == GL_TEXTURE_1D ? 1 : 2);
			GLint lim = 0;
			glGetIntegerv(target == GL_TEXTURE_3D ? GL_MAX_3D_TEXTURE_SIZE : (target == GL_TEXTURE_RECTANGLE ? GL_MAX_RECTANGLE_TEXTURE_SIZE : GL_MAX_TEXTURE_SIZE), &lim);
			lim = std::min<GLint>(lim > 0 ? lim : 2048, budget_.max_texture_size);
			for (int k = 0; k < nd; ++k)
				if (t.dims[k] < 1 || t.dims[k] > lim)
					return stand_in("a size of " + std::to_string(t.dims[k]) + " texels is none this driver can make (1 to " + std::to_string(lim) + ")");
			const int px = pixel_bytes(t.format, t.type);
			uint64_t file_need = 0;
			if (px == 0)
				return stand_in("its pixel format and type are no pair OpenGL reads");
			if (!untrusted_size({ uint64_t(t.dims[0]), uint64_t(t.dims[1]), uint64_t(t.dims[2]), uint64_t(px) }, kMaxPackEntry, file_need))
				return stand_in("larger than a pack's file may be");
			if (bytes.size() < file_need)
				return stand_in("its file has " + std::to_string(bytes.size()) + " bytes, its line describes " + std::to_string(file_need));
			need = size_t(raw_bytes(t));
		}
		else
		{
			// One that would not fit in what is left of the budget refuses the pack (as the budget does
			// whatever is over it), known from its header: it is not unpacked in the game's process first.
			const uint64_t left = budget_.vram_bytes > count_vram() ? uint64_t(budget_.vram_bytes - count_vram()) : 0;
			uint32_t pw = 0, ph = 0;
			if (png_size(bytes.data(), bytes.size(), pw, ph) && uint64_t(pw) * uint64_t(ph) * 4 > left)
			{
				if (over_budget_.empty())
					over_budget_ = "texture " + t.stage + "." + t.sampler + " = " + t.path + " is a picture of " + std::to_string(pw) + "x" + std::to_string(ph) + ", more than is left of the " +
						std::to_string(budget_.vram_bytes >> 20) + " MiB budget";
				return stand_in("over the budget");
			}
			std::string e;
			if (!decode_png(bytes.data(), bytes.size(), img, e))
				return stand_in(e);
			need = size_t(img.w) * size_t(img.h) * 4;
		}
		glGetError();
		glGenTextures(1, &tex);
		glBindTexture(target, tex);
		if (t.raw)
		{
			glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
			if (target == GL_TEXTURE_3D)
				glTexImage3D(GL_TEXTURE_3D, 0, GLint(t.internal), t.dims[0], t.dims[1], t.dims[2], 0, t.format, t.type, bytes.data());
			else if (target == GL_TEXTURE_1D)
				glTexImage1D(GL_TEXTURE_1D, 0, GLint(t.internal), t.dims[0], 0, t.format, t.type, bytes.data());
			else
				glTexImage2D(target, 0, GLint(t.internal), t.dims[0], t.dims[1], 0, t.format, t.type, bytes.data());
			glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		}
		else
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img.w, img.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.rgba.data());
		if (const GLenum e = glGetError(); e != GL_NO_ERROR)
		{
			// (an internal format the pixel format does not fit, say: this texture, not the pack)
			glDeleteTextures(1, &tex);
			return stand_in("OpenGL would not make it (error 0x" + hex(e) + ")");
		}
		glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, 0);
		bytes_out = need;
		return tex;
	}

	// ---------------------------------------------------------------- programs
	static int origin_line(const std::string &log_line)
	{
		// NVIDIA "0(123) : error", AMD/Intel "ERROR: 0:123: ..."
		size_t a = log_line.find("0(");
		if (a != std::string::npos && (a == 0 || !std::isdigit(static_cast<unsigned char>(log_line[a - 1]))))
			return atoi(log_line.c_str() + a + 2);
		a = log_line.find("0:");
		if (a != std::string::npos)
			return atoi(log_line.c_str() + a + 2);
		return 0;
	}
	std::string map_log(const std::string &log, const ShaderText &t) const
	{
		std::string out;
		for (const std::string &l : split_lines(log))
		{
			if (trim(l).empty())
				continue;
			const int n = origin_line(l);
			std::string where;
			if (n >= 1 && size_t(n) <= t.origin.size())
				where = pack_->where(t.origin[size_t(n - 1)]);
			out += "    " + (where.empty() ? std::string() : where + ": ") + trim(l) + "\n";
		}
		return out;
	}
	bool compile_all(std::string &err)
	{
		static const GLenum kinds[6] = { GL_VERTEX_SHADER, GL_GEOMETRY_SHADER, GL_TESS_CONTROL_SHADER, GL_TESS_EVALUATION_SHADER, GL_FRAGMENT_SHADER, GL_COMPUTE_SHADER };
		static const char *kind_names[6] = { "vertex", "geometry", "tessellation control", "tessellation evaluation", "fragment", "compute" };
		for (const ProgramDef &d : pack_->programs)
		{
			if (!d.enabled)
				continue;
			Program pr;
			pr.def = &d;
			pr.prog = glCreateProgram();
			std::vector<GLuint> shaders;
			bool ok = true;
			for (int s = 0; s < 6 && ok; ++s)
			{
				if (!d.has[size_t(s)])
					continue;
				const GLuint sh = glCreateShader(kinds[s]);
				const char *src = d.stage[size_t(s)].text.c_str();
				glShaderSource(sh, 1, &src, nullptr);
				glCompileShader(sh);
				GLint status = 0;
				glGetShaderiv(sh, GL_COMPILE_STATUS, &status);
				if (!status)
				{
					GLint n = 0;
					glGetShaderiv(sh, GL_INFO_LOG_LENGTH, &n);
					std::string log(size_t(std::max(1, n)), '\0');
					glGetShaderInfoLog(sh, n, nullptr, log.data());
					err = d.name + ": the " + kind_names[s] + " shader (" + d.stage[size_t(s)].file + ") does not compile:\n" + map_log(log, d.stage[size_t(s)]);
					ok = false;
				}
				glAttachShader(pr.prog, sh);
				shaders.push_back(sh);
			}
			if (ok)
			{
				// the generic attributes the format names (locations clear of the built-ins they alias)
				glBindAttribLocation(pr.prog, 10, "mc_Entity");
				glBindAttribLocation(pr.prog, 11, "mc_midTexCoord");
				glBindAttribLocation(pr.prog, 12, "at_tangent");
				glBindAttribLocation(pr.prog, 13, "at_midBlock");
				glBindAttribLocation(pr.prog, 14, "at_velocity");
				// the names Iris gives the core-profile inputs
				glBindAttribLocation(pr.prog, 1, "vaPosition");
				glBindAttribLocation(pr.prog, 4, "vaColor");
				glBindAttribLocation(pr.prog, 5, "vaUV0");
				glBindAttribLocation(pr.prog, 6, "vaUV2");
				glBindAttribLocation(pr.prog, 7, "vaNormal");
				glBindAttribLocation(pr.prog, 15, "vaUV1");
				glLinkProgram(pr.prog);
				GLint status = 0;
				glGetProgramiv(pr.prog, GL_LINK_STATUS, &status);
				if (!status)
				{
					GLint n = 0;
					glGetProgramiv(pr.prog, GL_INFO_LOG_LENGTH, &n);
					std::string log(size_t(std::max(1, n)), '\0');
					glGetProgramInfoLog(pr.prog, n, nullptr, log.data());
					err = d.name + ": does not link:\n" + log;
					ok = false;
				}
			}
			for (GLuint sh : shaders)
				glDeleteShader(sh);
			if (!ok)
			{
				glDeleteProgram(pr.prog);
				return false;
			}
			if (!d.compute && d.phase != Phase::Shadow && int(d.draw_buffers.size()) > 8)
			{
				err = d.name + " writes " + std::to_string(d.draw_buffers.size()) + " buffers at once; OpenGL here allows 8";
				glDeleteProgram(pr.prog);
				return false;
			}
			programs_.push_back(std::move(pr));
		}
		notes.push_back(std::to_string(programs_.size()) + " programs compiled and linked");
		++programs_built;
		has_final_ = has_setup_ = false;
		for (const Program &p : programs_)
		{
			has_final_ = has_final_ || (p.def->phase == Phase::Final && !p.def->compute);
			has_setup_ = has_setup_ || p.def->phase == Phase::Setup;
		}
		rerun_setup_on_resize_ = false;
		if (has_setup_)
		{
			for (const ImageDef &im : pack_->images)
				rerun_setup_on_resize_ = rerun_setup_on_resize_ || im.relative;
			for (const BufferObjectDef &b : pack_->buffer_objects)
				rerun_setup_on_resize_ = rerun_setup_on_resize_ || b.relative;
		}
		if (!has_final_)
			notes.push_back("no final program: colortex0 is the picture");
		return true;
	}

	// what a sampler name in a program refers to
	bool sampler_source(const Program &p, const std::string &name, GLenum type, SamplerBind &b)
	{
		b.name = name;
		b.target = (type == GL_SAMPLER_3D || type == GL_INT_SAMPLER_3D || type == GL_UNSIGNED_INT_SAMPLER_3D) ? GL_TEXTURE_3D :
			(type == GL_SAMPLER_1D || type == GL_INT_SAMPLER_1D || type == GL_UNSIGNED_INT_SAMPLER_1D) ? GL_TEXTURE_1D : GL_TEXTURE_2D;
		b.compare = type == GL_SAMPLER_2D_SHADOW;
		// Custom textures first: they may take a buffer's name in a stage. They share the texture
		// unit with what that name otherwise is, and the sampler's type picks between them: in one
		// stage a sampler3D colortex6 is a 3D noise and a sampler2D colortex6 still the buffer.
		const std::string stage = stage_key(*p.def);
		for (size_t i = 0; i < custom_.size(); ++i)
		{
			const TextureRef &t = *custom_[i].def;
			const GLenum have = custom_[i].tex ? custom_[i].target : GL_TEXTURE_2D;
			if (t.sampler == name && (t.stage == "*" || t.stage == stage) && have == b.target)
			{
				b.src = Src::Custom;
				b.index = int(i);
				return true;
			}
		}
		for (size_t i = 0; i < images_.size(); ++i)
			if (!images_[i].def->sampler.empty() && images_[i].def->sampler == name)
			{
				b.src = Src::ImageSampler;
				b.index = int(i);
				return true;
			}
		const int ct = colortex_index(name);
		if (ct >= 0)
		{
			b.src = Src::Color;
			b.index = ct;
			return true;
		}
		if (name == "depthtex0" || name == "gdepthtex")
		{
			b.src = Src::Depth;
			b.index = 0;
			return true;
		}
		if (name == "depthtex1" || name == "depthtex2")
		{
			b.src = Src::Depth;
			b.index = name[8] - '0';
			return true;
		}
		// shadowtex0/1, the old "shadow" and "watershadow" (with watershadow there, "shadow" is the opaque one)
		if (name == "shadowtex0" || name == "shadowtex1" || name == "shadow" || name == "watershadow" || name == "shadowtex0HW" || name == "shadowtex1HW")
		{
			b.src = Src::ShadowDepth;
			b.index = (name == "shadowtex1" || name == "shadowtex1HW") ? 1 : 0;
			if (name == "shadow" && has_uniform(p, "watershadow"))
				b.index = 1;
			const bool hw = name.size() > 2 && ends_with(name, "HW");
			b.compare = b.compare || hw || (pack_->shadow.hardware_filtering[b.index] && type == GL_SAMPLER_2D_SHADOW);
			return true;
		}
		if (starts_with(name, "shadowcolor"))
		{
			b.src = Src::ShadowColor;
			b.index = name == "shadowcolor" ? 0 : atoi(name.c_str() + 11);
			return b.index >= 0 && b.index < kShadowColor;
		}
		if (name == "noisetex")
		{
			b.src = Src::Noise;
			return true;
		}
		if (name == "gtexture" || name == "texture" || name == "tex")
		{
			b.src = Src::Atlas;
			return true;
		}
		if (name == "normals")
		{
			b.src = Src::Normals;
			return true;
		}
		if (name == "specular")
		{
			b.src = Src::Specular;
			return true;
		}
		if (name == "lightmap")
		{
			b.src = Src::Lightmap;
			return true;
		}
		return false;
	}
	static std::string stage_key(const ProgramDef &d)
	{
		switch (d.phase)
		{
		case Phase::Gbuffers: return "gbuffers";
		case Phase::Shadow: return "shadow";
		case Phase::ShadowComp: return "shadowcomp";
		case Phase::Prepare: return "prepare";
		case Phase::Deferred: return "deferred";
		case Phase::Composite: return "composite";
		case Phase::Final: return "composite"; // the format names final's textures as composite's
		case Phase::Begin: return "begin";
		case Phase::Setup: return "setup";
		}
		return "";
	}
	static bool has_uniform(const Program &p, const char *name) { return glGetUniformLocation(p.prog, name) >= 0; }

	void link_bindings()
	{
		for (Program &p : programs_)
		{
			GLint count = 0;
			glGetProgramiv(p.prog, GL_ACTIVE_UNIFORMS, &count);
			glUseProgram(p.prog);
			int unit = 0, image_unit = 0;
			for (GLint i = 0; i < count; ++i)
			{
				char nb[256];
				GLsizei len = 0;
				GLint size = 0;
				GLenum type = 0;
				glGetActiveUniform(p.prog, GLuint(i), sizeof nb, &len, &size, &type, nb);
				std::string name(nb, size_t(len));
				const size_t br = name.find('[');
				if (br != std::string::npos)
					name = name.substr(0, br);
				if (starts_with(name, "gl_"))
					continue;
				const GLint loc = glGetUniformLocation(p.prog, name.c_str());
				if (loc < 0)
					continue;
				if (is_sampler(type))
				{
					SamplerBind b;
					b.unit = unit++;
					if (!sampler_source(p, name, type, b))
					{
						missing_uniforms.insert(name + " (sampler, in " + p.def->name + ")");
						b.src = Src::Blank;
					}
					glUniform1i(loc, b.unit);
					p.samplers.push_back(b);
					continue;
				}
				if (is_image(type))
				{
					ImageBind b;
					b.unit = image_unit++;
					b.name = name;
					for (size_t k = 0; k < images_.size(); ++k)
						if (images_[k].def->name == name)
							b.image = int(k);
					if (b.image < 0 && starts_with(name, "colorimg"))
						b.colorimg = atoi(name.c_str() + 8);
					if (b.image < 0 && b.colorimg < 0)
						missing_uniforms.insert(name + " (image, in " + p.def->name + ")");
					glUniform1i(loc, b.unit);
					p.images.push_back(b);
					barriers_ = true;
					continue;
				}
				UniformBind u;
				u.loc = loc;
				u.type = type;
				for (size_t k = 0; k < pack_->uniforms.size(); ++k)
					if (!pack_->uniforms[k].variable && pack_->uniforms[k].name == name)
						u.custom = int(k);
				if (u.custom < 0)
				{
					const auto it = builtin_index_.find(name);
					if (it == builtin_index_.end())
					{
						missing_uniforms.insert(name);
						continue;
					}
					u.builtin = it->second;
					u.per_draw = builtins_[size_t(u.builtin)].per_draw;
				}
				p.uniforms.push_back(u);
			}
		}
		glUseProgram(0);
		barriers_ = barriers_ || !ssbos_.empty() || !images_.empty();
	}
	static bool is_sampler(GLenum t)
	{
		switch (t)
		{
		case GL_SAMPLER_1D: case GL_SAMPLER_2D: case GL_SAMPLER_3D: case GL_SAMPLER_2D_SHADOW: case GL_SAMPLER_2D_RECT: case GL_SAMPLER_CUBE:
		case GL_INT_SAMPLER_1D: case GL_INT_SAMPLER_2D: case GL_INT_SAMPLER_3D: case GL_UNSIGNED_INT_SAMPLER_1D: case GL_UNSIGNED_INT_SAMPLER_2D: case GL_UNSIGNED_INT_SAMPLER_3D:
		case GL_SAMPLER_2D_ARRAY:
			return true;
		default:
			return false;
		}
	}
	static bool is_image(GLenum t)
	{
		switch (t)
		{
		case GL_IMAGE_1D: case GL_IMAGE_2D: case GL_IMAGE_3D: case GL_INT_IMAGE_1D: case GL_INT_IMAGE_2D: case GL_INT_IMAGE_3D: case GL_UNSIGNED_INT_IMAGE_1D:
		case GL_UNSIGNED_INT_IMAGE_2D: case GL_UNSIGNED_INT_IMAGE_3D:
			return true;
		default:
			return false;
		}
	}

	// ---------------------------------------------------------------- uniforms
	static Value vec(double a, double b) { Value v; v.n = 2; v.v[0] = a; v.v[1] = b; return v; }
	static Value vec(double a, double b, double c) { Value v; v.n = 3; v.v[0] = a; v.v[1] = b; v.v[2] = c; return v; }
	static Value vec(double a, double b, double c, double d) { Value v; v.n = 4; v.v[0] = a; v.v[1] = b; v.v[2] = c; v.v[3] = d; return v; }
	static Value mat(const Mat4 &m) { Value v; v.n = 16; for (int i = 0; i < 16; ++i) v.v[i] = m.m[i]; return v; }
	static Value ival(int x) { return Value::num(double(x)); }

	void make_builtins()
	{
		builtins_.clear();
		builtin_index_.clear();
		const auto add = [&](const char *n, std::function<Value()> f, bool per_draw = false) {
			builtin_index_[n] = int(builtins_.size());
			builtins_.push_back({ n, std::move(f), per_draw });
		};
		add("gbufferModelView", [this] { return mat(view_); });
		add("gbufferModelViewInverse", [this] { return mat(view_inv_); });
		add("gbufferProjection", [this] { return mat(proj_); });
		add("gbufferProjectionInverse", [this] { return mat(proj_inv_); });
		add("gbufferPreviousModelView", [this] { return mat(prev_view_); });
		add("gbufferPreviousProjection", [this] { return mat(prev_proj_); });
		add("shadowModelView", [this] { return mat(shadow_mv_); });
		add("shadowModelViewInverse", [this] { return mat(shadow_mv_inv_); });
		add("shadowProjection", [this] { return mat(shadow_proj_); });
		add("shadowProjectionInverse", [this] { return mat(shadow_proj_inv_); });
		add("modelViewMatrix", [this] { return mat(draw_mv_); }, true);
		add("modelViewMatrixInverse", [this] { return mat(draw_mv_inverse()); }, true);
		add("projectionMatrix", [this] { return mat(draw_proj_); }, true);
		add("projectionMatrixInverse", [this] { return mat(draw_proj_inverse()); }, true);
		add("textureMatrix", [] { return mat(Mat4()); });
		add("normalMatrix", [this] { return mat(draw_normal()); }, true);
		add("chunkOffset", [] { return vec(0, 0, 0); });
		add("cameraPosition", [this] { return vec(camera_[0], camera_[1], camera_[2]); });
		add("previousCameraPosition", [this] { return vec(prev_camera_[0], prev_camera_[1], prev_camera_[2]); });
		add("cameraPositionFract", [this] { return vec(frac(camera_[0]), frac(camera_[1]), frac(camera_[2])); });
		add("cameraPositionInt", [this] { return vec(std::floor(camera_[0]), std::floor(camera_[1]), std::floor(camera_[2])); });
		add("previousCameraPositionFract", [this] { return vec(frac(prev_camera_[0]), frac(prev_camera_[1]), frac(prev_camera_[2])); });
		add("previousCameraPositionInt", [this] { return vec(std::floor(prev_camera_[0]), std::floor(prev_camera_[1]), std::floor(prev_camera_[2])); });
		add("eyePosition", [this] { return vec(camera_[0], camera_[1], camera_[2]); });
		add("relativeEyePosition", [] { return vec(0, 0, 0); });
		add("playerLookVector", [this] { return vec(in_->view_dir[0], in_->view_dir[1], in_->view_dir[2]); });
		add("playerBodyVector", [this] { return vec(in_->view_dir[0], 0, in_->view_dir[2]); });
		add("eyeAltitude", [this] { return Value::num(camera_[1]); });
		add("sunPosition", [this] { return vec(sun_view_[0], sun_view_[1], sun_view_[2]); });
		add("moonPosition", [this] { return vec(moon_view_[0], moon_view_[1], moon_view_[2]); });
		add("shadowLightPosition", [this] { return vec(light_view_[0], light_view_[1], light_view_[2]); });
		add("upPosition", [this] { return vec(up_view_[0], up_view_[1], up_view_[2]); });
		add("sunAngle", [this] { return Value::num(sun_angle_); });
		add("shadowAngle", [this] { return Value::num(shadow_angle_); });
		add("sunPathRotation", [this] { return Value::num(pack_->shadow.sun_path_rotation); });
		add("worldTime", [this] { return ival(int(world_time_)); });
		add("worldDay", [this] { return ival(in_->world_day); });
		add("moonPhase", [this] { return ival(in_->moon_phase); });
		add("frameTime", [this] { return Value::num(frame_time_); });
		add("frameTimeCounter", [this] { return Value::num(frame_counter_time_); });
		add("frameCounter", [this] { return ival(frame_counter % 720720); });
		add("viewWidth", [this] { return Value::num(w_); });
		add("viewHeight", [this] { return Value::num(h_); });
		add("aspectRatio", [this] { return Value::num(double(w_) / h_); });
		add("near", [this] { return Value::num(in_->near_plane); });
		add("far", [this] { return Value::num(in_->far_plane); });
		add("rainStrength", [this] { return Value::num(in_->rain); });
		add("thunderStrength", [this] { return Value::num(in_->thunder); });
		add("wetness", [this] { return Value::num(wetness_); });
		add("skyColor", [this] { return vec(in_->sky_color[0], in_->sky_color[1], in_->sky_color[2]); });
		add("fogColor", [this] { return vec(in_->fog_color[0], in_->fog_color[1], in_->fog_color[2]); });
		add("fogStart", [this] { return Value::num(in_->far_plane * 0.75); });
		add("fogEnd", [this] { return Value::num(in_->far_plane); });
		add("fogDensity", [] { return Value::num(0.0); });
		add("fogMode", [] { return ival(0x2601); }); // GL_LINEAR
		add("fogShape", [] { return ival(1); });
		add("eyeBrightness", [this] { return vec(in_->eye_block_light * 16, in_->eye_sky_light * 16); });
		add("eyeBrightnessSmooth", [this] { return vec(std::round(eye_smooth_[0]), std::round(eye_smooth_[1])); });
		add("eyeBrightnessFloat", [this] { return vec(eye_smooth_[0] / 240.0, eye_smooth_[1] / 240.0); });
		add("centerDepthSmooth", [this] { return Value::num(center_depth_smooth_); });
		add("isEyeInWater", [] { return ival(0); });
		add("hideGUI", [] { return ival(1); });
		add("nightVision", [] { return Value::num(0); });
		add("blindness", [] { return Value::num(0); });
		add("darknessFactor", [] { return Value::num(0); });
		add("darknessLightFactor", [] { return Value::num(0); });
		add("screenBrightness", [] { return Value::num(0.5); });
		add("playerMood", [] { return Value::num(0); });
		add("constantMood", [] { return Value::num(0); });
		add("heldItemId", [] { return ival(-1); });
		add("heldItemId2", [] { return ival(-1); });
		add("heldBlockLightValue", [] { return ival(0); });
		add("heldBlockLightValue2", [] { return ival(0); });
		add("currentRenderedItemId", [] { return ival(-1); });
		add("entityColor", [] { return vec(0, 0, 0, 0); }, true);
		add("entityId", [this] { return ival(entity_id_); }, true);
		add("blockEntityId", [this] { return ival(block_entity_id_); }, true);
		add("renderStage", [this] { return ival(render_stage_); }, true);
		add("blendFunc", [this] { return vec(blend_func_[0], blend_func_[1], blend_func_[2], blend_func_[3]); }, true);
		add("textureFilteringMode", [] { return ival(0); });
		add("alphaTestRef", [this] { return Value::num(alpha_ref_); }, true);
		add("atlasSize", [this] { return vec(tex_.atlas_size[0], tex_.atlas_size[1]); });
		add("terrainTextureSize", [this] { return vec(tex_.atlas_size[0], tex_.atlas_size[1]); });
		add("terrainIconSize", [] { return ival(16); });
		add("spriteBounds", [] { return vec(0, 0, 1, 1); }, true);
		add("biome", [] { return ival(1); });
		add("biome_category", [] { return ival(0); });
		add("biome_precipitation", [] { return ival(1); });
		add("temperature", [] { return Value::num(0.8); });
		add("rainfall", [] { return Value::num(0.4); });
		add("bossBattle", [] { return ival(0); });
		add("lightningBoltPosition", [] { return vec(0, 0, 0, 0); });
		add("cloudHeight", [] { return Value::num(192); });
		add("cloudTime", [this] { return Value::num(frame_counter_time_ * 20.0); });
		add("currentPlayerHealth", [] { return Value::num(1); });
		add("maxPlayerHealth", [] { return Value::num(20); });
		add("currentPlayerHunger", [] { return Value::num(1); });
		add("maxPlayerHunger", [] { return Value::num(20); });
		add("currentPlayerAir", [] { return Value::num(1); });
		add("maxPlayerAir", [] { return Value::num(300); });
		add("currentPlayerArmor", [] { return Value::num(0); });
		add("maxPlayerArmor", [] { return Value::num(20); });
		add("is_sneaking", [] { return Value::boolean(false); });
		add("is_sprinting", [] { return Value::boolean(false); });
		add("is_hurt", [] { return Value::boolean(false); });
		add("is_invisible", [] { return Value::boolean(false); });
		add("is_burning", [] { return Value::boolean(false); });
		add("is_on_ground", [] { return Value::boolean(true); });
		add("firstPersonCamera", [] { return Value::boolean(true); });
		add("isRightHanded", [] { return Value::boolean(true); });
		add("dimension", [] { return ival(0); });
		add("hasSkylight", [] { return Value::boolean(true); });
		add("hasCeiling", [] { return Value::boolean(false); });
		add("ambientLight", [] { return Value::num(0); });
		add("logicalHeightLimit", [] { return ival(384); });
		add("bedrockLevel", [] { return ival(-64); });
		add("heightLimit", [] { return ival(384); });
		add("dhRenderDistance", [this] { return Value::num(in_->far_plane); });
		add("dhNearPlane", [this] { return Value::num(in_->near_plane); });
		add("dhFarPlane", [this] { return Value::num(in_->far_plane); });
		add("vxRenderDistance", [] { return ival(0); });
		add("renderDistance", [this] { return Value::num(in_->far_plane); });
		// the biome constants custom uniforms compare `biome` and `biome_category` with (the scene is
		// one plains-like biome: every railway stands on land with weather)
		{
			static const char *biomes[] = { "OCEAN", "PLAINS", "DESERT", "WINDSWEPT_HILLS", "FOREST", "TAIGA", "SWAMP", "MANGROVE_SWAMP", "RIVER", "NETHER_WASTES", "THE_END",
				"FROZEN_RIVER", "FROZEN_OCEAN", "SNOWY_PLAINS", "MUSHROOM_FIELDS", "BEACH", "JUNGLE", "SPARSE_JUNGLE", "BAMBOO_JUNGLE", "DEEP_OCEAN", "STONY_SHORE", "SNOWY_BEACH",
				"BIRCH_FOREST", "DARK_FOREST", "SNOWY_TAIGA", "OLD_GROWTH_PINE_TAIGA", "WINDSWEPT_FOREST", "SAVANNA", "SAVANNA_PLATEAU", "BADLANDS", "WOODED_BADLANDS",
				"ERODED_BADLANDS", "SMALL_END_ISLANDS", "END_MIDLANDS", "END_HIGHLANDS", "END_BARRENS", "WARM_OCEAN", "LUKEWARM_OCEAN", "COLD_OCEAN", "DEEP_LUKEWARM_OCEAN",
				"DEEP_COLD_OCEAN", "DEEP_FROZEN_OCEAN", "THE_VOID", "SUNFLOWER_PLAINS", "WINDSWEPT_GRAVELLY_HILLS", "FLOWER_FOREST", "ICE_SPIKES", "OLD_GROWTH_BIRCH_FOREST",
				"OLD_GROWTH_SPRUCE_TAIGA", "WINDSWEPT_SAVANNA", "SOUL_SAND_VALLEY", "CRIMSON_FOREST", "WARPED_FOREST", "BASALT_DELTAS", "DRIPSTONE_CAVES", "LUSH_CAVES",
				"DEEP_DARK", "MEADOW", "GROVE", "SNOWY_SLOPES", "FROZEN_PEAKS", "JAGGED_PEAKS", "STONY_PEAKS", "CHERRY_GROVE", "PALE_GARDEN" };
			for (int i = 0; i < int(sizeof biomes / sizeof biomes[0]); ++i)
				add((std::string("BIOME_") + biomes[i]).c_str(), [i] { return ival(i); });
			static const char *old_biomes[] = { "EXTREME_HILLS", "SWAMPLAND", "HELL", "SKY", "ICE_FLATS", "ICE_MOUNTAINS", "MUSHROOM_ISLAND", "MUSHROOM_ISLAND_SHORE", "BEACHES",
				"DESERT_HILLS", "FOREST_HILLS", "TAIGA_HILLS", "SMALLER_EXTREME_HILLS", "JUNGLE_HILLS", "JUNGLE_EDGE", "STONE_BEACH", "COLD_BEACH", "BIRCH_FOREST_HILLS",
				"ROOFED_FOREST", "TAIGA_COLD", "TAIGA_COLD_HILLS", "REDWOOD_TAIGA", "REDWOOD_TAIGA_HILLS", "EXTREME_HILLS_WITH_TREES", "SAVANNA_ROCK", "MESA", "MESA_ROCK",
				"MESA_CLEAR_ROCK", "VOID", "SWAMP_HILLS", "MOUNTAINS", "SNOWY_TUNDRA", "SNOWY_MOUNTAINS", "MUSHROOM_FIELD_SHORE", "WOODED_HILLS", "GIANT_TREE_TAIGA",
				"WOODED_MOUNTAINS", "SHATTERED_SAVANNA", "MODIFIED_JUNGLE", "BAMBOO_JUNGLE_HILLS", "TALL_BIRCH_FOREST", "DARK_FOREST_HILLS", "GRAVELLY_MOUNTAINS", "NETHER" };
			for (int i = 0; i < int(sizeof old_biomes / sizeof old_biomes[0]); ++i)
				add((std::string("BIOME_") + old_biomes[i]).c_str(), [i] { return ival(200 + i); });
			static const char *cats[] = { "NONE", "TAIGA", "EXTREME_HILLS", "JUNGLE", "MESA", "PLAINS", "SAVANNA", "ICY", "THE_END", "BEACH", "FOREST", "OCEAN", "DESERT",
				"RIVER", "SWAMP", "MUSHROOM", "NETHER", "MOUNTAIN", "UNDERGROUND" };
			for (int i = 0; i < int(sizeof cats / sizeof cats[0]); ++i)
				add((std::string("CAT_") + cats[i]).c_str(), [i] { return ival(i); });
			add("PPT_NONE", [] { return ival(0); });
			add("PPT_RAIN", [] { return ival(1); });
			add("PPT_SNOW", [] { return ival(2); });
			builtins_[size_t(builtin_index_["biome_category"])].get = [] { return ival(5); }; // CAT_PLAINS
		}
		link_bindings();
		custom_values_.assign(pack_->uniforms.size(), Value());
		// the custom uniforms by name, and the lookup their expressions use (set once: it refers to
		// this runtime only, never to anything of one frame)
		custom_by_name_.clear();
		for (size_t k = 0; k < pack_->uniforms.size(); ++k)
			custom_by_name_[pack_->uniforms[k].name].push_back(k);
		evaluating_ = pack_->uniforms.size();
		eval_.lookup = [this](const std::string &n, Value &out) { return lookup(n, out); };
	}
	static double frac(double x) { return x - std::floor(x); }
	// the draw's matrices, and what is derived from them made again only when asked for
	void set_draw(const Mat4 &mv, const Mat4 &proj)
	{
		draw_mv_ = mv;
		draw_proj_ = proj;
		draw_mv_inv_ok_ = draw_proj_inv_ok_ = draw_normal_ok_ = false;
	}
	void set_draw_mv(const Mat4 &mv)
	{
		draw_mv_ = mv;
		draw_mv_inv_ok_ = draw_normal_ok_ = false;
	}
	const Mat4 &draw_mv_inverse()
	{
		if (!draw_mv_inv_ok_)
			draw_mv_inv_ = inverse(draw_mv_);
		draw_mv_inv_ok_ = true;
		return draw_mv_inv_;
	}
	const Mat4 &draw_proj_inverse()
	{
		if (!draw_proj_inv_ok_)
			draw_proj_inv_ = inverse(draw_proj_);
		draw_proj_inv_ok_ = true;
		return draw_proj_inv_;
	}
	const Mat4 &draw_normal()
	{
		if (!draw_normal_ok_)
		{
			// the inverse transpose of the upper 3x3
			const Mat4 &inv = draw_mv_inverse();
			draw_normal_ = Mat4();
			for (int c = 0; c < 3; ++c)
				for (int rr = 0; rr < 3; ++rr)
					draw_normal_.at(c, rr) = inv.at(rr, c);
		}
		draw_normal_ok_ = true;
		return draw_normal_;
	}
	void upload(const UniformBind &u, const Value &v)
	{
		const auto i = [&](int k) { return GLint(std::lround(v.v[std::min(k, v.n - 1)])); };
		const auto f = [&](int k) { return GLfloat(v.v[std::min(k, v.n - 1)]); };
		switch (u.type)
		{
		case GL_FLOAT: glUniform1f(u.loc, f(0)); break;
		case GL_FLOAT_VEC2: glUniform2f(u.loc, f(0), f(1)); break;
		case GL_FLOAT_VEC3: glUniform3f(u.loc, f(0), f(1), f(2)); break;
		case GL_FLOAT_VEC4: glUniform4f(u.loc, f(0), f(1), f(2), f(3)); break;
		case GL_INT: case GL_BOOL: glUniform1i(u.loc, i(0)); break;
		case GL_UNSIGNED_INT: glUniform1ui(u.loc, GLuint(std::max(0, i(0)))); break;
		case GL_INT_VEC2: case GL_BOOL_VEC2: glUniform2i(u.loc, i(0), i(1)); break;
		case GL_INT_VEC3: case GL_BOOL_VEC3: glUniform3i(u.loc, i(0), i(1), i(2)); break;
		case GL_INT_VEC4: case GL_BOOL_VEC4: glUniform4i(u.loc, i(0), i(1), i(2), i(3)); break;
		case GL_FLOAT_MAT4:
		{
			GLfloat m[16];
			for (int k = 0; k < 16; ++k)
				m[k] = GLfloat(v.n == 16 ? v.v[k] : (k % 5 == 0 ? 1 : 0));
			glUniformMatrix4fv(u.loc, 1, GL_FALSE, m);
			break;
		}
		case GL_FLOAT_MAT3:
		{
			GLfloat m[9];
			for (int c = 0; c < 3; ++c)
				for (int r = 0; r < 3; ++r)
					m[c * 3 + r] = GLfloat(v.n == 16 ? v.v[c * 4 + r] : (c == r ? 1 : 0));
			glUniformMatrix3fv(u.loc, 1, GL_FALSE, m);
			break;
		}
		default: break;
		}
	}
	// what a custom uniform's expression names: a custom uniform computed before it this frame (the
	// latest of that name), the backend's own uniforms, the pack's options
	bool lookup(const std::string &n, Value &out)
	{
		const auto d = custom_by_name_.find(n);
		if (d != custom_by_name_.end())
		{
			const std::vector<size_t> &ks = d->second;
			const auto after = std::lower_bound(ks.begin(), ks.end(), evaluating_);
			if (after != ks.begin())
			{
				out = custom_values_[*(after - 1)];
				return true;
			}
		}
		const auto it = builtin_index_.find(n);
		if (it != builtin_index_.end())
		{
			out = builtins_[size_t(it->second)].get();
			return true;
		}
		const auto o = pack_->values.find(n);
		if (o != pack_->values.end())
		{
			// an option of the pack, as its #define has it
			out = o->second == "true" || o->second == "false" ? Value::boolean(o->second == "true") : Value::num(atof(o->second.c_str()));
			return true;
		}
		return false;
	}
	void compute_custom_uniforms()
	{
		eval_.dt = frame_time_;
		eval_.time = frame_counter_time_;
		for (size_t k = 0; k < pack_->uniforms.size(); ++k)
		{
			const CustomUniformDef &u = pack_->uniforms[k];
			evaluating_ = k;
			eval_.error.clear();
			custom_values_[k] = eval_expr(*u.expr, eval_);
			if (!eval_.error.empty())
				missing_uniforms.insert("in custom uniform " + u.name + ": " + eval_.error);
		}
		evaluating_ = pack_->uniforms.size();
	}
	void set_uniforms(const Program &p, bool per_draw_only)
	{
		for (const UniformBind &u : p.uniforms)
		{
			if (per_draw_only && !u.per_draw)
				continue;
			if (u.custom >= 0)
				upload(u, custom_values_[size_t(u.custom)]);
			else if (u.builtin >= 0)
				upload(u, builtins_[size_t(u.builtin)].get());
		}
	}

	// ---------------------------------------------------------------- the frame's state
	void update_frame_state(const FrameInputs &in)
	{
		if (last_seconds_ < 0)
			last_seconds_ = in.seconds;
		frame_time_ = float(std::max(0.0, in.seconds - last_seconds_));
		last_seconds_ = in.seconds;
		frame_counter_time_ = std::fmod(in.seconds, 3600.0);
		for (int i = 0; i < 3; ++i)
			camera_[i] = in.camera[i];
		view_ = look_along(in.view_dir, in.up);
		proj_ = perspective(in.fov_y, float(w_) / float(h_), in.near_plane, in.far_plane);
		if (in.camera_epoch != epoch_)
		{
			// a new camera epoch: the previous frame belongs to another place; history is dropped
			if (epoch_ != ~0u)
				notes.push_back("camera epoch " + std::to_string(in.camera_epoch) + ": history buffers cleared");
			epoch_ = in.camera_epoch;
			prev_view_ = view_;
			prev_proj_ = proj_;
			for (int i = 0; i < 3; ++i)
				prev_camera_[i] = camera_[i];
			// what carries over from frame to frame: the buffers kept between frames (both versions),
			// the shadow's too, the images (unless a setup program, which runs once, may have filled
			// them), smooth() and the smoothed centre depth. (Storage buffers are kept: they hold what
			// setup made, and counters the pack keeps.)
			for (ColorBuffer &c : color_)
				if (c.tex[0] && c.def != nullptr && !c.def->clear)
					clear_initial(c, nullptr);
			const float ones[4] = { 1, 1, 1, 1 };
			for (ColorBuffer &c : shadow_color_)
				if (c.tex[0] && c.def != nullptr && !c.def->clear)
					clear_initial(c, ones);
			if (!has_setup_)
				for (Image &im : images_)
					if (im.tex && !im.def->clear)
						clear_tex(im.tex, im.def->format, im.def->type, integer_format(im.def->format), nullptr);
			for (const CustomUniformDef &u : pack_->uniforms)
				if (u.expr)
					reset_smooth(*u.expr);
			for (GLsync &f : depth_fence_)
			{
				if (f != nullptr)
					glDeleteSync(f);
				f = nullptr;
			}
			center_reset_ = true;
			wetness_ = in.rain;
			eye_smooth_[0] = float(in.eye_block_light * 16);
			eye_smooth_[1] = float(in.eye_sky_light * 16);
		}
		view_inv_ = inverse(view_);
		proj_inv_ = inverse(proj_);
		// the sun: its direction in view space (length 100), the angles the format derives from it
		const double s[3] = { in.sun_dir[0], in.sun_dir[1], in.sun_dir[2] };
		const double sl = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
		double sd[4] = { s[0] / sl, s[1] / sl, s[2] / sl, 0 }, out[4];
		transform(view_, sd, out);
		for (int i = 0; i < 3; ++i)
		{
			sun_view_[i] = out[i] * 100;
			moon_view_[i] = -out[i] * 100;
		}
		const double upv[4] = { 0, 1, 0, 0 };
		transform(view_, upv, out);
		for (int i = 0; i < 3; ++i)
			up_view_[i] = out[i] * 100;
		// sunAngle: 0 at sunrise, 0.25 at noon, 0.5 at sunset (the sun's place on its path east to west)
		double a = std::atan2(sd[1], sd[0]) / (2 * 3.14159265358979);
		if (a < 0)
			a += 1;
		sun_angle_ = float(a);
		shadow_angle_ = sun_angle_ < 0.5f ? sun_angle_ : sun_angle_ - 0.5f;
		// worldTime from it, by Minecraft's own celestial angle (the inverse of its curve)
		{
			double c = sun_angle_ - 0.25;
			if (c < 0)
				c += 1;
			double lo = 0, hi = 1;
			for (int k = 0; k < 40; ++k)
			{
				const double d = 0.5 * (lo + hi), e = 0.5 - std::cos(d * 3.14159265358979) / 2, cel = (2 * d + e) / 3;
				(cel < c ? lo : hi) = d;
			}
			const double d = 0.5 * (lo + hi);
			world_time_ = float(std::fmod((d + 0.25) * 24000.0, 24000.0));
		}
		const bool day = sun_angle_ < 0.5f;
		for (int i = 0; i < 3; ++i)
			light_view_[i] = day ? sun_view_[i] : moon_view_[i];
		// wetness and eye brightness follow slowly (their half lives are the pack's)
		const auto follow = [&](float &v, float target, float half) {
			if (half > 0 && frame_time_ > 0)
				v = target + (v - target) * std::pow(0.5f, frame_time_ / half);
		};
		if (in.wetness >= 0)
			wetness_ = in.wetness;
		else
			follow(wetness_, in.rain, in.rain > wetness_ ? pack_->wetness_half_life : pack_->dryness_half_life);
		follow(eye_smooth_[0], float(in.eye_block_light * 16), pack_->eye_brightness_half_life);
		follow(eye_smooth_[1], float(in.eye_sky_light * 16), pack_->eye_brightness_half_life);
		if (!center_reset_)
			follow(center_depth_smooth_, center_depth_, pack_->center_depth_half_life);
		// the shadow camera: looking from the light at the eye, its middle snapped to the interval
		// grid so that the map does not shimmer as the eye moves
		{
			const double l[3] = { day ? sd[0] : -sd[0], day ? sd[1] : -sd[1], day ? sd[2] : -sd[2] };
			const double back[3] = { -l[0], -l[1], -l[2] };
			const double z[3] = { 0, 0, 1 }, y[3] = { 0, 1, 0 };
			Mat4 rot = look_along(back, std::fabs(l[2]) > 0.95 ? y : z);
			const float iv = std::max(0.0f, pack_->shadow.interval);
			const float d = pack_->shadow.distance;
			double c[3] = { 0, 0, 0 };
			if (in.shadow_focus_set)
			{
				// the map's middle on the point looked at, on the interval grid: (positions are the eye's
				// offsets) eye - middle
				for (int i = 0; i < 3; ++i)
				{
					const double f = in.shadow_focus[i];
					const double mid = iv > 0 ? std::floor(f / iv) * iv + iv * 0.5 : f;
					c[i] = camera_[i] - mid;
				}
			}
			else if (iv > 0)
			{
				// (the eye's offset within one interval: the map's middle stays on the grid)
				for (int i = 0; i < 3; ++i)
					c[i] = std::fmod(camera_[i], double(iv)) - iv * 0.5;
			}
			// deep enough to hold what stands within the map's width, the light low or high (Minecraft's
			// 256 m held only the blocks round a player)
			const float pull = in.shadow_focus_set ? std::max(100.0f, d * 1.1f + 300.0f) : 100.0f;
			const float depth = in.shadow_focus_set ? std::max(256.0f, pull * 2.0f) : 256.0f;
			shadow_mv_ = translation(0, 0, -pull) * rot * translation(float(c[0]), float(c[1]), float(c[2]));
			shadow_proj_ = ortho(-d, d, -d, d, 0.05f, depth);
			shadow_mv_inv_ = inverse(shadow_mv_);
			shadow_proj_inv_ = inverse(shadow_proj_);
		}
		compute_custom_uniforms();
	}
	// The depth at the middle of the picture (centerDepthSmooth follows it), read back a frame or two
	// late: waiting for it kept the CPU until the card had drawn the frame's geometry
	void read_center_depth()
	{
		if (!depth_pbo_[0])
		{
			glGenBuffers(kDepthReads, depth_pbo_);
			for (GLuint b : depth_pbo_)
			{
				glBindBuffer(GL_PIXEL_PACK_BUFFER, b);
				glBufferData(GL_PIXEL_PACK_BUFFER, 4, nullptr, GL_STREAM_READ);
			}
		}
		// the newest the card has written; it and those older are done with then
		for (int age = 0; age < kDepthReads; ++age)
		{
			const int i = (depth_next_ + kDepthReads - 1 - age) % kDepthReads;
			if (depth_fence_[i] == nullptr || glClientWaitSync(depth_fence_[i], 0, 0) == GL_TIMEOUT_EXPIRED)
				continue;
			float d = 1;
			glBindBuffer(GL_PIXEL_PACK_BUFFER, depth_pbo_[i]);
			glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, 4, &d);
			center_depth_ = d;
			if (center_reset_)
				center_depth_smooth_ = d; // (the first of a new camera epoch: not eased from the old place)
			center_reset_ = false;
			for (int older = age; older < kDepthReads; ++older)
			{
				const int j = (depth_next_ + kDepthReads - 1 - older) % kDepthReads;
				if (depth_fence_[j] != nullptr)
					glDeleteSync(depth_fence_[j]);
				depth_fence_[j] = nullptr;
			}
			break;
		}
		glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_);
		glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth_[0], 0);
		glBindBuffer(GL_PIXEL_PACK_BUFFER, depth_pbo_[depth_next_]);
		glReadPixels(w_ / 2, h_ / 2, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
		glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
		glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
		if (depth_fence_[depth_next_] != nullptr)
			glDeleteSync(depth_fence_[depth_next_]);
		depth_fence_[depth_next_] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
		depth_next_ = (depth_next_ + 1) % kDepthReads;
	}

	// ---------------------------------------------------------------- passes
	void time_begin(const std::string &name)
	{
		if (!measure || next_query_ + 2 > queries_.size())
			return;
		query_names_[next_query_ / 2] = name;
		glQueryCounter(queries_[next_query_], GL_TIMESTAMP);
	}
	void time_end()
	{
		if (!measure || next_query_ + 2 > queries_.size())
			return;
		glQueryCounter(queries_[next_query_ + 1], GL_TIMESTAMP);
		next_query_ += 2;
	}
	void collect_times()
	{
		for (size_t q = 0; q + 1 < next_query_; q += 2)
		{
			GLuint64 a = 0, b = 0;
			glGetQueryObjectui64v(queries_[q], GL_QUERY_RESULT, &a);
			glGetQueryObjectui64v(queries_[q + 1], GL_QUERY_RESULT, &b);
			times.push_back({ query_names_[q / 2], double(b - a) / 1e6 });
		}
	}
	void bind_ssbos()
	{
		for (const Ssbo &s : ssbos_)
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, GLuint(s.def->index), s.buf);
	}
	// After a pass whose shaders may have written images or storage buffers: what the next reads,
	// samples, or draws into sees those writes. (Compute passes have their own, of every kind.)
	void barrier()
	{
		if (barriers_ && glMemoryBarrier != nullptr)
			glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT | GL_FRAMEBUFFER_BARRIER_BIT);
	}
	// a buffer's current texture with its mips made again if level 0 changed since (bound on the
	// active unit already)
	static void fresh_mips(ColorBuffer &c)
	{
		if (c.levels > 1 && c.stale[c.cur])
		{
			glGenerateMipmap(GL_TEXTURE_2D);
			c.stale[c.cur] = false;
		}
	}
	GLuint source_texture(const SamplerBind &b, bool shadow_stage) const
	{
		switch (b.src)
		{
		case Src::Color: return color_[b.index].tex[0] ? color_[b.index].tex[color_[b.index].cur] : blank_;
		case Src::Depth: return depth_[b.index];
		case Src::ShadowDepth: return shadow_depth_[b.index] ? shadow_depth_[b.index] : blank_;
		case Src::ShadowColor: return shadow_color_[b.index].tex[0] ? shadow_color_[b.index].tex[shadow_color_[b.index].cur] : blank_;
		case Src::Noise: return noise_;
		case Src::Custom: return custom_[size_t(b.index)].tex ? custom_[size_t(b.index)].tex : blank_;
		case Src::ImageSampler: return images_[size_t(b.index)].tex;
		case Src::Atlas: return tex_.atlas ? tex_.atlas : blank_;
		case Src::Normals: return tex_.normals ? tex_.normals : blank_;
		case Src::Specular: return tex_.specular ? tex_.specular : blank_;
		case Src::Lightmap: return tex_.lightmap ? tex_.lightmap : blank_;
		default: (void)shadow_stage; return blank_;
		}
	}
	void bind_textures(const Program &p)
	{
		for (const SamplerBind &b : p.samplers)
		{
			GLuint t = source_texture(b, p.def->phase == Phase::Shadow);
			GLenum target = b.target;
			if (b.src == Src::Custom)
				target = custom_[size_t(b.index)].tex ? custom_[size_t(b.index)].target : GL_TEXTURE_2D;
			if (b.src == Src::ImageSampler)
				target = images_[size_t(b.index)].target;
			if (t == blank_)
				target = GL_TEXTURE_2D;
			glActiveTexture(GL_TEXTURE0 + GLenum(b.unit));
			glBindTexture(target, t);
			// (mipmapped buffers are sampled with their mips: made here when what they hold changed)
			if (b.src == Src::Color && t != blank_ && target == GL_TEXTURE_2D)
				fresh_mips(color_[b.index]);
			else if (b.src == Src::ShadowColor && t != blank_ && target == GL_TEXTURE_2D)
				fresh_mips(shadow_color_[b.index]);
			GLuint smp = samplers_[LinearClamp];
			if (b.compare)
				smp = samplers_[Compare];
			else if (b.src == Src::Depth || b.src == Src::ShadowDepth)
				smp = samplers_[pack_->shadow.nearest[b.index & 1] || b.src == Src::Depth ? NearestClamp : LinearClamp];
			else if (b.src == Src::Color && color_[b.index].levels > 1)
				smp = samplers_[MipClamp];
			else if (b.src == Src::ShadowColor && shadow_color_[b.index].levels > 1)
				smp = samplers_[MipClamp];
			else if (b.src == Src::Color && integer_format(color_[b.index].fmt))
				smp = samplers_[NearestClamp];
			else if (b.src == Src::Noise || b.src == Src::Custom)
				smp = samplers_[LinearRepeat];
			else if (b.src == Src::Atlas || b.src == Src::Normals || b.src == Src::Specular)
				smp = samplers_[NearestRepeat];
			else if (b.src == Src::ImageSampler && integer_format(images_[size_t(b.index)].def->format))
				smp = samplers_[NearestClamp];
			glBindSampler(GLuint(b.unit), smp);
		}
		for (const ImageBind &b : p.images)
		{
			if (b.image >= 0)
			{
				const Image &im = images_[size_t(b.image)];
				glBindImageTexture(GLuint(b.unit), im.tex, 0, im.target == GL_TEXTURE_3D ? GL_TRUE : GL_FALSE, 0, GL_READ_WRITE, im.def->internal);
			}
			else if (b.colorimg >= 0 && b.colorimg < kColorTex && color_[b.colorimg].tex[0])
			{
				ColorBuffer &c = color_[b.colorimg];
				glBindImageTexture(GLuint(b.unit), c.tex[c.cur], 0, GL_FALSE, 0, GL_READ_WRITE, c.internal);
				c.stale[c.cur] = c.levels > 1; // (the pass may write it)
			}
		}
		glActiveTexture(GL_TEXTURE0);
	}
	// A batch's own textures in place of the atlas, its normals and its specular map (or back to the
	// atlas' for a batch that has none)
	void bind_scene_textures(const Program &p, const DrawBatch &b)
	{
		for (const SamplerBind &s : p.samplers)
		{
			if (s.src != Src::Atlas && s.src != Src::Normals && s.src != Src::Specular)
				continue;
			GLuint t = source_texture(s, false), smp = samplers_[NearestRepeat];
			if (b.albedo != 0)
			{
				t = s.src == Src::Atlas ? b.albedo : (s.src == Src::Normals ? b.normals : b.specular);
				smp = samplers_[b.repeat ? MipRepeat : MipClamp];
				if (t == 0)
					t = blank_;
			}
			glActiveTexture(GL_TEXTURE0 + GLenum(s.unit));
			glBindTexture(GL_TEXTURE_2D, t);
			glBindSampler(GLuint(s.unit), smp);
		}
		glActiveTexture(GL_TEXTURE0);
	}
	void clear_buffers()
	{
		const ShaderPack &p = *pack_;
		if (gl_step_on)
			gl_step = "clearing the buffers";
		for (int b = 0; b < kColorTex; ++b)
		{
			ColorBuffer &c = color_[b];
			if (!c.tex[0] || !p.buffers[b].clear)
				continue;
			float col[4] = { 0, 0, 0, 0 };
			if (p.buffers[b].clear_color_set)
				std::copy(p.buffers[b].clear_color, p.buffers[b].clear_color + 4, col);
			else if (b == 0)
			{
				// as Minecraft clears its frame: to the fog colour
				col[0] = in_->fog_color[0];
				col[1] = in_->fog_color[1];
				col[2] = in_->fog_color[2];
				col[3] = 1;
			}
			else if (b == 1)
				col[0] = col[1] = col[2] = col[3] = 1;
			clear_tex(c.tex[c.cur], c.fmt, c.type, integer_format(c.fmt), col);
			c.stale[c.cur] = c.levels > 1;
		}
		const float one = 1.0f;
		glClearTexImage(depth_[0], 0, GL_DEPTH_COMPONENT, GL_FLOAT, &one);
	}
	// the images the pack wants cleared every frame (image.<name> = ... clear=true), before the
	// frame's first pass
	void clear_images()
	{
		for (Image &im : images_)
			if (im.tex && im.def->clear)
				clear_tex(im.tex, im.def->format, im.def->type, integer_format(im.def->format), nullptr);
	}
	// the programs of a phase, compute before full-screen, in order
	void run_phase(Phase ph, std::string &err)
	{
		for (Program &p : programs_)
		{
			if (p.def->phase != ph)
				continue;
			if (p.def->compute)
				dispatch(p, err);
			else
				full_screen(p);
		}
	}
	void dispatch(Program &p, std::string &err)
	{
		const ProgramDef &d = *p.def;
		if (gl_step_on)
			gl_step = d.name + " (compute)";
		// the groups in doubles first: a share of the screen the pack gives may be anything
		double g[3] = { 1, 1, 1 };
		if (d.has_work_groups)
			for (int k = 0; k < 3; ++k)
				g[k] = double(d.work_groups[k]);
		else
		{
			const int w = d.phase == Phase::ShadowComp && shadow_on_ ? pack_->shadow.resolution : w_, h = d.phase == Phase::ShadowComp && shadow_on_ ? pack_->shadow.resolution : h_;
			g[0] = std::max(1.0, std::ceil(w * double(d.work_groups_render[0]) / d.local_size[0]));
			g[1] = std::max(1.0, std::ceil(h * double(d.work_groups_render[1]) / d.local_size[1]));
		}
		const double invocations = g[0] * g[1] * g[2] * d.local_size[0] * d.local_size[1] * d.local_size[2];
		if (!(invocations <= budget_.max_dispatch_invocations) || g[0] > 65535 || g[1] > 65535 || g[2] > 65535)
		{
			if (err.empty())
			{
				char b[160];
				snprintf(b, sizeof b, " (compute) would run %.0f invocations in one dispatch (%.0f x %.0f x %.0f groups), over the watchdog limit", invocations, g[0], g[1], g[2]);
				err = d.name + b;
			}
			return;
		}
		if (measure)
			time_begin(d.name + "(compute)");
		glUseProgram(p.prog);
		set_uniforms(p, false);
		bind_textures(p);
		glDispatchCompute(GLuint(g[0]), GLuint(g[1]), GLuint(g[2]));
		glMemoryBarrier(GL_ALL_BARRIER_BITS);
		time_end();
	}
	void apply_blend(const ProgramDef &d, size_t slot, int buffer, const Blend &def)
	{
		Blend b = def;
		if (d.blend.set)
			b = d.blend;
		const auto pb = d.buffer_blend.find(buffer);
		if (pb != d.buffer_blend.end())
			b = pb->second;
		if (!b.set || b.off)
			glDisablei(GL_BLEND, GLuint(slot));
		else
		{
			glEnablei(GL_BLEND, GLuint(slot));
			glBlendFuncSeparatei(GLuint(slot), b.src, b.dst, b.src_a, b.dst_a);
		}
	}
	void full_screen(Program &p)
	{
		const ProgramDef &d = *p.def;
		if (gl_step_on)
			gl_step = d.name;
		const bool shadowcomp = d.phase == Phase::ShadowComp;
		ColorBuffer *bufs = shadowcomp ? shadow_color_ : color_;
		const int nbuf = shadowcomp ? kShadowColor : kColorTex;
		if (measure)
			time_begin(d.name);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
		// (at most 8 targets: compile_all refuses a program that writes more)
		GLenum att[8];
		int written[8];
		size_t n_att = 0, n_written = 0;
		int vw = w_, vh = h_;
		const bool final_pass = d.phase == Phase::Final;
		if (final_pass)
		{
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output_, 0);
			att[n_att++] = GL_COLOR_ATTACHMENT0;
		}
		else
			for (size_t i = 0; i < d.draw_buffers.size() && i < 8; ++i)
			{
				const int b = d.draw_buffers[i];
				if (b < 0 || b >= nbuf || !bufs[b].tex[0])
				{
					att[n_att++] = GL_NONE;
					continue;
				}
				glFramebufferTexture2D(GL_FRAMEBUFFER, GLenum(GL_COLOR_ATTACHMENT0 + i), GL_TEXTURE_2D, bufs[b].tex[1 - bufs[b].cur], 0);
				att[n_att++] = GLenum(GL_COLOR_ATTACHMENT0 + i);
				written[n_written++] = b;
				if (i == 0)
				{
					vw = bufs[b].w;
					vh = bufs[b].h;
				}
			}
		for (size_t i = n_att; i < 8; ++i)
			glFramebufferTexture2D(GL_FRAMEBUFFER, GLenum(GL_COLOR_ATTACHMENT0 + i), GL_TEXTURE_2D, 0, 0);
		glDrawBuffers(GLsizei(n_att), att);
		// (as the format has it, what a pass does not draw in a buffer it writes is whatever the other
		// version held: no copy is made)
		const float sx = d.scale[0] > 0 ? d.scale[0] : 1.0f;
		glViewport(GLint(d.scale[1] * vw), GLint(d.scale[2] * vh), GLsizei(std::lround(vw * sx)), GLsizei(std::lround(vh * sx)));
		glDisable(GL_DEPTH_TEST);
		glDepthMask(GL_FALSE);
		glDisable(GL_ALPHA_TEST);
		for (size_t i = 0; i < n_att; ++i)
			apply_blend(d, i, final_pass ? 0 : d.draw_buffers[i], Blend());
		glUseProgram(p.prog);
		if (gl_step_on)
			gl_step = d.name + ": uniforms";
		set_uniforms(p, false);
		if (gl_step_on)
			gl_step = d.name + ": textures";
		bind_textures(p);
		if (gl_step_on)
			gl_step = d.name + ": draw";
		glMatrixMode(GL_PROJECTION);
		const Mat4 o = ortho(0, 1, 0, 1, -1, 1);
		glLoadMatrixf(o.m);
		glMatrixMode(GL_MODELVIEW);
		glLoadIdentity();
		set_draw(Mat4(), o);
		set_uniforms(p, true);
		glBindVertexArray(quad_vao_);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
		glBindVertexArray(0);
		for (size_t i = 0; i < n_att; ++i)
			glDisablei(GL_BLEND, GLuint(i));
		if (gl_step_on)
			gl_step = d.name + ": flip";
		// the written buffers swap; flip.<pass>.<buffer> may say otherwise
		bool flip[kColorTex] = {};
		for (size_t i = 0; i < n_written; ++i)
		{
			flip[written[i]] = true;
			bufs[written[i]].stale[1 - bufs[written[i]].cur] = bufs[written[i]].levels > 1;
		}
		for (const auto &kv : d.flip)
			if (kv.first >= 0 && kv.first < kColorTex)
				flip[kv.first] = kv.second;
		for (int b = 0; b < nbuf; ++b)
			if (flip[b] && bufs[b].tex[0])
				bufs[b].cur = 1 - bufs[b].cur; // (its mips are made when it is next sampled)
		barrier();
		time_end();
	}

	// the program a kind of geometry is drawn with
	const Program *program_for(DrawKind k, bool shadow) const
	{
		const char *name = nullptr;
		if (shadow)
			name = k == DrawKind::Cutout ? "shadow_cutout" : k == DrawKind::Translucent ? "shadow_water" : k == DrawKind::Entity ? "shadow_entities" : "shadow_solid";
		else
			switch (k)
			{
			case DrawKind::SkyBasic: name = "gbuffers_skybasic"; break;
			case DrawKind::SkyTextured: name = "gbuffers_skytextured"; break;
			case DrawKind::Solid: case DrawKind::Cutout: name = "gbuffers_terrain"; break;
			case DrawKind::Entity: name = "gbuffers_entities"; break;
			case DrawKind::Translucent: name = "gbuffers_water"; break;
			case DrawKind::Weather: name = "gbuffers_weather"; break;
			}
		const ProgramDef *d = pack_->geometry_program(name);
		if (d == nullptr)
			return nullptr;
		for (const Program &p : programs_)
			if (p.def == d)
				return &p;
		return nullptr;
	}
	static int render_stage(DrawKind k)
	{
		switch (k)
		{
		case DrawKind::SkyBasic: return 1;
		case DrawKind::SkyTextured: return 4;
		case DrawKind::Solid: return 8;
		case DrawKind::Cutout: return 9;
		case DrawKind::Entity: return 11;
		case DrawKind::Translucent: return 17;
		case DrawKind::Weather: return 21;
		}
		return 0;
	}
	// the fixed-function state a kind of geometry has in Minecraft, before the pack's blend/alphaTest rules
	static Blend default_blend(DrawKind k)
	{
		Blend b;
		b.set = k == DrawKind::Translucent || k == DrawKind::Weather || k == DrawKind::SkyTextured;
		if (k == DrawKind::SkyTextured)
		{
			b.src = GL_SRC_ALPHA;
			b.dst = GL_ONE;
			b.src_a = GL_ONE;
			b.dst_a = GL_ZERO;
		}
		return b;
	}
	void bind_geometry_target(const Program &p, bool shadow)
	{
		glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
		GLenum att[8];
		size_t n_att = 0;
		ColorBuffer *bufs = shadow ? shadow_color_ : color_;
		const int nbuf = shadow ? kShadowColor : kColorTex;
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, shadow ? shadow_depth_[0] : depth_[0], 0);
		for (size_t i = 0; i < p.def->draw_buffers.size() && i < 8; ++i)
		{
			const int b = p.def->draw_buffers[i];
			if (b >= 0 && b < nbuf && bufs[b].tex[0])
			{
				ColorBuffer &c = bufs[b];
				glFramebufferTexture2D(GL_FRAMEBUFFER, GLenum(GL_COLOR_ATTACHMENT0 + i), GL_TEXTURE_2D, c.tex[c.cur], 0);
				att[n_att++] = GLenum(GL_COLOR_ATTACHMENT0 + i);
				c.stale[c.cur] = c.levels > 1; // (drawn into: its mips are made when it is next sampled)
			}
			else
				att[n_att++] = GL_NONE;
		}
		for (size_t i = n_att; i < 8; ++i)
			glFramebufferTexture2D(GL_FRAMEBUFFER, GLenum(GL_COLOR_ATTACHMENT0 + i), GL_TEXTURE_2D, 0, 0);
		if (n_att == 0)
		{
			const GLenum none = GL_NONE;
			glDrawBuffers(1, &none);
		}
		else
			glDrawBuffers(GLsizei(n_att), att);
	}
	void draw_batches(const std::vector<DrawBatch> &draws, std::initializer_list<DrawKind> kinds, bool shadow)
	{
		for (DrawKind k : kinds)
		{
			const Program *p = program_for(k, shadow);
			bool any = false;
			for (const DrawBatch &b : draws)
				any = any || (b.kind == k && (!shadow || b.shadow));
			if (!any)
				continue;
			if (p == nullptr)
			{
				if (!shadow && !said_missing_[size_t(k)])
				{
					notes_once("no program in the pack draws " + std::string(kind_name(k)) + " geometry: it is left out");
					said_missing_[size_t(k)] = true;
				}
				continue;
			}
			if (measure)
				time_begin(std::string(shadow ? "shadow " : "") + p->def->name + " (" + kind_name(k) + ")");
			if (gl_step_on)
				gl_step = std::string(shadow ? "shadow " : "") + p->def->name;
			bind_geometry_target(*p, shadow);
			glUseProgram(p->prog);
			render_stage_ = render_stage(k);
			// fixed-function state: depth, cull, blend, alpha test
			glEnable(GL_DEPTH_TEST);
			glDepthFunc(GL_LEQUAL);
			// (the weather does not write depth, as in Minecraft: packs that outline edges by depth drew a
			// line round every streak of rain)
			glDepthMask(k == DrawKind::SkyBasic || k == DrawKind::SkyTextured || k == DrawKind::Weather ? GL_FALSE : GL_TRUE);
			if (k == DrawKind::SkyBasic || k == DrawKind::SkyTextured)
				glDisable(GL_DEPTH_TEST);
			const size_t n_att = shadow ? std::max<size_t>(1, p->def->draw_buffers.size()) : p->def->draw_buffers.size();
			for (size_t i = 0; i < n_att && i < 8; ++i)
				apply_blend(*p->def, i, i < p->def->draw_buffers.size() ? p->def->draw_buffers[i] : 0, default_blend(k));
			{
				// what the first target is blended with, for blendFunc
				Blend b = default_blend(k);
				if (p->def->blend.set)
					b = p->def->blend;
				const bool on = b.set && !b.off;
				blend_func_[0] = on ? int(b.src) : 0;
				blend_func_[1] = on ? int(b.dst) : 0;
				blend_func_[2] = on ? int(b.src_a) : 0;
				blend_func_[3] = on ? int(b.dst_a) : 0;
			}
			const bool cut = k == DrawKind::Cutout || k == DrawKind::Entity;
			AlphaTestRule a = p->def->alpha;
			if (!a.set)
			{
				a.off = !cut;
				a.ref = 0.1f;
			}
			alpha_ref_ = a.off ? 0.0f : a.ref;
			if (a.off)
				glDisable(GL_ALPHA_TEST);
			else
			{
				glEnable(GL_ALPHA_TEST);
				glAlphaFunc(a.func, a.ref);
			}
			set_uniforms(*p, false);
			bind_textures(*p);
			const Mat4 &v = shadow ? shadow_mv_ : view_;
			const Mat4 &pr = shadow ? shadow_proj_ : proj_;
			glMatrixMode(GL_PROJECTION);
			glLoadMatrixf(pr.m);
			glMatrixMode(GL_TEXTURE);
			glActiveTexture(GL_TEXTURE1);
			{
				// gl_TextureMatrix[1]: the lightmap coordinates 0..240 to the lightmap's texel middles
				Mat4 lm;
				lm.at(0, 0) = lm.at(1, 1) = lm.at(2, 2) = 1.0f / 256.0f;
				lm.at(3, 0) = lm.at(3, 1) = lm.at(3, 2) = 1.0f / 32.0f;
				glLoadMatrixf(lm.m);
			}
			glActiveTexture(GL_TEXTURE0);
			glLoadIdentity();
			glMatrixMode(GL_MODELVIEW);
			set_draw(draw_mv_, pr);
			GLuint bound_albedo = 0, bound_specular = 0; // the batch textures bound now (0: the atlas)
			for (const DrawBatch &b : draws)
			{
				if (b.kind != k || (shadow && !b.shadow) || b.count == 0)
					continue;
				// positions are from the scene origin: the camera is taken off here, as Minecraft does per chunk
				const Mat4 mv = v * translation(float(-camera_[0]), float(-camera_[1]), float(-camera_[2])) * b.model;
				glLoadMatrixf(mv.m);
				set_draw_mv(mv);
				entity_id_ = b.entity_id;
				block_entity_id_ = b.block_entity_id;
				set_uniforms(*p, true);
				if (b.albedo != bound_albedo || b.specular != bound_specular)
				{
					bind_scene_textures(*p, b);
					bound_albedo = b.albedo;
					bound_specular = b.specular;
				}
				glBindVertexArray(b.vao);
				const bool patches = p->def->has[2] || p->def->has[3];
				if (patches)
					glPatchParameteri(GL_PATCH_VERTICES, 3);
				if (b.indexed)
					glDrawElements(patches ? GL_PATCHES : GL_TRIANGLES, b.count, GL_UNSIGNED_INT, nullptr);
				else
					glDrawArrays(patches ? GL_PATCHES : GL_TRIANGLES, b.first, b.count);
			}
			glBindVertexArray(0);
			if (bound_albedo != 0)
			{
				const DrawBatch atlas;
				bind_scene_textures(*p, atlas);
			}
			for (size_t i = 0; i < 8; ++i)
				glDisablei(GL_BLEND, GLuint(i));
			glDisable(GL_ALPHA_TEST);
			glDepthMask(GL_TRUE);
			time_end();
		}
		entity_id_ = block_entity_id_ = -1;
		render_stage_ = 0;
	}
	static const char *kind_name(DrawKind k)
	{
		switch (k)
		{
		case DrawKind::SkyBasic: return "sky";
		case DrawKind::SkyTextured: return "sun and moon";
		case DrawKind::Solid: return "solid";
		case DrawKind::Cutout: return "cutout";
		case DrawKind::Entity: return "entity";
		case DrawKind::Translucent: return "translucent";
		case DrawKind::Weather: return "weather";
		}
		return "?";
	}
	std::set<std::string> said_;
	void notes_once(const std::string &n)
	{
		if (said_.insert(n).second)
			notes.push_back(n);
	}
	void geometry(const std::vector<DrawBatch> &draws, bool translucent)
	{
		glViewport(0, 0, w_, h_);
		if (!translucent)
			draw_batches(draws, { DrawKind::SkyBasic, DrawKind::SkyTextured, DrawKind::Solid, DrawKind::Cutout, DrawKind::Entity }, false);
		else
			draw_batches(draws, { DrawKind::Translucent, DrawKind::Weather }, false);
		barrier();
	}
	void shadow_pass(const std::vector<DrawBatch> &draws)
	{
		const ShaderPack &p = *pack_;
		const int r = p.shadow.resolution;
		glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
		const float one = 1.0f;
		glClearTexImage(shadow_depth_[0], 0, GL_DEPTH_COMPONENT, GL_FLOAT, &one);
		for (int b = 0; b < kShadowColor; ++b)
		{
			ColorBuffer &c = shadow_color_[b];
			if (!c.tex[0] || !p.shadow.color[b].clear)
				continue;
			float col[4] = { 1, 1, 1, 1 };
			if (p.shadow.color[b].clear_color_set)
				std::copy(p.shadow.color[b].clear_color, p.shadow.color[b].clear_color + 4, col);
			clear_tex(c.tex[c.cur], c.fmt, c.type, integer_format(c.fmt), col);
			c.stale[c.cur] = c.levels > 1;
		}
		glViewport(0, 0, r, r);
		if (p.shadow.terrain)
			draw_batches(draws, { DrawKind::Solid, DrawKind::Cutout }, true);
		if (p.shadow.entities)
			draw_batches(draws, { DrawKind::Entity }, true);
		glCopyImageSubData(shadow_depth_[0], GL_TEXTURE_2D, 0, 0, 0, 0, shadow_depth_[1], GL_TEXTURE_2D, 0, 0, 0, 0, r, r, 1);
		if (p.shadow.translucent)
			draw_batches(draws, { DrawKind::Translucent }, true);
		glViewport(0, 0, w_, h_);
		barrier();
	}
};
} // namespace n3d::iris
