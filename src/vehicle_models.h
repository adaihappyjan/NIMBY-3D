// Vehicles with models of their own. A train mod may carry, beside its mod.txt, a folder
// nimby3d/ with a manifest.json that names, for some of its units (by their id), a model in
// three levels of detail, each a GOV2 file: materials, and parts (a parent each, earlier in the
// list, and a translation from it) made of triangles, metres, +X the front, +Y up, +Z right,
// the origin at the middle of the vehicle on the rail head. A part may be a door leaf that slides
// along an axis when its side's doors open. The layout is the one the pack's README gives (it was
// written for this add-on); its rules are kept: the schema and the native format must be the
// ones known, the source Workshop item the mod's own, every path a plain file name beside the
// manifest, every file's SHA-256 the one the manifest gives. A model that fails any of it is not
// used (the vehicle keeps the generic model trains.h builds).
//
// What is kept of a model is what the GPU draws: its vertices in the rest pose (each part moved
// by its parents' translations), each with its material's colour and light, and, for a door
// leaf, which side it is on and how far it slides; the triangles of opaque materials first, then
// those of glass. Pure C++.
//
// A level's materials may be painted with textures (model_textures.h): its entry in the manifest
// then has a list, `textures`, of which material takes which PNG file of the folder - by its plain
// name and its SHA-256, as a model's files are named -, how the texture goes on past its edges
// (`wrap_s`, `wrap_t`: repeat, clamp or mirror; repeat if not said) and, if it is not the material's
// own colour, the colour the texture is multiplied with (`factor`: red, green, blue and opacity, 0
// to 1, as the GOV2 file has its colours). The GOV2 files are as they are without textures, and a
// reader that does not know the list (add-on 0.1.1) draws the materials' plain colours. So does
// this one, for the material it was for, when a texture is missing, broken or more than is kept:
// the model is used all the same, and what was wrong is told (VehicleIssue).
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "health.h" // one_line
#include "model_textures.h"

namespace n3d
{
// How much of the packs is read and kept. The packs this was written with: a manifest of 25 KB for 13
// models, a model's three levels 1.4 MB for the GPU, its finest 13 thousand triangles, 13 m from its
// middle at most. Far past that a pack is broken, or written to do harm: what a limit turns down is
// not used and noted (VehicleLibrary::notes), and the vehicle keeps the generic model.
constexpr size_t kManifestBytes = size_t(1) << 20;        // a manifest.json
constexpr size_t kManifestModels = 512;                   // the models one manifest names
constexpr size_t kModelIdBytes = 256;                     // a unit's id (rollingstock.h keeps none longer)
constexpr double kModelLengthLeast = 0.1, kModelLengthMost = 1000.0; // a model's length_m (the car's sprite is that many model metres long: next to none would stretch it without end)
constexpr float kGovReach = 500.f;                        // metres from the model's origin, a part's place and a vertex from its part's
constexpr double kModelReachLengths = 2.0;                // how many times its length_m a model may reach from its middle, along its length (a model as long as it says reaches half)
constexpr uint64_t kLibraryReadBytes = uint64_t(2) << 30; // files read, all packs together
constexpr uint64_t kLibraryKeptBytes = uint64_t(1) << 30; // what is kept of them for the GPU, all packs together
constexpr size_t kLibraryModels = 20000;                  // models kept, all packs together (the lists keep no more units: rollingstock.h, kStockUnits)
constexpr size_t kLibraryNotes = 2000;
// The triangles of the vehicles' own models in one picture (ModelBudget, below): each level of a model
// may have a million, and 400 cars are drawn with models; that many - again for each shadow map - no
// card draws in a frame's time, and one that gives up is the game's end. (400 cars at the finest level
// of the heaviest pack above are 5 million: no picture of those packs is drawn otherwise for this.)
constexpr uint64_t kModelFrameTriangles = 8000000;

// Pick a resident LOD without assuming that LOD0 uploaded successfully. Prefer
// the requested level, then cheaper geometry, then finer geometry. -1 means
// keep the generic vehicle rather than suppressing it for an undrawable model.
inline int resident_model_lod(unsigned resident, int requested)
{
	requested = std::clamp(requested, 0, 2);
	for (int i = requested; i < 3; ++i) if (resident & (1u << i)) return i;
	for (int i = requested - 1; i >= 0; --i) if (resident & (1u << i)) return i;
	return -1;
}
// ---------------------------------------------------------------- a little JSON
struct JsonValue
{
	enum Kind { null_v, bool_v, number_v, string_v, array_v, object_v } kind = null_v;
	bool b = false;
	double num = 0;
	std::string str;
	std::vector<JsonValue> items;
	std::vector<std::pair<std::string, JsonValue>> fields;

	const JsonValue *get(const char *key) const
	{
		if (kind != object_v)
			return nullptr;
		for (const auto &f : fields)
			if (f.first == key)
				return &f.second;
		return nullptr;
	}
	std::string text(const char *key) const
	{
		const JsonValue *v = get(key);
		return v != nullptr && v->kind == string_v ? v->str : std::string();
	}
	double number(const char *key, double fallback) const
	{
		const JsonValue *v = get(key);
		return v != nullptr && v->kind == number_v ? v->num : fallback;
	}
};

class JsonParser
{
public:
	JsonParser(const char *text, size_t n) : p_(text), e_(text + n) {}
	bool parse(JsonValue &out)
	{
		if (!value(out, 0))
			return false;
		space();
		return p_ == e_;
	}

private:
	const char *p_, *e_;
	void space()
	{
		while (p_ < e_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\n' || *p_ == '\r'))
			++p_;
	}
	bool literal(const char *w)
	{
		const size_t n = strlen(w);
		if (size_t(e_ - p_) < n || memcmp(p_, w, n) != 0)
			return false;
		p_ += n;
		return true;
	}
	bool string(std::string &out)
	{
		if (p_ >= e_ || *p_ != '"')
			return false;
		++p_;
		while (p_ < e_ && *p_ != '"')
		{
			char c = *p_++;
			if (c == '\\')
			{
				if (p_ >= e_)
					return false;
				const char x = *p_++;
				if (x == 'n') c = '\n';
				else if (x == 't') c = '\t';
				else if (x == 'r') c = '\r';
				else if (x == 'b') c = '\b';
				else if (x == 'f') c = '\f';
				else if (x == 'u')
				{
					if (e_ - p_ < 4)
						return false;
					unsigned cp = 0;
					for (int k = 0; k < 4; ++k)
					{
						const char h = *p_++;
						cp = cp * 16 + unsigned(h >= '0' && h <= '9' ? h - '0' : (h >= 'a' && h <= 'f' ? h - 'a' + 10 : (h >= 'A' && h <= 'F' ? h - 'A' + 10 : 0)));
					}
					// as UTF-8 (a lone surrogate half is kept as it is)
					if (cp < 0x80) out += char(cp);
					else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 63)); }
					else { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 63)); out += char(0x80 | (cp & 63)); }
					continue;
				}
				else
					c = x; // \" \\ \/
			}
			out += c;
		}
		if (p_ >= e_)
			return false;
		++p_;
		return true;
	}
	bool value(JsonValue &v, int depth)
	{
		if (depth > 64)
			return false;
		space();
		if (p_ >= e_)
			return false;
		const char c = *p_;
		if (c == '{')
		{
			++p_;
			v.kind = JsonValue::object_v;
			space();
			if (p_ < e_ && *p_ == '}') { ++p_; return true; }
			while (true)
			{
				space();
				std::string key;
				if (!string(key))
					return false;
				space();
				if (p_ >= e_ || *p_ != ':')
					return false;
				++p_;
				JsonValue item;
				if (!value(item, depth + 1))
					return false;
				v.fields.emplace_back(std::move(key), std::move(item));
				space();
				if (p_ < e_ && *p_ == ',') { ++p_; continue; }
				if (p_ < e_ && *p_ == '}') { ++p_; return true; }
				return false;
			}
		}
		if (c == '[')
		{
			++p_;
			v.kind = JsonValue::array_v;
			space();
			if (p_ < e_ && *p_ == ']') { ++p_; return true; }
			while (true)
			{
				JsonValue item;
				if (!value(item, depth + 1))
					return false;
				v.items.push_back(std::move(item));
				space();
				if (p_ < e_ && *p_ == ',') { ++p_; continue; }
				if (p_ < e_ && *p_ == ']') { ++p_; return true; }
				return false;
			}
		}
		if (c == '"')
		{
			v.kind = JsonValue::string_v;
			return string(v.str);
		}
		if (literal("true")) { v.kind = JsonValue::bool_v; v.b = true; return true; }
		if (literal("false")) { v.kind = JsonValue::bool_v; v.b = false; return true; }
		if (literal("null")) { v.kind = JsonValue::null_v; return true; }
		// a number (strchr also finds the string's own end: a NUL byte is not part of one)
		const char *start = p_;
		while (p_ < e_ && *p_ != 0 && strchr("+-0123456789.eE", *p_) != nullptr)
			++p_;
		if (p_ == start)
			return false;
		v.kind = JsonValue::number_v;
		v.num = number(start, p_);
		return true;
	}
	// The number at the start of [b, e) with a '.' for its decimal point, whatever the C runtime's
	// locale is (strtod follows it: under a German one "1.5" was read as 1). 0 if none is there; one
	// too large for a double comes out infinite, as strtod had it.
	static double number(const char *b, const char *e)
	{
		if (b < e && *b == '+')
			++b;
		double x = 0;
		const std::from_chars_result r = std::from_chars(b, e, x);
		if (r.ec == std::errc::result_out_of_range)
		{
			// (too large or too small: which, by the exponent's sign)
			const char *ex = b;
			while (ex < e && *ex != 'e' && *ex != 'E')
				++ex;
			const bool tiny = ex + 1 < e && ex[1] == '-';
			x = tiny ? 0.0 : (*b == '-' ? -HUGE_VAL : HUGE_VAL);
		}
		else if (r.ec != std::errc())
			x = 0;
		return x;
	}
};

