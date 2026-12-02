// Tests for ambient_models.h: the traffic's and the boats' own models (assets/ambient_vehicles) read
// from their GLB files into the vertices the add-on draws.
//
// Usage: test_ambient_models.exe [<the pack's folder>]
#include <windows.h>

#include "../src/ambient_models.h"

using namespace n3d;

static int g_fail = 0;
static void check(bool ok, const char *what)
{
	printf("  %s: %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		++g_fail;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	std::string dir = argc > 1 ? argv[1] : "assets\\ambient_vehicles";
	printf("the pack in %s\n", dir.c_str());
	std::vector<AmbientModel> models;
	std::vector<std::string> notes;
	const bool ok = read_ambient_pack(std::wstring(dir.begin(), dir.end()), models, notes);
	for (const std::string &n : notes)
		printf("  note: %s\n", n.c_str());
	check(ok && models.size() == size_t(kAmbModels), "the pack is read");
	// the manifest's triangle counts, level by level, against what was read
	std::vector<uint8_t> bytes;
	{
		FILE *f = fopen((dir + "\\manifest.json").c_str(), "rb");
		if (f != nullptr)
		{
			uint8_t buf[65536];
			size_t n;
			while ((n = fread(buf, 1, sizeof buf, f)) > 0)
				bytes.insert(bytes.end(), buf, buf + n);
			fclose(f);
		}
	}
	JsonValue man;
	JsonParser(reinterpret_cast<const char *>(bytes.data()), bytes.size()).parse(man);
	int counted = 0, matched = 0;
	if (const JsonValue *list = man.get("models"))
		for (const JsonValue &e : list->items)
			for (int m = 0; m < kAmbModels; ++m)
				if (e.text("id") == ambient_model_name(m))
				{
					const JsonValue *lods = e.get("lods");
					for (int l = 0; l < 3 && lods != nullptr && size_t(l) < lods->items.size(); ++l)
					{
						++counted;
						const size_t want = size_t(lods->items[size_t(l)].number("triangles", -1));
						const size_t got = models[size_t(m)].lod[l].idx.size() / 3;
						matched += want == got ? 1 : 0;
						if (want != got)
							printf("  %s level %d: %zu triangles, the manifest says %zu\n", ambient_model_name(m), l, got, want);
					}
				}
	check(counted == kAmbModels * 3 && matched == counted, "every level of every model has the manifest's triangles");
	// sizes and places: real metres, x forward, y left, z up; a car on the road, a hull through the water
	const AmbientModel &sedan = models[kAmbSedan], &bus = models[kAmbBus], &ferry = models[kAmbFerry];
	printf("  sedan %.2f x %.2f x %.2f m, bus %.2f m long, ferry %.2f m long, its keel %.2f m under the waterline\n", sedan.hi[0] - sedan.lo[0], sedan.hi[1] - sedan.lo[1], sedan.hi[2] - sedan.lo[2],
		bus.length(), ferry.length(), -ferry.lo[2]);
	check(std::fabs(sedan.length() - 4.6f) < 0.3f && std::fabs(sedan.hi[1] - sedan.lo[1] - 2.07f) < 0.25f && sedan.hi[2] > 1.3f && sedan.hi[2] < 1.6f, "a sedan is about 4.6 m long, 2 m wide, 1.45 m high");
	check(std::fabs(sedan.lo[2]) < 0.02f, "and stands on the road (its lowest point at 0)");
	check(bus.length() > 10.0f && bus.length() < 14.0f, "a bus is 10 to 14 m long");
	check(ferry.lo[2] < -0.3f && ferry.hi[2] > 2.0f, "a ferry's hull reaches below the waterline");
	// the wheels: at their places beside the body, below its middle
	{
		int left = 0, right = 0;
		for (const ModelVertex &v : sedan.lod[0].verts)
			if (v.z < 0.25f && std::fabs(v.x) > 1.2f)
				(v.y > 0 ? left : right) += 1;
		check(left > 100 && right > 100, "wheels on both sides (the nodes' translations applied, +Z right turned into -Y)");
	}
	// what each material is
	{
		int paint = 0, head = 0, tail = 0, nav = 0, up = 0, total = 0;
		for (const ModelVertex &v : sedan.lod[0].verts)
		{
			paint += v.dx == float(kAmbPaint);
			head += v.dx == float(kAmbHeadlight);
			tail += v.dx == float(kAmbTaillight);
			const float l = std::sqrt(v.nx * v.nx + v.ny * v.ny + v.nz * v.nz);
			up += std::fabs(l - 1.0f) < 1e-3f;
			++total;
		}
		for (const ModelVertex &v : models[kAmbMotorboat].lod[0].verts)
			nav += v.dx == float(kAmbNavLight);
		check(paint > 0 && head > 0 && tail > 0, "a car's paint, headlights and tail lights are told apart");
		check(nav > 0, "a boat's navigation lights too");
		check(up == total, "every normal has length 1");
		// headlights at the front (+x), tail lights at the back
		double hx = 0, tx = 0;
		int hn = 0, tn = 0;
		for (const ModelVertex &v : sedan.lod[0].verts)
		{
			if (v.dx == float(kAmbHeadlight)) { hx += v.x; ++hn; }
			if (v.dx == float(kAmbTaillight)) { tx += v.x; ++tn; }
		}
		check(hn > 0 && tn > 0 && hx / hn > 1.5 && tx / tn < -1.5, "headlights at the front, tail lights at the back");
	}
	// a broken file is turned down
	{
		AmbientLod lod;
		std::string err;
		std::vector<uint8_t> junk(64, 7);
		check(!read_glb(junk, lod, err), "something that is not a GLB is turned down");
	}
	// files made here: one triangle, its node listed in odd ways, its numbers out of all reason
	{
		std::vector<uint8_t> bin;
		const float pos[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
		bin.resize(sizeof pos);
		memcpy(bin.data(), pos, sizeof pos);
		const uint16_t tri[4] = { 0, 1, 2, 0 };
		bin.insert(bin.end(), reinterpret_cast<const uint8_t *>(tri), reinterpret_cast<const uint8_t *>(tri) + sizeof tri);
		const auto glb = [&](const std::string &nodes, const std::string &scene_nodes, const std::string &pos_accessor, const std::string &pad) {
			std::string j = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":" + scene_nodes + "}],\"nodes\":" + nodes +
				",\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],\"accessors\":[" + pos_accessor +
				",{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}],"
				"\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},{\"buffer\":0,\"byteOffset\":36,\"byteLength\":6}],\"buffers\":[{\"byteLength\":44}]}" + pad;
			while (j.size() % 4)
				j += ' ';
			std::vector<uint8_t> f;
			const auto u32 = [&](uint32_t v) { for (int k = 0; k < 4; ++k) f.push_back(uint8_t(v >> (8 * k))); };
			u32(0x46546C67u); u32(2); u32(uint32_t(12 + 8 + j.size() + 8 + bin.size()));
			u32(uint32_t(j.size())); u32(0x4E4F534Au);
			f.insert(f.end(), j.begin(), j.end());
			u32(uint32_t(bin.size())); u32(0x004E4942u);
			f.insert(f.end(), bin.begin(), bin.end());
			return f;
		};
		const std::string pos3 = "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}";
		AmbientLod lod;
		std::string err;
		check(read_glb(glb("[{\"mesh\":0}]", "[0]", pos3, ""), lod, err) && lod.idx.size() == 3, "one node, one triangle");
		const bool own = read_glb(glb("[{\"mesh\":0,\"children\":[0]}]", "[0]", pos3, ""), lod, err);
		printf("  a node its own child: %zu triangles\n", lod.idx.size() / 3);
		check(own && lod.idx.size() == 3, "a node that is its own child: drawn once (not again and again)");
		check(read_glb(glb("[{\"mesh\":0,\"children\":[1]},{\"mesh\":0,\"children\":[0]}]", "[0,1,0]", pos3, ""), lod, err) && lod.idx.size() == 6,
			"two nodes each the other's child, listed thrice: each drawn once");
		check(!read_glb(glb("[{\"mesh\":0}]", "[0]", "{\"bufferView\":0,\"componentType\":5126,\"count\":1e18,\"type\":\"VEC3\"}", ""), lod, err), "an accessor of 10^18 elements: turned down");
		check(!read_glb(glb("[{\"mesh\":0}]", "[0]", "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"byteOffset\":-12,\"type\":\"VEC3\"}", ""), lod, err), "a negative offset: turned down");
		check(!read_glb(glb("[{\"mesh\":0}]", "[0]", "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"byteOffset\":4294967284,\"type\":\"VEC3\"}", ""), lod, err),
			"an offset that wrapped round to the start: turned down");
		check(read_glb(glb("[{\"mesh\":0}]", "[0]", pos3, std::string(3, '\0')), lod, err) && lod.idx.size() == 3, "its JSON padded with NUL bytes: read");
	}
	printf("%s\n", g_fail == 0 ? "RESULT: ALL PASS" : "RESULT: FAILURES");
	return g_fail == 0 ? 0 : 1;
}
