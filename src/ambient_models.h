// The traffic's and the boats' own models (assets/ambient_vehicles, installed as nimby3d_ambient
// beside the add-on): sedan, SUV, van, bus and lorry; motorboat, sailboat, ferry and barge, three
// levels of detail each, as glTF 2.0 binaries (GLB) in real metres. Read here into the vertices the
// trains' own models use (vehicle_models.h ModelVertex), so the same shading draws them.
//
// What is read of glTF: the default scene's nodes and their children (translation, rotation, scale
// or a matrix), each mesh's triangles (POSITION, NORMAL, indices of 8, 16 or 32 bits) and their
// material's colour, metalness, roughness and emission. The pack has no textures. Its axes: +X
// forward, +Y up, +Z right; turned here into the authoring axes the add-on places them in, +X
// forward, +Y left, +Z up (x, y, z) -> (x, -z, y). The wheels are separate nodes; they are placed
// at rest (the pack's spin is a preview, not to be played at a fixed speed).
//
// Which material is what for the shading: "paint" takes the vehicle's own colour; "headlight",
// "taillight" and "navigation_*" are lamps, lit by the time of day and (tail lights) the brakes.
// That class is kept in ModelVertex's door x (these vehicles have no doors).
//
// Pure C++: tests/test_vehicles.cpp reads the whole pack.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "gltf_safe.h" // the GLB's chunks and accessors, checked
#include "vehicle_models.h"

namespace n3d
{
enum AmbientMaterialClass : int
{
	kAmbPlain = 0,
	kAmbPaint = 1,     // the vehicle's own colour
	kAmbHeadlight = 2, // lit after dark
	kAmbTaillight = 3, // lit after dark, brighter while braking
	kAmbNavLight = 4,  // a boat's navigation lights: lit after dark
};
// the road kinds (roads.h CarPlace kind) and boat kinds (boats.h) the models stand for
enum AmbientModelId : int
{
	kAmbSedan, kAmbSuv, kAmbVan, kAmbBus, kAmbTruck, kAmbMotorboat, kAmbSailboat, kAmbFerry, kAmbBarge, kAmbModels
};
inline const char *ambient_model_name(int m)
{
	static const char *const names[kAmbModels] = { "sedan", "suv", "van", "bus", "truck", "motorboat", "sailboat", "ferry", "barge" };
	return m >= 0 && m < kAmbModels ? names[m] : "?";
}

struct AmbientLod
{
	std::vector<ModelVertex> verts;
	std::vector<uint32_t> idx;
};
struct AmbientModel
{
	AmbientLod lod[3];
	float lo[3] = { 0, 0, 0 }, hi[3] = { 0, 0, 0 }; // its extent (authoring axes, metres), from the finest level
	float length() const { return hi[0] - lo[0]; }
	bool ok() const { return !lod[0].idx.empty() && !lod[1].idx.empty() && !lod[2].idx.empty(); }
};

namespace ambient_detail
{
struct Mat4d
{
	double m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }; // column-major, as glTF
	Mat4d operator*(const Mat4d &b) const
	{
		Mat4d r;
		for (int c = 0; c < 4; ++c)
			for (int k = 0; k < 4; ++k)
			{
				double s = 0;
				for (int j = 0; j < 4; ++j)
					s += m[j * 4 + k] * b.m[c * 4 + j];
				r.m[c * 4 + k] = s;
			}
		return r;
	}
};
inline Mat4d node_matrix(const JsonValue &node)
{
	Mat4d r;
	if (const JsonValue *mx = node.get("matrix"); mx != nullptr && mx->kind == JsonValue::array_v && mx->items.size() == 16)
	{
		for (int i = 0; i < 16; ++i)
			r.m[i] = mx->items[size_t(i)].num;
		return r;
	}
	double t[3] = { 0, 0, 0 }, q[4] = { 0, 0, 0, 1 }, s[3] = { 1, 1, 1 };
	const auto read = [&](const char *key, double *out, size_t n) {
		const JsonValue *v = node.get(key);
		if (v != nullptr && v->kind == JsonValue::array_v && v->items.size() == n)
			for (size_t i = 0; i < n; ++i)
				out[i] = v->items[i].num;
	};
	read("translation", t, 3);
	read("rotation", q, 4);
	read("scale", s, 3);
	const double x = q[0], y = q[1], z = q[2], w = q[3];
	const double R[9] = { 1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),
		2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
		2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y) }; // columns
	for (int c = 0; c < 3; ++c)
		for (int k = 0; k < 3; ++k)
			r.m[c * 4 + k] = R[c * 3 + k] * s[c];
	r.m[12] = t[0];
	r.m[13] = t[1];
	r.m[14] = t[2];
	return r;
}
} // namespace ambient_detail

