// A shader pack as the backend understands it, before anything is compiled: its options (and the
// values chosen for them), its properties, which programs exist for the overworld and which of them
// run (a program missing falls back along the format's chain; a condition in the properties may
// switch one off), what each program writes, the buffers' formats, sizes and clear rules, the
// shadow settings, custom textures, images and storage buffers, custom uniforms, and the
// features the pack requires. A required feature the backend cannot give is a refusal with the
// exact reason, never a pack that silently runs with a pass left out.
//
// Independently written for NIMBY 3D from the published description of the format.
#pragma once
#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "gl.h"
#include "props.h"

namespace n3d::iris
{
constexpr int kColorTex = 16;   // colortex0..15
constexpr int kShadowColor = 8; // shadowcolor0..7

// where a program runs in the frame
enum class Phase
{
	Setup,        // once, compute only
	Begin,        // every frame before anything
	Shadow,       // the shadow map's geometry
	ShadowComp,   // full-screen passes over the shadow buffers
	Prepare,      // full-screen, before the world's geometry
	Gbuffers,     // the world's geometry
	Deferred,     // full-screen, between opaque and translucent geometry
	Composite,    // full-screen, after all geometry
	Final,        // the last full-screen pass, to the output
};
inline const char *phase_name(Phase p)
{
	switch (p)
	{
	case Phase::Setup: return "setup";
	case Phase::Begin: return "begin";
	case Phase::Shadow: return "shadow";
	case Phase::ShadowComp: return "shadowcomp";
	case Phase::Prepare: return "prepare";
	case Phase::Gbuffers: return "gbuffers";
	case Phase::Deferred: return "deferred";
	case Phase::Composite: return "composite";
	case Phase::Final: return "final";
	}
	return "?";
}

// the geometry programs and what each falls back to when the pack does not have it
struct GbufferProgramDef
{
	const char *name, *fallback;
};
inline const std::vector<GbufferProgramDef> &gbuffer_programs()
{
	static const std::vector<GbufferProgramDef> v = {
		{ "gbuffers_basic", nullptr },
		{ "gbuffers_line", "gbuffers_basic" },
		{ "gbuffers_textured", "gbuffers_basic" },
		{ "gbuffers_textured_lit", "gbuffers_textured" },
		{ "gbuffers_skybasic", "gbuffers_basic" },
		{ "gbuffers_skytextured", "gbuffers_textured" },
		{ "gbuffers_clouds", "gbuffers_textured" },
		{ "gbuffers_terrain", "gbuffers_textured_lit" },
		{ "gbuffers_damagedblock", "gbuffers_terrain" },
		{ "gbuffers_block", "gbuffers_terrain" },
		{ "gbuffers_block_translucent", "gbuffers_block" },
		{ "gbuffers_beaconbeam", "gbuffers_textured" },
		{ "gbuffers_item", "gbuffers_textured_lit" },
		{ "gbuffers_entities", "gbuffers_textured_lit" },
		{ "gbuffers_entities_translucent", "gbuffers_entities" },
		{ "gbuffers_entities_glowing", "gbuffers_entities" },
		{ "gbuffers_lightning", "gbuffers_entities" },
		{ "gbuffers_particles", "gbuffers_textured_lit" },
		{ "gbuffers_particles_translucent", "gbuffers_particles" },
		{ "gbuffers_armor_glint", "gbuffers_textured" },
		{ "gbuffers_spidereyes", "gbuffers_textured" },
		{ "gbuffers_hand", "gbuffers_textured_lit" },
		{ "gbuffers_weather", "gbuffers_textured_lit" },
		{ "gbuffers_water", "gbuffers_terrain" },
		{ "gbuffers_hand_water", "gbuffers_hand" },
		{ "shadow", nullptr },
		{ "shadow_solid", "shadow" },
		{ "shadow_cutout", "shadow" },
		{ "shadow_water", "shadow" },
		{ "shadow_entities", "shadow" },
	};
	return v;
}

// a blend mode as the properties give it: four factors, or off
struct Blend
{
	bool set = false, off = false;
	GLenum src = GL_SRC_ALPHA, dst = GL_ONE_MINUS_SRC_ALPHA, src_a = GL_ONE, dst_a = GL_ONE_MINUS_SRC_ALPHA;
};
struct AlphaTestRule
{
	bool set = false, off = false;
	GLenum func = GL_GREATER;
	float ref = 0.1f;
};

struct ShaderText
{
	std::string text;               // what is given to the driver
	std::vector<LineOrigin> origin; // per line of `text` (-1 file for lines the backend added)
	std::string file;               // the program's own file
};

struct ProgramDef
{
	std::string name;     // as the pack names it: "composite3", "deferred4_a", "gbuffers_water"
	std::string resolved; // the program whose files are used (a gbuffers fallback), else = name
	Phase phase = Phase::Composite;
	int index = 0;        // composite3 -> 3; its compute letter in `compute_letter`
	char compute_letter = 0;
	bool compute = false;
	bool enabled = true;
	std::string disabled_by; // the condition that switched it off
	std::string world;       // "world0/" or "" (the root)
	// stages: 0 vertex, 1 geometry, 2 tess control, 3 tess eval, 4 fragment, 5 compute
	std::array<ShaderText, 6> stage;
	std::array<bool, 6> has{};
	// what the fragment stage writes (RENDERTARGETS / DRAWBUFFERS); empty = the default
	std::vector<int> draw_buffers;
	bool draw_directive = false;
	// compute dispatch: workGroups, or workGroupsRender (a share of the render size)
	int work_groups[3] = { 0, 0, 0 };
	bool has_work_groups = false;
	float work_groups_render[2] = { 1, 1 };
	bool has_work_groups_render = false;
	int local_size[3] = { 1, 1, 1 };
	Blend blend;
	std::map<int, Blend> buffer_blend; // per colortex
	AlphaTestRule alpha;
	float scale[3] = { 1, 0, 0 }; // render scale and offset (full-screen passes)
	std::map<int, bool> flip;     // flip.<program>.colortexN
};

struct BufferDef
{
	std::string format = "RGBA8";
	bool clear = true, clear_color_set = false, mipmap = false;
	float clear_color[4] = { 0, 0, 0, 0 };
	bool relative = true;
	float size[2] = { 1, 1 }; // a share of the screen, or pixels when not relative
	bool used = false;        // written or read by some program
};

struct ShadowDef
{
	bool enabled = false; // the pack has a shadow program that runs
	int resolution = 1024;
	float distance = 160.0f, render_mul = -1.0f, interval = 2.0f, sun_path_rotation = 0.0f;
	bool hardware_filtering[2] = { false, false };
	bool mipmap[2] = { false, false }, nearest[2] = { false, false };
	BufferDef color[kShadowColor];
	bool terrain = true, translucent = true, entities = true, block_entities = true;
};

struct TextureRef
{
	std::string stage;   // "composite", "deferred", ... or "*" (customTexture.*: every stage)
	std::string sampler; // the name the shaders use
	std::string path;    // in the pack, or "minecraft:..."
	bool raw = false;    // a .dat file with its layout given
	GLenum target = GL_TEXTURE_2D, internal = GL_RGBA8, format = GL_RGBA, type = GL_UNSIGNED_BYTE;
	int dims[3] = { 0, 0, 0 };
	int line = 0;
};

struct ImageDef
{
	std::string name, sampler; // the image's name (an image uniform) and the sampler that reads it
	GLenum format = GL_RGBA, internal = GL_RGBA8, type = GL_UNSIGNED_BYTE;
	bool clear = true, relative = false;
	float size[3] = { 0, 0, 0 }; // pixels, or a share of the screen when relative
	int line = 0;
};

struct BufferObjectDef
{
	int index = 0;
	size_t bytes = 0;
	bool relative = false;
	float scale[2] = { 0, 0 };
	int line = 0;
};

struct CustomUniformDef
{
	bool variable = false; // variable.*: computed, not uploaded
	std::string type, name, text;
	std::shared_ptr<ExprNode> expr;
	int line = 0;
};

// what the backend can give (decided from the context's caps)
inline std::set<std::string> supported_features(const GlCaps &caps)
{
	std::set<std::string> f = { "SEPARATE_HARDWARE_SAMPLERS", "PER_BUFFER_BLENDING", "ENTITY_TRANSLUCENT", "HIGHER_SHADOWCOLOR", "BLOCK_EMISSION_ATTRIBUTE", "REVERSED_CULLING",
		"TEXTURE_FILTERING", "FADE_VARIABLE" };
	if (caps.compute)
		f.insert("COMPUTE_SHADERS");
	if (caps.ssbo)
		f.insert("SSBO");
	if (caps.images)
		f.insert("CUSTOM_IMAGES");
	if (caps.tessellation)
		f.insert("TESSELLATION_SHADERS");
	return f;
}

inline bool parse_gl_format(std::string s, GLenum &internal, GLenum &fmt, GLenum &type)
{
	for (char &c : s)
		c = char(std::toupper(static_cast<unsigned char>(c)));
	struct F
	{
		const char *name;
		GLenum internal, fmt, type;
	};
	static const F table[] = {
		{ "R8", GL_R8, GL_RED, GL_UNSIGNED_BYTE }, { "RG8", GL_RG8, GL_RG, GL_UNSIGNED_BYTE }, { "RGB8", GL_RGB8, GL_RGB, GL_UNSIGNED_BYTE }, { "RGBA8", GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE },
		{ "R8_SNORM", GL_R8_SNORM, GL_RED, GL_BYTE }, { "RG8_SNORM", GL_RG8_SNORM, GL_RG, GL_BYTE }, { "RGB8_SNORM", GL_RGB8_SNORM, GL_RGB, GL_BYTE }, { "RGBA8_SNORM", GL_RGBA8_SNORM, GL_RGBA, GL_BYTE },
		{ "R16", GL_R16, GL_RED, GL_UNSIGNED_SHORT }, { "RG16", GL_RG16, GL_RG, GL_UNSIGNED_SHORT }, { "RGB16", GL_RGB16, GL_RGB, GL_UNSIGNED_SHORT }, { "RGBA16", GL_RGBA16, GL_RGBA, GL_UNSIGNED_SHORT },
		{ "R16_SNORM", GL_R16_SNORM, GL_RED, GL_SHORT }, { "RG16_SNORM", GL_RG16_SNORM, GL_RG, GL_SHORT }, { "RGBA16_SNORM", GL_RGBA16_SNORM, GL_RGBA, GL_SHORT },
		{ "R16F", GL_R16F, GL_RED, GL_HALF_FLOAT }, { "RG16F", GL_RG16F, GL_RG, GL_HALF_FLOAT }, { "RGB16F", GL_RGB16F, GL_RGB, GL_HALF_FLOAT }, { "RGBA16F", GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT },
		{ "R32F", GL_R32F, GL_RED, GL_FLOAT }, { "RG32F", GL_RG32F, GL_RG, GL_FLOAT }, { "RGB32F", GL_RGB32F, GL_RGB, GL_FLOAT }, { "RGBA32F", GL_RGBA32F, GL_RGBA, GL_FLOAT },
		{ "R8I", GL_R8I, GL_RED_INTEGER, GL_BYTE }, { "RG8I", GL_RG8I, GL_RG_INTEGER, GL_BYTE }, { "RGBA8I", GL_RGBA8I, GL_RGBA_INTEGER, GL_BYTE },
		{ "R8UI", GL_R8UI, GL_RED_INTEGER, GL_UNSIGNED_BYTE }, { "RG8UI", GL_RG8UI, GL_RG_INTEGER, GL_UNSIGNED_BYTE }, { "RGBA8UI", GL_RGBA8UI, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE },
		{ "R16I", GL_R16I, GL_RED_INTEGER, GL_SHORT }, { "RG16I", GL_RG16I, GL_RG_INTEGER, GL_SHORT }, { "RGBA16I", GL_RGBA16I, GL_RGBA_INTEGER, GL_SHORT },
		{ "R16UI", GL_R16UI, GL_RED_INTEGER, GL_UNSIGNED_SHORT }, { "RG16UI", GL_RG16UI, GL_RG_INTEGER, GL_UNSIGNED_SHORT }, { "RGBA16UI", GL_RGBA16UI, GL_RGBA_INTEGER, GL_UNSIGNED_SHORT },
		{ "R32I", GL_R32I, GL_RED_INTEGER, GL_INT }, { "RG32I", GL_RG32I, GL_RG_INTEGER, GL_INT }, { "RGBA32I", GL_RGBA32I, GL_RGBA_INTEGER, GL_INT },
		{ "R32UI", GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT }, { "RG32UI", GL_RG32UI, GL_RG_INTEGER, GL_UNSIGNED_INT }, { "RGBA32UI", GL_RGBA32UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT },
		{ "R3_G3_B2", GL_R3_G3_B2, GL_RGB, GL_UNSIGNED_BYTE }, { "RGB5_A1", GL_RGB5_A1, GL_RGBA, GL_UNSIGNED_BYTE }, { "RGB10_A2", GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV },
		{ "R11F_G11F_B10F", GL_R11F_G11F_B10F, GL_RGB, GL_FLOAT }, { "RGB9_E5", GL_RGB9_E5, GL_RGB, GL_FLOAT }, { "SRGB8", GL_SRGB8, GL_RGB, GL_UNSIGNED_BYTE },
		{ "SRGB8_ALPHA8", GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE }, { "RGB10_A2UI", GL_RGB10_A2UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT_2_10_10_10_REV },
	};
	for (const F &f : table)
		if (s == f.name)
		{
			internal = f.internal;
			fmt = f.fmt;
			type = f.type;
			return true;
		}
	return false;
}
inline bool parse_gl_enum(std::string s, GLenum &out)
{
	for (char &c : s)
		c = char(std::toupper(static_cast<unsigned char>(c)));
	struct E
	{
		const char *name;
		GLenum v;
	};
	static const E table[] = {
		{ "RED", GL_RED }, { "RG", GL_RG }, { "RGB", GL_RGB }, { "RGBA", GL_RGBA }, { "BGR", GL_BGR }, { "BGRA", GL_BGRA }, { "RED_INTEGER", GL_RED_INTEGER }, { "RG_INTEGER", GL_RG_INTEGER },
		{ "RGB_INTEGER", GL_RGB_INTEGER }, { "RGBA_INTEGER", GL_RGBA_INTEGER }, { "BYTE", GL_BYTE }, { "UNSIGNED_BYTE", GL_UNSIGNED_BYTE }, { "SHORT", GL_SHORT }, { "UNSIGNED_SHORT", GL_UNSIGNED_SHORT },
		{ "INT", GL_INT }, { "UNSIGNED_INT", GL_UNSIGNED_INT }, { "HALF_FLOAT", GL_HALF_FLOAT }, { "FLOAT", GL_FLOAT }, { "UNSIGNED_INT_10F_11F_11F_REV", GL_UNSIGNED_INT_10F_11F_11F_REV },
		{ "UNSIGNED_INT_2_10_10_10_REV", GL_UNSIGNED_INT_2_10_10_10_REV }, { "UNSIGNED_INT_8_8_8_8_REV", GL_UNSIGNED_INT_8_8_8_8_REV },
		{ "TEXTURE_1D", GL_TEXTURE_1D }, { "TEXTURE_2D", GL_TEXTURE_2D }, { "TEXTURE_3D", GL_TEXTURE_3D }, { "TEXTURE_RECTANGLE", GL_TEXTURE_RECTANGLE },
		{ "ZERO", GL_ZERO }, { "ONE", GL_ONE }, { "SRC_COLOR", GL_SRC_COLOR }, { "ONE_MINUS_SRC_COLOR", GL_ONE_MINUS_SRC_COLOR }, { "DST_COLOR", GL_DST_COLOR },
		{ "ONE_MINUS_DST_COLOR", GL_ONE_MINUS_DST_COLOR }, { "SRC_ALPHA", GL_SRC_ALPHA }, { "ONE_MINUS_SRC_ALPHA", GL_ONE_MINUS_SRC_ALPHA }, { "DST_ALPHA", GL_DST_ALPHA },
		{ "ONE_MINUS_DST_ALPHA", GL_ONE_MINUS_DST_ALPHA }, { "SRC_ALPHA_SATURATE", GL_SRC_ALPHA_SATURATE },
		{ "NEVER", GL_NEVER }, { "LESS", GL_LESS }, { "EQUAL", GL_EQUAL }, { "LEQUAL", GL_LEQUAL }, { "GREATER", GL_GREATER }, { "NOTEQUAL", GL_NOTEQUAL }, { "GEQUAL", GL_GEQUAL },
		{ "ALWAYS", GL_ALWAYS },
	};
	for (const E &e : table)
		if (s == e.name)
		{
			out = e.v;
			return true;
		}
	return false;
}
inline std::vector<std::string> words(const std::string &s)
{
	std::vector<std::string> out;
	std::string cur;
	for (char c : s)
	{
		if (std::isspace(static_cast<unsigned char>(c)))
		{
			if (!cur.empty())
				out.push_back(cur);
			cur.clear();
		}
		else
			cur += c;
	}
	if (!cur.empty())
		out.push_back(cur);
	return out;
}
// "colortex3", "gcolor", "gaux2" ... -> 0..15, or -1
inline int colortex_index(const std::string &n)
{
	static const char *legacy[] = { "gcolor", "gdepth", "gnormal", "composite", "gaux1", "gaux2", "gaux3", "gaux4" };
	for (int i = 0; i < 8; ++i)
		if (n == legacy[i])
			return i;
	if (starts_with(n, "colortex"))
	{
		const std::string d = n.substr(8);
		if (!d.empty() && d.size() <= 2 && std::isdigit(static_cast<unsigned char>(d[0])) && (d.size() == 1 || std::isdigit(static_cast<unsigned char>(d[1]))))
		{
			const int i = std::atoi(d.c_str());
			return i < kColorTex ? i : -1;
		}
	}
	return -1;
}

// What a pack is, read and decided: everything the runtime needs to compile and run it.
class ShaderPack
{
public:
	struct Report
	{
		std::vector<std::string> notes, warnings, errors;
	};