// ---------------------------------------------------------------- SHA-256
inline std::string sha256_hex(const uint8_t *data, size_t n)
{
	static const uint32_t K[64] = {
		0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
		0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
		0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
		0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
	uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
	const auto rotr = [](uint32_t x, int r) { return (x >> r) | (x << (32 - r)); };
	const uint64_t bits = uint64_t(n) * 8;
	const size_t total = ((n + 9 + 63) / 64) * 64;
	uint8_t block[64];
	for (size_t off = 0; off < total; off += 64)
	{
		for (size_t k = 0; k < 64; ++k)
		{
			const size_t at = off + k;
			uint8_t b = 0;
			if (at < n) b = data[at];
			else if (at == n) b = 0x80;
			else if (at >= total - 8) b = uint8_t(bits >> (8 * (total - 1 - at)));
			block[k] = b;
		}
		uint32_t w[64];
		for (int t = 0; t < 16; ++t)
			w[t] = (uint32_t(block[t * 4]) << 24) | (uint32_t(block[t * 4 + 1]) << 16) | (uint32_t(block[t * 4 + 2]) << 8) | uint32_t(block[t * 4 + 3]);
		for (int t = 16; t < 64; ++t)
		{
			const uint32_t s0 = rotr(w[t - 15], 7) ^ rotr(w[t - 15], 18) ^ (w[t - 15] >> 3), s1 = rotr(w[t - 2], 17) ^ rotr(w[t - 2], 19) ^ (w[t - 2] >> 10);
			w[t] = w[t - 16] + s0 + w[t - 7] + s1;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int t = 0; t < 64; ++t)
		{
			const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25), ch = (e & f) ^ (~e & g), t1 = hh + S1 + ch + K[t] + w[t];
			const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22), mj = (a & b) ^ (a & c) ^ (b & c), t2 = S0 + mj;
			hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
	}
	char out[65];
	for (int k = 0; k < 8; ++k)
		snprintf(out + k * 8, 9, "%08x", h[k]);
	return std::string(out, 64);
}

// ---------------------------------------------------------------- GOV2
struct GovMaterial
{
	std::string name;
	float rgba[4] = { 1, 1, 1, 1 }, metallic = 0, roughness = 1, emissive[3] = { 0, 0, 0 };
	bool blend = false, double_sided = false;
};
struct GovPrimitive
{
	uint32_t material = 0;
	std::vector<float> verts; // per vertex: position 3, normal 3, uv 2
	std::vector<uint32_t> idx;
};
struct GovPart
{
	std::string name, role;
	int32_t parent = -1;
	float t[3] = { 0, 0, 0 };
	uint32_t door_side = 0;
	float slide[3] = { 0, 0, 0 }, travel = 0, open_s = 0, close_s = 0, axis[3] = { 0, 0, 0 }, radius = 0;
	std::vector<GovPrimitive> prims;
};
struct GovModel
{
	uint32_t version = 0;
	std::vector<GovMaterial> materials;
	std::vector<GovPart> parts;
};