// One GLB into `out` (its vertices in the authoring axes). False, `err` saying why, if it cannot be read.
inline bool read_glb(const std::vector<uint8_t> &file, AmbientLod &out, std::string &err)
{
	using namespace ambient_detail;
	out = AmbientLod();
	gltf::Glb glb;
	if (!gltf::read_glb_chunks(file, glb, err))
		return false;
	const JsonValue &j = glb.json;
	const JsonValue *accessors = j.get("accessors"), *views = j.get("bufferViews"), *meshes = j.get("meshes"), *nodes = j.get("nodes"), *materials = j.get("materials");
	if (accessors == nullptr || views == nullptr || meshes == nullptr || nodes == nullptr)
	{
		err = "accessors, buffer views, meshes or nodes missing";
		return false;
	}
	// an accessor's data: where its elements start, their stride, count, components and type (each
	// element inside the binary chunk: gltf_safe.h)
	using Acc = gltf::Accessor;
	const auto accessor = [&](int index, Acc &a) { return gltf::accessor(accessors, views, index, glb.bin, glb.bin_len, a); };
	const auto fetch3 = [](const Acc &a, size_t i, float *v) { memcpy(v, a.p + i * a.stride, 12); };
	const auto index_at = [](const Acc &a, size_t i) -> uint32_t {
		const uint8_t *p = a.p + i * a.stride;
		if (a.type == 5125) { uint32_t v; memcpy(&v, p, 4); return v; }
		if (a.type == 5123) { uint16_t v; memcpy(&v, p, 2); return v; }
		return *p;
	};
	// the materials: colour and light as the screen shows them, roughness, metalness, what each is
	struct Mat
	{
		uint32_t colour = 0xffbfbfbfu, light = 0xcc000000u;
		float metal = 0;
		int cls = kAmbPlain;
	};
	std::vector<Mat> mats;
	if (materials != nullptr)
		for (const JsonValue &m : materials->items)
		{
			Mat mt;
			float base[4] = { 0.75f, 0.75f, 0.75f, 1 }, emit[3] = { 0, 0, 0 }, rough = 0.8f;
			if (const JsonValue *pbr = m.get("pbrMetallicRoughness"))
			{
				if (const JsonValue *bc = pbr->get("baseColorFactor"); bc != nullptr && bc->items.size() == 4)
					for (int k = 0; k < 4; ++k)
						base[k] = float(bc->items[size_t(k)].num);
				mt.metal = float(pbr->number("metallicFactor", 1.0));
				rough = float(pbr->number("roughnessFactor", 1.0));
			}
			if (const JsonValue *ef = m.get("emissiveFactor"); ef != nullptr && ef->items.size() == 3)
				for (int k = 0; k < 3; ++k)
					emit[k] = float(ef->items[size_t(k)].num);
			mt.colour = uint32_t(to_screen(base[0])) | (uint32_t(to_screen(base[1])) << 8) | (uint32_t(to_screen(base[2])) << 16) | (uint32_t(std::lround(std::clamp(base[3], 0.f, 1.f) * 255.f)) << 24);
			mt.light = uint32_t(to_screen(emit[0])) | (uint32_t(to_screen(emit[1])) << 8) | (uint32_t(to_screen(emit[2])) << 16) | (uint32_t(std::lround(std::clamp(rough, 0.f, 1.f) * 255.f)) << 24);
			const std::string name = m.text("name");
			mt.cls = name == "paint" ? kAmbPaint : (name == "headlight" ? kAmbHeadlight : (name == "taillight" ? kAmbTaillight : (name.rfind("navigation", 0) == 0 ? kAmbNavLight : kAmbPlain)));
			mats.push_back(mt);
		}
	// the nodes of the scene, depth first, with their matrices; each node once (a node listed as its
	// own child, or under two parents, was walked again and again: millions of vertices from a small file)
	std::vector<std::pair<int, Mat4d>> todo;
	std::vector<char> visited(nodes->items.size(), 0);
	const JsonValue *scenes = j.get("scenes");
	const int scene = gltf::index(j, "scene", 0);
	if (scenes != nullptr && scene >= 0 && size_t(scene) < scenes->items.size())
	{
		if (const JsonValue *roots = scenes->items[size_t(scene)].get("nodes"))
			for (const JsonValue &r : roots->items)
				todo.push_back({ gltf::index(r.num), Mat4d() });
	}
	else
	{
		// no scene: every node that is no other's child
		std::vector<char> child(nodes->items.size(), 0);
		for (const JsonValue &node : nodes->items)
			if (const JsonValue *kids = node.get("children"))
				for (const JsonValue &k : kids->items)
					if (const int ki = gltf::index(k.num); ki >= 0 && size_t(ki) < child.size())
						child[size_t(ki)] = 1;
		for (size_t n = 0; n < nodes->items.size(); ++n)
			if (!child[n])
				todo.push_back({ int(n), Mat4d() });
	}
	constexpr size_t kMostVertices = size_t(1) << 22, kMostIndices = size_t(1) << 24;
	while (!todo.empty())
	{
		const auto [ni, parent] = todo.back();
		todo.pop_back();
		if (ni < 0 || size_t(ni) >= nodes->items.size() || visited[size_t(ni)])
			continue;
		visited[size_t(ni)] = 1;
		const JsonValue &node = nodes->items[size_t(ni)];
		const Mat4d m = parent * node_matrix(node);
		if (const JsonValue *kids = node.get("children"))
			for (const JsonValue &k : kids->items)
				todo.push_back({ gltf::index(k.num), m });
		const int mi = gltf::index(node, "mesh");
		if (mi < 0 || size_t(mi) >= meshes->items.size())
			continue;
		const JsonValue *prims = meshes->items[size_t(mi)].get("primitives");
		if (prims == nullptr)
			continue;
		// normals go by the inverse transpose; these nodes have no shear, so the upper 3x3 with its
		// scale divided out twice is enough (and normalised after)
		for (const JsonValue &pr : prims->items)
		{
			if (gltf::index(pr, "mode", 4) != 4)
				continue; // (triangles only)
			const JsonValue *attrs = pr.get("attributes");
			Acc pos, nrm, ind;
			if (attrs == nullptr || !accessor(gltf::index(*attrs, "POSITION"), pos) || pos.comp != 3 || pos.type != 5126)
			{
				err = "a primitive without float positions";
				return false;
			}
			const bool have_n = accessor(gltf::index(*attrs, "NORMAL"), nrm) && nrm.comp == 3 && nrm.type == 5126 && nrm.count == pos.count;
			const bool have_i = accessor(gltf::index(pr, "indices"), ind) && ind.comp == 1 && (ind.type == 5121 || ind.type == 5123 || ind.type == 5125);
			if (pos.count > kMostVertices - out.verts.size() || (have_i ? ind.count : pos.count) > kMostIndices - out.idx.size())
			{
				err = "too many vertices or triangles";
				return false;
			}
			const int mat = gltf::index(pr, "material");
			const Mat mt = mat >= 0 && size_t(mat) < mats.size() ? mats[size_t(mat)] : Mat();
			const uint32_t base = uint32_t(out.verts.size());
			for (size_t i = 0; i < pos.count; ++i)
			{
				float p[3], n[3] = { 0, 1, 0 };
				fetch3(pos, i, p);
				if (have_n)
					fetch3(nrm, i, n);
				double w[3], wn[3];
				for (int r = 0; r < 3; ++r)
				{
					w[r] = m.m[0 * 4 + r] * p[0] + m.m[1 * 4 + r] * p[1] + m.m[2 * 4 + r] * p[2] + m.m[3 * 4 + r];
					wn[r] = m.m[0 * 4 + r] * n[0] + m.m[1 * 4 + r] * n[1] + m.m[2 * 4 + r] * n[2];
				}
				const double l = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
				ModelVertex v = {};
				// glTF (x forward, y up, z right) -> authoring (x forward, y left, z up)
				v.x = float(w[0]);
				v.y = float(-w[2]);
				v.z = float(w[1]);
				v.nx = float(wn[0] / (l > 1e-12 ? l : 1));
				v.ny = float(-wn[2] / (l > 1e-12 ? l : 1));
				v.nz = float(wn[1] / (l > 1e-12 ? l : 1));
				v.colour = mt.colour;
				v.light = mt.light;
				v.dx = float(mt.cls);
				v.metallic = mt.metal;
				out.verts.push_back(v);
			}
			if (have_i)
			{
				for (size_t i = 0; i + 2 < ind.count; i += 3)
				{
					const uint32_t a = index_at(ind, i), b = index_at(ind, i + 1), c = index_at(ind, i + 2);
					if (a >= pos.count || b >= pos.count || c >= pos.count)
					{
						err = "an index past the vertices";
						return false;
					}
					// (the turn from glTF's right-handed axes to the authoring ones keeps the winding:
					// it is a rotation)
					out.idx.insert(out.idx.end(), { base + a, base + b, base + c });
				}
			}
			else
				for (uint32_t i = 0; i + 2 < uint32_t(pos.count); i += 3)
					out.idx.insert(out.idx.end(), { base + i, base + i + 1, base + i + 2 });
		}
	}
	if (out.idx.empty())
	{
		err = "no triangles";
		return false;
	}
	return true;
}