	std::string name;
	PackSource src;
	std::string world; // "world0/" or ""
	std::map<std::string, OptionDef> options;
	std::vector<std::string> option_order;
	std::map<std::string, std::string> profiles; // name -> its definition
	OptionValues values;                          // what each option is set to
	// Set before load(): the options adjusted to a world of NIMBY's size (the add-on): a cloud layer at
	// Minecraft's height (some 130 m over the land, where a city's towers stand) as high as the pack
	// lets it go, one layer of them. (Complementary's volumetric clouds look more like weather but
	// cost it three times the time at 4K: chosen in nimby3d.ini, CLOUD_STYLE_DEFINE=3.) What `chosen`
	// names is set after and wins.
	bool nimby_scale = false;
	// options `chosen` names that the pack has not, or with a value it does not list: left out and
	// said in report.warnings (when false, as in the tests: refused)
	bool lenient_choices = false;
	Properties props;
	std::vector<ProgramDef> programs;             // every program that exists, in frame order
	BufferDef buffers[kColorTex];
	ShadowDef shadow;
	int noise_resolution = 256;
	std::string noise_path;
	std::vector<TextureRef> textures;
	std::vector<ImageDef> images;
	std::vector<BufferObjectDef> buffer_objects;
	std::vector<CustomUniformDef> uniforms; // in order
	std::set<std::string> required, optional, granted;
	float eye_brightness_half_life = 10.0f, center_depth_half_life = 1.0f, wetness_half_life = 600.0f, dryness_half_life = 200.0f, ambient_occlusion_level = 1.0f;
	bool sun = true, moon = true, stars = true, separate_ao = false, old_lighting = false, rain_depth = false;
	std::string clouds = "fancy";
	Report report;