// Reads a GOV2 file (GOV1 too: it has no rig). False, with the reason, on anything amiss: `why` in
// words for the log, `code` the same as a name that stays as it is (the health lines' issue codes,
// health.h; each is the reason beside it below).
inline bool gov_decode(const std::vector<uint8_t> &bytes, GovModel &m, std::string &why, const char *&code)
{
	size_t at = 0;
	bool ok = true;
	const auto fail = [&](const char *c, const char *w) { if (ok) { why = w; code = c; } ok = false; return false; };
	const auto u32 = [&]() -> uint32_t {
		if (!ok || bytes.size() - at < 4) { fail("gov_truncated", "truncated"); return 0; }
		const uint32_t v = uint32_t(bytes[at]) | (uint32_t(bytes[at + 1]) << 8) | (uint32_t(bytes[at + 2]) << 16) | (uint32_t(bytes[at + 3]) << 24);
		at += 4;
		return v;
	};
	const auto f32 = [&]() -> float {
		const uint32_t b = u32();
		float v;
		memcpy(&v, &b, 4);
		if (ok && !std::isfinite(v)) { fail("gov_not_finite", "a number that is not finite"); return 0; }
		return v;
	};
	const auto text = [&]() -> std::string {
		const uint32_t n = u32();
		if (!ok) return std::string();
		if (n > 4096 || n > bytes.size() - at) { fail("gov_name_too_long", "a name too long"); return std::string(); }
		std::string s(reinterpret_cast<const char *>(bytes.data() + at), n);
		at += n;
		return s;
	};
	if (bytes.size() > (size_t(64) << 20))
		return fail("gov_too_large", "larger than 64 MB");
	const uint32_t magic = u32();
	if (magic != 0x31564f47u && magic != 0x32564f47u)
		return fail("gov_bad_magic", "not GOV1 or GOV2");
	m = GovModel();
	m.version = magic == 0x32564f47u ? 2 : 1;
	const uint32_t nm = u32(), np = u32();
	if (!ok || nm == 0 || nm > 256 || np == 0 || np > 4096)
		return fail("gov_counts", "material or part count out of range");
	for (uint32_t i = 0; i < nm && ok; ++i)
	{
		GovMaterial a;
		a.name = text();
		for (float &f : a.rgba) f = f32();
		a.metallic = f32(); a.roughness = f32();
		for (float f : a.rgba)
			if (f < 0 || f > 1) return fail("gov_colour", "a colour out of range");
		if (a.metallic < 0 || a.metallic > 1 || a.roughness < 0 || a.roughness > 1)
			return fail("gov_material", "metallic or roughness out of range");
		if (m.version == 2)
		{
			for (float &f : a.emissive)
			{
				f = f32();
				if (f < 0 || f > 1) return fail("gov_emission", "emission out of range");
			}
			const uint32_t blend = u32(), two = u32();
			if (blend > 1 || two > 1) return fail("gov_material_flags", "material flags out of range");
			a.blend = blend != 0; a.double_sided = two != 0;
		}
		m.materials.push_back(a);
	}
	size_t total_v = 0, total_i = 0;
	std::vector<std::array<float, 3>> origin(np); // each part's place: its parents' translations and its own (as bake_model adds them)
	for (uint32_t i = 0; i < np && ok; ++i)
	{
		GovPart p;
		p.name = text();
		const uint32_t parent = u32();
		if (parent != 0xffffffffu && parent >= i)
			return fail("gov_parent_order", "a parent after its child");
		p.parent = parent == 0xffffffffu ? -1 : int32_t(parent);
		for (float &f : p.t) f = f32();
		// (finite is not enough: a part - or, below, a vertex - further off than any vehicle reaches is no
		// vehicle's, and numbers near the largest a float holds do not survive being added up and scaled)
		for (size_t k = 0; k < 3; ++k)
		{
			origin[i][k] = p.t[k] + (p.parent >= 0 ? origin[size_t(p.parent)][k] : 0.f);
			if (ok && !(std::fabs(origin[i][k]) <= kGovReach))
				return fail("gov_part_too_far", "a part too far from the model's origin");
		}
		if (m.version == 2)
		{
			p.role = text();
			p.door_side = u32();
			for (float &f : p.slide) f = f32();
			p.travel = f32(); p.open_s = f32(); p.close_s = f32();
			for (float &f : p.axis) f = f32();
			p.radius = f32();
			const float sn = p.slide[0] * p.slide[0] + p.slide[1] * p.slide[1] + p.slide[2] * p.slide[2];
			const float rn = p.axis[0] * p.axis[0] + p.axis[1] * p.axis[1] + p.axis[2] * p.axis[2];
			if (p.door_side > 2 || p.travel < 0 || p.travel > 2 || p.radius < 0 || p.radius > 3)
				return fail("gov_rig", "rig values out of range");
			if (p.role == "door_leaf" && (p.door_side == 0 || std::fabs(sn - 1) > 0.002f || p.travel <= 0 || p.open_s <= 0 || p.close_s <= 0))
				return fail("gov_door", "a door leaf without a valid binding");
			if (p.role != "door_leaf" && p.door_side != 0)
				return fail("gov_door_side", "a door side on a part that is not a door");
			if ((p.role == "bogie" || p.role == "wheelset") && std::fabs(rn - 1) > 0.002f)
				return fail("gov_axis", "a bogie or wheelset without a valid axis");
			if (p.role == "wheelset" && p.radius <= 0)
				return fail("gov_wheel_radius", "a wheelset without a radius");
		}
		const uint32_t count = u32();
		if (count > 256)
			return fail("gov_primitives", "too many primitives in a part");
		for (uint32_t j = 0; j < count && ok; ++j)
		{
			GovPrimitive q;
			q.material = u32();
			const uint32_t nv = u32(), ni = u32();
			if (!ok || q.material >= nm || nv == 0 || ni == 0 || ni % 3 != 0 || nv > 1000000 || ni > 3000000)
				return fail("gov_primitive", "a primitive out of range");
			total_v += nv; total_i += ni;
			if (total_v > 1000000 || total_i > 3000000 || size_t(nv) * 32 + size_t(ni) * 4 > bytes.size() - at)
				return fail("gov_sizes", "buffer sizes out of range");
			q.verts.resize(size_t(nv) * 8);
			for (uint32_t v = 0; v < nv && ok; ++v)
			{
				float *d = q.verts.data() + size_t(v) * 8;
				for (int k = 0; k < 8; ++k) d[k] = f32();
				const float nn = d[3] * d[3] + d[4] * d[4] + d[5] * d[5];
				if (std::fabs(nn - 1) > 0.002f)
					return fail("gov_normal", "a normal that is not of unit length");
				if (std::fabs(d[0]) > kGovReach || std::fabs(d[1]) > kGovReach || std::fabs(d[2]) > kGovReach)
					return fail("gov_vertex_too_far", "a vertex too far from the model's origin");
			}
			q.idx.resize(ni);
			for (uint32_t &k : q.idx)
			{
				k = u32();
				if (ok && k >= nv)
					return fail("gov_index", "an index past its vertices");
			}
			p.prims.push_back(std::move(q));
		}
		m.parts.push_back(std::move(p));
	}
	if (ok && at != bytes.size())
		return fail("gov_trailing", "bytes left over at the end");
	return ok;
}
inline bool gov_decode(const std::vector<uint8_t> &bytes, GovModel &m, std::string &why)
{
	const char *code = "";
	return gov_decode(bytes, m, why, code);
}

// ---------------------------------------------------------------- what the GPU draws
struct ModelVertex
{
	float x, y, z;        // model metres, rest pose: x the front, y up, z right
	float nx, ny, nz;
	uint32_t colour;      // the material's colour (as the screen shows it), alpha its opacity
	uint32_t light;       // its own light (as the screen shows it), alpha its roughness
	float dx, dy, dz;     // a door leaf: where it moves when its side's doors are open (model metres)
	float side;           // 1 a door on the left (-Z), 2 on the right (+Z), 0 not a door
	float metallic;       // how much of a metal its material is, 0..1 (scene_hlsl.h, ps_car: the sky and the sun mirrored in its colour)
};

// One car drawn with a model (scene_hlsl.h, vs_model): its middle (camera-relative Mercator
// metres), how high its rails are and their rise per Mercator metre towards its front; its front
// and its right (unit vectors); Mercator metres per model metre along and across, real metres
// per model metre up; how far its left and right doors are open (0..1).
struct ModelInstance
{
	float o[4], f[4], s[4], d[4];
};

// What a vertex of a level with textures has beside (a buffer of its own: the vertices above are as
// they are for every model, the traffic's and the boats' too): where on its material's texture it
// is, and the colour that texture is multiplied with (as the screen shows it, alpha its opacity).
// A vertex of a material without a texture has its material's colour there, as in its ModelVertex:
// the whole level goes through one vertex shader (vs_model_tex), so that its surfaces meet to the
// last bit wherever a material with a texture touches one without.
struct ModelTexVertex
{
	float u, v;
	uint32_t tint;
};
// A run of a level's triangles that is drawn in one go: those of one texture, laid on in one way
// (texture_wrap), or those of no texture (texture -1).
struct ModelRange
{
	uint32_t first = 0, count = 0; // indices
	int16_t texture = -1;          // which of the model's textures (VehicleModel::textures)
	uint8_t wrap_s = 0, wrap_t = 0;
};
// What a material of a level is painted with (the manifest's `textures`): none (texture -1), or one
// of the model's textures, laid on so and multiplied with that colour (linear, as the GOV2 file's).
struct ModelPaint
{
	int32_t texture = -1;
	uint8_t wrap_s = 0, wrap_t = 0;
	float tint[4] = { 1, 1, 1, 1 };
};

