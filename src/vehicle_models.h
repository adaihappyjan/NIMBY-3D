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

namespace n3d
{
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

// Reads a GOV2 file (GOV1 too: it has no rig). False, with the reason, on anything amiss.
inline bool gov_decode(const std::vector<uint8_t> &bytes, GovModel &m, std::string &why)
{
	size_t at = 0;
	bool ok = true;
	const auto fail = [&](const char *w) { if (ok) why = w; ok = false; return false; };
	const auto u32 = [&]() -> uint32_t {
		if (!ok || bytes.size() - at < 4) { fail("truncated"); return 0; }
		const uint32_t v = uint32_t(bytes[at]) | (uint32_t(bytes[at + 1]) << 8) | (uint32_t(bytes[at + 2]) << 16) | (uint32_t(bytes[at + 3]) << 24);
		at += 4;
		return v;
	};
	const auto f32 = [&]() -> float {
		const uint32_t b = u32();
		float v;
		memcpy(&v, &b, 4);
		if (ok && !std::isfinite(v)) { fail("a number that is not finite"); return 0; }
		return v;
	};
	const auto text = [&]() -> std::string {
		const uint32_t n = u32();
		if (!ok) return std::string();
		if (n > 4096 || n > bytes.size() - at) { fail("a name too long"); return std::string(); }
		std::string s(reinterpret_cast<const char *>(bytes.data() + at), n);
		at += n;
		return s;
	};
	if (bytes.size() > (size_t(64) << 20))
		return fail("larger than 64 MB");
	const uint32_t magic = u32();
	if (magic != 0x31564f47u && magic != 0x32564f47u)
		return fail("not GOV1 or GOV2");
	m = GovModel();
	m.version = magic == 0x32564f47u ? 2 : 1;
	const uint32_t nm = u32(), np = u32();
	if (!ok || nm == 0 || nm > 256 || np == 0 || np > 4096)
		return fail("material or part count out of range");
	for (uint32_t i = 0; i < nm && ok; ++i)
	{
		GovMaterial a;
		a.name = text();
		for (float &f : a.rgba) f = f32();
		a.metallic = f32(); a.roughness = f32();
		for (float f : a.rgba)
			if (f < 0 || f > 1) return fail("a colour out of range");
		if (a.metallic < 0 || a.metallic > 1 || a.roughness < 0 || a.roughness > 1)
			return fail("metallic or roughness out of range");
		if (m.version == 2)
		{
			for (float &f : a.emissive)
			{
				f = f32();
				if (f < 0 || f > 1) return fail("emission out of range");
			}
			const uint32_t blend = u32(), two = u32();
			if (blend > 1 || two > 1) return fail("material flags out of range");
			a.blend = blend != 0; a.double_sided = two != 0;
		}
		m.materials.push_back(a);
	}
	size_t total_v = 0, total_i = 0;
	for (uint32_t i = 0; i < np && ok; ++i)
	{
		GovPart p;
		p.name = text();
		const uint32_t parent = u32();
		if (parent != 0xffffffffu && parent >= i)
			return fail("a parent after its child");
		p.parent = parent == 0xffffffffu ? -1 : int32_t(parent);
		for (float &f : p.t) f = f32();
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
				return fail("rig values out of range");
			if (p.role == "door_leaf" && (p.door_side == 0 || std::fabs(sn - 1) > 0.002f || p.travel <= 0 || p.open_s <= 0 || p.close_s <= 0))
				return fail("a door leaf without a valid binding");
			if (p.role != "door_leaf" && p.door_side != 0)
				return fail("a door side on a part that is not a door");
			if ((p.role == "bogie" || p.role == "wheelset") && std::fabs(rn - 1) > 0.002f)
				return fail("a bogie or wheelset without a valid axis");
			if (p.role == "wheelset" && p.radius <= 0)
				return fail("a wheelset without a radius");
		}
		const uint32_t count = u32();
		if (count > 256)
			return fail("too many primitives in a part");
		for (uint32_t j = 0; j < count && ok; ++j)
		{
			GovPrimitive q;
			q.material = u32();
			const uint32_t nv = u32(), ni = u32();
			if (!ok || q.material >= nm || nv == 0 || ni == 0 || ni % 3 != 0 || nv > 1000000 || ni > 3000000)
				return fail("a primitive out of range");
			total_v += nv; total_i += ni;
			if (total_v > 1000000 || total_i > 3000000 || size_t(nv) * 32 + size_t(ni) * 4 > bytes.size() - at)
				return fail("buffer sizes out of range");
			q.verts.resize(size_t(nv) * 8);
			for (uint32_t v = 0; v < nv && ok; ++v)
			{
				float *d = q.verts.data() + size_t(v) * 8;
				for (int k = 0; k < 8; ++k) d[k] = f32();
				const float nn = d[3] * d[3] + d[4] * d[4] + d[5] * d[5];
				if (std::fabs(nn - 1) > 0.002f)
					return fail("a normal that is not of unit length");
			}
			q.idx.resize(ni);
			for (uint32_t &k : q.idx)
			{
				k = u32();
				if (ok && k >= nv)
					return fail("an index past its vertices");
			}
			p.prims.push_back(std::move(q));
		}
		m.parts.push_back(std::move(p));
	}
	if (ok && at != bytes.size())
		return fail("bytes left over at the end");
	return ok;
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

struct ModelLod
{
	std::vector<ModelVertex> verts;
	std::vector<uint32_t> idx;      // opaque triangles first, then glass
	uint32_t opaque = 0;            // how many indices are opaque
	uint32_t triangles = 0;
	float x0 = 0, x1 = 0, y1 = 0, z0 = 0, z1 = 0; // its extent
	uint32_t door_vertices = 0;
};

// linear colour (as the pack gives it) to the colour the screen shows (the scene's colours are those)
inline uint8_t to_screen(float c)
{
	c = c < 0 ? 0 : (c > 1 ? 1 : c);
	const float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f;
	return uint8_t(std::lround(s * 255.f));
}

inline void bake_model(const GovModel &m, ModelLod &out)
{
	out = ModelLod();
	std::vector<std::array<float, 3>> at(m.parts.size());
	std::vector<uint32_t> glass;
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
			const uint32_t base = uint32_t(out.verts.size());
			for (size_t v = 0; v + 8 <= q.verts.size(); v += 8)
			{
				const float *d = q.verts.data() + v;
				ModelVertex mv = { d[0] + at[i][0], d[1] + at[i][1], d[2] + at[i][2], d[3], d[4], d[5], colour, light, door[0], door[1], door[2], side, mat.metallic };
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
			std::vector<uint32_t> &dst = mat.blend ? glass : out.idx;
			for (uint32_t k : q.idx)
				dst.push_back(base + k);
		}
	}
	out.opaque = uint32_t(out.idx.size());
	out.idx.insert(out.idx.end(), glass.begin(), glass.end());
	out.triangles = uint32_t(out.idx.size() / 3);
}