// The pack in `dir` (manifest.json and the GLBs it lists). `notes`: what was read, and what not.
// Models that are not all there are left out (the vehicles they stand for keep the generic bodies).
inline bool read_ambient_pack(const std::wstring &dir, std::vector<AmbientModel> &models, std::vector<std::string> &notes)
{
	models.assign(kAmbModels, AmbientModel());
	const auto read_all = [](const std::wstring &path, std::vector<uint8_t> &out) {
		out.clear();
		FILE *f = _wfopen(path.c_str(), L"rb");
		if (f == nullptr)
			return false;
		uint8_t buf[65536];
		size_t n;
		while ((n = fread(buf, 1, sizeof buf, f)) > 0)
			out.insert(out.end(), buf, buf + n);
		fclose(f);
		return true;
	};
	std::vector<uint8_t> bytes;
	if (!read_all(dir + L"\\manifest.json", bytes))
	{
		notes.push_back("no manifest.json");
		return false;
	}
	JsonValue man;
	if (!JsonParser(reinterpret_cast<const char *>(bytes.data()), bytes.size()).parse(man))
	{
		notes.push_back("manifest.json does not parse");
		return false;
	}
	notes.push_back("pack " + man.text("schema") + " " + man.text("asset_version"));
	const JsonValue *list = man.get("models");
	int read = 0;
	for (int m = 0; m < kAmbModels && list != nullptr; ++m)
	{
		const JsonValue *entry = nullptr;
		for (const JsonValue &e : list->items)
			if (e.text("id") == ambient_model_name(m))
				entry = &e;
		const JsonValue *lods = entry != nullptr ? entry->get("lods") : nullptr;
		if (lods == nullptr || lods->items.size() < 3)
		{
			notes.push_back(std::string(ambient_model_name(m)) + ": not in the manifest");
			continue;
		}
		AmbientModel &am = models[size_t(m)];
		bool ok = true;
		for (int l = 0; l < 3 && ok; ++l)
		{
			const std::string file = lods->items[size_t(l)].text("file");
			std::string err;
			ok = read_all(dir + L"\\" + std::wstring(file.begin(), file.end()), bytes);
			if (!ok)
				err = "not there";
			else if (!lods->items[size_t(l)].text("sha256").empty() && sha256_hex(bytes.data(), bytes.size()) != lods->items[size_t(l)].text("sha256"))
			{
				ok = false;
				err = "its SHA-256 is not the manifest's";
			}
			else
			{
				// (running out of memory on a file: that model left out, not the game ended)
				try
				{
					ok = read_glb(bytes, am.lod[l], err);
				}
				catch (...)
				{
					am.lod[l] = AmbientLod();
					ok = false;
					err = "it could not be read";
				}
			}
			if (!ok)
				notes.push_back(std::string(ambient_model_name(m)) + " " + file + ": " + err);
		}
		if (!ok)
		{
			am = AmbientModel();
			continue;
		}
		for (int k = 0; k < 3; ++k)
		{
			am.lo[k] = 1e9f;
			am.hi[k] = -1e9f;
		}
		for (const ModelVertex &v : am.lod[0].verts)
		{
			const float p[3] = { v.x, v.y, v.z };
			for (int k = 0; k < 3; ++k)
			{
				am.lo[k] = std::min(am.lo[k], p[k]);
				am.hi[k] = std::max(am.hi[k], p[k]);
			}
		}
		++read;
	}
	notes.push_back(std::to_string(read) + " of " + std::to_string(kAmbModels) + " models read");
	return read > 0;
}
} // namespace n3d