struct ModelLod
{
	std::vector<ModelVertex> verts;
	std::vector<uint32_t> idx;      // opaque triangles first, then glass
	uint32_t opaque = 0;            // how many indices are opaque
	uint32_t triangles = 0;
	float x0 = 0, x1 = 0, y1 = 0, z0 = 0, z1 = 0; // its extent
	uint32_t door_vertices = 0;
	// A level with textures: a ModelTexVertex for each vertex, and the indices in runs, all of them:
	// the opaque ones first, then the glass, each in the order they first come in the file. Both
	// empty for a level without textures, which is drawn as it ever was.
	std::vector<ModelTexVertex> tex;
	std::vector<ModelRange> ranges;
};

// linear colour (as the pack gives it) to the colour the screen shows (the scene's colours are those)
inline uint8_t to_screen(float c)
{
	c = c < 0 ? 0 : (c > 1 ? 1 : c);
	const float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f;
	return uint8_t(std::lround(s * 255.f));
}

// `paint`: what each of the model's materials is painted with (none given, or fewer than there are
// materials: those have no texture). Without a texture among them the level is as it is without `paint`.
inline void bake_model(const GovModel &m, ModelLod &out, const std::vector<ModelPaint> *paint = nullptr)
{
	out = ModelLod();
	bool painted = false;
	if (paint != nullptr)
		for (size_t k = 0; k < paint->size() && k < m.materials.size(); ++k)
			painted = painted || (*paint)[k].texture >= 0;
	std::vector<std::array<float, 3>> at(m.parts.size());
	// The indices run by run (`what`: glass or not, which texture, laid on in which way), in the order the
	// runs first come in the file. They are drawn in that order, the opaque ones before the glass: a level
	// whose materials come one after the other is drawn triangle by triangle in the order it has without
	// textures. (The order shows where two surfaces are equally far, along an edge they share: there the
	// later one is seen.)
	struct Run
	{
		uint32_t what;
		std::vector<uint32_t> idx;
	};
	std::vector<Run> runs;
	bool first = true;
	for (size_t i = 0; i < m.parts.size(); ++i)
	{
		const GovPart &p = m.parts[i];
		at[i] = { p.t[0], p.t[1], p.t[2] };
		if (p.parent >= 0)
			for (int k = 0; k < 3; ++k)
				at[i][size_t(k)] += at[size_t(p.parent)][size_t(k)];
		// a door leaf moves its whole part, and every part under it
		float door[3] = { 0, 0, 0 }, side = 0;
		for (int32_t q = int32_t(i); q >= 0; q = m.parts[size_t(q)].parent)
		{
			const GovPart &d = m.parts[size_t(q)];
			if (d.role == "door_leaf")
			{
				for (int k = 0; k < 3; ++k)
					door[k] = d.slide[k] * d.travel;
				side = float(d.door_side);
				break;
			}
		}
		for (const GovPrimitive &q : p.prims)
		{
			const GovMaterial &mat = m.materials[q.material];
			const uint32_t colour = uint32_t(to_screen(mat.rgba[0])) | (uint32_t(to_screen(mat.rgba[1])) << 8) | (uint32_t(to_screen(mat.rgba[2])) << 16) | (uint32_t(std::lround(mat.rgba[3] * 255.f)) << 24);
			const uint32_t light = uint32_t(to_screen(mat.emissive[0])) | (uint32_t(to_screen(mat.emissive[1])) << 8) | (uint32_t(to_screen(mat.emissive[2])) << 16) | (uint32_t(std::lround(mat.roughness * 255.f)) << 24);
			const ModelPaint *mp = painted && q.material < paint->size() && (*paint)[q.material].texture >= 0 ? &(*paint)[q.material] : nullptr;
			const uint32_t tint = mp == nullptr ? 0xffffffffu :
				uint32_t(to_screen(mp->tint[0])) | (uint32_t(to_screen(mp->tint[1])) << 8) | (uint32_t(to_screen(mp->tint[2])) << 16) | (uint32_t(std::lround(std::clamp(mp->tint[3], 0.f, 1.f) * 255.f)) << 24);
			const uint32_t base = uint32_t(out.verts.size());
			for (size_t v = 0; v + 8 <= q.verts.size(); v += 8)
			{
				const float *d = q.verts.data() + v;
				ModelVertex mv = { d[0] + at[i][0], d[1] + at[i][1], d[2] + at[i][2], d[3], d[4], d[5], colour, light, door[0], door[1], door[2], side, mat.metallic };
				if (painted)
					out.tex.push_back({ mp != nullptr ? d[6] : 0.f, mp != nullptr ? d[7] : 0.f, mp != nullptr ? tint : colour });
				if (first)
				{
					out.x0 = out.x1 = mv.x; out.y1 = mv.y; out.z0 = out.z1 = mv.z;
					first = false;
				}
				out.x0 = std::fmin(out.x0, mv.x); out.x1 = std::fmax(out.x1, mv.x);
				out.y1 = std::fmax(out.y1, mv.y);
				out.z0 = std::fmin(out.z0, mv.z); out.z1 = std::fmax(out.z1, mv.z);
				out.door_vertices += side > 0 ? 1 : 0;
				out.verts.push_back(mv);
			}
			const uint32_t what = (mat.blend ? 0x80000000u : 0u) | (mp == nullptr ? 0u : (uint32_t(mp->texture + 1) << 8) | (uint32_t(mp->wrap_s & 15) << 4) | uint32_t(mp->wrap_t & 15));
			size_t run = 0;
			while (run < runs.size() && runs[run].what != what)
				++run;
			if (run == runs.size())
				runs.push_back({ what, {} });
			std::vector<uint32_t> &dst = runs[run].idx;
			for (uint32_t k : q.idx)
				dst.push_back(base + k);
		}
	}
	for (int glass = 0; glass < 2; ++glass)
	{
		for (Run &r : runs)
		{
			if (((r.what & 0x80000000u) != 0) != (glass != 0) || r.idx.empty())
				continue;
			if (painted)
				out.ranges.push_back({ uint32_t(out.idx.size()), uint32_t(r.idx.size()), int16_t(int32_t((r.what >> 8) & 0x7fff) - 1), uint8_t((r.what >> 4) & 15), uint8_t(r.what & 15) });
			if (out.idx.empty())
				out.idx = std::move(r.idx);
			else
				out.idx.insert(out.idx.end(), r.idx.begin(), r.idx.end());
		}
		if (glass == 0)
			out.opaque = uint32_t(out.idx.size());
	}
	out.triangles = uint32_t(out.idx.size() / 3);
}

// ---------------------------------------------------------------- the models of the mods
struct VehicleModel
{
	std::string mod, unit;   // which unit of which mod it is for
	float length_m = 0, width_m = 0;
	ModelLod lods[3];
	int lod_count = 0;       // levels 0 .. lod_count - 1 are there
	// the textures its levels' materials are painted with (ModelRange::texture is a place in this list);
	// kModelTextures at most, each once, shared with every other model that names the same file
	std::vector<TexturePtr> textures;
	// What it was made from: the SHA-256 of each level's file and its lengths as the manifest has them,
	// and for a level with a list of textures, what came of each entry (which material, which texture by
	// its hash, laid on how and multiplied with what - or why it has none).
	// Two models of one unit made from the same are the same model: when the mods are read again while
	// the game runs (stock_reload.h), the one in use is kept, and what is on the card of it stays there.
	std::string made_of;
};