	// Reads the pack at `path` with these option values (unlisted options keep their defaults; a
	// value the option does not list is refused). `profile`: a profile of the pack to start from.
	bool load(const std::string &path, const GlCaps &caps, const OptionValues &chosen, const std::string &profile, std::string &err)
	{
		name = path.substr(path.find_last_of("/\\") + 1);
		if (!src.open(path, err))
			return fail(err);
		return load_opened(caps, chosen, profile, err);
	}
	// load() for a pack whose `src` is open already (PackSource::open_zip_data: a ZIP in memory)
	bool load_opened(const GlCaps &caps, const OptionValues &chosen, const std::string &profile, std::string &err)
	{
		if (name.empty())
			name = src.path().substr(src.path().find_last_of("/\\") + 1);
		world = has_programs("world0/") ? "world0/" : "";
		report.notes.push_back("pack " + name + ": " + std::to_string(src.file_count()) + " files under " + (src.root().empty() ? std::string("the top") : src.root()) +
			(src.is_zip() ? " (read from the ZIP as it is)" : " (a folder)") + "; overworld programs from " + (world.empty() ? std::string("the shaders folder") : world));
		granted.clear();
		const std::set<std::string> can = supported_features(caps);
		caps_ = caps;
		feature_set_ = can;

		// options: found in every file the programs include
		find_options();
		values.clear();
		for (const std::string &n : option_order)
			values[n] = options[n].def;
		std::string props_text;
		has_props_ = src.read_text("shaders.properties", props_text);
		if (has_props_)
		{
			// the profiles are read from a first pass over the properties with the defaults
			Properties first;
			std::string e;
			if (first.parse(props_text, macros_for(values), e))
				for (const PropLine &p : first.lines)
					if (starts_with(p.key, "profile."))
						profiles[p.key.substr(8)] = p.value;
		}
		if (!profile.empty())
		{
			if (!profiles.count(profile))
				return fail(err = "the pack has no profile \"" + profile + "\"");
			std::set<std::string> seen;
			apply_profile(profile, seen);
		}
		if (nimby_scale)
			adjust_for_nimby();
		for (const auto &kv : chosen)
		{
			const auto it = options.find(kv.first);
			std::string why;
			if (it == options.end())
				why = "the pack has no option " + kv.first;
			else if (it->second.kind == OptionDef::Switch && kv.second != "true" && kv.second != "false")
				why = "option " + kv.first + " is a switch: true or false, not " + kv.second;
			else if (it->second.kind != OptionDef::Switch && !it->second.allowed.empty() && std::find(it->second.allowed.begin(), it->second.allowed.end(), kv.second) == it->second.allowed.end())
				why = "option " + kv.first + " does not list " + kv.second;
			if (!why.empty())
			{
				if (!lenient_choices)
					return fail(err = why);
				report.warnings.push_back(why + ": left as it was");
				continue;
			}
			values[kv.first] = kv.second;
			if (lenient_choices)
				report.notes.push_back("option " + kv.first + " = " + kv.second + " (chosen)");
		}
		if (!ambiguous_.empty())
			report.notes.push_back(std::to_string(ambiguous_.size()) + " names #defined differently in different files are not options (each file keeps its own)");
		report.notes.push_back(std::to_string(options.size()) + " options (" + std::to_string(count_kind(OptionDef::Switch)) + " switches, " + std::to_string(count_kind(OptionDef::Value)) + " values, " +
			std::to_string(count_kind(OptionDef::Const)) + " consts), " + std::to_string(profiles.size()) + " profiles" + (profile.empty() ? "" : "; profile " + profile));

		// the properties, preprocessed with the options as they now are
		if (has_props_)
		{
			std::string e;
			if (!props.parse(props_text, macros_for(values), e))
				return fail(err = "shaders.properties: " + e);
			for (const std::string &w : props.warnings)
				report.warnings.push_back("shaders.properties: " + w);
		}
		read_features();
		for (const std::string &f : required)
			if (!can.count(f))
			{
				err = "the pack requires " + f + ", which this backend " + (known_feature(f) ? "cannot give on this graphics driver" : "does not know") + " (iris.features.required)";
				report.errors.push_back(err);
				return false;
			}
		for (const std::string &f : optional)
			if (can.count(f))
				granted.insert(f);
		for (const std::string &f : required)
			granted.insert(f);

		// the programs, their sources with the options applied, and what they declare
		if (!find_programs(err))
			return fail(err);
		read_properties();
		read_directives();
		mark_used_buffers();
		return report.errors.empty() || (err = report.errors.front(), false);
	}

	// the defines every program is given after its #version line
	std::vector<std::string> standard_defines(const ProgramDef *p = nullptr) const
	{
		std::vector<std::string> d = {
			"#define MC_VERSION 12004",
			"#define MC_GL_VERSION " + std::to_string(caps_.major * 100 + caps_.minor * 10),
			"#define MC_GLSL_VERSION " + std::to_string(caps_.major * 100 + caps_.minor * 10),
			"#define MC_OS_WINDOWS",
			"#define MC_RENDER_QUALITY 1.0",
			"#define MC_SHADOW_QUALITY 1.0",
			"#define MC_HAND_DEPTH 0.125",
			"#define MC_NORMAL_MAP",
			"#define MC_SPECULAR_MAP",
			"#define MC_TEXTURE_FORMAT_LAB_PBR",
			"#define MC_TEXTURE_FORMAT_LAB_PBR_1_3",
			"#define IS_IRIS",
			"#define IRIS_VERSION 10800",
			"#define NIMBY3D 1",
		};
		const std::string v = lower(caps_.vendor), r = lower(caps_.renderer);
		d.push_back(v.find("nvidia") != std::string::npos ? "#define MC_GL_VENDOR_NVIDIA" : v.find("ati") != std::string::npos || v.find("amd") != std::string::npos ? "#define MC_GL_VENDOR_ATI" :
			v.find("intel") != std::string::npos ? "#define MC_GL_VENDOR_INTEL" : "#define MC_GL_VENDOR_OTHER");
		d.push_back(r.find("geforce") != std::string::npos || r.find("rtx") != std::string::npos ? "#define MC_GL_RENDERER_GEFORCE" : r.find("radeon") != std::string::npos ? "#define MC_GL_RENDERER_RADEON" :
			r.find("intel") != std::string::npos ? "#define MC_GL_RENDERER_INTEL" : "#define MC_GL_RENDERER_OTHER");
		static const char *stages[] = { "NONE", "SKY", "SUNSET", "CUSTOM_SKY", "SUN", "MOON", "STARS", "VOID", "TERRAIN_SOLID", "TERRAIN_CUTOUT_MIPPED", "TERRAIN_CUTOUT", "ENTITIES",
			"BLOCK_ENTITIES", "DESTROY", "OUTLINE", "DEBUG", "HAND_SOLID", "TERRAIN_TRANSLUCENT", "TRIPWIRE", "PARTICLES", "CLOUDS", "RAIN_SNOW", "WORLD_BORDER", "HAND_TRANSLUCENT" };
		for (int i = 0; i < 24; ++i)
			d.push_back("#define MC_RENDER_STAGE_" + std::string(stages[i]) + " " + std::to_string(i));
		for (const std::string &f : feature_set_)
			d.push_back("#define IRIS_FEATURE_" + f);
		(void)p;
		return d;
	}

	// block.properties / entity.properties: "block.<id> = name name ..." -> name -> id (names with and
	// without their "minecraft:" namespace; block states kept as written). Preprocessed like
	// shaders.properties.
	bool read_id_map(const std::string &file, const std::string &prefix, std::map<std::string, int> &out) const
	{
		std::string text;
		if (!src.read_text(world + file, text) && !src.read_text(file, text))
			return false;
		Properties pr;
		std::string e;
		if (!pr.parse(text, macros_for(values), e))
			return false;
		for (const PropLine &p : pr.lines)
		{
			if (!starts_with(p.key, (prefix + ".").c_str()))
				continue;
			const int id = parse_int(p.key.c_str() + prefix.size() + 1, -1, 1 << 30);
			for (const std::string &n : words(p.value))
			{
				if (!out.count(n))
					out[n] = id;
				if (starts_with(n, "minecraft:") && !out.count(n.substr(10)))
					out[n.substr(10)] = id;
			}
		}
		return true;
	}

	const ProgramDef *program(const std::string &n) const
	{
		for (const ProgramDef &p : programs)
			if (p.name == n)
				return &p;
		return nullptr;
	}
	// the program a geometry program name resolves to (its own, or one it falls back to), or null
	const ProgramDef *geometry_program(const std::string &n) const
	{
		std::string cur = n;
		for (int guard = 0; guard < 8 && !cur.empty(); ++guard)
		{
			const ProgramDef *p = program(cur);
			if (p != nullptr && p->enabled)
				return p;
			const char *fb = nullptr;
			for (const auto &g : gbuffer_programs())
				if (cur == g.name)
					fb = g.fallback;
			cur = fb != nullptr ? fb : "";
		}
		return nullptr;
	}

	// a readable account of the pass graph
	std::string describe() const
	{
		std::string s;
		const auto bufs = [](const std::vector<int> &b) {
			std::string o;
			for (int i : b)
				o += (o.empty() ? "" : ",") + std::to_string(i);
			return o;
		};
		for (const ProgramDef &p : programs)
		{
			if (p.phase == Phase::Gbuffers || p.phase == Phase::Shadow)
				continue;
			s += "  " + std::string(phase_name(p.phase)) + " " + p.name + (p.compute ? " (compute)" : "") + (p.enabled ? "" : " — off: " + p.disabled_by);
			if (p.enabled && !p.compute)
				s += " -> colortex " + bufs(p.draw_buffers);
			if (p.enabled && p.compute)
				s += p.has_work_groups ? " groups " + std::to_string(p.work_groups[0]) + "x" + std::to_string(p.work_groups[1]) + "x" + std::to_string(p.work_groups[2]) :
					" groups by render size x" + std::to_string(p.work_groups_render[0]);
			s += "\n";
		}
		for (const auto &g : gbuffer_programs())
		{
			const ProgramDef *own = program(g.name);
			const ProgramDef *r = geometry_program(g.name);
			if (own == nullptr && r == nullptr)
				continue;
			s += std::string("  geometry ") + g.name + ": " + (r == nullptr ? "built-in fallback" : (r->name == g.name ? "own" : "falls back to " + r->name)) +
				(own != nullptr && !own->enabled ? " (own one off: " + own->disabled_by + ")" : "") + (r != nullptr ? " -> colortex " + bufs(r->draw_buffers) : "") + "\n";
		}
		for (int i = 0; i < kColorTex; ++i)
			if (buffers[i].used)
				s += "  colortex" + std::to_string(i) + " " + buffers[i].format + (buffers[i].relative ? " x" + fmt(buffers[i].size[0]) : " " + fmt(buffers[i].size[0]) + "x" + fmt(buffers[i].size[1]) + "px") +
					(buffers[i].clear ? "" : " kept between frames") + (buffers[i].mipmap ? " mipmapped" : "") + "\n";
		if (shadow.enabled)
			s += "  shadow map " + std::to_string(shadow.resolution) + "px over " + fmt(shadow.distance) + " m, sun path rotation " + fmt(shadow.sun_path_rotation) + "\n";
		for (const ImageDef &im : images)
			s += "  image " + im.name + " (sampler " + im.sampler + ") " + fmt(im.size[0]) + "x" + fmt(im.size[1]) + (im.size[2] > 0 ? "x" + fmt(im.size[2]) : "") + (im.relative ? " of the screen" : "") + "\n";
		for (const BufferObjectDef &b : buffer_objects)
			s += "  storage buffer " + std::to_string(b.index) + ": " + (b.relative ? "per pixel " : "") + std::to_string(b.bytes) + " bytes\n";
		for (const TextureRef &t : textures)
			s += "  texture " + t.stage + "." + t.sampler + " = " + t.path + "\n";
		return s;
	}

private:
	GlCaps caps_;
	std::set<std::string> feature_set_;
	std::set<std::string> ambiguous_;
	bool has_props_ = false;

