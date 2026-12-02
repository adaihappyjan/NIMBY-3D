// The player's figure, seen in the third person (and standing where the first person's eye is): a
// VRM model the player puts beside the add-on as nimby3d_avatar.vrm (VRM 0.x or 1.0: a glTF 2.0
// binary with a humanoid skeleton). Its mesh, skeleton, materials and pictures are read here (PNG
// decoded here too); avatar_pose gives the joints' matrices for a moment of standing, walking,
// running or riding, procedurally (the model's own animations, if any, are not used). Pure C++.
//
// Nothing of a model is shipped with the add-on: models carry their authors' terms, and the
// character's own rights holders' (see the README).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "gltf_safe.h"      // the GLB's chunks and accessors, checked
#include "tiles.h"          // inflate_any
#include "vehicle_models.h" // JsonValue, JsonParser

namespace n3d
{
struct AvatarVertex
{
	float pos[3], nrm[3], uv[2];
	uint16_t joints[4];
	float weights[4];
};
static_assert(sizeof(AvatarVertex) == 56, "an avatar vertex is 56 bytes");

struct AvatarMaterial
{
	std::string name;
	int image = -1;                        // its picture, -1 none
	float colour[4] = { 1, 1, 1, 1 };      // linear base colour factor
	int alpha = 0;                         // 0 opaque, 1 cut out at `cutoff`, 2 blended
	float cutoff = 0.5f;
	bool outline = true;                   // drawn with an outline (not the see-through overlays of a face)
};
struct AvatarPart
{
	uint32_t first = 0, count = 0; // indices
	int material = 0;
};
struct AvatarImage
{
	int w = 0, h = 0;
	std::vector<uint8_t> rgba;
	float clear = 0; // the share of its texels more than half see-through
};
struct AvatarNode
{
	int parent = -1;
	float t[3] = { 0, 0, 0 }, r[4] = { 0, 0, 0, 1 }, s[3] = { 1, 1, 1 };
	std::string name;
};
// the humanoid bones the poses move
namespace hbone
{
enum : int
{
	hips, spine, chest, upper_chest, neck, head,
	l_shoulder, l_upper_arm, l_lower_arm, l_hand, r_shoulder, r_upper_arm, r_lower_arm, r_hand,
	l_upper_leg, l_lower_leg, l_foot, l_toes, r_upper_leg, r_lower_leg, r_foot, r_toes, count
};
inline const char *name(int b)
{
	static const char *const n[count] = { "hips", "spine", "chest", "upperChest", "neck", "head",
		"leftShoulder", "leftUpperArm", "leftLowerArm", "leftHand", "rightShoulder", "rightUpperArm", "rightLowerArm", "rightHand",
		"leftUpperLeg", "leftLowerLeg", "leftFoot", "leftToes", "rightUpperLeg", "rightLowerLeg", "rightFoot", "rightToes" };
	return b >= 0 && b < count ? n[b] : "?";
}
} // namespace hbone

struct AvatarModel
{
	std::string title, author, licence, version; // as the model's own meta says
	std::vector<AvatarVertex> verts;
	std::vector<uint32_t> idx;
	std::vector<AvatarPart> parts;   // one per primitive, in the file's order
	std::vector<AvatarMaterial> materials;
	std::vector<AvatarImage> images;
	std::vector<AvatarNode> nodes;   // all of the scene's nodes, parents before children not guaranteed
	std::vector<int> order;          // the nodes, each after its parent
	std::vector<int> joint_node;     // the skin's joints (the vertices' joint numbers): their nodes
	std::vector<float> ibm;          // ... and their inverse bind matrices, 16 each (column-major)
	int human[hbone::count];         // a node for each humanoid bone, -1 none
	float forward = -1;              // the way the model faces along its z axis: -1 (VRM 0.x) or +1 (1.0)
	float top = 1.6f, eye = 1.5f;    // its height and its eyes' (metres, as modelled)
	float lo[3] = { 0, 0, 0 }, hi[3] = { 0, 0, 0 };
	AvatarModel()
	{
		for (int &h : human)
			h = -1;
	}
};

namespace avatar_detail
{
inline bool fail(std::string &err, const std::string &why)
{
	err = why;
	return false;
}
// ---- PNG, 8-bit (or 16-bit, its high byte) grey, grey and alpha, RGB, RGBA, palette; not interlaced
inline bool decode_png(const uint8_t *d, size_t n, AvatarImage &out, std::string &err)
{
	static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
	if (n < 33 || memcmp(d, sig, 8) != 0)
		return fail(err, "not a PNG");
	const auto be32 = [](const uint8_t *p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]); };
	size_t at = 8;
	int w = 0, h = 0, depth = 0, type = 0, interlace = 0;
	std::vector<uint8_t> idat, palette, trns;
	while (at + 12 <= n)
	{
		const uint32_t len = be32(d + at);
		if (at + 12 + size_t(len) > n)
			return fail(err, "a PNG cut short");
		const uint8_t *type4 = d + at + 4, *body = d + at + 8;
		if (memcmp(type4, "IHDR", 4) == 0 && len >= 13)
		{
			w = int(be32(body));
			h = int(be32(body + 4));
			depth = body[8];
			type = body[9];
			interlace = body[12];
		}
		else if (memcmp(type4, "PLTE", 4) == 0)
			palette.assign(body, body + len);
		else if (memcmp(type4, "tRNS", 4) == 0)
			trns.assign(body, body + len);
		else if (memcmp(type4, "IDAT", 4) == 0)
			idat.insert(idat.end(), body, body + len);
		else if (memcmp(type4, "IEND", 4) == 0)
			break;
		at += 12 + size_t(len);
	}
	// The whole picture is held while it is read (and halved after, to the size kept): no more than
	// 64 million pixels, and 320 MB of rows as they inflate (an 8192 x 8192 RGBA picture fits; a
	// 16384 x 16384 one took gigabytes)
	if (w <= 0 || h <= 0 || uint64_t(w) * uint64_t(h) > (uint64_t(1) << 26))
		return fail(err, "a PNG of no size, or too large");
	if (interlace != 0)
		return fail(err, "an interlaced PNG");
	const int ch = type == 0 ? 1 : (type == 2 ? 3 : (type == 3 ? 1 : (type == 4 ? 2 : (type == 6 ? 4 : 0))));
	// (a palette's indices are 1, 2, 4 or 8 bits; the others 8 or 16, the high byte of 16 kept)
	if (ch == 0 || (type == 3 ? !(depth == 1 || depth == 2 || depth == 4 || depth == 8) : (depth != 8 && depth != 16)))
		return fail(err, "a PNG of a kind not read here");
	const size_t bits = size_t(ch) * size_t(depth), stride = (size_t(w) * bits + 7) / 8, bpp = std::max<size_t>(1, bits / 8);
	const size_t need = (stride + 1) * size_t(h);
	if (need > (size_t(320) << 20))
		return fail(err, "a PNG too large");
	std::vector<uint8_t> raw;
	if (!inflate_any(idat.data(), idat.size(), raw, need + 1024))
		return fail(err, "a PNG's data does not inflate");
	if (raw.size() < need)
		return fail(err, "a PNG's data is short");
	std::vector<uint8_t> cur(stride), prev(stride, 0);
	out.w = w;
	out.h = h;
	out.rgba.assign(size_t(w) * size_t(h) * 4, 255);
	for (int y = 0; y < h; ++y)
	{
		const uint8_t *line = raw.data() + size_t(y) * (stride + 1);
		const uint8_t f = line[0];
		for (size_t i = 0; i < stride; ++i)
		{
			const uint8_t x = line[1 + i];
			const uint8_t a = i >= bpp ? cur[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0;
			uint8_t v;
			switch (f)
			{
			case 0: v = x; break;
			case 1: v = uint8_t(x + a); break;
			case 2: v = uint8_t(x + b); break;
			case 3: v = uint8_t(x + ((int(a) + int(b)) >> 1)); break;
			case 4:
			{
				const int p = int(a) + int(b) - int(c), pa = std::abs(p - int(a)), pb = std::abs(p - int(b)), pc = std::abs(p - int(c));
				v = uint8_t(x + (pa <= pb && pa <= pc ? a : (pb <= pc ? b : c)));
				break;
			}
			default: return fail(err, "a PNG with an unknown filter");
			}
			cur[i] = v;
		}
		uint8_t *o = out.rgba.data() + size_t(y) * size_t(w) * 4;
		for (int x = 0; x < w; ++x, o += 4)
		{
			if (type == 3)
			{
				const size_t bit = size_t(x) * size_t(depth);
				const int k = depth == 8 ? cur[size_t(x)] : (cur[bit / 8] >> (8 - depth - int(bit % 8))) & ((1 << depth) - 1);
				if (size_t(k) * 3 + 2 < palette.size())
				{
					o[0] = palette[size_t(k) * 3];
					o[1] = palette[size_t(k) * 3 + 1];
					o[2] = palette[size_t(k) * 3 + 2];
				}
				o[3] = size_t(k) < trns.size() ? trns[size_t(k)] : 255;
				continue;
			}
			const size_t step = size_t(depth / 8);
			const auto sample = [&](int c) { return cur[(size_t(x) * size_t(ch) + size_t(c)) * step]; }; // (16-bit: the high byte)
			if (ch == 1 || ch == 2)
			{
				o[0] = o[1] = o[2] = sample(0);
				o[3] = ch == 2 ? sample(1) : 255;
			}
			else
			{
				o[0] = sample(0);
				o[1] = sample(1);
				o[2] = sample(2);
				o[3] = ch == 4 ? sample(3) : 255;
			}
		}
		std::swap(cur, prev);
	}
	return true;
}
// a picture no larger than `most` along either side: halved, averaging, until it is
inline void shrink(AvatarImage &im, int most)
{
	most = std::max(1, most);
	while (im.w > most || im.h > most)
	{
		const int w = std::max(1, im.w / 2), h = std::max(1, im.h / 2);
		std::vector<uint8_t> o(size_t(w) * size_t(h) * 4);
		for (int y = 0; y < h; ++y)
			for (int x = 0; x < w; ++x)
				for (int c = 0; c < 4; ++c)
				{
					int s = 0;
					for (int j = 0; j < 2; ++j)
						for (int i = 0; i < 2; ++i)
							s += im.rgba[(size_t(std::min(im.h - 1, y * 2 + j)) * size_t(im.w) + size_t(std::min(im.w - 1, x * 2 + i))) * 4 + size_t(c)];
					o[(size_t(y) * size_t(w) + size_t(x)) * 4 + size_t(c)] = uint8_t((s + 2) / 4);
				}
		im.rgba.swap(o);
		im.w = w;
		im.h = h;
	}
}
// ---- quaternions (x, y, z, w) and matrices (4 x 4 column-major, as glTF has them)
struct Q
{
	float x = 0, y = 0, z = 0, w = 1;
};
inline Q qmul(Q a, Q b)
{
	return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
		a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}
inline Q qinv(Q a) { return { -a.x, -a.y, -a.z, a.w }; }
inline Q qaxis(float ax, float ay, float az, float angle)
{
	const float l = std::sqrt(ax * ax + ay * ay + az * az), s = std::sin(angle * 0.5f) / (l > 1e-9f ? l : 1.f);
	return { ax * s, ay * s, az * s, std::cos(angle * 0.5f) };
}
inline void qrot(Q q, const float v[3], float out[3])
{
	// v + 2 w (q x v) + 2 q x (q x v)
	const float tx = 2 * (q.y * v[2] - q.z * v[1]), ty = 2 * (q.z * v[0] - q.x * v[2]), tz = 2 * (q.x * v[1] - q.y * v[0]);
	out[0] = v[0] + q.w * tx + (q.y * tz - q.z * ty);
	out[1] = v[1] + q.w * ty + (q.z * tx - q.x * tz);
	out[2] = v[2] + q.w * tz + (q.x * ty - q.y * tx);
}
// the rotation taking direction a to direction b (both unit)
inline Q qfrom_to(const float a[3], const float b[3])
{
	const float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
	if (d < -0.9999f)
		return qaxis(0, 0, 1, 3.14159265f);
	Q q{ a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0], 1.f + d };
	const float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
	return { q.x / l, q.y / l, q.z / l, q.w / l };
}
inline void trs(const float t[3], Q r, const float s[3], float m[16])
{
	const float x = r.x, y = r.y, z = r.z, w = r.w;
	const float R[9] = { 1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),
		2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
		2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y) }; // columns
	for (int c = 0; c < 3; ++c)
	{
		for (int k = 0; k < 3; ++k)
			m[c * 4 + k] = R[c * 3 + k] * s[c];
		m[c * 4 + 3] = 0;
	}
	m[12] = t[0];
	m[13] = t[1];
	m[14] = t[2];
	m[15] = 1;
}
inline void mmul(const float a[16], const float b[16], float o[16])
{
	float r[16];
	for (int c = 0; c < 4; ++c)
		for (int k = 0; k < 4; ++k)
			r[c * 4 + k] = a[k] * b[c * 4] + a[4 + k] * b[c * 4 + 1] + a[8 + k] * b[c * 4 + 2] + a[12 + k] * b[c * 4 + 3];
	memcpy(o, r, sizeof r);
}
// The inverse of an affine matrix (its last row 0 0 0 1). False where it has none (a node scaled to
// nothing, or a matrix not finite).
inline bool invert_affine(const float m[16], float o[16])
{
	// the 3 x 3 by rows (a b c / d e f / g h i): element (row r, column c) is m[c * 4 + r]
	const double a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], i = m[10];
	const double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
	const double det = a * A + b * B + c * C;
	if (!(std::fabs(det) > 1e-12) || !std::isfinite(det))
		return false;
	const double inv[9] = { A / det, -(b * i - c * h) / det, (b * f - c * e) / det,
		B / det, (a * i - c * g) / det, -(a * f - c * d) / det,
		C / det, -(a * h - b * g) / det, (a * e - b * d) / det }; // by rows
	for (int r = 0; r < 3; ++r)
	{
		for (int k = 0; k < 3; ++k)
			o[k * 4 + r] = float(inv[r * 3 + k]);
		o[12 + r] = float(-(inv[r * 3] * m[12] + inv[r * 3 + 1] * m[13] + inv[r * 3 + 2] * m[14]));
		o[r * 4 + 3] = 0;
	}
	o[15] = 1;
	for (int k = 0; k < 16; ++k)
		if (!std::isfinite(o[k]))
			return false;
	return true;
}