// Something of a pack that was not used, for the health lines (health.h, `issue`): what kind of thing
// it is (manifest, model, limit), a code that stays as it is whatever the log's words become, and the
// mod, unit and file it is about (empty: none in particular); `detail` is what the log says of it.
// The codes, each raised below beside the words it stands for:
//   kind manifest: manifest_unreadable, manifest_too_large, manifest_not_json, manifest_schema,
//     manifest_source, manifest_no_models, pack_read_failed
//   kind model: model_entry_incomplete, model_named_twice, model_length, variant_incomplete, lod_twice,
//     file_unreadable, hash_mismatch, model_reach, lod_missing, no_lods, gov_not_v2, and the file
//     format's own (gov_decode, above): gov_truncated, gov_not_finite, gov_name_too_long, gov_too_large,
//     gov_bad_magic, gov_counts, gov_colour, gov_material, gov_emission, gov_material_flags,
//     gov_parent_order, gov_part_too_far, gov_rig, gov_door, gov_door_side, gov_axis, gov_wheel_radius,
//     gov_primitives, gov_primitive, gov_sizes, gov_normal, gov_vertex_too_far, gov_index, gov_trailing
//   kind limit: limit_manifest_models, limit_models_total, limit_read_total, limit_kept_total
// And of a model's textures - the model is used, the material the texture was for keeps its plain colour:
//   kind model: texture_list (a level's `textures` is not a list), texture_entry_incomplete,
//     texture_material, texture_unreadable, texture_too_large, texture_hash_mismatch, and the texture
//     file's own (model_textures.h, texture_decode): texture_not_png, texture_format, texture_size,
//     texture_broken
//   kind limit: limit_variant_textures, limit_model_textures, limit_textures_read, limit_textures_total
struct VehicleIssue
{
	const char *kind = "model";
	const char *code = "";
	std::string mod, unit, file, detail;
};
// Whether an issue is of what all the packs together may take (the files read, the memory kept, the
// models): with other packs before it, the same pack may come out otherwise.
inline bool issue_of_all_packs(const VehicleIssue &i)
{
	return strcmp(i.code, "limit_models_total") == 0 || strcmp(i.code, "limit_read_total") == 0 || strcmp(i.code, "limit_kept_total") == 0 ||
		strcmp(i.code, "limit_textures_read") == 0 || strcmp(i.code, "limit_textures_total") == 0;
}
// Whether an issue is of a file that could not be opened when the pack was read. That may be over in
// a moment - a file still being written, or held by Steam or a virus scanner while it looks at it -
// and nothing about the file's name, size or time changes when it is: such a pack is not taken as it
// was at the next read (stock_reload.h, PackRead::whole), and the next read is not waited for until
// something else changes (ReloadTimer: a few times, a few seconds apart).
inline bool issue_of_a_file_not_opened(const VehicleIssue &i)
{
	return strcmp(i.code, "manifest_unreadable") == 0 || strcmp(i.code, "file_unreadable") == 0 || strcmp(i.code, "texture_unreadable") == 0;
}
// Whether an issue is of a model's textures: its model is used all the same (every other issue that
// names a unit is of a model that is not).
inline bool issue_of_a_texture(const VehicleIssue &i)
{
	return strncmp(i.code, "texture_", 8) == 0 || strstr(i.code, "_textures") != nullptr;
}

class VehicleLibrary
{
public:
	std::vector<VehicleModel> models;
	std::vector<std::string> notes; // what was found, and what was turned down and why
	size_t notes_left_out = 0;      // ... and how many more notes there was no room for (kLibraryNotes)
	std::vector<VehicleIssue> issues; // what was turned down, piece by piece (as many as notes may be; issues_left_out more)
	size_t issues_left_out = 0;
	uint64_t read_bytes = 0;        // files read so far, all packs together (no more than kLibraryReadBytes and a file)
	uint64_t kept_bytes = 0;        // what the models kept take (no more than kLibraryKeptBytes)
	// The packs can be read each into a library of its own (stock_reload.h reads again only those that
	// changed): what the packs before it came to is then put here, and in read_bytes and kept_bytes,
	// before this one is read, and it comes out as it would in one library for them all.
	size_t models_before = 0;       // models kept of the packs before (they count towards kLibraryModels)
	// The models' textures (model_textures.h): what the files of those the models kept name take, all
	// packs together (no more than kLibraryTextureBytes); and the textures found good before, by their
	// hash - of the packs as they were last read, and of the packs read before this one -: a file of
	// the same bytes is that texture, and is not decoded a second time to be checked.
	uint64_t texture_bytes = 0;
	const std::unordered_map<std::string, TexturePtr> *known_textures = nullptr;

	using Reader = std::function<bool(const std::string &, std::vector<uint8_t> &)>;

	// Reads one mod's nimby3d/manifest.json. `read(name, bytes)`: a file of the mod's nimby3d
	// folder by its plain name. `mod`: the mod's Workshop item (its folder's name).
	// A pack that cannot be read through (the memory ran out part way, or `read` threw) is left out
	// whole, with a note: the packs read before it stay as they were, and those after it are read.
	bool add_mod(const std::string &mod, const Reader &read)
	{
		const size_t models_then = models.size(), notes_before = notes.size(), issues_before = issues.size();
		const uint64_t kept_before = kept_bytes, textures_before = texture_bytes;
		try
		{
			return read_mod(mod, read);
		}
		catch (...)
		{
			models.resize(models_then);
			kept_bytes = kept_before;
			texture_bytes = textures_before;
			if (notes.size() > notes_before)
				notes.resize(notes_before); // (what was said of its models read so far no longer holds)
			if (issues.size() > issues_before)
				issues.resize(issues_before);
			try
			{
				note((mod.empty() ? std::string("the game's own trains") : mod) + ": the pack could not be read through (out of memory?); not used");
			}
			catch (...)
			{
				++notes_left_out;
			}
			try
			{
				issue("manifest", "pack_read_failed", mod, std::string(), "manifest.json", "the pack could not be read through (out of memory?); not used");
			}
			catch (...)
			{
				++issues_left_out;
			}
			return false;
		}
	}