	static std::string lower(std::string s)
	{
		for (char &c : s)
			c = char(std::tolower(static_cast<unsigned char>(c)));
		return s;
	}
	static std::string fmt(float v)
	{
		char b[32];
		snprintf(b, sizeof b, "%g", v);
		return b;
	}
	bool fail(const std::string &e)
	{
		report.errors.push_back(e);
		return false;
	}
	size_t count_kind(OptionDef::Kind k) const
	{
		size_t n = 0;
		for (const auto &kv : options)
			n += kv.second.kind == k ? 1 : 0;
		return n;
	}
	bool has_programs(const std::string &folder) const
	{
		for (const std::string &f : src.list(folder))
			if (f.find('/', folder.size()) == std::string::npos && (ends_with(f, ".fsh") || ends_with(f, ".csh")))
				return true;
		return false;
	}
	static bool known_feature(const std::string &f)
	{
		static const std::set<std::string> k = { "SEPARATE_HARDWARE_SAMPLERS", "PER_BUFFER_BLENDING", "ENTITY_TRANSLUCENT", "HIGHER_SHADOWCOLOR", "BLOCK_EMISSION_ATTRIBUTE",
			"REVERSED_CULLING", "TEXTURE_FILTERING", "FADE_VARIABLE", "COMPUTE_SHADERS", "SSBO", "CUSTOM_IMAGES", "TESSELLATION_SHADERS" };
		return k.count(f) != 0;
	}

	// the macros a properties file (or a #if over options) is preprocessed with
	// see nimby_scale
	void adjust_for_nimby()
	{
		for (const auto &kv : options)
		{
			const OptionDef &d = kv.second;
			// (two layers of block clouds raised to the same height are one layer twice: Complementary's second off)
			if (d.kind == OptionDef::Switch && kv.first == "DOUBLE_REIM_CLOUDS")
			{
				values[kv.first] = "false";
				report.notes.push_back("option " + kv.first + " = false (one layer of clouds, raised for NIMBY's scale)");
				continue;
			}
			// The add-on's surfaces carry LabPBR maps (the buildings' windows: glass that reflects, rooms lit
			// at night; what gets wet in the rain): BSL and the packs made from it read none of them until
			// their advanced materials are on, and take the old SEUS format until told otherwise.
			if (d.kind == OptionDef::Switch && kv.first == "ADVANCED_MATERIALS" && d.def != "true")
			{
				values[kv.first] = "true";
				report.notes.push_back("option ADVANCED_MATERIALS = true (the add-on's surfaces have LabPBR maps: windows, wet ground)");
				continue;
			}
			if (kv.first == "MATERIAL_FORMAT" && d.def == "0" && std::find(d.allowed.begin(), d.allowed.end(), "1") != d.allowed.end())
			{
				values[kv.first] = "1";
				report.notes.push_back("option MATERIAL_FORMAT = 1 (was 0: the add-on's maps are LabPBR 1.3)");
				continue;
			}
			if (d.kind == OptionDef::Switch || d.allowed.empty())
				continue;
			std::string up = kv.first;
			for (char &c : up)
				c = char(toupper(static_cast<unsigned char>(c)));
			// Shadows over NIMBY's views (the eye hundreds of metres up, a city in sight): the map as wide
			// as the pack allows (up to a kilometre each way; the runtime centres it on the point looked
			// at), and at least 4096 texels across. The pack scales its own biases with these.
			if (up == "SHADOWDISTANCE" || up == "SHADOWMAPRESOLUTION")
			{
				const bool dist = up == "SHADOWDISTANCE";
				const double want = dist ? 1024.0 : 4096.0;
				char *e0 = nullptr;
				const double def = strtod(d.def.c_str(), &e0);
				std::string best;
				double best_v = -1;
				for (const std::string &a : d.allowed)
				{
					char *e2 = nullptr;
					const double v = strtod(a.c_str(), &e2);
					if (e2 == a.c_str())
						continue;
					// the distance: the largest up to `want`; the resolution: the smallest from `want` up
					const bool better = dist ? (v <= want && v > best_v) : (v >= want && (best_v < 0 || v < best_v));
					if (better)
					{
						best_v = v;
						best = a;
					}
				}
				if (!best.empty() && e0 != d.def.c_str() && best_v > def)
				{
					values[kv.first] = best;
					report.notes.push_back("option " + kv.first + " = " + best + " (was " + d.def + "; shadows over NIMBY's views)");
				}
				continue;
			}
			if (up.find("CLOUD") == std::string::npos || (up.find("ALT") == std::string::npos && up.find("HEIGHT") == std::string::npos))
				continue;
			char *end = nullptr;
			const double def = strtod(d.def.c_str(), &end);
			if (end == d.def.c_str() || def >= 400.0)
				continue; // (not a number, or already a real height)
			std::string best;
			double most = def;
			for (const std::string &a : d.allowed)
			{
				char *e2 = nullptr;
				const double v = strtod(a.c_str(), &e2);
				if (e2 != a.c_str() && v > most)
				{
					most = v;
					best = a;
				}
			}
			if (!best.empty())
			{
				values[kv.first] = best;
				report.notes.push_back("option " + kv.first + " = " + best + " (was " + d.def + "; clouds as high as the pack lets them, for NIMBY's scale)");
			}
		}
	}
	Preprocessor macros_for(const OptionValues &vals) const
	{
		Preprocessor pp;
		for (const std::string &d : standard_defines())
		{
			const std::vector<std::string> w = words(d);
			if (w.size() >= 2)
				pp.define(w[1], w.size() >= 3 ? w[2] : "");
		}
		for (const auto &kv : vals)
		{
			const auto it = options.find(kv.first);
			if (it == options.end())
				continue;
			if (it->second.kind == OptionDef::Switch)
			{
				if (kv.second == "true")
					pp.define(kv.first, "");
			}
			else
				pp.define(kv.first, kv.second);
		}
		return pp;
	}

	// every program file of every world, and what they include: where options are found
	void find_options()
	{
		options.clear();
		option_order.clear();
		std::set<std::string> files, tested;
		IncludeExpander ex(src);
		for (const std::string &f : src.list())
		{
			if (!(ends_with(f, ".fsh") || ends_with(f, ".vsh") || ends_with(f, ".csh") || ends_with(f, ".gsh") || ends_with(f, ".tcs") || ends_with(f, ".tes")))
				continue;
			Expanded e;
			if (ex.expand(f, e))
				for (const LineOrigin &o : e.origin)
					files.insert(ex.file_names()[size_t(o.file)]);
			else
				files.insert(f);
		}
		// what the sources test with #if: a switch is an option only when something tests it
		for (const std::string &f : files)
		{
			std::string text;
			if (!src.read_text(f, text))
				continue;
			for (const std::string &l : split_lines(text))
			{
				const std::string t = trim(l);
				if (!starts_with(t, "#if") && !starts_with(t, "#elif"))
					continue;
				for (size_t i = 0; i < t.size();)
				{
					if (is_ident_start(t[i]))
					{
						size_t j = i;
						while (j < t.size() && is_ident(t[j]))
							++j;
						tested.insert(t.substr(i, j - i));
						i = j;
					}
					else
						++i;
				}
			}
		}
		// A name found with different defaults in different files (on in one, commented out in
		// another) is no option: each file keeps what it says (as Iris treats such ambiguous options).
		std::map<std::string, std::set<std::string>> defaults;
		for (const std::string &f : files)
		{
			std::string text;
			if (!src.read_text(f, text))
				continue;
			for (const std::string &l : split_lines(text))
			{
				const DefineLine d = parse_define_line(l);
				if (d.valid)
					defaults[d.name].insert(d.commented ? std::string("\x01off") : d.value);
			}
		}
		std::set<std::string> &ambiguous = ambiguous_;
		ambiguous.clear();
		for (const auto &kv : defaults)
			if (kv.second.size() > 1)
				ambiguous.insert(kv.first);
		for (const std::string &f : files)
		{
			std::string text;
			if (!src.read_text(f, text))
				continue;
			const std::vector<std::string> lines = split_lines(text);
			for (size_t i = 0; i < lines.size(); ++i)
			{
				const DefineLine d = parse_define_line(lines[i]);
				if (d.valid && ambiguous.count(d.name))
					continue;
				if (d.valid && !options.count(d.name))
				{
					const std::vector<std::string> allowed = bracket_values(d.comment);
					OptionDef o;
					o.name = d.name;
					o.file = f;
					o.line = int(i + 1);
					o.comment = d.comment;
					if (!d.value.empty() && !allowed.empty() && !d.commented)
					{
						o.kind = OptionDef::Value;
						o.def = d.value;
						o.allowed = allowed;
					}
					else if (d.value.empty() && tested.count(d.name))
					{
						o.kind = OptionDef::Switch;
						o.def = d.commented ? "false" : "true";
					}
					else
						continue;
					options[o.name] = o;
					option_order.push_back(o.name);
					continue;
				}
				const ConstLine c = parse_const_line(lines[i]);
				if (c.valid && !options.count(c.name))
				{
					const std::vector<std::string> allowed = bracket_values(c.comment);
					if (allowed.empty())
						continue;
					OptionDef o;
					o.kind = OptionDef::Const;
					o.name = c.name;
					o.def = c.value;
					o.allowed = allowed;
					o.file = f;
					o.line = int(i + 1);
					options[o.name] = o;
					option_order.push_back(o.name);
				}
			}
		}
	}
	// profile.NAME = OPT !OPT OPT:value OPT=value profile.OTHER. Each profile is applied once (profiles
	// that name each other many times over multiplied), and none nested deeper than 16.
	void apply_profile(const std::string &p, std::set<std::string> &seen, int depth = 0)
	{
		if (depth > 16 || !seen.insert(p).second)
			return;
		const auto it = profiles.find(p);
		if (it == profiles.end())
			return;
		for (const std::string &w : words(it->second))
		{
			if (starts_with(w, "profile."))
				apply_profile(w.substr(8), seen, depth + 1);
			else if (w[0] == '!')
				values[w.substr(1)] = "false";
			else
			{
				const size_t c = w.find_first_of(":=");
				if (c != std::string::npos)
					values[w.substr(0, c)] = w.substr(c + 1);
				else
					values[w] = "true";
			}
		}
	}
	void read_features()
	{
		required.clear();
		optional.clear();
		for (const PropLine &p : props.lines)
		{
			if (p.key == "iris.features.required")
				for (const std::string &w : words(p.value))
					required.insert(w);
			if (p.key == "iris.features.optional")
				for (const std::string &w : words(p.value))
					optional.insert(w);
		}
	}