constexpr size_t kMostJoints = 1024;           // in all the skins together (the add-on draws 256)
constexpr size_t kMostVertices = size_t(1) << 22;
constexpr size_t kMostIndices = size_t(1) << 25;

inline bool read_avatar_file(const std::vector<uint8_t> &file, AvatarModel &out, std::string &err, int most_px)
{
	gltf::Glb glb;
	if (!gltf::read_glb_chunks(file, glb, err))
	{
		if (err == "not a glTF 2.0 binary")
			err += " (a .vrm or .glb)";
		return false;
	}
	const JsonValue &j = glb.json;
	const uint8_t *bin = glb.bin;
	const size_t bin_len = glb.bin_len;
	const JsonValue *accessors = j.get("accessors"), *views = j.get("bufferViews"), *meshes = j.get("meshes"), *nodes = j.get("nodes");
	if (accessors == nullptr || views == nullptr || meshes == nullptr || nodes == nullptr)
		return fail(err, "accessors, buffer views, meshes or nodes missing");
	// ---- accessors (gltf_safe.h: each element of one is inside the binary chunk)
	using Acc = gltf::Accessor;
	const auto accessor = [&](int index, Acc &a) { return gltf::accessor(accessors, views, index, bin, bin_len, a); };
	const auto value = [](const Acc &a, size_t i, int c) -> float {
		const uint8_t *p = a.p + i * a.stride;
		switch (a.type)
		{
		case 5126: { float v; memcpy(&v, p + size_t(c) * 4, 4); return v; }
		case 5125: { uint32_t v; memcpy(&v, p + size_t(c) * 4, 4); return float(v); }
		case 5123: { uint16_t v; memcpy(&v, p + size_t(c) * 2, 2); return a.norm ? float(v) / 65535.f : float(v); }
		case 5122: { int16_t v; memcpy(&v, p + size_t(c) * 2, 2); return a.norm ? std::max(-1.f, float(v) / 32767.f) : float(v); }
		case 5121: return a.norm ? float(p[c]) / 255.f : float(p[c]);
		case 5120: return a.norm ? std::max(-1.f, float(int8_t(p[c])) / 127.f) : float(int8_t(p[c]));
		default: return 0.f;
		}
	};
	// a vertex's index as the whole number it is (not through a float, which holds only 24 bits);
	// one that is none (negative, or a float not whole): past every vertex
	const auto index_at = [&](const Acc &a, size_t i) -> uint32_t {
		const uint8_t *p = a.p + i * a.stride;
		switch (a.type)
		{
		case 5125: { uint32_t v; memcpy(&v, p, 4); return v; }
		case 5123: { uint16_t v; memcpy(&v, p, 2); return v; }
		case 5121: return p[0];
		default:
		{
			const float f = value(a, i, 0);
			return f >= 0 && f < 4294967040.f && f == std::floor(f) ? uint32_t(f) : 0xFFFFFFFFu;
		}
		}
	};
	// ---- the pictures
	if (const JsonValue *images = j.get("images"))
		for (const JsonValue &im : images->items)
		{
			AvatarImage pic;
			std::string why;
			bool ok = false;
			gltf::View v;
			if (gltf::buffer_view(views, gltf::index(im, "bufferView"), bin_len, v))
				ok = decode_png(bin + v.off, v.len, pic, why);
			if (!ok)
			{
				// (a picture not read here, a JPEG say: a plain white one, and the material's colour shows)
				pic = AvatarImage();
				pic.w = pic.h = 1;
				pic.rgba = { 255, 255, 255, 255 };
			}
			shrink(pic, most_px);
			size_t clear = 0;
			for (size_t k = 3; k < pic.rgba.size(); k += 4)
				clear += pic.rgba[k] < 128 ? 1 : 0;
			pic.clear = float(clear) / float(std::max<size_t>(1, pic.rgba.size() / 4));
			out.images.push_back(std::move(pic));
		}
	std::vector<int> tex_image;
	if (const JsonValue *textures = j.get("textures"))
		for (const JsonValue &t : textures->items)
			tex_image.push_back(gltf::index(t, "source"));
	// ---- materials
	if (const JsonValue *materials = j.get("materials"))
		for (const JsonValue &m : materials->items)
		{
			AvatarMaterial mt;
			mt.name = m.text("name");
			if (const JsonValue *pbr = m.get("pbrMetallicRoughness"))
			{
				if (const JsonValue *bc = pbr->get("baseColorFactor"); bc != nullptr && bc->items.size() == 4)
					for (int k = 0; k < 4; ++k)
						mt.colour[k] = float(bc->items[size_t(k)].num);
				if (const JsonValue *bt = pbr->get("baseColorTexture"))
				{
					const int t = gltf::index(*bt, "index");
					mt.image = t >= 0 && size_t(t) < tex_image.size() ? tex_image[size_t(t)] : -1;
					if (mt.image >= int(out.images.size()))
						mt.image = -1;
				}
			}
			const std::string am = m.text("alphaMode");
			mt.alpha = am == "MASK" ? 1 : (am == "BLEND" ? 2 : 0);
			mt.cutoff = float(m.number("alphaCutoff", 0.5));
			out.materials.push_back(mt);
		}
	if (out.materials.empty())
		out.materials.push_back(AvatarMaterial());
	// (the see-through overlays of a face, its eyes, brows, cheeks: no outline round them)
	for (AvatarMaterial &m : out.materials)
		m.outline = !(m.alpha == 2 && m.image >= 0 && out.images[size_t(m.image)].clear > 0.25f);
	// ---- nodes: their transforms, parents, and an order with each after its parent
	out.nodes.resize(nodes->items.size());
	for (size_t i = 0; i < nodes->items.size(); ++i)
	{
		const JsonValue &nd = nodes->items[i];
		AvatarNode &n = out.nodes[i];
		n.name = nd.text("name");
		const auto read = [&](const char *key, float *dst, size_t count) {
			if (const JsonValue *v = nd.get(key); v != nullptr && v->items.size() == count)
				for (size_t k = 0; k < count; ++k)
					dst[k] = float(v->items[k].num);
		};
		read("translation", n.t, 3);
		read("rotation", n.r, 4);
		read("scale", n.s, 3);
		if (const JsonValue *mx = nd.get("matrix"); mx != nullptr && mx->items.size() == 16)
		{
			// (a matrix: its translation and, assuming no shear, its rotation and scale)
			float m[16];
			for (int k = 0; k < 16; ++k)
				m[k] = float(mx->items[size_t(k)].num);
			n.t[0] = m[12]; n.t[1] = m[13]; n.t[2] = m[14];
			for (int c = 0; c < 3; ++c)
				n.s[c] = std::sqrt(m[c * 4] * m[c * 4] + m[c * 4 + 1] * m[c * 4 + 1] + m[c * 4 + 2] * m[c * 4 + 2]);
			const float r00 = m[0] / n.s[0], r11 = m[5] / n.s[1], r22 = m[10] / n.s[2];
			const float tr = r00 + r11 + r22;
			if (tr > 0)
			{
				const float s = std::sqrt(tr + 1.f) * 2.f;
				n.r[3] = 0.25f * s;
				n.r[0] = (m[6] / n.s[1] - m[9] / n.s[2]) / s;
				n.r[1] = (m[8] / n.s[2] - m[2] / n.s[0]) / s;
				n.r[2] = (m[1] / n.s[0] - m[4] / n.s[1]) / s;
			}
		}
		if (const JsonValue *ch = nd.get("children"))
			for (const JsonValue &c : ch->items)
			{
				const int ci = gltf::index(c.num);
				if (ci >= 0 && size_t(ci) < out.nodes.size())
					out.nodes[size_t(ci)].parent = int(i);
			}
	}
	const size_t nn = out.nodes.size();
	{
		// each node's depth (the parents above it), walking up from each node once: a node met again on
		// the way up is a parent of itself (its own child, or a ring of nodes), and such a model is not
		// read (its pose, worked out from the parents down, would have no top to start from)
		std::vector<int> depth(nn, -1); // -1 not known yet, -2 on the way being walked now
		std::vector<int> path;
		for (size_t i = 0; i < nn; ++i)
		{
			path.clear();
			int k = int(i);
			while (k >= 0 && depth[size_t(k)] == -1)
			{
				depth[size_t(k)] = -2;
				path.push_back(k);
				k = out.nodes[size_t(k)].parent;
			}
			if (k >= 0 && depth[size_t(k)] == -2)
				return fail(err, "its nodes' parents go round in a ring (a node is its own parent)");
			int d = k >= 0 ? depth[size_t(k)] + 1 : 0;
			for (auto it = path.rbegin(); it != path.rend(); ++it)
				depth[size_t(*it)] = d++;
		}
		for (size_t i = 0; i < nn; ++i)
			out.order.push_back(int(i));
		std::stable_sort(out.order.begin(), out.order.end(), [&](int a, int b) { return depth[size_t(a)] < depth[size_t(b)]; });
	}
	// the rest pose's places of the nodes (model space)
	std::vector<float> rest(nn * 16);
	for (int i : out.order)
	{
		const AvatarNode &n = out.nodes[size_t(i)];
		float m[16];
		trs(n.t, Q{ n.r[0], n.r[1], n.r[2], n.r[3] }, n.s, m);
		if (n.parent >= 0)
			mmul(&rest[size_t(n.parent) * 16], m, &rest[size_t(i) * 16]);
		else
			memcpy(&rest[size_t(i) * 16], m, sizeof m);
	}
	// ---- the skins: the joints of each skin a mesh uses, in one list (the vertices' joint numbers),
	// the first skin's first and as they are in it
	const JsonValue *skins = j.get("skins");
	if (skins == nullptr || skins->items.empty())
		return fail(err, "it has no skeleton (glTF skin)");
	// a joint (a node, and the inverse of where it holds the vertices at rest): the same one already in
	// the list if `share`, else a new one; -1 when the list is full
	const auto add_joint = [&](int node, const float ib[16], bool share) -> int {
		if (share)
			for (size_t k = 0; k < out.joint_node.size(); ++k)
				if (out.joint_node[k] == node && memcmp(&out.ibm[k * 16], ib, 16 * sizeof(float)) == 0)
					return int(k);
		if (out.joint_node.size() >= kMostJoints)
			return -1;
		out.joint_node.push_back(node);
		out.ibm.insert(out.ibm.end(), ib, ib + 16);
		return int(out.joint_node.size() - 1);
	};
	// skin s's joints as places in the list, read the first time a mesh asks; empty: a skin of no
	// joints (its meshes are then bound to their nodes, like meshes without a skin)
	std::vector<std::vector<uint16_t>> skin_joints(skins->items.size());
	std::vector<char> skin_read(skins->items.size(), 0);
	bool joints_full = false;
	const auto skin_of = [&](size_t s) -> const std::vector<uint16_t> & {
		if (skin_read[s])
			return skin_joints[s];
		skin_read[s] = 1;
		const JsonValue &sk = skins->items[s];
		std::vector<int> jn;
		if (const JsonValue *list = sk.get("joints"))
			for (const JsonValue &v : list->items)
				jn.push_back(gltf::index(v.num));
		if (jn.empty() || jn.size() > kMostJoints)
			return skin_joints[s];
		Acc a;
		const bool have = accessor(gltf::index(sk, "inverseBindMatrices"), a) && a.comp == 16 && a.count >= jn.size() && a.type == 5126;
		for (size_t i = 0; i < jn.size(); ++i)
		{
			float ib[16] = {};
			if (have)
				for (int k = 0; k < 16; ++k)
					ib[k] = value(a, i, k);
			else
				for (int k = 0; k < 4; ++k)
					ib[k * 5] = 1.f;
			// (the first skin's joints keep their own places, two of one node and all)
			const int at = add_joint(jn[i], ib, s != 0);
			if (at < 0)
			{
				joints_full = true;
				skin_joints[s].clear();
				break;
			}
			skin_joints[s].push_back(uint16_t(at));
		}
		return skin_joints[s];
	};
	if (skin_of(0).empty())
		return fail(err, "its skeleton has no joints, or too many");
	// ---- the meshes of the nodes, each primitive a part. A node's mesh with a skin is bound to that
	// skin's joints; one without (a hat, a bag) to its node: its vertices put where the node holds
	// them at rest, and moved as that node moves.
	std::set<std::pair<int, int>> done; // (mesh, its skin; or -2 - its node without one): each read once
	for (size_t ni = 0; ni < nodes->items.size(); ++ni)
	{
		const JsonValue &nd = nodes->items[ni];
		const int mi = gltf::index(nd, "mesh");
		if (mi < 0 || size_t(mi) >= meshes->items.size())
			continue;
		const JsonValue *prims = meshes->items[size_t(mi)].get("primitives");
		if (prims == nullptr)
			continue;
		const int si = gltf::index(nd, "skin");
		const std::vector<uint16_t> *joints = si >= 0 && size_t(si) < skins->items.size() ? &skin_of(size_t(si)) : nullptr;
		if (joints_full)
			return fail(err, "its skeletons have too many joints");
		if (joints != nullptr && joints->empty())
			joints = nullptr;
		if (!done.insert({ mi, joints != nullptr ? si : -2 - int(ni) }).second)
			continue;
		int rigid = -1;
		float place[16], back[16];
		if (joints == nullptr)
		{
			memcpy(place, &rest[ni * 16], sizeof place);
			if (!invert_affine(place, back))
				continue; // (a node scaled to nothing: nothing of it shows)
			rigid = add_joint(int(ni), back, true);
			if (rigid < 0)
				return fail(err, "its skeletons have too many joints");
		}
		// primitives often share one set of vertices: each set read once
		struct Set { int pos; uint32_t base; size_t count; };
		std::vector<Set> sets;
		for (const JsonValue &pr : prims->items)
		{
			const JsonValue *attr = pr.get("attributes");
			if (attr == nullptr || gltf::index(pr, "mode", 4) != 4)
				continue;
			const int pos_i = gltf::index(*attr, "POSITION");
			const Set *set = nullptr;
			for (const Set &s : sets)
				if (s.pos == pos_i)
					set = &s;
			if (set == nullptr)
			{
				Acc P, N, T, J, W;
				if (!accessor(pos_i, P) || P.comp != 3)
					return fail(err, "a primitive without positions");
				const bool hn = accessor(gltf::index(*attr, "NORMAL"), N) && N.comp == 3 && N.count == P.count;
				const bool ht = accessor(gltf::index(*attr, "TEXCOORD_0"), T) && T.comp == 2 && T.count == P.count;
				const bool hj = joints != nullptr && accessor(gltf::index(*attr, "JOINTS_0"), J) && J.comp == 4 && J.count == P.count;
				const bool hw = joints != nullptr && accessor(gltf::index(*attr, "WEIGHTS_0"), W) && W.comp == 4 && W.count == P.count;
				if (P.count > kMostVertices - out.verts.size())
					return fail(err, "too many vertices");
				const uint32_t base = uint32_t(out.verts.size());
				for (size_t v = 0; v < P.count; ++v)
				{
					AvatarVertex av = {};
					for (int c = 0; c < 3; ++c)
					{
						av.pos[c] = value(P, v, c);
						av.nrm[c] = hn ? value(N, v, c) : (c == 1 ? 1.f : 0.f);
					}
					if (ht)
					{
						av.uv[0] = value(T, v, 0);
						av.uv[1] = value(T, v, 1);
					}
					if (rigid >= 0)
					{
						// where its node holds it at rest; the normal by the inverse's transpose
						float p[3], q[3];
						for (int r = 0; r < 3; ++r)
						{
							p[r] = place[r] * av.pos[0] + place[4 + r] * av.pos[1] + place[8 + r] * av.pos[2] + place[12 + r];
							q[r] = back[r * 4] * av.nrm[0] + back[r * 4 + 1] * av.nrm[1] + back[r * 4 + 2] * av.nrm[2];
						}
						const float l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
						for (int r = 0; r < 3; ++r)
						{
							av.pos[r] = p[r];
							av.nrm[r] = l > 1e-12f ? q[r] / l : (r == 1 ? 1.f : 0.f);
						}
						av.joints[0] = uint16_t(rigid);
						av.weights[0] = 1.f;
						out.verts.push_back(av);
						continue;
					}
					float sum = 0;
					for (int c = 0; c < 4; ++c)
					{
						// (a joint number past the skin's: its last; one that is not a number: its first)
						const float jn = hj ? value(J, v, c) : 0.f;
						const size_t slot = jn >= 1.f ? size_t(std::min(jn, float(joints->size() - 1))) : 0;
						av.joints[c] = (*joints)[slot];
						av.weights[c] = hw ? std::max(0.f, value(W, v, c)) : (c == 0 ? 1.f : 0.f);
						sum += av.weights[c];
					}
					for (int c = 0; c < 4; ++c)
						av.weights[c] = sum > 1e-6f ? av.weights[c] / sum : (c == 0 ? 1.f : 0.f);
					out.verts.push_back(av);
				}
				sets.push_back({ pos_i, base, P.count });
				set = &sets.back();
			}
			Acc I;
			AvatarPart part;
			part.first = uint32_t(out.idx.size());
			part.material = std::min(gltf::index(pr, "material", 0), int(out.materials.size()) - 1);
			if (accessor(gltf::index(pr, "indices"), I) && I.comp == 1)
			{
				if (I.count > kMostIndices - out.idx.size())
					return fail(err, "too many triangles");
				for (size_t k = 0; k < I.count; ++k)
				{
					const uint32_t ix = index_at(I, k);
					if (ix >= set->count)
						return fail(err, "an index past its vertices");
					out.idx.push_back(set->base + ix);
				}
			}
			part.count = uint32_t(out.idx.size()) - part.first;
			part.count -= part.count % 3;
			out.idx.resize(part.first + part.count);
			if (part.count > 0)
				out.parts.push_back(part);
		}
	}
	if (out.verts.empty() || out.idx.empty())
		return fail(err, "it has no mesh");
	for (uint32_t i : out.idx)
		if (i >= out.verts.size())
			return fail(err, "an index past its vertices");
	// ---- VRM: the meta, the humanoid bones, which way it faces
	const JsonValue *ext = j.get("extensions");
	const JsonValue *vrm0 = ext != nullptr ? ext->get("VRM") : nullptr, *vrm1 = ext != nullptr ? ext->get("VRMC_vrm") : nullptr;
	if (vrm1 != nullptr)
	{
		out.version = "VRM 1.0";
		if (const JsonValue *meta = vrm1->get("meta"))
		{
			out.title = meta->text("name");
			if (const JsonValue *au = meta->get("authors"); au != nullptr && !au->items.empty())
				out.author = au->items[0].str;
			out.licence = meta->text("licenseUrl");
		}
		if (const JsonValue *hum = vrm1->get("humanoid"))
			if (const JsonValue *hb = hum->get("humanBones"))
				for (int b = 0; b < hbone::count; ++b)
					if (const JsonValue *bone = hb->get(hbone::name(b)))
						out.human[b] = gltf::index(*bone, "node");
	}
	else if (vrm0 != nullptr)
	{
		out.version = "VRM 0.x";
		if (const JsonValue *meta = vrm0->get("meta"))
		{
			out.title = meta->text("title");
			out.author = meta->text("author");
			out.licence = meta->text("licenseName");
		}
		if (const JsonValue *hum = vrm0->get("humanoid"))
			if (const JsonValue *hb = hum->get("humanBones"))
				for (const JsonValue &bone : hb->items)
				{
					const std::string nm = bone.text("bone");
					for (int b = 0; b < hbone::count; ++b)
						if (nm == hbone::name(b))
							out.human[b] = gltf::index(bone, "node");
				}
	}
	else
		out.version = "glTF";
	for (int &h : out.human)
		if (h < 0 || size_t(h) >= out.nodes.size())
			h = -1;
	if (out.human[hbone::hips] < 0 || out.human[hbone::head] < 0)
		return fail(err, "no humanoid bones (hips, head): not a VRM");
	const auto at = [&](int bone, int c) { return rest[size_t(out.human[bone]) * 16 + 12 + size_t(c)]; };
	// which way it faces: its toes ahead of its feet (else, by the version: 0.x looks down -z)
	out.forward = out.version == "VRM 1.0" ? 1.f : -1.f;
	if (out.human[hbone::l_toes] >= 0 && out.human[hbone::l_foot] >= 0)
	{
		const float dz = at(hbone::l_toes, 2) - at(hbone::l_foot, 2);
		if (std::fabs(dz) > 0.01f)
			out.forward = dz > 0 ? 1.f : -1.f;
	}
	for (int c = 0; c < 3; ++c)
	{
		out.lo[c] = 1e9f;
		out.hi[c] = -1e9f;
	}
	for (const AvatarVertex &v : out.verts)
		for (int c = 0; c < 3; ++c)
		{
			out.lo[c] = std::min(out.lo[c], v.pos[c]);
			out.hi[c] = std::max(out.hi[c], v.pos[c]);
		}
	out.top = out.hi[1] - std::min(0.f, out.lo[1]);
	out.eye = at(hbone::head, 1) + 0.06f;
	return true;
}
} // namespace avatar_detail