	// the model for a unit of a mod, -1 if there is none
	int32_t find(const std::string &mod, const std::string &unit) const
	{
		for (size_t i = 0; i < models.size(); ++i)
			if (models[i].mod == mod && models[i].unit == unit)
				return int32_t(i);
		return -1;
	}

private:
	// (one line each, whatever a manifest put into the names a note is made of - a unit's name may hold
	// a line break, and the notes go into the log: health.h, one_line)
	void note(std::string s)
	{
		one_line(s);
		if (notes.size() < kLibraryNotes)
			notes.push_back(std::move(s));
		else
			++notes_left_out;
	}
	void issue(const char *kind, const char *code, const std::string &mod, const std::string &unit, const std::string &file, const std::string &detail)
	{
		if (issues.size() < kLibraryNotes)
			issues.push_back({ kind, code, mod, unit, file, detail });
		else
			++issues_left_out;
	}
	// A texture file of the pack, as it was found when a model first named it: read, hashed and checked
	// once, whichever of the pack's models and levels name it.
	struct PackTexture
	{
		std::string sha;     // of the file as it is (empty: it was not read)
		TexturePtr tex;      // none: it is not used, for the reason below
		const char *kind = "model", *code = "";
		std::string why;
	};
	struct PackTextures
	{
		std::unordered_map<std::string, PackTexture> by_file;
		std::unordered_map<std::string, TexturePtr> by_hash; // (two names for the same bytes are one texture)
	};
	// what a model has named and been told so far
	struct PaintSoFar
	{
		std::vector<std::string> files;                        // the texture files it named (no more than kModelTextures are opened for it)
		std::vector<std::pair<std::string, std::string>> said; // the issues told of it: code and file, each once
	};
	// `sum`: the hash the manifest gives for it, in small letters. A file that is not the one named is
	// not looked into, and neither is it for whoever names it after.
	const PackTexture &pack_texture(const std::string &file, const std::string &sum, const Reader &read, PackTextures &pack)
	{
		const auto seen = pack.by_file.find(file);
		if (seen != pack.by_file.end())
			return seen->second;
		PackTexture t;
		const auto no = [&t](const char *kind, const char *code, std::string why) { t.tex.reset(); t.kind = kind; t.code = code; t.why = std::move(why); };
		std::vector<uint8_t> bytes;
		if (read_bytes >= kLibraryReadBytes)
			no("limit", "limit_textures_read", "the packs read before it are as much as is read (" + std::to_string(kLibraryReadBytes >> 20) + " MB)");
		else if (!read(file, bytes))
			no("model", "texture_unreadable", "it cannot be read");
		else
		{
			read_bytes += bytes.size();
			if (bytes.size() > kTextureFileBytes)
				no("model", "texture_too_large", "it is larger than a texture's file may be (" + std::to_string(kTextureFileBytes >> 20) + " MB)");
			else
			{
				t.sha = sha256_hex(bytes.data(), bytes.size());
				const auto here = pack.by_hash.find(t.sha);
				if (t.sha != sum)
					no("model", "texture_hash_mismatch", "it is not the file the manifest names (its hash differs)");
				else if (here != pack.by_hash.end())
					t.tex = here->second;
				else
				{
					if (known_textures != nullptr)
					{
						const auto known = known_textures->find(t.sha);
						if (known != known_textures->end())
							t.tex = known->second;
					}
					if (!t.tex)
					{
						TexturePixels px;
						std::string bad;
						const char *code = "texture_broken";
						if (!texture_decode(bytes.data(), bytes.size(), px, bad, code))
							no("model", code, "it is " + bad);
						else
						{
							const std::shared_ptr<ModelTexture> made = std::make_shared<ModelTexture>();
							made->sha = t.sha;
							made->w = px.w;
							made->h = px.h;
							made->alpha = px.alpha;
							made->png = std::move(bytes);
							made->png.shrink_to_fit();
							t.tex = made;
						}
					}
					// (the files stay in memory for as long as the game runs, as the models do)
					if (t.tex && texture_bytes + t.tex->png.size() > kLibraryTextureBytes)
						no("limit", "limit_textures_total", "the textures kept before it fill the memory textures may take (" + std::to_string(kLibraryTextureBytes >> 20) + " MB)");
					else if (t.tex)
					{
						texture_bytes += t.tex->png.size();
						pack.by_hash.emplace(t.sha, t.tex);
					}
				}
			}
		}
		return pack.by_file.emplace(file, std::move(t)).first->second;
	}
	// One level's list of textures (`list`: the `textures` of its entry in the manifest; `gm`: the level
	// as its file has it). `paint` gets, for each material, what it is painted with. An entry that cannot
	// be used leaves its material its plain colour and is told as an issue - once a file and reason for
	// the model, whichever of its levels it is in - and the model is none the worse for it. Returns what
	// came of the list, entry by entry, for VehicleModel::made_of.
	std::string read_paint(const JsonValue &list, int lod, const GovModel &gm, VehicleModel &vm, const std::string &label, const Reader &read,
		PackTextures &pack, PaintSoFar &so_far, std::vector<ModelPaint> &paint)
	{
		const std::string none, level = "level " + std::to_string(lod);
		std::string made;
		const auto skip = [&](const char *kind, const char *code, const std::string &file, const std::string &what) {
			made += std::string("!") + code + ";";
			for (const auto &s : so_far.said)
				if (s.first == code && s.second == file)
					return;
			so_far.said.emplace_back(code, file);
			note(label + ": " + (file.empty() ? std::string() : file + ": ") + what);
			issue(kind, code, vm.mod, vm.unit, file, what);
		};
		if (list.kind != JsonValue::array_v)
		{
			skip("model", "texture_list", none, level + "'s textures is not a list; its materials keep their plain colours");
			return made;
		}
		paint.assign(gm.materials.size(), ModelPaint());
		std::vector<uint8_t> named(gm.materials.size(), 0);
		size_t k = 0;
		for (const JsonValue &e : list.items)
		{
			// (a level has no more materials than that: a longer list names some twice, or none)
			if (++k > kVariantTextures)
			{
				skip("limit", "limit_variant_textures", none, level + "'s list names more textures than a level may (" + std::to_string(kVariantTextures) + "); the rest are not read");
				break;
			}
			const std::string entry = "entry " + std::to_string(k) + " of " + level + "'s textures";
			// (asked before it is made a whole number: one too large for it has no conversion)
			const double number = e.number("material", -1);
			const std::string file = e.text("file"), sum = lower(e.text("sha256"));
			const auto wrap = [&e](const char *key) {
				const JsonValue *w = e.get(key);
				return w == nullptr ? int(texture_wrap::repeat) : (w->kind == JsonValue::string_v ? texture_wrap::of(w->str) : -1);
			};
			const int wrap_s = wrap("wrap_s"), wrap_t = wrap("wrap_t");
			float tint[4] = { 1, 1, 1, 1 };
			const JsonValue *factor = e.get("factor");
			bool factor_good = factor == nullptr || (factor->kind == JsonValue::array_v && factor->items.size() == 4);
			for (size_t c = 0; factor != nullptr && factor_good && c < 4; ++c)
			{
				const JsonValue &f = factor->items[c];
				factor_good = f.kind == JsonValue::number_v && f.num >= 0 && f.num <= 1;
				tint[c] = factor_good ? float(f.num) : 1.f;
			}
			if (!(number >= 0 && number < 256 && number == std::floor(number)) || !plain_name(file) || sum.size() != 64 || wrap_s < 0 || wrap_t < 0 || !factor_good)
			{
				skip("model", "texture_entry_incomplete", plain_name(file) ? file : none, entry + " is skipped: it needs a material's number, a plain file name and a hash; "
					"a wrap mode must be repeat, clamp or mirror, a factor four numbers from 0 to 1");
				continue;
			}
			const size_t mat = size_t(number);
			if (mat >= gm.materials.size())
			{
				skip("model", "texture_material", file, entry + " is skipped: it names material " + std::to_string(mat) + ", and the level has " + std::to_string(gm.materials.size()));
				continue;
			}
			if (named[mat] != 0)
			{
				skip("model", "texture_material", file, entry + " is skipped: material " + std::to_string(mat) + " is given a texture a second time, and the first is kept");
				continue;
			}
			named[mat] = 1;
			made += "m" + std::to_string(mat) + "=";
			// (no more files than a model may name are opened for it, whatever becomes of them: each is read in full)
			if (std::find(so_far.files.begin(), so_far.files.end(), file) == so_far.files.end())
			{
				if (so_far.files.size() >= kModelTextures)
				{
					skip("limit", "limit_model_textures", none, "the model names more texture files than a model may (" + std::to_string(kModelTextures) + "); the materials of the rest keep their plain colours");
					continue;
				}
				so_far.files.push_back(file);
			}
			const PackTexture &found = pack_texture(file, sum, read, pack);
			if (!found.tex)
			{
				skip(found.kind, found.code, file, found.why + "; the material keeps its plain colour");
				continue;
			}
			if (found.sha != sum)
			{
				skip("model", "texture_hash_mismatch", file, "it is not the file the manifest names (its hash differs); the material keeps its plain colour");
				continue;
			}
			size_t at = 0;
			while (at < vm.textures.size() && vm.textures[at] != found.tex)
				++at;
			if (at == vm.textures.size())
				vm.textures.push_back(found.tex);
			ModelPaint &p = paint[mat];
			p.texture = int32_t(at);
			p.wrap_s = uint8_t(wrap_s);
			p.wrap_t = uint8_t(wrap_t);
			char how[64];
			uint32_t bits[4];
			for (size_t c = 0; c < 4; ++c)
			{
				p.tint[c] = factor != nullptr ? tint[c] : gm.materials[mat].rgba[c];
				memcpy(&bits[c], &p.tint[c], 4);
			}
			snprintf(how, sizeof(how), ",%d%d,%08x%08x%08x%08x;", wrap_s, wrap_t, unsigned(bits[0]), unsigned(bits[1]), unsigned(bits[2]), unsigned(bits[3]));
			made += found.sha + how;
		}
		return made;
	}
	bool read_mod(const std::string &mod, const Reader &read)
	{
		const std::string none;
		const size_t models_then = models.size();
		const uint64_t textures_before = texture_bytes;
		PackTextures textures;
		std::vector<uint8_t> raw;
		if (!read("manifest.json", raw))
		{
			issue("manifest", "manifest_unreadable", mod, none, "manifest.json", "manifest.json cannot be read; not used");
			return false;
		}
		read_bytes += raw.size();
		// (each value of a manifest takes some ninety bytes once read: megabytes of "0," took gigabytes)
		if (raw.size() > kManifestBytes)
		{
			note(mod + ": manifest.json is larger than a manifest is (1 MB); not used");
			issue("manifest", "manifest_too_large", mod, none, "manifest.json", "manifest.json is larger than a manifest is (1 MB); not used");
			return false;
		}
		JsonValue root;
		JsonParser jp(reinterpret_cast<const char *>(raw.data()), raw.size());
		if (!jp.parse(root) || root.kind != JsonValue::object_v)
		{
			note(mod + ": manifest.json is not JSON; not used");
			issue("manifest", "manifest_not_json", mod, none, "manifest.json", "manifest.json is not JSON; not used");
			return false;
		}
		if (root.number("schema", 0) != 2 || root.text("native_format") != "GOV2")
		{
			note(mod + ": a manifest of another schema or format; not used");
			issue("manifest", "manifest_schema", mod, none, "manifest.json", "a manifest of another schema or format; not used");
			return false;
		}
		// a Workshop item's pack names that item; the pack for the game's own trains (in
		// resources/trains/nimby3d, `mod` empty) names "builtin"
		const std::string source = root.text("source_workshop_id");
		if (mod.empty() ? source != "builtin" : source != mod)
		{
			const std::string what = "the manifest is for " + (source.empty() ? std::string("nothing named") : source.substr(0, 80)) + ", not this; not used";
			note((mod.empty() ? std::string("the game's own trains") : mod) + ": " + what);
			issue("manifest", "manifest_source", mod, none, "manifest.json", what);
			return false;
		}
		const JsonValue *list = root.get("models");
		if (list == nullptr || list->kind != JsonValue::array_v)
		{
			issue("manifest", "manifest_no_models", mod, none, "manifest.json", "the manifest has no list of models; not used");
			return false;
		}
		int added = 0;
		size_t named = 0;
		for (const JsonValue &mv : list->items)
		{
			if (++named > kManifestModels)
			{
				const std::string what = "more models than a manifest may name (" + std::to_string(kManifestModels) + "); the rest are not read";
				note((mod.empty() ? std::string("game") : mod) + ": " + what);
				issue("limit", "limit_manifest_models", mod, none, "manifest.json", what);
				break;
			}
			VehicleModel vm;
			vm.mod = mod;
			vm.unit = mv.text("unit_id");
			// (the numbers as the manifest has them: one too large for a float has no conversion to one)
			const double length = mv.number("length_m", 0), width = mv.number("width_m", 0);
			const JsonValue *vars = mv.get("variants");
			if (vm.unit.empty() || vm.unit.size() > kModelIdBytes || !(length > 0) || vars == nullptr || vars->kind != JsonValue::array_v)
			{
				// (skipped without a word in the log, as ever; the health lines tell of it)
				issue("model", "model_entry_incomplete", mod, vm.unit.substr(0, kModelIdBytes), none,
					"model " + std::to_string(named) + " of the manifest is skipped: it needs a unit_id (of at most " + std::to_string(kModelIdBytes) + " bytes), a length_m above 0 and a list of variants");
				continue;
			}
			const std::string label = (mod.empty() ? std::string("game") : mod) + "/" + vm.unit;
			if (find(mod, vm.unit) >= 0)
			{
				note(label + ": named again; the model read first is kept");
				issue("model", "model_named_twice", mod, vm.unit, none, "named again; the model read first is kept");
				continue;
			}
			bool good = true;
			std::string why, bad_file;
			const char *kind = "model", *code = "";
			if (length < kModelLengthLeast || length > kModelLengthMost)
			{
				good = false;
				why = "a length_m that is no vehicle's";
				code = "model_length";
			}
			else if (models.size() + models_before >= kLibraryModels)
			{
				// (each model named is looked for among those kept: without an end to them, that alone would take hours)
				good = false;
				why = "as many models are kept as there may be (" + std::to_string(kLibraryModels) + ")";
				kind = "limit";
				code = "limit_models_total";
			}
			else if (read_bytes >= kLibraryReadBytes)
			{
				good = false;
				why = "the packs read before it are as much as is read (" + std::to_string(kLibraryReadBytes >> 20) + " MB)";
				kind = "limit";
				code = "limit_read_total";
			}
			else
			{
				vm.length_m = float(length);
				vm.width_m = width > 0 && width <= kModelLengthMost ? float(width) : 0.f;
			}
			bool given[3] = { false, false, false };
			std::string sums[3], painted[3];
			PaintSoFar paint_so_far;
			for (size_t v = 0; good && v < vars->items.size(); ++v)
			{
				const JsonValue &var = vars->items[v];
				// (asked before it is made an int: a number too large for one has no conversion either)
				const double level = var.number("lod", -1);
				const int lod = level > -1.0 && level < 3.0 ? int(level) : -1;
				const std::string file = var.text("native_mesh"), sum = var.text("native_sha256");
				if (lod < 0 || lod > 2 || !plain_name(file) || sum.size() != 64)
				{
					good = false;
					why = "a variant without a level, a plain file name or a hash";
					code = "variant_incomplete";
					break;
				}
				// (one file a level: each is read, checked and built in full, and a manifest could name
				// thousands for the same level)
				if (given[lod])
				{
					good = false;
					why = "a level of detail given twice";
					code = "lod_twice";
					break;
				}
				given[lod] = true;
				bad_file = file; // (the file this level is about, should it be turned down)
				std::vector<uint8_t> bytes;
				if (!read(file, bytes))
				{
					good = false;
					why = file + " cannot be read";
					code = "file_unreadable";
					break;
				}
				read_bytes += bytes.size();
				sums[lod] = sha256_hex(bytes.data(), bytes.size());
				if (sums[lod] != lower(sum))
				{
					good = false;
					why = file + " is not the file the manifest names (its hash differs)";
					code = "hash_mismatch";
					break;
				}
				GovModel gm;
				std::string bad;
				const char *gov_code = "";
				if (!gov_decode(bytes, gm, bad, gov_code) || gm.version != 2)
				{
					good = false;
					why = file + ": " + (bad.empty() ? std::string("not GOV2") : bad);
					code = bad.empty() ? "gov_not_v2" : gov_code;
					break;
				}
				// the textures its materials are painted with, if it names any (what cannot be used of them
				// leaves a material its plain colour: the level is good all the same)
				std::vector<ModelPaint> paint;
				if (const JsonValue *list = var.get("textures"))
					painted[lod] = read_paint(*list, lod, gm, vm, label, read, textures, paint_so_far, paint);
				bake_model(gm, vm.lods[lod], paint.empty() ? nullptr : &paint);
				// (the car's sprite is taken to be length_m model metres long: a model reaching many times
				// further is drawn that many cars long - the models there are reach half their length_m)
				if (double(std::fmax(std::fabs(vm.lods[lod].x0), std::fabs(vm.lods[lod].x1))) > kModelReachLengths * length)
				{
					good = false;
					why = file + ": the model reaches more than " + std::to_string(int(kModelReachLengths)) + " times its length_m from its middle";
					code = "model_reach";
					break;
				}
				bad_file.clear();
				vm.lod_count = std::max(vm.lod_count, lod + 1);
			}
			// every level up to the coarsest must be there
			for (int l = 0; good && l < vm.lod_count; ++l)
				if (vm.lods[l].verts.empty())
				{
					good = false;
					why = "a level of detail is missing";
					code = "lod_missing";
				}
			// (the models stay in memory for as long as the game runs, whether or not their trains are in
			// the save: all the packs together no more than kLibraryKeptBytes)
			uint64_t takes = 0;
			for (const ModelLod &l : vm.lods)
				takes += uint64_t(l.verts.size()) * sizeof(ModelVertex) + uint64_t(l.idx.size()) * sizeof(uint32_t) + uint64_t(l.tex.size()) * sizeof(ModelTexVertex) + uint64_t(l.ranges.size()) * sizeof(ModelRange);
			if (good && vm.lod_count > 0 && kept_bytes + takes > kLibraryKeptBytes)
			{
				good = false;
				why = "the models read before it fill the memory the models may take (" + std::to_string(kLibraryKeptBytes >> 20) + " MB)";
				kind = "limit";
				code = "limit_kept_total";
			}
			if (!good || vm.lod_count == 0)
			{
				note(label + ": not used (" + why + ")");
				issue(kind, good ? "no_lods" : code, mod, vm.unit, bad_file, "not used (" + (good ? std::string("it names no level of detail") : why) + ")");
				continue;
			}
			// what it was made from: each level's file by its hash, and its lengths as they are kept
			{
				char lengths[64];
				uint32_t lb, wb;
				memcpy(&lb, &vm.length_m, 4);
				memcpy(&wb, &vm.width_m, 4);
				snprintf(lengths, sizeof(lengths), "%08x/%08x/%d", unsigned(lb), unsigned(wb), vm.lod_count);
				vm.made_of = std::string(lengths) + "/" + sums[0] + "/" + sums[1] + "/" + sums[2];
				// (a model without a list of textures is made of what it ever was)
				for (int l = 0; l < 3; ++l)
					if (!painted[l].empty())
						vm.made_of += "/t" + std::to_string(l) + ":" + painted[l];
			}
			// (the names whole: in a buffer of 200 bytes a mod in a folder with a long name lost the rest of its line)
			char line[128];
			snprintf(line, sizeof(line), ": %d levels, %u / %u / %u triangles", vm.lod_count, vm.lods[0].triangles,
				vm.lod_count > 1 ? vm.lods[1].triangles : 0u, vm.lod_count > 2 ? vm.lods[2].triangles : 0u);
			if (!vm.textures.empty())
				snprintf(line + strlen(line), sizeof(line) - strlen(line), ", %zu texture%s", vm.textures.size(), vm.textures.size() == 1 ? "" : "s");
			note(label + line);
			models.push_back(std::move(vm));
			kept_bytes += takes;
			++added;
		}
		// (what was counted on the way is every texture found good; what counts from here on is what the
		// models kept name: a model turned down for something else takes its textures with it)
		uint64_t held = 0;
		std::unordered_map<const ModelTexture *, bool> once;
		for (size_t i = models_then; i < models.size(); ++i)
			for (const TexturePtr &t : models[i].textures)
				if (once.emplace(t.get(), true).second)
					held += t->png.size();
		texture_bytes = textures_before + held;
		return added > 0;
	}