	// the value of a program condition, with the options as they are set
	bool condition(const std::string &expr, std::string &why)
	{
		std::string e;
		auto node = ExprParser::parse(expr, e);
		if (!node)
		{
			report.warnings.push_back("a program condition that cannot be read, taken as true: " + expr + " (" + e + ")");
			return true;
		}
		const Preprocessor pp = macros_for(values);
		EvalContext c;
		c.lookup = [&](const std::string &n, Value &v) {
			const auto it = values.find(n);
			if (it != values.end())
			{
				if (it->second == "true" || it->second == "false")
					v = Value::boolean(it->second == "true");
				else
					v = Value::num(atof(it->second.c_str()));
				return true;
			}
			const auto m = pp.macros.find(n);
			if (m != pp.macros.end())
			{
				v = m->second.body.empty() ? Value::boolean(true) : Value::num(atof(m->second.body.c_str()));
				return true;
			}
			v = Value::boolean(false); // an option that is not there: off
			return true;
		};
		const bool on = eval_expr(*node, c).truth();
		if (!on)
			why = expr;
		return on;
	}

	bool find_programs(std::string &err)
	{
		programs.clear();
		static const char *ext[6] = { ".vsh", ".gsh", ".tcs", ".tes", ".fsh", ".csh" };
		const auto locate = [&](const std::string &base, int s) -> std::string {
			if (!world.empty() && src.exists(world + base + ext[s]))
				return world + base + ext[s];
			if (src.exists(base + ext[s]))
				return base + ext[s];
			return "";
		};
		const auto add = [&](const std::string &n, Phase ph, int index, char letter, bool compute) {
			ProgramDef p;
			p.name = n;
			p.resolved = n;
			p.phase = ph;
			p.index = index;
			p.compute_letter = letter;
			p.compute = compute;
			p.world = world;
			bool any = false;
			for (int s = 0; s < 6; ++s)
			{
				if (compute != (s == 5))
					continue;
				const std::string f = locate(n, s);
				if (!f.empty())
				{
					p.stage[size_t(s)].file = f;
					p.has[size_t(s)] = true;
					any = true;
				}
			}
			if (!any)
				return;
			if (!compute && (!p.has[0] || !p.has[4]))
			{
				report.warnings.push_back(n + " has " + (p.has[0] ? "a vertex shader but no fragment shader" : "a fragment shader but no vertex shader") + ": left out");
				return;
			}
			std::string why;
			const std::string key1 = "program." + world + n + ".enabled", key2 = "program." + n + ".enabled";
			const std::string *cond = props.get(key1);
			if (cond == nullptr)
				cond = props.get(key2);
			if (cond != nullptr && !condition(*cond, why))
			{
				p.enabled = false;
				p.disabled_by = why;
			}
			programs.push_back(std::move(p));
		};
		const auto composite_like = [&](const std::string &base, Phase ph, bool compute_only) {
			for (int i = 0; i < 100; ++i)
			{
				const std::string n = i == 0 ? base : base + std::to_string(i);
				// compute passes run before the full-screen pass of the same name
				if (caps_.compute)
				{
					add(n, ph, i, 0, true);
					for (char l = 'a'; l <= 'z'; ++l)
						add(n + "_" + l, ph, i, l, true);
				}
				if (!compute_only)
					add(n, ph, i, 0, false);
			}
		};
		composite_like("setup", Phase::Setup, true);
		composite_like("begin", Phase::Begin, false);
		for (const auto &g : gbuffer_programs())
			if (starts_with(g.name, "shadow"))
				add(g.name, Phase::Shadow, 0, 0, false);
		composite_like("shadowcomp", Phase::ShadowComp, false);
		composite_like("prepare", Phase::Prepare, false);
		for (const auto &g : gbuffer_programs())
			if (!starts_with(g.name, "shadow"))
				add(g.name, Phase::Gbuffers, 0, 0, false);
		composite_like("deferred", Phase::Deferred, false);
		composite_like("composite", Phase::Composite, false);
		if (caps_.compute)
		{
			add("final", Phase::Final, 0, 0, true);
			for (char l = 'a'; l <= 'z'; ++l)
				add(std::string("final_") + l, Phase::Final, 0, l, true);
		}
		add("final", Phase::Final, 0, 0, false);
		// compute programs the pack has but the driver cannot run
		if (!caps_.compute)
			for (const std::string &f : src.list(world))
				if (ends_with(f, ".csh"))
				{
					err = "the pack has compute shaders (" + f + ") and this driver has no OpenGL 4.3";
					return false;
				}
		const ProgramDef *sh = program("shadow");
		shadow.enabled = sh != nullptr && sh->enabled;
		// the sources, options applied, each with the standard defines after #version
		IncludeExpander ex(src);
		ex.set_options(&options, &values);
		for (ProgramDef &p : programs)
		{
			if (!p.enabled)
				continue;
			for (int s = 0; s < 6; ++s)
			{
				if (!p.has[size_t(s)])
					continue;
				Expanded e;
				if (!ex.expand(p.stage[size_t(s)].file, e))
				{
					err = p.name + ": " + e.error;
					report.errors.push_back(err);
					return false;
				}
				ShaderText &t = p.stage[size_t(s)];
				build_text(e, ex, p, s, t);
			}
		}
		include_names_ = ex.file_names();
		return true;
	}
	std::vector<std::string> include_names_;

public:
	const std::vector<std::string> &file_names() const { return include_names_; }
	std::string where(const LineOrigin &o) const
	{
		if (o.file < 0 || size_t(o.file) >= include_names_.size())
			return "(added by the backend)";
		return include_names_[size_t(o.file)] + ":" + std::to_string(o.line);
	}

private:
	// #version first, then the standard defines, then the rest; then every #if resolved here (as Iris
	// resolves them before the driver sees the code: packs write floats in #if, which a GLSL
	// compiler refuses), the #defines kept for the driver to expand; then what Iris gives a program
	// that it uses without declaring (the core-profile inputs, modelViewMatrix and the like)
	void build_text(const Expanded &e, const IncludeExpander &ex, const ProgramDef &p, int stage, ShaderText &t)
	{
		(void)ex;
		size_t version_line = SIZE_MAX;
		for (size_t i = 0; i < e.lines.size() && i < 400; ++i)
		{
			const std::string tl = trim(e.lines[i]);
			if (starts_with(tl, "#version"))
			{
				version_line = i;
				break;
			}
		}
		std::string version = version_line != SIZE_MAX ? trim(e.lines[version_line]) : std::string("#version 120");
		// "core" packs written for Iris on newer Minecraft still use the old built-ins where Iris
		// rewrites them; in this compatibility context they need the compatibility profile
		const std::vector<std::string> vw = words(version);
		int vnum = vw.size() >= 2 ? parse_int(vw[1].c_str(), 0, 100000) : 120;
		if (vnum >= 150 && (vw.size() < 3 || vw[2] == "core"))
			version = "#version " + std::to_string(vnum) + " compatibility";
		// Code that says 1.20 but is written as Iris runs it, raised to 3.30 (texture(), global in/out,
		// layout qualifiers): raised here too, a sampler named `texture` renamed as Iris renames it
		bool raised = false;
		if (vnum < 130)
		{
			int depth = 0;
			bool in_block = false, modern = false;
			for (const std::string &l : e.lines)
			{
				const std::string code = Preprocessor::strip_comments(l, in_block);
				const std::string t = trim(code);
				if (depth == 0 && (starts_with(t, "out ") || starts_with(t, "in ") || starts_with(t, "layout") || starts_with(t, "flat ")))
					modern = true;
				for (size_t at = code.find("texture"); at != std::string::npos && !modern; at = code.find("texture", at + 1))
				{
					size_t e2 = at + 7;
					while (e2 < code.size() && code[e2] == ' ')
						++e2;
					if ((at == 0 || !is_ident(code[at - 1])) && e2 < code.size() && code[e2] == '(' && (at + 7 >= code.size() || !is_ident(code[at + 7])))
						modern = true;
				}
				for (char c : code)
					depth += c == '{' ? 1 : (c == '}' ? -1 : 0);
				if (modern)
					break;
			}
			if (modern)
			{
				version = "#version 330 compatibility";
				vnum = 330;
				raised = true;
			}
		}
		Expanded full;
		const auto add = [&](const std::string &l, LineOrigin o) {
			full.lines.push_back(l);
			full.origin.push_back(o);
		};
		add(version, version_line != SIZE_MAX ? e.origin[version_line] : LineOrigin{ -1, 0 });
		// integer operators, texelFetch2D and the ARB gradient lookups in #version 120 code (Iris
		// raises such code to a newer version; newer code gets the functions' later names below)
		if (vnum < 130 && caps_.extensions.count("GL_EXT_gpu_shader4"))
			add("#extension GL_EXT_gpu_shader4 : enable", LineOrigin{ -1, 0 });
		if (vnum < 130 && caps_.extensions.count("GL_ARB_shader_texture_lod"))
			add("#extension GL_ARB_shader_texture_lod : enable", LineOrigin{ -1, 0 });
		// layout(location = n) in code of a version before 3.30 (Iris raises such code to 3.30)
		if (vnum < 330 && caps_.extensions.count("GL_ARB_explicit_attrib_location"))
		{
			bool layout = false;
			for (const std::string &l : e.lines)
				layout = layout || (l.find("layout") != std::string::npos && l.find("location") != std::string::npos);
			if (layout)
				add("#extension GL_ARB_explicit_attrib_location : enable", LineOrigin{ -1, 0 });
		}
		for (const std::string &d : standard_defines(&p))
			add(d, LineOrigin{ -1, 0 });
		static const char *stage_names[6] = { "VERTEX", "GEOMETRY", "TESS_CONTROL", "TESS_EVALUATION", "FRAGMENT", "COMPUTE" };
		add(std::string("#define NIMBY3D_STAGE_") + stage_names[stage], LineOrigin{ -1, 0 });
		for (size_t i = 0; i < e.lines.size(); ++i)
			if (i != version_line)
				add(e.lines[i], e.origin[i]);
		// the conditionals, resolved with what the driver would define
		Preprocessor pp;
		pp.define("__VERSION__", std::to_string(vnum));
		pp.define("GL_compatibility_profile", "1");
		for (const std::string &x : caps_.extensions)
			pp.define(x, "1");
		std::vector<std::string> active;
		std::vector<LineOrigin> origin;
		std::string err;
		if (!pp.run(full, active, origin, err))
		{
			report.warnings.push_back(p.name + ": " + err + " — the driver's preprocessor is left to it");
			active = full.lines;
			origin = full.origin;
		}
		for (const std::string &w : pp.warnings)
			report.warnings.push_back(p.name + " (" + t.file + "): " + w);
		// the old names of lookup functions in code of a version that has their new names
		if (raised)
		{
			// `texture` the sampler (not texture() the function) is gtexture, as Iris names it
			bool in_block = false;
			for (std::string &l : active)
			{
				const bool was_block = in_block;
				Preprocessor::strip_comments(l, in_block);
				if (was_block)
					continue;
				std::string out;
				size_t i = 0;
				for (size_t at = l.find("texture"); at != std::string::npos; at = l.find("texture", at + 7))
				{
					const size_t end = at + 7;
					if ((at > 0 && is_ident(l[at - 1])) || (end < l.size() && is_ident(l[end])))
						continue;
					size_t k = end;
					while (k < l.size() && l[k] == ' ')
						++k;
					if (k < l.size() && l[k] == '(')
						continue; // the function
					const size_t c = l.find("//");
					if (c != std::string::npos && c < at)
						break;
					out += l.substr(i, at - i) + "gtexture";
					i = end;
				}
				l = out + l.substr(i);
			}
		}
		if (vnum >= 130)
		{
			// (and varying/attribute as in and out: `flat varying` is no declaration in GLSL 1.30 and later)
			std::vector<std::pair<const char *, const char *>> renames = { { "texelFetch2D", "texelFetch" }, { "texelFetch3D", "texelFetch" }, { "texture2DGradARB", "textureGrad" },
				{ "texture3DGradARB", "textureGrad" }, { "texture2DLodARB", "textureLod" }, { "texture3DLodARB", "textureLod" }, { "texture2DGrad", "textureGrad" } };
			if (stage == 0)
			{
				renames.push_back({ "attribute", "in" });
				renames.push_back({ "varying", "out" });
			}
			else if (stage == 4)
				renames.push_back({ "varying", "in" });
			bool in_block = false;
			for (std::string &l : active)
			{
				const bool was_block = in_block;
				Preprocessor::strip_comments(l, in_block);
				if (was_block || l.find("//") != std::string::npos || l.find("/*") != std::string::npos)
				{
					// only the code before any comment is touched
					const size_t c = std::min(l.find("//"), l.find("/*"));
					if (was_block || c == 0)
						continue;
					std::string code = l.substr(0, c), rest = l.substr(c);
					for (const auto &r : renames)
						code = replace_word(code, r.first, r.second);
					l = code + rest;
					continue;
				}
				for (const auto &r : renames)
					l = replace_word(l, r.first, r.second);
			}
		}
		// what Iris provides, declared where the program uses it without a declaration
		const bool vertex = stage == 0;
		const bool modern = vnum >= 130;
		struct Provided
		{
			const char *name, *decl;
			bool vertex_only;
		};
		static const Provided provided[] = {
			{ "vaPosition", "vec3 vaPosition", true }, { "vaColor", "vec4 vaColor", true }, { "vaUV0", "vec2 vaUV0", true },
			{ "vaUV1", "ivec2 vaUV1", true }, { "vaUV2", "ivec2 vaUV2", true }, { "vaNormal", "vec3 vaNormal", true },
			{ "modelViewMatrix", "mat4 modelViewMatrix", false }, { "modelViewMatrixInverse", "mat4 modelViewMatrixInverse", false },
			{ "projectionMatrix", "mat4 projectionMatrix", false }, { "projectionMatrixInverse", "mat4 projectionMatrixInverse", false },
			{ "normalMatrix", "mat3 normalMatrix", false }, { "textureMatrix", "mat4 textureMatrix", false }, { "chunkOffset", "vec3 chunkOffset", false },
			{ "entityId", "int entityId", false }, { "blockEntityId", "int blockEntityId", false }, { "renderStage", "int renderStage", false },
			{ "alphaTestRef", "float alphaTestRef", false },
		};
		// Iris's chunk fade-in (FADE_VARIABLE): every chunk here is fully in
		static const char *fade = "mc_chunkFade";
		std::vector<std::string> inject;
		for (const Provided &pr : provided)
		{
			if (pr.vertex_only && !vertex)
				continue;
			bool used = false, declared = false;
			bool in_block = false;
			for (const std::string &l : active)
			{
				const std::string code = Preprocessor::strip_comments(l, in_block);
				size_t at = code.find(pr.name);
				while (at != std::string::npos)
				{
					const size_t end = at + strlen(pr.name);
					if ((at == 0 || !is_ident(code[at - 1])) && (end >= code.size() || !is_ident(code[end])))
					{
						used = true;
						const std::vector<std::string> w = words(code.substr(0, at));
						for (const std::string &q : w)
							if (q == "uniform" || q == "in" || q == "attribute" || q == "out" || q == "varying" || starts_with(q, "layout"))
								declared = true;
						if (!w.empty() && (w.back() == "#define" || w.back() == "#undef"))
							declared = true;
					}
					at = code.find(pr.name, at + 1);
				}
				if (declared)
					break;
			}
			if (used && !declared)
				inject.push_back(std::string(pr.vertex_only ? (modern ? "in " : "attribute ") : "uniform ") + pr.decl + ";");
		}
		{
			bool used = false, in_block = false;
			for (const std::string &l : active)
			{
				const std::string code = Preprocessor::strip_comments(l, in_block);
				const size_t at = code.find(fade);
				if (at != std::string::npos && (at == 0 || !is_ident(code[at - 1])))
				{
					const std::vector<std::string> w = words(code.substr(0, at));
					bool decl = false;
					for (const std::string &q : w)
						decl = decl || q == "in" || q == "attribute" || q == "uniform" || q == "out";
					if (decl)
					{
						used = false;
						break;
					}
					used = true;
				}
			}
			if (used)
				inject.push_back(std::string("const float ") + fade + " = 1.0;");
		}
		// #version, then every #extension (they must come before any code, and the declarations
		// added here are code), then those declarations, then the rest
		t.text.clear();
		t.origin.clear();
		const auto put = [&](const std::string &l, LineOrigin o) {
			t.text += l + "\n";
			t.origin.push_back(o);
		};
		size_t first = 0;
		if (!active.empty() && starts_with(trim(active[0]), "#version"))
		{
			put(active[0], origin[0]);
			first = 1;
		}
		for (size_t i = first; i < active.size(); ++i)
			if (starts_with(trim(active[i]), "#extension"))
				put(active[i], origin[i]);
		for (const std::string &d : inject)
			put(d, LineOrigin{ -1, 0 });
		for (size_t i = first; i < active.size(); ++i)
			if (!starts_with(trim(active[i]), "#extension"))
				put(active[i], origin[i]);
	}