// The model in `file` into `out`. Pictures larger than `most_px` are halved until they fit. False,
// `err` saying why, if it cannot be read (and `out` empty). The file is the player's: nothing in it,
// a size, a count or a node's place, is taken on trust, and running out of memory reading it is only
// a model that cannot be read.
inline bool read_avatar(const std::vector<uint8_t> &file, AvatarModel &out, std::string &err, int most_px = 2048)
{
	out = AvatarModel();
	bool ok = false;
	try
	{
		ok = avatar_detail::read_avatar_file(file, out, err, most_px);
	}
	catch (const std::exception &e)
	{
		ok = false;
		out = AvatarModel(); // (what it held let go first)
		err = std::string("it could not be read: ") + e.what();
	}
	catch (...)
	{
		ok = false;
		out = AvatarModel();
		err = "it could not be read";
	}
	if (!ok)
		out = AvatarModel();
	return ok;
}

// ---- poses
struct AvatarPose
{
	float time = 0;      // seconds, for breathing
	float stride = 0;    // the walk's phase, radians (two steps a turn)
	float pace = 0;      // 0 standing .. 1 walking .. 2 running
	float look = 0;      // the head turned up (positive) or down, radians
	float air = 0;       // 0 on its feet .. 1 in the air (a jump): the knees drawn up, the arms out
};