	static bool plain_name(const std::string &f)
	{
		if (f.empty() || f.size() > 128 || f[0] == '.')
			return false;
		for (char c : f)
			if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || uint8_t(c) < 32)
				return false;
		// Windows drops dots and spaces at a name's end ("a.gov." opens "a.gov"): not plain either
		if (f.back() == '.' || f.back() == ' ')
			return false;
		return f.find("..") == std::string::npos && !device_name(f);
	}
public:
	// Whether Windows takes the name for a device rather than a file (CON, PRN, AUX, NUL, CONIN$,
	// CONOUT$, COM0-9 and LPT0-9, the superscript ¹ ² ³ ones too), whatever its case and with any
	// extension ("nul.gov" is NUL): opening one would block the thread on a port, or read nothing.
	static bool device_name(const std::string &f)
	{
		std::string base = f.substr(0, f.find('.'));
		while (!base.empty() && base.back() == ' ')
			base.pop_back(); // ("CON .gov" is CON too)
		for (char &c : base)
			if (c >= 'a' && c <= 'z')
				c = char(c - 'a' + 'A');
		if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL" || base == "CONIN$" || base == "CONOUT$")
			return true;
		if (base.size() >= 4 && (base.compare(0, 3, "COM") == 0 || base.compare(0, 3, "LPT") == 0))
		{
			const std::string n = base.substr(3);
			return (n.size() == 1 && n[0] >= '0' && n[0] <= '9') || n == "\xC2\xB9" || n == "\xC2\xB2" || n == "\xC2\xB3";
		}
		return false;
	}