// ---------------------------------------------------------------- the models of the mods
struct VehicleModel
{
	std::string mod, unit;   // which unit of which mod it is for
	float length_m = 0, width_m = 0;
	ModelLod lods[3];
	int lod_count = 0;       // levels 0 .. lod_count - 1 are there
};

class VehicleLibrary
{
public:
	std::vector<VehicleModel> models;
	std::vector<std::string> notes; // what was found, and what was turned down and why

	// Reads one mod's nimby3d/manifest.json. `read(name, bytes)`: a file of the mod's nimby3d
	// folder by its plain name. `mod`: the mod's Workshop item (its folder's name).
	bool add_mod(const std::string &mod, const std::function<bool(const std::string &, std::vector<uint8_t> &)> &read)
	{
		std::vector<uint8_t> raw;
		if (!read("manifest.json", raw))
			return false;
		JsonValue root;
		JsonParser jp(reinterpret_cast<const char *>(raw.data()), raw.size());
		if (!jp.parse(root) || root.kind != JsonValue::object_v)
		{
			notes.push_back(mod + ": manifest.json is not JSON; not used");
			return false;
		}
		if (root.number("schema", 0) != 2 || root.text("native_format") != "GOV2")
		{
			notes.push_back(mod + ": a manifest of another schema or format; not used");
			return false;
		}
		// a Workshop item's pack names that item; the pack for the game's own trains (in
		// resources/trains/nimby3d, `mod` empty) names "builtin"
		const std::string source = root.text("source_workshop_id");
		if (mod.empty() ? source != "builtin" : source != mod)
		{
			notes.push_back((mod.empty() ? std::string("the game's own trains") : mod) + ": the manifest is for " + (source.empty() ? std::string("nothing named") : source) + ", not this; not used");
			return false;
		}
		const JsonValue *list = root.get("models");
		if (list == nullptr || list->kind != JsonValue::array_v)
			return false;
		int added = 0;
		for (const JsonValue &mv : list->items)
		{
			VehicleModel vm;
			vm.mod = mod;
			vm.unit = mv.text("unit_id");
			vm.length_m = float(mv.number("length_m", 0));
			vm.width_m = float(mv.number("width_m", 0));
			const JsonValue *vars = mv.get("variants");
			if (vm.unit.empty() || vm.length_m <= 0 || vars == nullptr || vars->kind != JsonValue::array_v)
				continue;
			bool good = true;
			std::string why;
			for (const JsonValue &var : vars->items)
			{
				const int lod = int(var.number("lod", -1));
				const std::string file = var.text("native_mesh"), sum = var.text("native_sha256");
				if (lod < 0 || lod > 2 || !plain_name(file) || sum.size() != 64)
				{
					good = false;
					why = "a variant without a level, a plain file name or a hash";
					break;
				}
				std::vector<uint8_t> bytes;
				if (!read(file, bytes))
				{
					good = false;
					why = file + " cannot be read";
					break;
				}
				if (sha256_hex(bytes.data(), bytes.size()) != lower(sum))
				{
					good = false;
					why = file + " is not the file the manifest names (its hash differs)";
					break;
				}
				GovModel gm;
				std::string bad;
				if (!gov_decode(bytes, gm, bad) || gm.version != 2)
				{
					good = false;
					why = file + ": " + (bad.empty() ? std::string("not GOV2") : bad);
					break;
				}
				bake_model(gm, vm.lods[lod]);
				vm.lod_count = std::max(vm.lod_count, lod + 1);
			}
			// every level up to the coarsest must be there
			for (int l = 0; good && l < vm.lod_count; ++l)
				if (vm.lods[l].verts.empty())
				{
					good = false;
					why = "a level of detail is missing";
				}
			if (!good || vm.lod_count == 0)
			{
				notes.push_back((mod.empty() ? std::string("game") : mod) + "/" + vm.unit + ": not used (" + why + ")");
				continue;
			}
			char line[200];
			snprintf(line, sizeof(line), "%s/%s: %d levels, %u / %u / %u triangles", mod.empty() ? "game" : mod.c_str(), vm.unit.c_str(), vm.lod_count, vm.lods[0].triangles,
				vm.lod_count > 1 ? vm.lods[1].triangles : 0u, vm.lod_count > 2 ? vm.lods[2].triangles : 0u);
			notes.push_back(line);
			models.push_back(std::move(vm));
			++added;
		}
		return added > 0;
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
} // namespace n3d