	// every whole-word `from` in `s` replaced by `to`
	static std::string replace_word(const std::string &s, const char *from, const char *to)
	{
		const size_t n = strlen(from);
		std::string out;
		size_t i = 0;
		for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + n))
		{
			if ((at > 0 && is_ident(s[at - 1])) || (at + n < s.size() && is_ident(s[at + n])))
				continue;
			out += s.substr(i, at - i) + to;
			i = at + n;
		}
		return out + s.substr(i);
	}

	void read_properties()
	{
		for (const PropLine &p : props.lines)
		{
			const std::string &k = p.key;
			const std::vector<std::string> w = words(p.value);
			if (starts_with(k, "blend."))
			{
				// blend.<program>[.<buffer>] = off | src dst srcA dstA
				std::string rest = k.substr(6), prog = rest, buf;
				const size_t dot = rest.rfind('.');
				if (dot != std::string::npos && colortex_index(rest.substr(dot + 1)) >= 0)
				{
					prog = rest.substr(0, dot);
					buf = rest.substr(dot + 1);
				}
				Blend b;
				b.set = true;
				if (w.size() == 1 && (w[0] == "off" || w[0] == "OFF"))
					b.off = true;
				else if (w.size() == 4 && parse_gl_enum(w[0], b.src) && parse_gl_enum(w[1], b.dst) && parse_gl_enum(w[2], b.src_a) && parse_gl_enum(w[3], b.dst_a))
					;
				else
				{
					report.warnings.push_back("shaders.properties:" + std::to_string(p.line) + ": a blend mode that cannot be read: " + p.value);
					continue;
				}
				for (ProgramDef &pd : programs)
					if (pd.name == prog || pd.name == strip_world(prog))
					{
						if (buf.empty())
							pd.blend = b;
						else
							pd.buffer_blend[colortex_index(buf)] = b;
					}
			}
			else if (starts_with(k, "alphaTest."))
			{
				AlphaTestRule a;
				a.set = true;
				if (w.size() == 1 && (w[0] == "off" || w[0] == "false"))
					a.off = true;
				else if (w.size() == 2 && parse_gl_enum(w[0], a.func))
					a.ref = float(atof(w[1].c_str()));
				else
					continue;
				for (ProgramDef &pd : programs)
					if (pd.name == strip_world(k.substr(10)))
						pd.alpha = a;
			}
			else if (starts_with(k, "scale."))
			{
				for (ProgramDef &pd : programs)
					if (pd.name == strip_world(k.substr(6)))
						for (size_t i = 0; i < w.size() && i < 3; ++i)
							pd.scale[i] = float(atof(w[i].c_str()));
			}
			else if (starts_with(k, "flip."))
			{
				const std::string rest = k.substr(5);
				const size_t dot = rest.rfind('.');
				if (dot == std::string::npos)
					continue;
				const int b = colortex_index(rest.substr(dot + 1));
				for (ProgramDef &pd : programs)
					if (b >= 0 && pd.name == strip_world(rest.substr(0, dot)))
						pd.flip[b] = p.value == "true";
			}
			else if (starts_with(k, "size.buffer."))
			{
				const int b = colortex_index(k.substr(12));
				if (b < 0 || w.size() < 2)
					continue;
				const float x = float(atof(w[0].c_str())), y = float(atof(w[1].c_str()));
				buffers[b].relative = x <= 2.0f && y <= 2.0f; // a share of the screen; larger: pixels
				buffers[b].size[0] = x;
				buffers[b].size[1] = y;
			}
			else if (k == "texture.noise")
				noise_path = p.value;
			else if (starts_with(k, "texture.") || starts_with(k, "customTexture."))
			{
				TextureRef t;
				t.line = p.line;
				if (starts_with(k, "customTexture."))
				{
					t.stage = "*";
					t.sampler = k.substr(14);
				}
				else
				{
					const std::string rest = k.substr(8);
					const size_t dot = rest.find('.');
					if (dot == std::string::npos)
						continue;
					t.stage = rest.substr(0, dot);
					t.sampler = rest.substr(dot + 1);
					const size_t d2 = t.sampler.find('.');
					if (d2 != std::string::npos)
					{
						report.warnings.push_back("shaders.properties:" + std::to_string(p.line) + ": " + k + " — the suffix after the sampler name is not understood; bound to " + t.sampler.substr(0, d2));
						t.sampler = t.sampler.substr(0, d2);
					}
				}
				if (w.empty())
					continue;
				t.path = w[0];
				if (w.size() >= 2)
				{
					// raw: path TARGET internal dims... pixelFormat type
					t.raw = true;
					GLenum target = GL_TEXTURE_2D, fmt = GL_RGBA, type = GL_UNSIGNED_BYTE, internal = GL_RGBA8, f2, t2;
					const bool known = parse_gl_enum(w[1], target);
					if (w.size() >= 3)
						parse_gl_format(w[2], internal, f2, t2);
					if (!known || (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D && target != GL_TEXTURE_3D && target != GL_TEXTURE_RECTANGLE))
					{
						report.warnings.push_back("shaders.properties:" + std::to_string(p.line) + ": " + k + " — " + w[1] + " is no texture target: TEXTURE_2D");
						target = GL_TEXTURE_2D;
					}
					const int ndims = target == GL_TEXTURE_3D ? 3 : (target == GL_TEXTURE_1D ? 1 : 2);
					// (0 or less: no size, refused when it is loaded; the runtime checks them against the limits)
					for (int d = 0; d < ndims && size_t(3 + d) < w.size(); ++d)
						t.dims[d] = parse_int(w[size_t(3 + d)].c_str(), 0, 1 << 30);
					for (int d = ndims; d < 3; ++d)
						t.dims[d] = 1;
					if (size_t(3 + ndims) < w.size())
						parse_gl_enum(w[size_t(3 + ndims)], fmt);
					if (size_t(4 + ndims) < w.size())
						parse_gl_enum(w[size_t(4 + ndims)], type);
					t.target = target;
					t.internal = internal;
					t.format = fmt;
					t.type = type;
				}
				textures.push_back(t);
			}
			else if (starts_with(k, "image."))
			{
				// image.name = sampler format internalFormat pixelType clear relative x y [z]
				ImageDef im;
				im.name = k.substr(6);
				im.line = p.line;
				if (w.size() < 7)
				{
					report.warnings.push_back("shaders.properties:" + std::to_string(p.line) + ": an image line with too few words: " + p.value);
					continue;
				}
				im.sampler = w[0] == "none" ? std::string() : w[0];
				GLenum f2, t2;
				parse_gl_enum(w[1], im.format);
				if (!parse_gl_format(w[2], im.internal, f2, t2))
					report.warnings.push_back("shaders.properties:" + std::to_string(p.line) + ": image format " + w[2] + " not known");
				parse_gl_enum(w[3], im.type);
				im.clear = w[4] == "true";
				im.relative = w[5] == "true";
				for (size_t i = 6; i < w.size() && i < 9; ++i)
					im.size[i - 6] = float(atof(w[i].c_str()));
				// a later line for the same image (in another #if branch) replaces it
				bool replaced = false;
				for (ImageDef &old : images)
					if (old.name == im.name)
					{
						old = im;
						replaced = true;
					}
				if (!replaced)
					images.push_back(im);
			}
			else if (starts_with(k, "bufferObject."))
			{
				BufferObjectDef b;
				b.index = parse_int(k.substr(13).c_str(), -1, 1 << 20);
				b.line = p.line;
				if (w.empty())
					continue;
				const long long bytes = strtoll(w[0].c_str(), nullptr, 10);
				if (b.index < 0 || bytes < 0)
				{
					// (a negative size was a size_t of nearly 2^64)
					report.warnings.push_back("shaders.properties:" + std::to_string(p.line) + ": " + k + " = " + p.value + " — not a buffer index and size: left out");
					continue;
				}
				b.bytes = size_t(bytes);
				if (w.size() >= 4 && w[1] == "true")
				{
					b.relative = true;
					b.scale[0] = float(atof(w[2].c_str()));
					b.scale[1] = float(atof(w[3].c_str()));
				}
				buffer_objects.push_back(b);
			}
			else if (starts_with(k, "uniform.") || starts_with(k, "variable."))
			{
				CustomUniformDef u;
				u.variable = starts_with(k, "variable.");
				const std::string rest = k.substr(u.variable ? 9 : 8);
				const size_t dot = rest.find('.');
				if (dot == std::string::npos)
					continue;
				u.type = rest.substr(0, dot);
				u.name = rest.substr(dot + 1);
				u.text = p.value;
				u.line = p.line;
				std::string e;
				auto node = ExprParser::parse(p.value, e);
				if (!node)
				{
					report.warnings.push_back("shaders.properties:" + std::to_string(p.line) + ": custom uniform " + u.name + " cannot be read (" + e + "): it stays 0");
					continue;
				}
				u.expr = std::shared_ptr<ExprNode>(node.release());
				uniforms.push_back(std::move(u));
			}
			else if (k == "shadowTerrain")
				shadow.terrain = p.value != "false";
			else if (k == "shadowTranslucent")
				shadow.translucent = p.value != "false";
			else if (k == "shadowEntities")
				shadow.entities = p.value != "false";
			else if (k == "shadowBlockEntities")
				shadow.block_entities = p.value != "false";
			else if (k == "sun")
				sun = p.value != "false";
			else if (k == "moon")
				moon = p.value != "false";
			else if (k == "stars")
				stars = p.value != "false";
			else if (k == "clouds")
				clouds = p.value;
			else if (k == "separateAo")
				separate_ao = p.value == "true";
			else if (k == "oldLighting")
				old_lighting = p.value == "true";
			else if (k == "rain.depth")
				rain_depth = p.value == "true";
			else if (k == "shadow.enabled" && p.value == "false")
				shadow.enabled = false;
			else if (starts_with(k, "dh") || starts_with(k, "dhShadow"))
				report.notes.push_back("shaders.properties:" + std::to_string(p.line) + ": " + k + " is for Distant Horizons, which this scene does not have: ignored");
		}
	}
	std::string strip_world(const std::string &prog) const
	{
		const size_t slash = prog.find('/');
		if (slash == std::string::npos)
			return prog;
		return prog.substr(0, slash + 1) == world || world.empty() ? prog.substr(slash + 1) : std::string("\x01"); // another world's: matches nothing
	}

	// the directives in the active lines of every program
	void read_directives()
	{
		for (ProgramDef &p : programs)
		{
			if (!p.enabled)
				continue;
			for (int s = 0; s < 6; ++s)
			{
				if (!p.has[size_t(s)])
					continue;
				Preprocessor pp;
				Expanded e;
				e.lines = split_lines(p.stage[size_t(s)].text);
				e.origin = p.stage[size_t(s)].origin;
				e.origin.resize(e.lines.size());
				std::vector<std::string> active;
				std::vector<LineOrigin> origin;
				std::string err;
				if (!pp.run(e, active, origin, err))
				{
					report.warnings.push_back(p.name + ": " + err);
					continue;
				}
				for (size_t i = 0; i < active.size(); ++i)
					scan_line(p, s, active[i], pp);
			}
			if (!p.compute && p.draw_buffers.empty())
				p.draw_buffers = default_draw_buffers(p); // (a shadow program's are shadowcolor buffers)
		}
	}
	std::vector<int> default_draw_buffers(const ProgramDef &p) const
	{
		// No directive: as many buffers as gl_FragData[n] reaches, from colortex0. Only in code (not
		// comments), and an n that is no buffer is left out: gl_FragData[2000000000] in a comment
		// made a list of two billion buffers.
		int top = 0;
		bool in_block = false;
		for (const std::string &l : split_lines(p.stage[4].text))
		{
			const std::string t = Preprocessor::strip_comments(l, in_block);
			for (size_t at = t.find("gl_FragData["); at != std::string::npos; at = t.find("gl_FragData[", at + 1))
			{
				const int n = parse_int(t.c_str() + at + 12, -1, 1 << 20);
				if (n >= 0 && n < kColorTex)
					top = std::max(top, n);
			}
		}
		std::vector<int> d;
		for (int i = 0; i <= top; ++i)
			d.push_back(i);
		return d;
	}
	// a value from a const line: a literal or a macro (the format names are words, not macros)
	static std::string const_value(const std::string &raw, const Preprocessor &pp)
	{
		return trim(pp.expand(raw));
	}
	void scan_line(ProgramDef &p, int stage, const std::string &line, const Preprocessor &pp)
	{
		// RENDERTARGETS: 0,1,2  /  DRAWBUFFERS:012 (inside a comment)
		size_t at = line.find("RENDERTARGETS:");
		if (at != std::string::npos && stage == 4)
		{
			std::vector<int> b;
			std::string cur;
			for (size_t i = at + 14; i < line.size(); ++i)
			{
				const char c = line[i];
				if (std::isdigit(static_cast<unsigned char>(c)))
					cur += c;
				else if (c == ',' || c == ' ' || c == '*')
				{
					if (!cur.empty())
						b.push_back(parse_int(cur.c_str(), 0, 1 << 20));
					cur.clear();
					if (c == '*')
						break;
				}
				else
					break;
				if (b.size() > 64)
					break; // (no program writes more: the runtime refuses more than 8)
			}
			if (!cur.empty())
				b.push_back(parse_int(cur.c_str(), 0, 1 << 20));
			p.draw_buffers = b;
			p.draw_directive = true;
		}
		at = line.find("DRAWBUFFERS:");
		if (at != std::string::npos && stage == 4)
		{
			std::vector<int> b;
			for (size_t i = at + 12; i < line.size() && std::isdigit(static_cast<unsigned char>(line[i])); ++i)
				b.push_back(line[i] - '0');
			p.draw_buffers = b;
			p.draw_directive = true;
		}
		// layout(local_size_x = 8, local_size_y = 8) in;
		at = line.find("local_size_x");
		if (at != std::string::npos && stage == 5)
		{
			bool in_block = false;
			const std::string l = pp.expand(Preprocessor::strip_comments(line, in_block));
			for (int k = 0; k < 3; ++k)
			{
				const char *key = k == 0 ? "local_size_x" : (k == 1 ? "local_size_y" : "local_size_z");
				const size_t q = l.find(key);
				if (q != std::string::npos)
				{
					const size_t eq = l.find('=', q);
					if (eq != std::string::npos)
						p.local_size[k] = parse_int(l.c_str() + eq + 1, 1, 1 << 16);
				}
			}
		}
		// const declarations (also inside comments, as packs write them)
		const size_t c = line.find("const ");
		if (c == std::string::npos)
			return;
		const std::string rest = line.substr(c + 6);
		// split on the '=' first: "const int shadowMapResolution=4096;" has no blank round it
		const size_t eq = rest.find('='), semi = rest.find(';');
		if (eq == std::string::npos || semi == std::string::npos || semi < eq)
			return;
		const std::vector<std::string> lhs = words(rest.substr(0, eq));
		if (lhs.size() < 2)
			return; // a type and a name
		const std::string nm = lhs.back();
		const std::string raw = trim(rest.substr(eq + 1, semi - eq - 1));
		const std::string v = const_value(raw, pp);
		const auto num = [&]() { return float(atof(v.c_str())); };
		const auto boolean = [&]() { return v == "true" || v == "1"; };
		const auto vec = [&](float *out, int n) {
			const size_t lp = v.find('('), rp = v.rfind(')');
			if (lp == std::string::npos || rp == std::string::npos)
			{
				for (int i = 0; i < n; ++i)
					out[i] = num();
				return;
			}
			std::string inner = v.substr(lp + 1, rp - lp - 1);
			std::vector<float> f;
			std::string cur;
			for (char ch : inner + ",")
			{
				if (ch == ',')
				{
					f.push_back(float(atof(trim(cur).c_str())));
					cur.clear();
				}
				else
					cur += ch;
			}
			for (int i = 0; i < n; ++i)
				out[i] = f.empty() ? 0.0f : f[std::min(size_t(i), f.size() - 1)];
		};
		// colortexNFormat / colortexNClear / colortexNClearColor / colortexNMipmapEnabled (and the old names)
		for (int b = 0; b < kColorTex; ++b)
		{
			static const char *legacy[] = { "gcolor", "gdepth", "gnormal", "composite", "gaux1", "gaux2", "gaux3", "gaux4" };
			const std::string base1 = "colortex" + std::to_string(b), base2 = b < 8 ? legacy[b] : "";
			for (const std::string &base : { base1, base2 })
			{
				if (base.empty() || !starts_with(nm, base.c_str()))
					continue;
				const std::string suffix = nm.substr(base.size());
				if (suffix == "Format")
					buffers[b].format = v;
				else if (suffix == "Clear")
					buffers[b].clear = boolean();
				else if (suffix == "ClearColor")
				{
					vec(buffers[b].clear_color, 4);
					buffers[b].clear_color_set = true;
				}
				else if (suffix == "MipmapEnabled")
					buffers[b].mipmap = buffers[b].mipmap || boolean();
			}
		}
		for (int b = 0; b < kShadowColor; ++b)
		{
			const std::string base = "shadowcolor" + std::to_string(b);
			if (!starts_with(nm, base.c_str()))
				continue;
			const std::string suffix = nm.substr(base.size());
			if (suffix == "Format")
				shadow.color[b].format = v;
			else if (suffix == "Clear")
				shadow.color[b].clear = boolean();
			else if (suffix == "ClearColor")
			{
				vec(shadow.color[b].clear_color, 4);
				shadow.color[b].clear_color_set = true;
			}
			else if (suffix == "MipmapEnabled" || suffix == "Mipmap")
				shadow.color[b].mipmap = boolean();
		}
		if (nm == "shadowMapResolution")
			shadow.resolution = saturate_int(num(), 16, 1 << 20); // (the runtime refuses one past the texture limit)
		else if (nm == "shadowDistance")
			shadow.distance = num();
		else if (nm == "shadowDistanceRenderMul")
			shadow.render_mul = num();
		else if (nm == "shadowIntervalSize")
			shadow.interval = num();
		else if (nm == "sunPathRotation")
			shadow.sun_path_rotation = num();
		else if (nm == "shadowHardwareFiltering")
			shadow.hardware_filtering[0] = shadow.hardware_filtering[1] = boolean();
		else if (nm == "shadowHardwareFiltering0" || nm == "shadowtex0HardwareFiltering")
			shadow.hardware_filtering[0] = boolean();
		else if (nm == "shadowHardwareFiltering1" || nm == "shadowtex1HardwareFiltering")
			shadow.hardware_filtering[1] = boolean();
		else if (nm == "shadowtex0Mipmap" || nm == "shadowtexMipmap")
			shadow.mipmap[0] = boolean();
		else if (nm == "shadowtex1Mipmap")
			shadow.mipmap[1] = boolean();
		else if (nm == "shadowtex0Nearest" || nm == "shadowtexNearest")
			shadow.nearest[0] = boolean();
		else if (nm == "shadowtex1Nearest")
			shadow.nearest[1] = boolean();
		else if (nm == "noiseTextureResolution")
			noise_resolution = saturate_int(num(), 1, 1 << 20); // (the runtime holds it to what it makes)
		else if (nm == "eyeBrightnessHalflife")
			eye_brightness_half_life = num();
		else if (nm == "centerDepthHalflife")
			center_depth_half_life = num();
		else if (nm == "wetnessHalflife")
			wetness_half_life = num();
		else if (nm == "drynessHalflife")
			dryness_half_life = num();
		else if (nm == "ambientOcclusionLevel")
			ambient_occlusion_level = num();
		else if (nm == "workGroups" && stage == 5)
		{
			float g[3];
			vec(g, 3);
			for (int k = 0; k < 3; ++k)
				p.work_groups[k] = saturate_int(g[k], 1, 1 << 30); // (the runtime's watchdog limits the product)
			p.has_work_groups = true;
		}
		else if (nm == "workGroupsRender" && stage == 5)
		{
			vec(p.work_groups_render, 2);
			p.has_work_groups_render = true;
		}
	}
	void mark_used_buffers()
	{
		for (ProgramDef &p : programs)
		{
			if (!p.enabled)
				continue;
			for (int b : p.draw_buffers)
				if (b >= 0 && b < kColorTex)
					buffers[b].used = true;
			for (int s = 0; s < 6; ++s)
			{
				if (!p.has[size_t(s)])
					continue;
				const std::string &t = p.stage[size_t(s)].text;
				for (int b = 0; b < kColorTex; ++b)
				{
					const std::string n = "colortex" + std::to_string(b);
					size_t at = t.find(n);
					while (at != std::string::npos)
					{
						const size_t e = at + n.size();
						if ((at == 0 || !is_ident(t[at - 1])) && (e >= t.size() || !std::isdigit(static_cast<unsigned char>(t[e]))))
						{
							buffers[b].used = true;
							break;
						}
						at = t.find(n, at + 1);
					}
				}
				static const char *legacy[] = { "gcolor", "gdepth", "gnormal", "composite", "gaux1", "gaux2", "gaux3", "gaux4" };
				for (int b = 0; b < 8; ++b)
					if (t.find(std::string("uniform sampler2D ") + legacy[b]) != std::string::npos)
						buffers[b].used = true;
			}
		}
		buffers[0].used = true; // the scene's colour is always there
	}
};
} // namespace n3d::iris