private:
	static std::string lower(std::string s)
	{
		for (char &c : s)
			if (c >= 'A' && c <= 'Z')
				c = char(c - 'A' + 'a');
		return s;
	}
};

// ---------------------------------------------------------------- how much of them a picture draws
// Of a model's levels on the card (`resident`: a bit each), the one of fewest triangles; -1 if none is.
inline int cheapest_model_lod(const VehicleModel &vm, unsigned resident)
{
	int best = -1;
	for (int l = 0; l < vm.lod_count && l < 3; ++l)
		if ((resident & (1u << l)) != 0 && (best < 0 || vm.lods[l].triangles < vm.lods[best].triangles))
			best = l;
	return best;
}

// One picture's triangles, shared out among the cars drawn with their own models (kModelFrameTriangles).
// First every such car is let in (admit) as long as its cheapest level still has room: one turned away
// keeps the generic model. Then each car let in, in the same order, is given its level (level): the
// one asked for where there is room for it beside the cheapest of each car still to come, else its
// cheapest. So no picture has more than `most`, and one whose cars all have room at the levels asked
// for - every picture of the packs there are - is drawn as if there were no limit.
struct ModelBudget
{
	uint64_t most = kModelFrameTriangles;
	uint64_t held = 0;  // kept back for the cars let in and not yet given their level: each one's cheapest
	uint64_t given = 0; // of the cars given their level
	bool admit(const VehicleModel &vm, unsigned resident)
	{
		const int cheap = cheapest_model_lod(vm, resident);
		if (cheap < 0 || held + vm.lods[cheap].triangles > most)
			return false;
		held += vm.lods[cheap].triangles;
		return true;
	}
	// `wanted`: a level on the card (resident_model_lod). -1 if none is.
	int level(const VehicleModel &vm, unsigned resident, int wanted)
	{
		const int cheap = cheapest_model_lod(vm, resident);
		if (cheap < 0 || wanted < 0 || wanted > 2)
			return -1;
		held -= std::min<uint64_t>(held, vm.lods[cheap].triangles); // (its own share is given out now)
		const int l = given + held + vm.lods[wanted].triangles <= most ? wanted : cheap;
		given += vm.lods[l].triangles;
		return l;
	}
};
} // namespace n3d