// The joints' matrices for the pose: 12 floats each (the rows of a 3 x 4 matrix taking a vertex of the
// rest pose to its place, model space). The model's rest pose may be a T or an A: the arms are hung
// down from wherever they rest.
inline void avatar_pose(const AvatarModel &m, const AvatarPose &p, std::vector<float> &rows)
{
	using namespace avatar_detail;
	const size_t nn = m.nodes.size();
	// each node's rest rotation, accumulated (model space)
	std::vector<Q> rest_world(nn), world(nn);
	std::vector<float> place(nn * 16);
	for (int i : m.order)
	{
		const AvatarNode &n = m.nodes[size_t(i)];
		const Q r{ n.r[0], n.r[1], n.r[2], n.r[3] };
		rest_world[size_t(i)] = n.parent >= 0 ? qmul(rest_world[size_t(n.parent)], r) : r;
	}
	// what each humanoid bone is turned by, in model space (applied over its rest rotation)
	std::vector<Q> delta(nn);
	std::vector<char> has(nn, 0);
	const float f = m.forward; // the model faces +z (1) or -z (-1)
	const float kRad = 3.14159265f / 180.f;
	// about the model's right-left axis: positive tips what points down forward (and what points up,
	// the spine, the head, backward: the face up)
	const auto pitch = [&](float deg) { return qaxis(1, 0, 0, deg * kRad * -f); };
	const auto set = [&](int bone, Q q) {
		const int nd = m.human[bone];
		if (nd >= 0)
		{
			delta[size_t(nd)] = q;
			has[size_t(nd)] = 1;
		}
	};
	const auto node_pos = [&](int bone, float out[3]) {
		// the rest place of a bone (model space), from the rest matrices up its parents (read_avatar
		// turns down a model whose parents go round in a ring; a walk longer than there are nodes
		// stops all the same)
		const int nd = m.human[bone];
		out[0] = out[1] = out[2] = 0;
		if (nd < 0 || size_t(nd) >= nn)
			return;
		float acc[16];
		trs(m.nodes[size_t(nd)].t, Q{ m.nodes[size_t(nd)].r[0], m.nodes[size_t(nd)].r[1], m.nodes[size_t(nd)].r[2], m.nodes[size_t(nd)].r[3] }, m.nodes[size_t(nd)].s, acc);
		int k = m.nodes[size_t(nd)].parent;
		for (size_t steps = 0; k >= 0 && size_t(k) < nn && steps < nn; ++steps)
		{
			float pm[16];
			const AvatarNode &pn = m.nodes[size_t(k)];
			trs(pn.t, Q{ pn.r[0], pn.r[1], pn.r[2], pn.r[3] }, pn.s, pm);
			mmul(pm, acc, acc);
			k = pn.parent;
		}
		out[0] = acc[12]; out[1] = acc[13]; out[2] = acc[14];
	};
	const float walk = std::min(1.f, p.pace), run = std::clamp(p.pace - 1.f, 0.f, 1.f);
	const float s = std::sin(p.stride), c = std::cos(p.stride);
	const float breathe = std::sin(p.time * 1.7f);
	// legs: forward and back, the knee bent as the leg comes through, the foot kept level-ish
	const float leg_amp = 26.f * walk + 16.f * run;
	// (the knee bends most as the leg swings through, under the body, its foot lifted off the ground)
	const float knee_l = 5.f * walk + (50.f * walk + 55.f * run) * std::pow(std::max(0.f, c), 1.5f) + 6.f * run;
	const float knee_r = 5.f * walk + (50.f * walk + 55.f * run) * std::pow(std::max(0.f, -c), 1.5f) + 6.f * run;
	// (in the air the stride stops, the thighs come up and the knees bend, one more than the other)
	const float air = std::clamp(p.air, 0.f, 1.f), swing_legs = leg_amp * s * (1.f - air);
	const Q ul = pitch(swing_legs + 38.f * air), ur = pitch(-swing_legs + 24.f * air);
	set(hbone::l_upper_leg, ul);
	set(hbone::r_upper_leg, ur);
	const Q ll = qmul(ul, pitch(-(knee_l + 70.f * air))), lr = qmul(ur, pitch(-(knee_r + 50.f * air)));
	set(hbone::l_lower_leg, ll);
	set(hbone::r_lower_leg, lr);
	set(hbone::l_foot, qmul(ll, pitch((knee_l + 70.f * air) * 0.6f - swing_legs * 0.3f)));
	set(hbone::r_foot, qmul(lr, pitch((knee_r + 50.f * air) * 0.6f + swing_legs * 0.3f)));
	// the body: leaning into a run, turning a little against the hips, breathing
	const float lean = 3.f * walk + 9.f * run;
	const Q hips_turn = qaxis(0, 1, 0, 6.f * kRad * s * walk);
	set(hbone::hips, hips_turn);
	const Q spine = qmul(qmul(hips_turn, qaxis(0, 1, 0, -10.f * kRad * s * walk)), pitch(-lean * 0.5f + 0.8f * breathe));
	set(hbone::spine, spine);
	const Q chest = qmul(spine, pitch(-lean * 0.5f + 0.6f * breathe));
	if (m.human[hbone::chest] >= 0)
		set(hbone::chest, chest);
	if (m.human[hbone::upper_chest] >= 0)
		set(hbone::upper_chest, chest);
	const Q neck = qmul(chest, pitch(lean * 0.7f));
	set(hbone::neck, neck);
	set(hbone::head, qmul(neck, pitch(std::clamp(p.look * 0.6f, -0.6f, 0.5f) / kRad)));
	// arms: hung down from their rest (T or A), swinging against the legs, elbows bent more running
	for (int side = 0; side < 2; ++side)
	{
		const int ua = side == 0 ? hbone::l_upper_arm : hbone::r_upper_arm, la = side == 0 ? hbone::l_lower_arm : hbone::r_lower_arm, hd = side == 0 ? hbone::l_hand : hbone::r_hand;
		if (m.human[ua] < 0 || m.human[la] < 0)
			continue;
		float a[3], b[3];
		node_pos(ua, a);
		node_pos(la, b);
		float d[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
		const float dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
		if (dl < 1e-5f)
			continue;
		for (float &v : d)
			v /= dl;
		// down, a little out to its side and a little forward
		const float out_x = d[0] >= 0 ? 1.f : -1.f;
		float want[3] = { out_x * (0.16f + 0.55f * air), -0.985f + 0.45f * air, f * 0.06f };
		const float wl = std::sqrt(want[0] * want[0] + want[1] * want[1] + want[2] * want[2]);
		for (float &v : want)
			v /= wl;
		const Q hang = qfrom_to(d, want);
		const float swing = (side == 0 ? -1.f : 1.f) * (18.f * walk + 22.f * run) * s;
		const Q upper = qmul(qmul(chest, pitch(swing)), hang);
		set(ua, upper);
		const float elbow = 8.f + 10.f * walk + 70.f * run + 2.f * breathe;
		// the elbow bends the forearm forward: about the axis across the hung arm
		float across[3] = { 0, 0, 0 };
		{
			// the arm's direction as hung, crossed with the body's forward: the axis to bend about
			const float fw[3] = { 0, 0, f };
			across[0] = want[1] * fw[2] - want[2] * fw[1];
			across[1] = want[2] * fw[0] - want[0] * fw[2];
			across[2] = want[0] * fw[1] - want[1] * fw[0];
		}
		// in the rest frame: the bend about `across` taken back through the hang
		float across_rest[3];
		qrot(qinv(hang), across, across_rest);
		// (about `across` = the arm's way crossed with forward, a positive turn takes the forearm forward)
		const Q bend = qaxis(across_rest[0], across_rest[1], across_rest[2], elbow * kRad);
		const Q fore = qmul(upper, bend);
		set(la, fore);
		if (m.human[hd] >= 0)
			set(hd, fore);
	}
	// each node's rotation: over its rest, the bone's turn (in model space); others follow their parents
	for (int i : m.order)
	{
		const AvatarNode &n = m.nodes[size_t(i)];
		const Q parent_world = n.parent >= 0 ? world[size_t(n.parent)] : Q{};
		const Q parent_rest = n.parent >= 0 ? rest_world[size_t(n.parent)] : Q{};
		const Q r{ n.r[0], n.r[1], n.r[2], n.r[3] };
		if (has[size_t(i)])
			world[size_t(i)] = qmul(delta[size_t(i)], rest_world[size_t(i)]);
		else
			world[size_t(i)] = qmul(qmul(parent_world, qinv(parent_rest)), rest_world[size_t(i)]);
		// the local rotation that gives it
		const Q local = qmul(qinv(parent_world), world[size_t(i)]);
		float t[3] = { n.t[0], n.t[1], n.t[2] };
		if (i == m.human[hbone::hips])
		{
			// the body bobs as it walks, and sinks a little running
			t[1] += (0.018f * walk + 0.03f * run) * std::fabs(c) - 0.03f * run;
		}
		float lm[16];
		trs(t, local, n.s, lm);
		if (n.parent >= 0)
			mmul(&place[size_t(n.parent) * 16], lm, &place[size_t(i) * 16]);
		else
			memcpy(&place[size_t(i) * 16], lm, sizeof lm);
		(void)r;
	}
	rows.assign(m.joint_node.size() * 12, 0.f);
	for (size_t k = 0; k < m.joint_node.size(); ++k)
	{
		const int nd = m.joint_node[k];
		float jm[16];
		if (nd < 0 || size_t(nd) >= nn)
		{
			for (int i = 0; i < 16; ++i)
				jm[i] = i % 5 == 0 ? 1.f : 0.f;
		}
		else
			mmul(&place[size_t(nd) * 16], &m.ibm[k * 16], jm);
		// rows of the 3 x 4: row r is (m[r], m[4 + r], m[8 + r], m[12 + r]) of the column-major matrix
		for (int r = 0; r < 3; ++r)
			for (int cc = 0; cc < 4; ++cc)
				rows[k * 12 + size_t(r) * 4 + size_t(cc)] = jm[size_t(cc) * 4 + size_t(r)];
	}
}
} // namespace n3d
