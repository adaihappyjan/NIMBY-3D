// Offline test of the textures the vehicles' own models are painted with (src/model_textures.h, and
// their part of src/vehicle_models.h and src/stock_reload.h): PNG files made here - and spoilt in the
// ways a file from the Workshop may be -, a texture's smaller copies, a level's triangles in runs, the
// manifest's lists of textures with everything they may get wrong, and what becomes of the textures
// when the mods are read again. Nothing of this machine is needed.
// Usage: test_model_textures
#include "../src/stock_reload.h"

#include <cmath>
#include <cstdio>
#include <string>

using namespace n3d;

static int failures = 0;
static void check(bool ok, const char *what)
{
	printf("  %s: %s\n", ok ? "PASS" : "FAIL", what);
	failures += ok ? 0 : 1;
}

// ---------------------------------------------------------------- a PNG file, written here
struct PngOptions
{
	int filter = 0;         // each row filtered so (0 to 4); 9: row by row, each of them in turn
	uint8_t depth = 8, interlace = 0;
	int colour = -1;        // the header's colour type (-1: 2 or 6, as the pixels are)
	size_t idat = 0;        // the packed pixels in chunks of so many bytes (0: one chunk)
	bool extras = false;    // chunks a painting program adds: gAMA, pHYs, tEXt
	int width = -1, height = -1; // what the header says (-1: what the pixels are)
};
static uint32_t crc32_of(const uint8_t *p, size_t n, uint32_t crc = 0)
{
	static uint32_t table[256];
	if (table[1] == 0)
		for (uint32_t i = 0; i < 256; ++i)
		{
			uint32_t c = i;
			for (int k = 0; k < 8; ++k)
				c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
	crc = ~crc;
	for (size_t i = 0; i < n; ++i)
		crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
	return ~crc;
}
static void be32(std::vector<uint8_t> &b, uint32_t v)
{
	for (int k = 3; k >= 0; --k)
		b.push_back(uint8_t(v >> (8 * k)));
}
static void chunk(std::vector<uint8_t> &out, const char *name, const std::vector<uint8_t> &body)
{
	be32(out, uint32_t(body.size()));
	std::vector<uint8_t> named(name, name + 4);
	named.insert(named.end(), body.begin(), body.end());
	out.insert(out.end(), named.begin(), named.end());
	be32(out, crc32_of(named.data(), named.size()));
}
// zlib, its bytes stored as they are
static std::vector<uint8_t> stored(const std::vector<uint8_t> &raw)
{
	std::vector<uint8_t> z = { 0x78, 0x01 };
	size_t at = 0;
	do
	{
		const size_t n = std::min<size_t>(65535, raw.size() - at);
		z.push_back(at + n == raw.size() ? 1 : 0);
		z.push_back(uint8_t(n)); z.push_back(uint8_t(n >> 8)); z.push_back(uint8_t(~n)); z.push_back(uint8_t((~n) >> 8));
		z.insert(z.end(), raw.begin() + long(at), raw.begin() + long(at + n));
		at += n;
	} while (at < raw.size());
	uint32_t a = 1, b = 0;
	for (uint8_t c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; }
	be32(z, (b << 16) | a);
	return z;
}
// `px`: w * h pixels of `channels` bytes each (3 or 4), rows from the top
static std::vector<uint8_t> png_of(uint32_t w, uint32_t h, size_t channels, const std::vector<uint8_t> &px, const PngOptions &o = PngOptions())
{
	std::vector<uint8_t> out = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
	std::vector<uint8_t> head;
	be32(head, o.width >= 0 ? uint32_t(o.width) : w);
	be32(head, o.height >= 0 ? uint32_t(o.height) : h);
	head.push_back(o.depth);
	head.push_back(uint8_t(o.colour >= 0 ? o.colour : (channels == 4 ? 6 : 2)));
	head.push_back(0); head.push_back(0); head.push_back(o.interlace);
	chunk(out, "IHDR", head);
	if (o.extras)
	{
		chunk(out, "gAMA", { 0, 0, 0xB1, 0x8F });
		chunk(out, "pHYs", { 0, 0, 0x0B, 0x13, 0, 0, 0x0B, 0x13, 1 });
		chunk(out, "tEXt", { 'S', 'o', 'f', 't', 'w', 'a', 'r', 'e', 0, 'x' });
	}
	const size_t row = size_t(w) * channels;
	std::vector<uint8_t> raw;
	for (uint32_t y = 0; y < h; ++y)
	{
		const int f = o.filter == 9 ? int(y % 5) : o.filter;
		raw.push_back(uint8_t(f));
		const uint8_t *cur = px.data() + size_t(y) * row, *up = y > 0 ? cur - row : nullptr;
		for (size_t x = 0; x < row; ++x)
		{
			const int a = x >= channels ? cur[x - channels] : 0, b = up != nullptr ? up[x] : 0, c = x >= channels && up != nullptr ? up[x - channels] : 0;
			int sub = 0;
			if (f == 1) sub = a;
			else if (f == 2) sub = b;
			else if (f == 3) sub = (a + b) >> 1;
			else if (f == 4)
			{
				const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
				sub = pa <= pb && pa <= pc ? a : (pb <= pc ? b : c);
			}
			raw.push_back(uint8_t(cur[x] - sub));
		}
	}
	const std::vector<uint8_t> z = stored(raw);
	for (size_t at = 0; at < z.size();)
	{
		const size_t n = o.idat == 0 ? z.size() : std::min(o.idat, z.size() - at);
		chunk(out, "IDAT", std::vector<uint8_t>(z.begin() + long(at), z.begin() + long(at + n)));
		at += n;
	}
	if (o.extras)
		chunk(out, "tIME", { 7, 0xEA, 12, 12, 0, 0, 0 });
	chunk(out, "IEND", {});
	return out;
}
// pixels that differ from each other in every way a filter looks at
static std::vector<uint8_t> noisy(uint32_t w, uint32_t h, size_t channels, uint32_t seed = 7)
{
	std::vector<uint8_t> px(size_t(w) * h * channels);
	uint32_t s = seed * 2654435761u + 1;
	for (uint8_t &b : px)
	{
		s = s * 1664525u + 1013904223u;
		b = uint8_t(s >> 24);
	}
	return px;
}
static std::vector<uint8_t> flat(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, int a = -1)
{
	std::vector<uint8_t> px;
	for (size_t k = 0; k < size_t(w) * h; ++k)
	{
		px.push_back(r); px.push_back(g); px.push_back(b);
		if (a >= 0)
			px.push_back(uint8_t(a));
	}
	return px;
}
static bool reads(const std::vector<uint8_t> &file, TexturePixels &px, std::string *code = nullptr)
{
	std::string why;
	const char *c = "";
	const bool ok = texture_decode(file.data(), file.size(), px, why, c);
	if (code != nullptr)
		*code = ok ? "" : c;
	return ok;
}
static std::string refused(const std::vector<uint8_t> &file)
{
	TexturePixels px;
	std::string code;
	return reads(file, px, &code) ? std::string("read") : code;
}

// ---------------------------------------------------------------- a GOV2 file of several materials
struct GovWriter
{
	std::vector<uint8_t> b;
	void u32(uint32_t v) { for (int k = 0; k < 4; ++k) b.push_back(uint8_t(v >> (8 * k))); }
	void f32(float f) { uint32_t v; memcpy(&v, &f, 4); u32(v); }
	void text(const char *s) { u32(uint32_t(strlen(s))); b.insert(b.end(), s, s + strlen(s)); }
};
// `materials` of them, the odd ones glass; a part with a triangle of each, in the order given (`order`:
// the material of each triangle), its corners' places on the texture 0.25 apart from `uv` on
static std::vector<uint8_t> gov_of(uint32_t materials, const std::vector<uint32_t> &order, float uv = 0.f, float red = 0.2f)
{
	GovWriter w;
	w.u32(0x32564f47u);
	w.u32(materials); w.u32(1);
	for (uint32_t m = 0; m < materials; ++m)
	{
		w.text("m"); w.f32(red); w.f32(0.5f); w.f32(0.1f); w.f32(m % 2 ? 0.5f : 1.f); w.f32(0.f); w.f32(0.5f);
		w.f32(0.f); w.f32(0.f); w.f32(0.f); w.u32(m % 2); w.u32(0);
	}
	w.text("root"); w.u32(0xffffffffu); w.f32(0); w.f32(0); w.f32(0);
	w.text("vehicle_root"); w.u32(0); for (int k = 0; k < 3; ++k) w.f32(0); w.f32(0); w.f32(0); w.f32(0); for (int k = 0; k < 3; ++k) w.f32(0); w.f32(0);
	w.u32(uint32_t(order.size()));
	for (size_t t = 0; t < order.size(); ++t)
	{
		w.u32(order[t]); w.u32(3); w.u32(3);
		for (int v = 0; v < 3; ++v) { w.f32(1.f + float(v)); w.f32(0.5f + float(t)); w.f32(0); w.f32(0); w.f32(1); w.f32(0); w.f32(uv + 0.25f * float(v)); w.f32(uv + 0.5f); }
		w.u32(0); w.u32(1); w.u32(2);
	}
	return w.b;
}
static std::string sum_of(const std::vector<uint8_t> &b) { return sha256_hex(b.data(), b.size()); }

// a pack in memory: its files by their names, and how often each was asked for
struct Pack
{
	std::map<std::string, std::vector<uint8_t>> files;
	std::map<std::string, int> asked;
	VehicleLibrary::Reader reader()
	{
		return [this](const std::string &name, std::vector<uint8_t> &out) {
			++asked[name];
			const auto it = files.find(name);
			if (it == files.end())
				return false;
			out = it->second;
			return true;
		};
	}
	void manifest(const std::string &mod, const std::string &models)
	{
		const std::string m = "{\"schema\": 2, \"native_format\": \"GOV2\", \"source_workshop_id\": \"" + mod + "\", \"models\": [" + models + "]}";
		files["manifest.json"].assign(m.begin(), m.end());
	}
};
static std::string entry(int material, const std::string &file, const std::string &sum, const std::string &more = "")
{
	return "{\"material\": " + std::to_string(material) + ", \"file\": \"" + file + "\", \"sha256\": \"" + sum + "\"" + more + "}";
}
static std::string variant(int lod, const std::string &file, const std::string &sum, const std::string &textures = "")
{
	return "{\"lod\": " + std::to_string(lod) + ", \"native_mesh\": \"" + file + "\", \"native_sha256\": \"" + sum + "\"" + (textures.empty() ? std::string() : ", \"textures\": " + textures) + "}";
}
static std::string model(const std::string &unit, const std::string &variants)
{
	return "{\"unit_id\": \"" + unit + "\", \"length_m\": 20, \"variants\": [" + variants + "]}";
}
static int issues_of(const VehicleLibrary &lib, const char *code, const char *file = nullptr)
{
	int n = 0;
	for (const VehicleIssue &i : lib.issues)
		n += strcmp(i.code, code) == 0 && (file == nullptr || i.file == file) ? 1 : 0;
	return n;
}
static int issues_of(const std::vector<VehicleIssue> &issues, const char *code)
{
	int n = 0;
	for (const VehicleIssue &i : issues)
		n += strcmp(i.code, code) == 0 ? 1 : 0;
	return n;
}

int main()
{
	setvbuf(stdout, nullptr, _IONBF, 0);

	printf("a PNG as the train editor writes it\n");
	{
		TexturePixels px;
		const std::vector<uint8_t> rgb = noisy(5, 3, 3), rgba = noisy(4, 6, 4);
		bool same = reads(png_of(5, 3, 3, rgb), px) && px.w == 5 && px.h == 3 && !px.alpha && px.rgba.size() == 60;
		for (size_t k = 0; same && k < 15; ++k)
			same = px.rgba[k * 4] == rgb[k * 3] && px.rgba[k * 4 + 1] == rgb[k * 3 + 1] && px.rgba[k * 4 + 2] == rgb[k * 3 + 2] && px.rgba[k * 4 + 3] == 255;
		check(same, "RGB: its pixels as they are, each of them opaque");
		check(reads(png_of(4, 6, 4, rgba), px) && px.w == 4 && px.h == 6 && px.alpha && px.rgba == rgba, "RGBA: its pixels as they are");
		bool filters = true;
		for (int f = 0; f <= 4; ++f)
		{
			PngOptions o;
			o.filter = f;
			filters = filters && reads(png_of(4, 6, 4, rgba, o), px) && px.rgba == rgba;
			const std::vector<uint8_t> wide = noisy(37, 11, 3, 3 + uint32_t(f));
			TexturePixels q;
			filters = filters && reads(png_of(37, 11, 3, wide, o), q) && q.w == 37 && q.rgba[36 * 4 + 2] == wide[36 * 3 + 2] && q.rgba[(10 * 37 + 36) * 4] == wide[(10 * 37 + 36) * 3];
		}
		PngOptions mixed;
		mixed.filter = 9;
		check(filters && reads(png_of(4, 6, 4, rgba, mixed), px) && px.rgba == rgba, "rows filtered in each of the five ways, and in all of them in one file");
		PngOptions pieces;
		pieces.idat = 7;
		pieces.extras = true;
		check(reads(png_of(4, 6, 4, rgba, pieces), px) && px.rgba == rgba, "its pixels in many chunks, among chunks a painting program adds");
		const std::vector<uint8_t> opaque = flat(3, 3, 10, 20, 30, 255);
		check(reads(png_of(3, 3, 4, opaque), px) && !px.alpha, "RGBA with every pixel opaque is told as having nothing see-through");
		check(reads(png_of(1, 1, 3, flat(1, 1, 9, 8, 7)), px) && px.w == 1 && px.h == 1 && px.rgba[0] == 9, "one pixel");
		check(reads(png_of(2048, 2, 3, noisy(2048, 2, 3)), px) && px.w == 2048 && px.h == 2, "2048 pixels wide: as wide as a texture may be");
	}

	printf("files no one should make\n");
	{
		const std::vector<uint8_t> rgba = noisy(4, 6, 4);
		const std::vector<uint8_t> good = png_of(4, 6, 4, rgba);
		// cut short anywhere: never read as a texture, never read past its end
		bool none = true;
		for (size_t n = 0; n < good.size(); ++n)
		{
			// (in a buffer of its own size: reading past it is past the buffer)
			const std::vector<uint8_t> part(good.begin(), good.begin() + long(n));
			TexturePixels px;
			none = none && !reads(part, px) && px.rgba.empty();
		}
		check(none, "cut short after any of its bytes: not a texture");
		// a byte changed anywhere: a texture of the same size, or not one - whatever it is, it is told
		bool sound = true;
		for (size_t n = 8; n < good.size(); ++n)
			for (uint8_t flip : { uint8_t(0xFF), uint8_t(0x01), uint8_t(0x80) })
			{
				std::vector<uint8_t> bad = good;
				bad[n] ^= flip;
				TexturePixels px;
				const bool ok = reads(bad, px);
				sound = sound && (ok ? px.w >= 1 && px.w <= kTextureSide && px.h >= 1 && px.h <= kTextureSide && px.rgba.size() == size_t(px.w) * px.h * 4 : px.rgba.empty());
			}
		check(sound, "any byte of it changed: read as a texture of the size it says, or turned down");
		std::vector<uint8_t> jpeg = { 0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0 };
		check(refused(jpeg) == "texture_not_png" && refused({}) == "texture_not_png" && refused({ 0x89, 'P', 'N', 'G' }) == "texture_not_png", "a JPEG, an empty file, half a signature: not a PNG");
		PngOptions o16, pal, grey, laced;
		o16.depth = 16;
		pal.colour = 3;
		grey.colour = 0;
		laced.interlace = 1;
		check(refused(png_of(4, 6, 4, rgba, o16)) == "texture_format" && refused(png_of(4, 6, 4, rgba, pal)) == "texture_format" && refused(png_of(4, 6, 4, rgba, grey)) == "texture_format" &&
			  refused(png_of(4, 6, 4, rgba, laced)) == "texture_format",
			"16 bits a channel, a palette, greys, interlaced: PNG, but not of the kind that is drawn");
		PngOptions wide, huge, tall, none_w, lies;
		wide.width = 2049;
		huge.width = 0x7FFFFFFF;
		huge.height = 0x7FFFFFFF;
		tall.height = 100000;
		none_w.width = 0;
		lies.height = 7;
		check(refused(png_of(4, 6, 4, rgba, wide)) == "texture_size" && refused(png_of(4, 6, 4, rgba, huge)) == "texture_size" && refused(png_of(4, 6, 4, rgba, tall)) == "texture_size",
			"a header that says 2049 pixels, or two thousand million: turned down by its size, nothing of that size made");
		check(refused(png_of(4, 6, 4, rgba, none_w)) == "texture_broken" && refused(png_of(4, 6, 4, rgba, lies)) == "texture_broken" && refused(png_of(4, 5, 4, rgba, PngOptions())) == "read",
			"a header of no width, or of more rows than there are pixels for: broken");
		{
			// more pixels than the header says: the same
			PngOptions less;
			less.height = 5;
			check(refused(png_of(4, 6, 4, rgba, less)) == "texture_broken", "... and of fewer rows than there are pixels");
			// a row filtered in a sixth way
			PngOptions f5;
			f5.filter = 5;
			check(refused(png_of(4, 6, 4, rgba, f5)) == "texture_broken", "a row filtered in a way there is not");
			// no pixels at all; a chunk as long as four thousand million bytes
			std::vector<uint8_t> empty = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
			std::vector<uint8_t> head;
			be32(head, 4); be32(head, 4);
			for (uint8_t b : { uint8_t(8), uint8_t(6), uint8_t(0), uint8_t(0), uint8_t(0) }) head.push_back(b);
			chunk(empty, "IHDR", head);
			std::vector<uint8_t> endless = empty;
			chunk(empty, "IEND", {});
			be32(endless, 0xFFFFFFF0u);
			for (char c : std::string("IDATxxxxxxxxxxxx")) endless.push_back(uint8_t(c));
			check(refused(empty) == "texture_broken" && refused(endless) == "texture_broken", "no pixels at all; a chunk that says it is four thousand million bytes long");
			// A few hundred kilobytes that unpack into fifty megabytes (one byte, then "the last byte 258 times
			// more" two hundred thousand times, in the fixed code): no more is unpacked than the header's size needs
			std::vector<uint8_t> bomb(empty.begin(), empty.begin() + 33);
			std::vector<uint8_t> z = { 0x78, 0x01 };
			uint32_t acc = 0;
			int held = 0;
			const auto bits = [&](uint32_t v, int n, bool code) {
				for (int k = 0; k < n; ++k)
				{
					// (a code's bits go most significant first, everything else least)
					acc |= ((v >> (code ? n - 1 - k : k)) & 1u) << held;
					if (++held == 8)
					{
						z.push_back(uint8_t(acc));
						acc = 0;
						held = 0;
					}
				}
			};
			bits(1, 1, false); bits(1, 2, false); // the last block, in the fixed code
			bits(0x30, 8, true);                  // the byte 0
			for (int k = 0; k < 200000; ++k)
			{
				bits(0xC5, 8, true); // 258 bytes
				bits(0, 5, true);    // from one byte back
			}
			bits(0, 7, true); // the block's end
			bits(0, 7, false);
			for (int k = 0; k < 4; ++k) z.push_back(0);
			chunk(bomb, "IDAT", z);
			chunk(bomb, "IEND", {});
			std::vector<uint8_t> out;
			const bool unpacks = inflate_any(z.data(), z.size() - 4, out, size_t(64) << 20) && out.size() == size_t(200000) * 258 + 1;
			check(unpacks && bomb.size() < (size_t(1) << 20) && refused(bomb) == "texture_broken", "a file of 330 KB whose pixels unpack into 50 MB: no more is unpacked than a texture of its size has");
		}
		std::vector<uint8_t> large(kTextureFileBytes + 1, 0);
		memcpy(large.data(), good.data(), 8);
		check(refused(large) == "texture_too_large", "a file of more than 24 MB is not looked into");
	}

	printf("a texture's smaller copies\n");
	{
		check(texture_levels(1, 1) == 1 && texture_levels(2, 2) == 2 && texture_levels(1024, 1024) == 11 && texture_levels(2048, 1) == 12 && texture_levels(5, 3) == 3, "as many as halve it down to one pixel");
		check(texture_card_bytes(1, 1) == 4 && texture_card_bytes(2, 2) == 20 && texture_card_bytes(4, 1) == 28 && texture_card_bytes(2048, 2048) == 22369620, "what they take together (2048 a side: 21.3 MB)");
		// one colour at every size, exactly: a car painted with a texture of one colour is the colour it would be without
		bool exact = true;
		for (int v = 0; v < 256; ++v)
		{
			TexturePixels px;
			px.w = 8; px.h = 4;
			px.rgba = flat(8, 4, uint8_t(v), uint8_t(255 - v), uint8_t((v * 7) & 255), 255);
			// (a pixel apart, so that no four are the same and each is worked out)
			px.rgba[3] = 254;
			TextureMips m;
			texture_mips(px, m);
			exact = exact && m.levels == 4 && m.px.size() == size_t(texture_card_bytes(8, 4));
			for (size_t k = 0; exact && k < m.px.size() / 4; ++k)
				exact = m.px[k * 4] == v && m.px[k * 4 + 1] == 255 - v && m.px[k * 4 + 2] == ((v * 7) & 255);
		}
		check(exact, "a texture of one colour is that colour in every smaller copy, for each of the 256 values a channel has");
		{
			// black and white side by side: half the light, which the screen shows as 188, not 128
			TexturePixels px;
			px.w = 2; px.h = 2;
			px.rgba = { 0, 0, 0, 255, 255, 255, 255, 255, 0, 0, 0, 255, 255, 255, 255, 255 };
			TextureMips m;
			texture_mips(px, m);
			check(m.levels == 2 && m.px[16] == 188 && m.px[17] == 188 && m.px[19] == 255, "black and white together are half the light (188 of 255 on the screen)");
			// a red pixel among three clear ones (black where nothing is painted): red, a quarter opaque
			px.rgba = { 255, 0, 0, 255, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
			texture_mips(px, m);
			check(m.px[16] == 255 && m.px[17] == 0 && m.px[19] == 64, "a painted pixel among clear ones keeps its colour, and is a quarter as opaque");
			px.rgba = { 9, 9, 9, 0, 9, 9, 9, 0, 9, 9, 9, 0, 9, 9, 7, 0 };
			texture_mips(px, m);
			check(m.px[16] == 9 && m.px[19] == 0, "four clear pixels are a clear one");
		}
		{
			// sizes that do not halve evenly
			TexturePixels px;
			px.w = 5; px.h = 3;
			px.rgba = noisy(5, 3, 4);
			TextureMips m;
			texture_mips(px, m);
			check(m.levels == 3 && m.px.size() == size_t(5 * 3 + 2 * 1 + 1) * 4 && memcmp(m.px.data(), px.rgba.data(), 60) == 0, "5 by 3: then 2 by 1, then 1 by 1; the first is the texture itself");
			px.w = 1; px.h = 7;
			px.rgba = noisy(1, 7, 4);
			texture_mips(px, m);
			check(m.levels == 3 && m.px.size() == size_t(7 + 3 + 1) * 4, "1 by 7: 1 by 3, 1 by 1");
			TexturePixels nothing;
			texture_mips(nothing, m);
			check(m.levels == 0 && m.px.empty(), "no texture: no copies");
		}
	}

	printf("a level's triangles in runs\n");
	{
		// four materials (1 and 3 glass), a triangle of each in the order 3 0 1 2 0
		GovModel gm;
		std::string why;
		check(gov_decode(gov_of(4, { 3, 0, 1, 2, 0 }), gm, why), "(a model of four materials is read)");
		ModelLod plain, same, none;
		bake_model(gm, plain);
		std::vector<ModelPaint> no_paint(4);
		bake_model(gm, same, &no_paint);
		check(plain.tex.empty() && plain.ranges.empty() && plain.opaque == 9 && plain.idx.size() == 15 && same.tex.empty() && same.ranges.empty() && same.idx == plain.idx &&
			  same.verts.size() == plain.verts.size() && memcmp(same.verts.data(), plain.verts.data(), plain.verts.size() * sizeof(ModelVertex)) == 0,
			"without a texture the level is what it ever was: no runs, no second buffer");
		check(plain.idx[0] == 3 && plain.idx[3] == 9 && plain.idx[6] == 12 && plain.idx[9] == 0 && plain.idx[12] == 6, "(opaque triangles in the file's order, then the glass in its)");
		// material 2 painted with texture 1, material 0 with texture 0 clamped, the glass 3 with texture 0 repeated
		std::vector<ModelPaint> paint(4);
		paint[2].texture = 1;
		paint[0].texture = 0; paint[0].wrap_s = texture_wrap::clamp; paint[0].wrap_t = texture_wrap::mirror;
		paint[0].tint[0] = 0.5f; paint[0].tint[3] = 0.25f;
		paint[3].texture = 0;
		ModelLod lod;
		bake_model(gm, lod, &paint);
		check(lod.verts.size() == 15 && lod.tex.size() == 15 && memcmp(lod.verts.data(), plain.verts.data(), 15 * sizeof(ModelVertex)) == 0 && sizeof(ModelTexVertex) == 12,
			"with textures: the vertices as they are without, and beside each where it is on its texture");
		// the runs: opaque with texture 0 (two triangles of material 0), opaque with texture 1, glass with texture 0 (material 3, the
		// file's first triangle), glass without (material 1)
		const bool runs = lod.ranges.size() == 4 && lod.opaque == 9 && lod.idx.size() == 15 &&
			lod.ranges[0].first == 0 && lod.ranges[0].count == 6 && lod.ranges[0].texture == 0 && lod.ranges[0].wrap_s == texture_wrap::clamp && lod.ranges[0].wrap_t == texture_wrap::mirror &&
			lod.ranges[1].first == 6 && lod.ranges[1].count == 3 && lod.ranges[1].texture == 1 && lod.ranges[1].wrap_s == texture_wrap::repeat &&
			lod.ranges[2].first == 9 && lod.ranges[2].count == 3 && lod.ranges[2].texture == 0 && lod.ranges[2].wrap_s == texture_wrap::repeat && lod.ranges[3].first == 12 && lod.ranges[3].count == 3 && lod.ranges[3].texture == -1;
		check(runs, "the runs: what is opaque before the glass, each in the order the file first has it, each way of laying a texture on its own run");
		check(runs && lod.idx[0] == 3 && lod.idx[3] == 12 && lod.idx[6] == 9 && lod.idx[9] == 0 && lod.idx[12] == 6, "... each run its triangles in the file's order");
		// a vertex of material 0 (the second triangle: vertices 3 to 5), of material 1 (no texture: 6 to 8)
		check(lod.tex[4].u == 0.25f && lod.tex[4].v == 0.5f && (lod.tex[4].tint & 0xFF) == to_screen(0.5f) && (lod.tex[4].tint >> 24) == 64 && lod.tex[6].u == 0.f && lod.tex[6].v == 0.f &&
			  lod.tex[6].tint == lod.verts[6].colour && lod.tex[6].tint != 0xFFFFFFFFu,
			"a painted vertex has its place on the texture and the colour it is multiplied with; one without a texture, its material's colour (one vertex shader draws the whole level)");
		// every index in a run, once
		uint32_t covered = 0;
		bool whole = true;
		for (const ModelRange &r : lod.ranges)
		{
			whole = whole && r.first == covered && (r.first < lod.opaque) == (r.first + r.count <= lod.opaque);
			covered += r.count;
		}
		check(whole && covered == lod.idx.size(), "the runs are all the level's triangles, none of them partly glass");
		// The order of the runs is the file's, with a texture or without: a level whose materials come one after the other is
		// drawn triangle by triangle as it is without textures (which shows where two surfaces are equally far).
		std::vector<ModelPaint> one(4);
		one[2].texture = 0;
		bake_model(gm, lod, &one);
		check(lod.ranges.size() == 3 && lod.ranges[0].texture == -1 && lod.ranges[0].count == 6 && lod.ranges[1].texture == 0 && lod.ranges[2].first == 9 && lod.ranges[2].count == 6 && lod.ranges[2].texture == -1,
			"material 0 without a texture comes before the painted material 2, as in the file");
		one[2].texture = -1;
		one[0].texture = 0;
		bake_model(gm, lod, &one);
		check(lod.ranges.size() == 3 && lod.ranges[0].texture == 0 && lod.ranges[0].count == 6 && lod.ranges[1].texture == -1 && lod.ranges[1].first == 6 && lod.ranges[1].count == 3 && lod.ranges[2].first == 9 &&
			  lod.ranges[2].count == 6 && lod.ranges[2].texture == -1 && lod.idx[0] == 3 && lod.idx[3] == 12 && lod.idx[6] == 9,
			"material 0 painted comes before the bare material 2 all the same");
		// two materials, one after the other, both painted: the indices are those of the level without textures
		GovModel two;
		check(gov_decode(gov_of(4, { 0, 0, 2, 2, 1, 3 }), two, why), "(a model whose materials come one after the other is read)");
		ModelLod bare, both;
		bake_model(two, bare);
		std::vector<ModelPaint> all(4);
		all[0].texture = 1; all[2].texture = 0; all[1].texture = 0; all[3].texture = 1;
		bake_model(two, both, &all);
		check(both.idx == bare.idx && both.opaque == bare.opaque && both.ranges.size() == 4 && both.ranges[0].texture == 1 && both.ranges[1].texture == 0 && both.ranges[2].texture == 0 && both.ranges[3].texture == 1,
			"a level whose materials come one after the other has its triangles in the order it has without textures");
	}

	printf("a manifest's lists of textures\n");
	const std::vector<uint8_t> gov = gov_of(3, { 0, 1, 2 }), gov1 = gov_of(3, { 0, 2 }, 0.125f);
	const std::vector<uint8_t> body = png_of(8, 8, 3, noisy(8, 8, 3, 1)), glass = png_of(4, 4, 4, noisy(4, 4, 4, 2)), roof = png_of(2, 2, 3, flat(2, 2, 200, 10, 10));
	const std::string gov_sum = sum_of(gov), gov1_sum = sum_of(gov1), body_sum = sum_of(body), glass_sum = sum_of(glass), roof_sum = sum_of(roof);
	{
		Pack p;
		p.files["a.gov"] = gov;
		p.files["a1.gov"] = gov1;
		p.files["body.png"] = body;
		p.files["glass.png"] = glass;
		const std::string l0 = "[" + entry(0, "body.png", body_sum) + ", " + entry(1, "glass.png", glass_sum, ", \"wrap_s\": \"clamp\", \"wrap_t\": \"mirror\", \"factor\": [1, 0.5, 0.25, 0.5]") + "]";
		const std::string l1 = "[" + entry(0, "body.png", body_sum) + "]";
		p.manifest("m", model("car", variant(0, "a.gov", gov_sum, l0) + ", " + variant(1, "a1.gov", gov1_sum, l1)) + ", " + model("other", variant(0, "a.gov", gov_sum, l1)) + ", " +
			model("bare", variant(0, "a.gov", gov_sum)));
		VehicleLibrary lib;
		check(lib.add_mod("m", p.reader()) && lib.models.size() == 3 && lib.issues.empty(), "a pack of models with textures is read, and nothing is said against it");
		const VehicleModel &car = lib.models[0], &other = lib.models[1], &bare = lib.models[2];
		check(car.textures.size() == 2 && car.textures[0]->sha == body_sum && car.textures[0]->w == 8 && !car.textures[0]->alpha && car.textures[0]->png == body && car.textures[1]->alpha,
			"the model has its textures: each file as it is, its size and whether it is see-through");
		check(car.lods[0].ranges.size() == 3 && car.lods[0].ranges[0].texture == 0 && car.lods[0].ranges[0].count == 3 && car.lods[0].ranges[1].texture == -1 && car.lods[0].ranges[1].count == 3 &&
			  car.lods[0].ranges[2].texture == 1 && car.lods[0].ranges[2].wrap_s == texture_wrap::clamp && car.lods[0].ranges[2].wrap_t == texture_wrap::mirror && car.lods[0].opaque == 6,
			"its finest level in runs: the painted body, the bare third material, then the painted glass, laid on as the manifest says");
		// the body's tint is its material's own colour (no factor given), the glass's the factor
		check((car.lods[0].tex[0].tint & 0xFF) == to_screen(0.2f) && (car.lods[0].tex[0].tint >> 24) == 255 && (car.lods[0].tex[3].tint & 0xFF) == 255 && ((car.lods[0].tex[3].tint >> 8) & 0xFF) == to_screen(0.5f) &&
			  (car.lods[0].tex[3].tint >> 24) == 128,
			"a texture is multiplied with its material's colour, or with the factor the manifest gives");
		check(car.lods[1].ranges.size() == 2 && car.lods[1].ranges[0].texture == 0 && car.lods[1].ranges[1].texture == -1 && car.lods[1].tex[0].u == 0.125f, "its second level too, from the same file");
		check(other.textures.size() == 1 && other.textures[0] == car.textures[0] && p.asked["body.png"] == 1 && p.asked["glass.png"] == 1,
			"a file two levels and two models name is read once, and is one texture for them all");
		check(bare.textures.empty() && bare.lods[0].ranges.empty() && bare.lods[0].tex.empty(), "a model without a list has no textures");
		check(lib.texture_bytes == body.size() + glass.size(), "what is kept of the textures: each file once");
		check(bare.made_of.find("/t") == std::string::npos && car.made_of.find("/t0:m0=" + body_sum) != std::string::npos && car.made_of.find("/t1:m0=" + body_sum) != std::string::npos &&
			  car.made_of != other.made_of && other.made_of.size() > bare.made_of.size() && other.made_of.compare(0, bare.made_of.size(), bare.made_of) == 0,
			"what a model is made of names its textures; one without textures is made of what it ever was");
		bool said = false;
		for (const std::string &n : lib.notes)
			said = said || (n.find("m/car: 2 levels") != std::string::npos && n.find("2 textures") != std::string::npos);
		check(said, "the log is told how many textures a model has");
		// the same files, another wrap mode: another model
		Pack q = p;
		q.manifest("m", model("car", variant(0, "a.gov", gov_sum, "[" + entry(0, "body.png", body_sum, ", \"wrap_s\": \"mirror\"") + "]")));
		Pack r = p;
		r.manifest("m", model("car", variant(0, "a.gov", gov_sum, "[" + entry(0, "body.png", body_sum) + "]")));
		Pack s = p;
		s.manifest("m", model("car", variant(0, "a.gov", gov_sum, "[" + entry(0, "body.png", body_sum, ", \"factor\": [1, 1, 1, 0.5]") + "]")));
		VehicleLibrary lq, lr, ls;
		lq.add_mod("m", q.reader());
		lr.add_mod("m", r.reader());
		ls.add_mod("m", s.reader());
		check(lq.models.size() == 1 && lr.models.size() == 1 && ls.models.size() == 1 && lq.models[0].made_of != lr.models[0].made_of && ls.models[0].made_of != lr.models[0].made_of &&
			  lr.models[0].made_of == other.made_of,
			"laid on in another way, or multiplied with another colour, it is made of something else; the same list is the same");
	}

	printf("lists no one should write\n");
	{
		// whatever a list says, the model is used: what cannot be used of it leaves a material its plain colour
		const auto with = [&](const std::string &list, Pack &p) {
			p.files["a.gov"] = gov;
			if (p.files.count("body.png") == 0)
				p.files["body.png"] = body;
			p.manifest("m", model("car", variant(0, "a.gov", gov_sum, list)));
		};
		const auto plain = [](const VehicleLibrary &lib) { return lib.models.size() == 1 && lib.models[0].textures.empty() && lib.models[0].lods[0].ranges.empty() && lib.models[0].lods[0].tex.empty(); };
		{
			Pack p;
			with("[" + entry(0, "gone.png", body_sum) + ", " + entry(2, "body.png", body_sum) + "]", p);
			VehicleLibrary lib;
			check(lib.add_mod("m", p.reader()) && lib.models.size() == 1 && lib.models[0].textures.size() == 1 && lib.models[0].lods[0].ranges.size() == 3 && issues_of(lib, "texture_unreadable", "gone.png") == 1 &&
				  lib.issues.size() == 1 && strcmp(lib.issues[0].kind, "model") == 0 && lib.issues[0].unit == "car",
				"a texture that is not there: its material plain, the other painted, the model used, one issue");
		}
		{
			Pack p;
			with("[" + entry(0, "body.png", glass_sum) + "]", p);
			VehicleLibrary lib;
			check(lib.add_mod("m", p.reader()) && plain(lib) && issues_of(lib, "texture_hash_mismatch", "body.png") == 1 && lib.texture_bytes == 0, "a texture that is not the file the manifest names: not used");
			Pack up;
			std::string shout = body_sum;
			for (char &c : shout)
				c = char(toupper(c));
			with("[" + entry(0, "body.png", shout) + "]", up);
			VehicleLibrary lu;
			check(lu.add_mod("m", up.reader()) && lu.models[0].textures.size() == 1 && lu.issues.empty(), "(a hash in capital letters is the same hash)");
		}
		{
			Pack p;
			std::vector<uint8_t> jpeg = { 0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0 };
			p.files["photo.png"] = jpeg;
			PngOptions o16;
			o16.depth = 16;
			p.files["deep.png"] = png_of(2, 2, 3, noisy(2, 2, 3), o16);
			PngOptions wide;
			wide.width = 4096;
			p.files["wide.png"] = png_of(2, 2, 3, noisy(2, 2, 3), wide);
			std::vector<uint8_t> cut = body;
			cut.resize(cut.size() - 20);
			p.files["cut.png"] = cut;
			p.files["a.gov"] = gov_of(5, { 0, 1, 2, 3, 4 });
			p.manifest("m", model("car", variant(0, "a.gov", sum_of(p.files["a.gov"]), "[" + entry(0, "photo.png", sum_of(jpeg)) + ", " + entry(1, "deep.png", sum_of(p.files["deep.png"])) + ", " +
				entry(2, "wide.png", sum_of(p.files["wide.png"])) + ", " + entry(3, "cut.png", sum_of(cut)) + ", " + entry(4, "body.png", body_sum) + "]")));
			p.files["body.png"] = body;
			VehicleLibrary lib;
			check(lib.add_mod("m", p.reader()) && lib.models.size() == 1 && lib.models[0].textures.size() == 1 && issues_of(lib, "texture_not_png", "photo.png") == 1 && issues_of(lib, "texture_format", "deep.png") == 1 &&
				  issues_of(lib, "texture_size", "wide.png") == 1 && issues_of(lib, "texture_broken", "cut.png") == 1 && lib.issues.size() == 4 && lib.texture_bytes == body.size(),
				"a JPEG under a PNG's name, 16 bits, 4096 pixels wide, a file cut short: each told, the fifth material painted");
			bool worded = false;
			for (const VehicleIssue &i : lib.issues)
				worded = worded || i.detail == "it is not a PNG file; the material keeps its plain colour";
			check(worded, "... in words a player can read");
		}
		{
			Pack p;
			p.files["big.png"].assign(kTextureFileBytes + 1, 0);
			with("[" + entry(0, "big.png", sum_of(p.files["big.png"])) + "]", p);
			VehicleLibrary lib;
			check(lib.add_mod("m", p.reader()) && plain(lib) && issues_of(lib, "texture_too_large", "big.png") == 1, "a texture file of more than 24 MB: not looked into");
		}
		{
			// names that are no plain file names: never opened
			Pack p;
			std::string list = "[";
			const char *names[] = { "../body.png", "..\\\\body.png", "sub/body.png", "C:body.png", "/body.png", "nul.png", "COM1.png", "body.png.", "body.png ", ".hidden.png", "a|b.png", "" };
			for (const char *n : names)
				list += std::string(list.size() > 1 ? ", " : "") + entry(0, n, body_sum);
			with(list + "]", p);
			VehicleLibrary lib;
			check(lib.add_mod("m", p.reader()) && plain(lib) && p.asked.size() == 2 && p.asked["manifest.json"] == 1 && p.asked["a.gov"] == 1 && issues_of(lib, "texture_entry_incomplete") >= 1,
				"a texture named with a path, a device's name or a name Windows would read otherwise: not opened");
		}
		{
			Pack p;
			with("[{\"file\": \"body.png\", \"sha256\": \"" + body_sum + "\"}, " + entry(0, "body.png", "abc") + ", " + entry(0, "body.png", body_sum, ", \"wrap_s\": \"stretch\"") + ", " +
				entry(0, "body.png", body_sum, ", \"wrap_t\": 3") + ", " + entry(0, "body.png", body_sum, ", \"factor\": [1, 1, 1]") + ", " + entry(0, "body.png", body_sum, ", \"factor\": [1, 1, 2, 1]") + ", " +
				entry(0, "body.png", body_sum, ", \"factor\": \"red\"") + ", {\"material\": 0.5, \"file\": \"body.png\", \"sha256\": \"" + body_sum + "\"}, {\"material\": 1e30, \"file\": \"body.png\", \"sha256\": \"" +
				body_sum + "\"}, {\"material\": -1, \"file\": \"body.png\", \"sha256\": \"" + body_sum + "\"}, 7, \"body.png\", null]", p);
			VehicleLibrary lib;
			check(lib.add_mod("m", p.reader()) && plain(lib) && p.asked.count("body.png") == 0 && issues_of(lib, "texture_entry_incomplete") == 2,
				"entries without a material, with half a hash, an unknown wrap mode, a factor that is none: skipped unopened (told once for the file, once for those that name none)");
		}
		{
			Pack p;
			with("[" + entry(3, "body.png", body_sum) + ", " + entry(255, "body.png", body_sum) + ", " + entry(1, "body.png", body_sum) + ", " + entry(1, "glass.png", glass_sum) + "]", p);
			p.files["glass.png"] = glass;
			VehicleLibrary lib;
			check(lib.add_mod("m", p.reader()) && lib.models[0].textures.size() == 1 && lib.models[0].textures[0]->sha == body_sum && issues_of(lib, "texture_material", "body.png") == 1 &&
				  issues_of(lib, "texture_material", "glass.png") == 1 && p.asked.count("glass.png") == 0,
				"a material the level has not, and a material named twice: the first texture given is kept");
		}
		{
			Pack p;
			with("{\"0\": \"body.png\"}", p);
			VehicleLibrary lib;
			check(lib.add_mod("m", p.reader()) && plain(lib) && issues_of(lib, "texture_list") == 1, "a list that is no list");
			Pack e;
			with("[]", e);
			VehicleLibrary le;
			check(le.add_mod("m", e.reader()) && plain(le) && le.issues.empty(), "an empty list: no textures, nothing said");
		}
		{
			// more files than a model may name: no more are opened, whatever becomes of them
			Pack p;
			p.files["a.gov"] = gov_of(40, std::vector<uint32_t>(1, 0));
			std::string list = "[";
			for (int k = 0; k < 40; ++k)
			{
				const std::string name = "p" + std::to_string(k) + ".png";
				// (the first ten are not what the manifest names: they count all the same)
				p.files[name] = png_of(2, 2, 3, flat(2, 2, uint8_t(k), 0, 0));
				list += std::string(k ? ", " : "") + entry(k, name, k < 10 ? body_sum : sum_of(p.files[name]));
			}
			p.manifest("m", model("car", variant(0, "a.gov", sum_of(p.files["a.gov"]), list + "]")));
			VehicleLibrary lib;
			int opened = 0;
			const bool used = lib.add_mod("m", p.reader());
			for (const auto &a : p.asked)
				opened += a.first.find(".png") != std::string::npos ? a.second : 0;
			check(used && lib.models.size() == 1 && opened == int(kModelTextures) && lib.models[0].textures.size() == kModelTextures - 10 && issues_of(lib, "limit_model_textures") == 1 &&
				  issues_of(lib, "texture_hash_mismatch") == 10,
				"a model naming forty texture files: sixteen are opened, the rest of its materials stay plain, told once");
		}
		{
			// a list longer than a level has materials
			Pack p;
			std::string list = "[";
			for (size_t k = 0; k < kVariantTextures + 50; ++k)
				list += std::string(k ? ", " : "") + entry(7, "body.png", body_sum);
			with(list + "]", p);
			VehicleLibrary lib;
			check(lib.add_mod("m", p.reader()) && plain(lib) && issues_of(lib, "limit_variant_textures") == 1 && issues_of(lib, "texture_material") == 1, "a list of 306 entries: 256 are looked at");
		}
		{
			// all the packs together
			Pack p;
			with("[" + entry(0, "body.png", body_sum) + "]", p);
			VehicleLibrary full;
			full.texture_bytes = kLibraryTextureBytes - 10;
			check(full.add_mod("m", p.reader()) && plain(full) && issues_of(full, "limit_textures_total", "body.png") == 1 && strcmp(full.issues[0].kind, "limit") == 0 && full.texture_bytes == kLibraryTextureBytes - 10 &&
				  issue_of_all_packs(full.issues[0]),
				"where the textures kept before fill the memory they may take, one more is not kept: the model is plain");
			Pack q;
			with("[" + entry(0, "body.png", body_sum) + "]", q);
			VehicleLibrary read;
			// (the manifest is read, the model's file is the last that is)
			read.read_bytes = kLibraryReadBytes - q.files["manifest.json"].size() - 1;
			check(read.add_mod("m", q.reader()) && plain(read) && q.asked.count("body.png") == 0 && issues_of(read, "limit_textures_read", "body.png") == 1 && issue_of_all_packs(read.issues[0]),
				"where as much is read as may be, no texture file is opened");
		}
		{
			// a model turned down for something else takes its textures with it
			Pack p;
			p.files["a.gov"] = gov;
			p.files["body.png"] = body;
			p.files["glass.png"] = glass;
			p.manifest("m", model("bad", variant(0, "a.gov", gov_sum, "[" + entry(0, "glass.png", glass_sum) + "]") + ", " + variant(1, "gone.gov", gov_sum)) + ", " +
				model("car", variant(0, "a.gov", gov_sum, "[" + entry(0, "body.png", body_sum) + "]")));
			VehicleLibrary lib;
			check(lib.add_mod("m", p.reader()) && lib.models.size() == 1 && lib.texture_bytes == body.size(), "the textures of a model that is not used are not counted as kept");
			// ... and a pack that cannot be read through leaves nothing behind
			VehicleLibrary broken;
			broken.texture_bytes = 77;
			int asked = 0;
			const auto inner = p.reader();
			const bool used = broken.add_mod("m", [&](const std::string &name, std::vector<uint8_t> &out) {
				if (++asked == 5)
					throw std::bad_alloc();
				return inner(name, out);
			});
			check(!used && broken.models.empty() && broken.texture_bytes == 77 && issues_of(broken, "pack_read_failed") == 1, "the memory running out part way through a pack: its textures are not counted either");
		}
		{
			// a texture known from before is not decoded again; it is the same texture
			Pack p;
			with("[" + entry(0, "body.png", body_sum) + "]", p);
			std::unordered_map<std::string, TexturePtr> known;
			const std::shared_ptr<ModelTexture> old = std::make_shared<ModelTexture>();
			old->sha = body_sum;
			old->w = 8; old->h = 8;
			old->png = body;
			known[body_sum] = old;
			VehicleLibrary lib;
			lib.known_textures = &known;
			check(lib.add_mod("m", p.reader()) && lib.models[0].textures.size() == 1 && lib.models[0].textures[0] == old && lib.texture_bytes == body.size(), "a file of the bytes of a texture known from before is that texture");
		}
	}

	printf("the mods read again\n");
	{
		// two mods: "m" with a painted car and a bare one, "n" with a car painted with the same file
		Pack m, n;
		m.files["a.gov"] = gov;
		m.files["body.png"] = body;
		m.files["roof.png"] = roof;
		const auto write_m = [&](const std::string &body_file, const std::string &body_hash) {
			m.manifest("m", model("car", variant(0, "a.gov", gov_sum, "[" + entry(0, body_file, body_hash) + ", " + entry(2, "roof.png", roof_sum) + "]")) + ", " + model("bare", variant(0, "a.gov", gov_sum)));
		};
		write_m("body.png", body_sum);
		n.files["a.gov"] = gov;
		n.files["skin.png"] = body;
		n.manifest("n", model("car", variant(0, "a.gov", gov_sum, "[" + entry(0, "skin.png", body_sum) + "]")));
		const auto sources = [&](uint64_t sig_m, uint64_t sig_n) {
			return std::vector<PackSource>{ { "m", sig_m, m.reader() }, { "n", sig_n, n.reader() } };
		};
		const PacksRead first = read_packs(sources(1, 1), PackCache());
		check(first.models.size() == 3 && first.issues.empty() && first.models[0]->textures.size() == 2 && first.models[2]->textures.size() == 1 && first.models[2]->textures[0] == first.models[0]->textures[0],
			"two mods naming a file of the same bytes: one texture");
		check(first.texture_bytes == 2 * body.size() + roof.size() && first.cache.at("m").texture_bytes == body.size() + roof.size() && first.cache.at("n").texture_bytes == body.size() && first.cache.at("m").whole,
			"what each pack's textures take is counted with the pack");
		// nothing changed: taken as they were
		const PacksRead again = read_packs(sources(1, 1), first.cache);
		check(again.packs_as_were == 2 && again.models[0] == first.models[0] && again.texture_bytes == first.texture_bytes, "read again with nothing changed: the packs as they were");
		// a folder touched, its files the same: read, and every model the model it was
		m.asked.clear();
		const PacksRead touched = read_packs(sources(2, 1), first.cache);
		check(touched.packs_read == 1 && touched.models_as_were == 3 && touched.models_new == 0 && touched.models[0] == first.models[0] && touched.models[1] == first.models[1] && m.asked["body.png"] == 1,
			"a pack's folder touched, its files the same: every model is the model it was");
		// the body's texture painted anew: the painted car is another model, the bare one and the other mod's stay
		const std::vector<uint8_t> body2 = png_of(8, 8, 3, noisy(8, 8, 3, 99));
		m.files["body.png"] = body2;
		write_m("body.png", sum_of(body2));
		const PacksRead painted = read_packs(sources(3, 1), touched.cache);
		check(painted.models_new == 1 && painted.models_as_were == 2 && painted.models[0] != first.models[0] && painted.models[1] == first.models[1] && painted.models[2] == first.models[2] &&
			  painted.models[0]->textures[0]->sha == sum_of(body2) && painted.models[0]->textures[1] == first.models[0]->textures[1],
			"a texture exported anew: its model is a new model, with the new texture and the roof's as it was; the others are the models they were");
		const CarryPlan plan = plan_carry(first.models, painted.models);
		check(plan.kept == 2 && plan.gone == 1 && plan.from[0] == -1 && plan.from[1] == 1 && plan.from[2] == 2, "(and the card is told so: one model to send again, two to keep)");
		// the texture taken away, the manifest as it is: the car plain, and told why
		m.files.erase("body.png");
		const PacksRead lost = read_packs(sources(4, 1), painted.cache);
		check(lost.models.size() == 3 && lost.models[0] != painted.models[0] && lost.models[0]->textures.size() == 1 && issues_of(lost.issues, "texture_unreadable") == 1,
			"a texture deleted from the folder: its model is drawn without it, and the Check-up is told");
		// A file that could not be opened may only have been held by another program for that moment, and
		// nothing of the folder looks any different once it is let go: the pack is not taken as it was.
		check(lost.not_opened == 1 && !lost.cache.at("m").whole, "... and its pack is not one read whole: a file of it could not be opened");
		m.asked.clear();
		const PacksRead still = read_packs(sources(4, 1), lost.cache);
		check(still.packs_read == 1 && still.packs_as_were == 1 && m.asked["manifest.json"] == 1 && still.models[0] == lost.models[0] && issues_of(still.issues, "texture_unreadable") == 1 && still.not_opened == 1,
			"read again with the folder looking as it did, the file still not to be had: the pack is read, and its models are the models they were");
		// the file can be opened - the folder still looking as it did: painted again
		m.files["body.png"] = body2;
		const PacksRead back = read_packs(sources(4, 1), still.cache);
		check(back.models[0]->textures.size() == 2 && back.issues.empty() && back.models[0]->made_of == painted.models[0]->made_of && back.not_opened == 0 && back.cache.at("m").whole,
			"the file can be opened again, nothing else any different: painted again, made of what it was made of before");
		// a pack whose textures were turned down for the room all the packs share is read again when there may be room
		PackRead full = first.cache.at("n");
		PackTotals so_far;
		check(pack_as_it_was(full, 1, so_far), "(a pack read whole is taken as it was)");
		so_far.texture_bytes = kLibraryTextureBytes - 3;
		check(!pack_as_it_was(full, 1, so_far), "a pack whose textures no longer fit beside those before it is read again, not taken as it was");
	}

	printf("the textures on the card\n");
	{
		// handles stand in for the card's textures: each made is counted, each let go counted off
		int made = 0, live = 0;
		TextureCard<int> card;
		struct Held { std::vector<std::string> took; };
		std::vector<Held> held;
		std::vector<ModelPtr> table;
		const auto send = [&](const std::vector<ModelPtr> &models) {
			// (addon.cpp, stock_swap and send_model_textures, without the card)
			const CarryPlan plan = plan_carry(table, models);
			carry_models(plan, held, [&](Held &h) {
				for (const std::string &sha : h.took)
					card.give_back(sha);
				h = Held();
			});
			std::unordered_map<std::string, bool> named;
			for (const ModelPtr &m : models)
				for (const TexturePtr &t : m->textures)
					named[t->sha] = true;
			const size_t gone = card.sweep([&](const std::string &sha) { return named.count(sha) != 0; }, [&](int) { --live; });
			table = models;
			for (size_t i = 0; i < table.size(); ++i)
			{
				if (!held[i].took.empty())
					continue;
				for (const TexturePtr &t : table[i]->textures)
				{
					if (card.take(t->sha) == nullptr)
					{
						card.put(t->sha, ++made, texture_card_bytes(t->w, t->h));
						++live;
					}
					held[i].took.push_back(t->sha);
				}
			}
			return gone;
		};
		Pack m, n;
		m.files["a.gov"] = gov;
		m.files["roof.png"] = roof;
		n.files["a.gov"] = gov;
		n.files["skin.png"] = body;
		n.manifest("n", model("car", variant(0, "a.gov", gov_sum, "[" + entry(0, "skin.png", body_sum) + "]")));
		const auto export_m = [&](uint32_t seed) {
			m.files["body.png"] = seed == 0 ? body : png_of(8, 8, 3, noisy(8, 8, 3, 1000 + seed));
			m.manifest("m", model("car", variant(0, "a.gov", gov_sum, "[" + entry(0, "body.png", sum_of(m.files["body.png"])) + ", " + entry(2, "roof.png", roof_sum) + "]")) + ", " +
				model("twin", variant(0, "a.gov", gov_sum, "[" + entry(0, "body.png", sum_of(m.files["body.png"])) + "]")));
		};
		export_m(0);
		PacksRead now = read_packs({ { "m", 1, m.reader() }, { "n", 1, n.reader() } }, PackCache());
		send(now.models);
		const uint64_t body_card = texture_card_bytes(8, 8), roof_card = texture_card_bytes(2, 2);
		check(made == 2 && live == 2 && card.held.size() == 2 && card.held.at(body_sum).users == 3 && card.held.at(roof_sum).users == 1 && card.bytes == body_card + roof_card,
			"three models painted with one texture: the card has it once, and knows three hold it");
		// exported again and again, each time with a body painted anew
		bool steady = true;
		for (uint32_t k = 1; k <= 200; ++k)
		{
			export_m(k);
			PacksRead next = read_packs({ { "m", 1 + k, m.reader() }, { "n", 1, n.reader() } }, now.cache);
			const size_t gone = send(next.models);
			// the other mod's car keeps the first body (its texture stays), the roof stays; each new body takes the place of the one before
			steady = steady && live == 3 && card.held.size() == 3 && card.bytes == 2 * body_card + roof_card && gone == (k == 1 ? 0u : 1u) && card.held.at(body_sum).users == 1 && card.held.at(roof_sum).users == 1 &&
				card.held.at(sum_of(m.files["body.png"])).users == 2 && next.texture_bytes == 2 * m.files["body.png"].size() + roof.size();
			now = std::move(next);
		}
		check(steady && made == 202, "a texture exported 200 times: the card holds the latest, the roof's and the other mod's all along - nothing of the 199 before is left");
		// the mods gone: nothing left
		const size_t gone = send({});
		check(gone == 3 && live == 0 && card.held.empty() && card.bytes == 0, "the mods taken away: the card holds no texture");
		TextureCard<int> lost;
		lost.put("a", 1, 10);
		lost.put("b", 2, 20);
		int freed = 0;
		check(!lost.put("a", 3, 10) && lost.take("zz") == nullptr && lost.bytes == 30, "(a texture the card has is not put a second time; one it has not is not taken)");
		lost.clear([&](int) { ++freed; });
		check(freed == 2 && lost.held.empty() && lost.bytes == 0, "the device gone: every texture let go, whoever held it");
	}

	printf("the textures on their way to the card\n");
	{
		// A texture stands in as a number, what is made of it as that number: the thread's part (addon.cpp,
		// texture_worker) is `unpack`, a model in view asking in a picture is `asks`.
		using Queue = TextureQueue<int, std::unique_ptr<int>>;
		const uint64_t big = texture_card_bytes(2048, 2048); // 22 MB: four of them are more than may lie unpacked
		const auto name = [](int t) { return "texture " + std::to_string(t); };
		const auto unpack = [&](Queue &q, int *which = nullptr) {
			int t = 0;
			if (!q.next(t))
				return false;
			if (which != nullptr)
				*which = t;
			return q.done(name(t), q.round, std::make_unique<int>(t), big) || true;
		};
		// a model in view asks for its three textures (the first is `first`); returns how many it has now
		struct Model
		{
			int first = 0;
			bool has[3] = {};
			int count() const { return int(has[0]) + int(has[1]) + int(has[2]); }
		};
		const auto asks = [&](Queue &q, Model &m, bool take = true) {
			for (int k = 0; k < 3; ++k)
			{
				if (m.has[k])
					continue;
				std::unique_ptr<int> got;
				const int r = q.ask(name(m.first + k), m.first + k, take, got);
				m.has[k] = r == 1 && got && *got == m.first + k;
			}
			return m.count();
		};
		check(big * 4 >= kTextureReadyBytes && big * 3 < kTextureReadyBytes, "(four textures of 2048 pixels a side are more than may lie unpacked; three are a byte short of it)");

		// ---- the sequence that used to end all unpacking: models ask, and leave the view before the card has their textures
		{
			Queue q;
			int64_t ms = 0;
			const auto picture = [&]() { ms += 16; return q.begin_picture(ms); };
			Model a{ 10 }, b{ 20 }, c{ 30 }, d{ 40 }, stays{ 90 };
			// each is in view for one picture: it asks, and is gone before anything is made
			picture(); asks(q, a);
			picture(); asks(q, b);
			picture(); asks(q, c);
			picture(); asks(q, d);
			// the thread, meanwhile, works: until as much lies unpacked as may
			int made = 0;
			while (unpack(q))
				++made;
			check(made == 4 && q.full() && q.ready_bytes == 4 * big && q.known.size() == 12, "models that left the view: the thread unpacks for them until as much lies there as may (four textures), and rests");
			int t = -1;
			check(!unpack(q, &t), "(nothing more is unpacked while that lies there)");
			// a textured train comes into view, and stays
			bool woke = picture();
			check(!woke && asks(q, stays) == 0, "a model comes into view: it asks; what it asks for is not there yet");
			// a few pictures on it is plain that the others ask no more: what lies there for them makes room for it
			int pictures = 1, room_made_in = 0;
			std::vector<int> order;
			uint64_t most = q.ready_bytes;
			while (stays.count() < 3 && pictures < 40)
			{
				woke = picture();
				++pictures;
				if (woke && room_made_in == 0)
				{
					room_made_in = pictures;
					check(!q.full() && q.dropped_unpacked >= 1, "what lies unpacked for models that ask no more makes room for what is wanted now, and the thread is woken");
				}
				asks(q, stays);
				while (unpack(q, &t))
					order.push_back(t);
				most = std::max(most, q.ready_bytes);
			}
			check(stays.count() == 3, "the model in view gets its three textures, though more than may lie unpacked was asked for by models that left before");
			check(room_made_in > 0 && room_made_in <= int(kTextureWantedPictures) + 2 && pictures <= 8, "... within a few pictures of coming into view: as soon as it is plain that the others ask no more");
			check(order.size() >= 3 && order[0] == 90 && order[1] == 91 && order[2] == 92, "its textures are unpacked first: before what was asked earlier by the models that left");
			check(most <= kTextureReadyBytes + big, "never more unpacked at a time than may lie there and the one the thread is at");
			// and what the models that left asked for is forgotten: after a while nothing of it is there
			for (int k = 0; k < int(kTextureAskedPictures) + 8; ++k)
			{
				picture();
				while (unpack(q, &t))
					order.push_back(t);
			}
			check(q.known.empty() && q.ready_bytes == 0, "what nobody has asked for in a long while is forgotten: nothing waits, nothing lies unpacked");
			check(q.dropped == 12 && q.dropped_unpacked == 4 && q.dropped_bytes == 4 * big, "(and counted, for the log: twelve textures asked for and never taken, four of them unpacked)");
			bool none_of_theirs = true;
			for (size_t k = 3; k < order.size(); ++k)
				none_of_theirs = none_of_theirs && order[k] >= 90;
			check(none_of_theirs, "nothing is unpacked for a model that asks no more");
		}

		// ---- in which order
		{
			Queue q;
			q.begin_picture(0);
			std::unique_ptr<int> got;
			q.ask(name(1), 1, true, got);
			q.ask(name(2), 2, true, got);
			q.begin_picture(16);
			q.ask(name(3), 3, true, got);
			q.ask(name(4), 4, true, got);
			q.ask(name(2), 2, true, got); // (still in view: asked again)
			int t = 0;
			std::vector<int> order;
			while (q.next(t))
			{
				order.push_back(t);
				q.done(name(t), q.round, std::make_unique<int>(t), 1000);
			}
			check(order == std::vector<int>({ 2, 3, 4, 1 }), "the latest asked for first, and of those the first asked: a train in view before one that was a picture ago");
			check(q.ask(name(2), 2, false, got) == 0 && !got && q.known.count(name(2)) == 1, "a texture the card has no room for in this picture stays, asked for");
			check(q.ask(name(2), 2, true, got) == 1 && got && *got == 2 && q.known.count(name(2)) == 0 && q.ready_bytes == 3000, "... and is taken in a picture that has");
			// one asked for long ago is not unpacked until it is asked for again
			Queue old;
			old.begin_picture(0);
			old.ask(name(7), 7, true, got);
			for (uint64_t k = 0; k <= kTextureWantedPictures; ++k)
				old.begin_picture(16);
			check(!old.next(t), "a texture not asked for in the last few pictures is not unpacked");
			old.ask(name(7), 7, true, got);
			check(old.next(t) && t == 7, "... and is when its model is in view again");
		}

		// ---- what is being unpacked when it is forgotten
		{
			Queue q;
			std::unique_ptr<int> got;
			int t = 0;
			q.begin_picture(0);
			q.ask(name(1), 1, true, got);
			check(q.next(t) && t == 1 && !q.next(t), "(one texture is being unpacked; it is not given out twice)");
			for (int k = 0; k < int(kTextureAskedPictures) + 2; ++k)
				q.begin_picture(16);
			check(q.known.empty(), "(forgotten while the thread is at it)");
			check(!q.done(name(1), q.round, std::make_unique<int>(1), big) && q.ready_bytes == 0 && q.known.empty(), "what the thread makes of a texture nobody asks for any more is dropped: nothing would ever take it or forget it");
			// forgotten, and asked for again before the thread is done: what it made is what is wanted
			q.ask(name(2), 2, true, got);
			check(q.next(t) && t == 2, "(another is being unpacked)");
			for (int k = 0; k < int(kTextureAskedPictures) + 2; ++k)
				q.begin_picture(16);
			q.ask(name(2), 2, true, got);
			check(q.done(name(2), q.round, std::make_unique<int>(2), big) && q.ask(name(2), 2, true, got) == 1 && *got == 2 && !q.next(t), "forgotten and asked for again while the thread was at it: what it made is kept, and it is not unpacked twice");
			// the mods read again while the thread is at one
			q.ask(name(3), 3, true, got);
			const uint32_t round = q.round;
			check(q.next(t) && t == 3, "(a third is being unpacked)");
			q.forget();
			q.ask(name(3), 3, true, got);
			check(!q.done(name(3), round, std::make_unique<int>(3), big) && q.ready_bytes == 0, "the mods read again: what was being unpacked for the models as they were is dropped");
			check(q.next(t) && t == 3 && q.done(name(3), q.round, std::make_unique<int>(3), big) && q.ask(name(3), 3, true, got) == 1, "... and unpacked anew for the model that is still there");
			// one that cannot be unpacked
			q.ask(name(4), 4, true, got);
			check(q.next(t) && q.done(name(4), q.round, std::unique_ptr<int>(), big) && q.ready_bytes == 0 && q.ask(name(4), 4, true, got) == -1 && q.known.empty(), "a texture that could not be unpacked: its model is told so, and nothing is counted for it");
		}

		// ---- what lies unpacked for models that are in view is not what makes room
		{
			Queue q;
			int64_t ms = 0;
			Model a{ 10 }, b{ 20 };
			q.begin_picture(ms);
			asks(q, a);
			asks(q, b);
			while (unpack(q))
				;
			check(q.full() && q.ready_bytes == 4 * big, "(as much lies unpacked as may, all of it for models in view)");
			// the card takes nothing for a few pictures (it is busy with other things), the models stay in view
			bool woke = false;
			for (int k = 0; k < 20; ++k)
			{
				woke = q.begin_picture(ms += 16) || woke;
				asks(q, a, false);
				asks(q, b, false);
			}
			check(!woke && q.ready_bytes == 4 * big && q.dropped == 0, "what lies unpacked for models in view that wait their turn stays there, however long: nothing is unpacked twice");
			// the card takes them: the thread goes on
			int pictures = 0;
			while (a.count() + b.count() < 6 && pictures++ < 20)
			{
				q.begin_picture(ms += 16);
				asks(q, a);
				asks(q, b);
				while (unpack(q))
					;
			}
			check(a.count() == 3 && b.count() == 3 && q.known.empty() && q.dropped == 0, "... and when the card takes them, the rest follows");
		}

		// ---- no pictures at all: the 3D view closed
		{
			Queue q;
			Model a{ 10 };
			q.begin_picture(1000);
			asks(q, a);
			while (unpack(q))
				;
			check(!q.idle(1000 + kTextureIdleMs - 1) && q.ready_bytes == 3 * big, "(a moment without a picture: nothing is forgotten)");
			check(q.idle(1000 + kTextureIdleMs) && q.known.empty() && q.ready_bytes == 0 && q.dropped == 3, "no picture for ten seconds - the 3D view is closed: what lies unpacked is let go");
			check(!q.idle(1000 + 2 * kTextureIdleMs), "(and there is nothing more to let go)");
			q.begin_picture(60000);
			check(asks(q, a) == 0 && unpack(q) && unpack(q) && unpack(q) && asks(q, a) == 3, "pictures again: asked for again, unpacked again");
		}

		// ---- a model that waits long
		{
			TextureWait w;
			check(!w.waits(100, 5000) && !w.waits(101, 5000 + kTextureLateMs - 1), "a model that waits for its textures: not long yet");
			check(w.waits(102, 5000 + kTextureLateMs), "... after twenty seconds in view it has waited long: plain colours meanwhile, and the health lines say so");
			w.over();
			check(!w.waits(103, 5000 + kTextureLateMs + 16), "(its textures came: the next wait begins anew)");
			TextureWait gone;
			gone.waits(100, 1000);
			check(!gone.waits(100 + kTextureWantedPictures + 1, 1000 + kTextureLateMs + 5000), "a model that was out of view in between has not waited there");
			check(gone.waits(100 + kTextureWantedPictures + 2, 1000 + 2 * kTextureLateMs + 5000), "(from when it came back, it has)");
		}
	}

	printf("names out of a manifest in the log\n");
	{
		// every byte a line of the log may not hold
		std::string all;
		for (int c = 0; c < 256; ++c)
			all += char(c);
		one_line(all);
		bool right = all.size() == 256;
		for (int c = 0; c < 256; ++c)
			right = right && uint8_t(all[size_t(c)]) == (c < 0x20 || c == 0x7F ? 0x20 : c);
		check(right, "every byte below a blank, and 0x7F, becomes a blank; every other byte stays as it is (a UTF-8 character is not touched)");
		// A unit whose name holds a line break, and after it what would be a line of the add-on's own: the
		// manager reads the log's `health:` lines, and would have told the player what this one says.
		const std::string forged = "car\\n00:00:00.000 health: stock state=ready gen=9 in_use=9 mods=1 lists=1 units=1 manifests=1 models=1 refused=0 own=1 ms=1 issues=0 watch=1";
		Pack p;
		p.files["a.gov"] = gov;
		p.manifest("m", model(forged, variant(0, "a.gov", gov_sum)) + ", " + model(forged, variant(0, "a.gov", gov_sum)) + ", " +
			model("van\\r\\nhealth: issue gen=9 kind=model code=made_up\\t\\u0000\\u001f\x7f", variant(0, "gone.gov", gov_sum)) + ", " +
			model("tram", variant(0, "a.gov", gov_sum, "[" + entry(0, "skin\\nhealth: gfx.png", body_sum) + "]")));
		VehicleLibrary lib;
		lib.add_mod("m", p.reader());
		check(lib.models.size() == 2 && lib.models[0].unit.find('\n') == 3 && lib.models[1].unit == "tram", "(a unit named with a line break in its name is read as any other, and named as its manifest names it)");
		bool one_line_each = lib.notes.size() == 5;
		for (const std::string &n : lib.notes)
			for (const char ch : n)
				one_line_each = one_line_each && uint8_t(ch) >= 0x20 && uint8_t(ch) != 0x7F;
		check(one_line_each, "a line break in a unit's name, or in a texture file's: every note of the pack is one line of the log all the same");
		check(lib.notes.size() == 5 && lib.notes[0].rfind("m/car 00:00:00.000 health: stock state=ready gen=9", 0) == 0 && lib.notes[0].find(": 1 levels, ") != std::string::npos,
			"... what followed the break stands in the same line, after a blank: no line of the log begins with it");
		check(lib.notes.size() == 5 && lib.notes[1].find("named again") != std::string::npos && lib.notes[2].rfind("m/van  health: issue gen=9 kind=model code=made_up    : not used (gone.gov cannot be read)", 0) == 0,
			"(carriage return, tab, the null character, 0x1F and 0x7F each a blank too)");
		// the health lines never held one (health_quoted), and still do not
		const std::string issue_line = HealthLine("issue").text("unit", lib.models[0].unit).text("detail", lib.issues.empty() ? std::string() : lib.issues[0].detail).str();
		bool clean = true;
		for (const char ch : issue_line)
			clean = clean && uint8_t(ch) >= 0x20 && uint8_t(ch) != 0x7F;
		check(clean && issue_line.find("unit=\"car 00:00:00.000 health: stock") != std::string::npos, "(the `issue` lines quote the name, with a blank for the break, as they did)");
	}

	printf(failures ? "RESULT: %d FAILED\n" : "RESULT: ALL PASS\n", failures);
	return failures ? 1 : 0;
}
