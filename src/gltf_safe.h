// Reading a glTF binary (GLB: a .vrm, a .glb) without trusting what its JSON says. Every number
// the file gives for where data lies (an index, an offset, a length, a stride, a count) is a
// double in the JSON; each is checked on its own (finite, whole, not negative, not past what it
// may be) before any is added to or multiplied by another, so a huge or negative one cannot wrap
// round and point outside the binary chunk (and no double out of range is turned into an integer,
// which C++ leaves undefined). Used by avatar.h and ambient_models.h. Pure C++.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "vehicle_models.h" // JsonValue, JsonParser

namespace n3d
{
namespace gltf
{
// A JSON number as an index (0 .. 2^31 - 1), or `fallback` if it is not one: absent, negative, not
// whole, not finite or too large.
inline int index(double v, int fallback = -1)
{
	if (!(v >= 0 && v <= 2147483647.0) || v != std::floor(v))
		return fallback;
	return int(v);
}
inline int index(const JsonValue &obj, const char *key, int fallback = -1)
{
	const JsonValue *v = obj.get(key);
	return v != nullptr && v->kind == JsonValue::number_v ? index(v->num, fallback) : fallback;
}
// A JSON number as a size (bytes, or a count): whole, not negative, at most `most`.
inline bool size(double v, uint64_t most, size_t &out)
{
	if (most > (uint64_t(1) << 53))
		most = uint64_t(1) << 53; // (where a double still holds every whole number)
	if (!(v >= 0 && v <= double(most)) || v != std::floor(v))
		return false;
	out = size_t(v);
	return true;
}
// ... of `obj`'s `key`: `fallback` where it has none; false where it is there and not one.
inline bool size_of(const JsonValue &obj, const char *key, uint64_t most, size_t fallback, size_t &out)
{
	const JsonValue *v = obj.get(key);
	if (v == nullptr)
	{
		out = fallback;
		return true;
	}
	return v->kind == JsonValue::number_v && size(v->num, most, out);
}

// The two chunks of a GLB: its JSON (parsed) and its binary data.
struct Glb
{
	JsonValue json;
	const uint8_t *bin = nullptr;
	size_t bin_len = 0;
};
inline bool read_glb_chunks(const std::vector<uint8_t> &file, Glb &out, std::string &err)
{
	const auto u32 = [&](size_t at) { uint32_t v; memcpy(&v, file.data() + at, 4); return v; };
	if (file.size() < 28 || u32(0) != 0x46546C67u || u32(4) != 2)
	{
		err = "not a glTF 2.0 binary";
		return false;
	}
	const size_t json_len = u32(12);
	if (u32(16) != 0x4E4F534Au || 20 + json_len + 8 > file.size())
	{
		err = "no JSON chunk";
		return false;
	}
	const size_t bin_at = 20 + json_len + 8;
	const size_t bin_len = u32(20 + json_len);
	if (u32(24 + json_len) != 0x004E4942u || bin_len > file.size() - bin_at)
	{
		err = "no binary chunk";
		return false;
	}
	// (a model's JSON is a few hundred kilobytes; parsed, one of tens of megabytes would take gigabytes)
	if (json_len > (size_t(64) << 20))
	{
		err = "its JSON is too large";
		return false;
	}
	// the JSON chunk is padded to four bytes, with spaces as the format says, or (some writers) NULs
	size_t n = json_len;
	while (n > 0 && (file[20 + n - 1] == 0 || file[20 + n - 1] == ' '))
		--n;
	if (!JsonParser(reinterpret_cast<const char *>(file.data() + 20), n).parse(out.json))
	{
		err = "its JSON does not parse";
		return false;
	}
	out.bin = file.data() + bin_at;
	out.bin_len = bin_len;
	return true;
}

// A buffer view: where it lies in the binary chunk, how long it is, and its stride (0: none given).
struct View
{
	size_t off = 0, len = 0, stride = 0;
};
// Buffer view `view` of `views` (the JSON's "bufferViews"), wholly inside a binary chunk of `bin_len`
// bytes. False if there is no such view, it is of another buffer (a GLB's own data is buffer 0),
// or it does not fit.
inline bool buffer_view(const JsonValue *views, int view, size_t bin_len, View &out)
{
	if (views == nullptr || view < 0 || size_t(view) >= views->items.size())
		return false;
	const JsonValue &bv = views->items[size_t(view)];
	if (index(bv, "buffer", 0) != 0)
		return false;
	size_t off = 0, len = 0, stride = 0;
	if (!size_of(bv, "byteOffset", bin_len, 0, off))
		return false;
	// (a view that does not say how long it is: the rest of the chunk, as it was read before)
	if (!size_of(bv, "byteLength", bin_len - off, bin_len - off, len))
		return false;
	if (!size_of(bv, "byteStride", 252, 0, stride))
		return false;
	out.off = off;
	out.len = len;
	out.stride = stride;
	return true;
}

// An accessor's elements: where the first is, how many bytes from one to the next, how many there
// are, how many bytes one is, its components (SCALAR 1, VEC2 2, VEC3 3, VEC4 4, MAT4 16) and their
// type (glTF's componentType: 5120 byte .. 5126 float).
struct Accessor
{
	const uint8_t *p = nullptr;
	size_t stride = 0, count = 0, elem = 0;
	int comp = 0, type = 0;
	bool norm = false;
};
inline size_t component_bytes(int type)
{
	return type == 5126 || type == 5125 ? 4 : (type == 5123 || type == 5122 ? 2 : (type == 5121 || type == 5120 ? 1 : 0));
}
inline int components(const std::string &t)
{
	return t == "SCALAR" ? 1 : (t == "VEC2" ? 2 : (t == "VEC3" ? 3 : (t == "VEC4" ? 4 : (t == "MAT4" ? 16 : 0))));
}
// Accessor `index` of `accessors` (the JSON's "accessors"), every one of its elements inside its
// buffer view and the view inside the binary chunk (`bin`, `bin_len` bytes). Reading element i < count
// at p + i * stride, its `elem` bytes, stays inside.
inline bool accessor(const JsonValue *accessors, const JsonValue *views, int index, const uint8_t *bin, size_t bin_len, Accessor &a)
{
	a = Accessor();
	if (accessors == nullptr || index < 0 || size_t(index) >= accessors->items.size())
		return false;
	const JsonValue &ac = accessors->items[size_t(index)];
	View v;
	if (!buffer_view(views, gltf::index(ac, "bufferView"), bin_len, v))
		return false;
	a.comp = components(ac.text("type"));
	a.type = gltf::index(ac, "componentType", 0);
	const size_t bytes = component_bytes(a.type);
	if (a.comp == 0 || bytes == 0)
		return false;
	a.elem = bytes * size_t(a.comp);
	a.stride = v.stride != 0 ? v.stride : a.elem;
	if (a.stride < a.elem)
		return false;
	size_t off = 0;
	if (!size_of(ac, "byteOffset", v.len, 0, off) || !size_of(ac, "count", uint64_t(1) << 32, 0, a.count))
		return false;
	// the last element must end inside the view: (count - 1) * stride + elem <= room, put so that
	// nothing is multiplied before it is known to fit
	const size_t room = v.len - off;
	if (a.count > 0 && (room < a.elem || a.count - 1 > (room - a.elem) / a.stride))
		return false;
	a.p = bin + v.off + off;
	const JsonValue *nm = ac.get("normalized");
	a.norm = nm != nullptr && nm->kind == JsonValue::bool_v && nm->b;
	return true;
}
} // namespace gltf
} // namespace n3d
