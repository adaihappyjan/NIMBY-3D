// The land's cover where the map has none. In much of the world the map's data says nothing of
// what grows on the land: in northern Canada its forests were brought in sheet by sheet, so whole
// squares of map have woods and the next ones bare ground (and the 3D land showed the squares).
// Under the map's own covers the chunks (ground.h) are given a base from a global land cover
// map instead: the Copernicus Global Land Service's 100 m land cover of 2019 (CGLS-LC100,
// collection 3, its discrete classification; CC BY 4.0), a GeoTIFF in latitude and longitude,
// read here a block at a time; and, for chunks too coarse for that, an overview of it made once
// by tools/make_landcover.cpp (each pixel the class most of the 100 m pixels under it have).
// Each class is drawn in the colour of the map cover it is (landmat.h: forest, woods, scrub,
// meadow, fields, ...), so the chunks' table of the land shows it like the map's own. Pure C++
// (but for the file access, which goes through a callback).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "tiles.h"

namespace n3d
{
// ---------------------------------------------------------------- reading a (Big)TIFF
// One image of a TIFF file: its size, how it is cut into blocks (tiles, or strips of whole
// rows), how each block is compressed, where the blocks are, and where on the earth it lies.
struct TiffImage
{
	uint64_t w = 0, h = 0;
	uint32_t tile_w = 0, tile_h = 0;   // tiles; 0: strips of rows_per_strip whole rows
	uint32_t rows_per_strip = 0;
	uint16_t bits = 8, samples = 1, compression = 1, predictor = 1, planar = 1;
	std::vector<uint64_t> offsets, counts;
	double lon0 = 0, lat0 = 0, dlon = 0, dlat = 0; // the top-left corner, degrees a pixel (GeoTIFF tags)
	bool geo = false;
	uint32_t block_w() const { return tile_w ? tile_w : uint32_t(w); }
	uint32_t block_h() const { return tile_w ? tile_h : rows_per_strip; }
	uint64_t blocks_across() const { return tile_w ? (w + tile_w - 1) / tile_w : 1; }
};

// read(offset, bytes, out): `bytes` bytes of the file from `offset`; false past its end.
using FileRead = std::function<bool(uint64_t, size_t, uint8_t *)>;

// The most a block (a tile, or a strip of whole rows) may hold, one byte a pixel: what is read is
// held a block at a time, and a block's size comes from the file.
constexpr uint64_t kTiffMostBlock = uint64_t(64) << 20;
// ... and the most blocks an image may have (the 100 m map has 782,736 of 256 x 256)
constexpr uint64_t kTiffMostBlocks = uint64_t(1) << 24;

inline bool tiff_images(const FileRead &read, std::vector<TiffImage> &images, std::string &why)
{
	images.clear();
	uint8_t hd[16];
	if (!read(0, 16, hd))
		return why = "too short", false;
	if (hd[0] != 'I' || hd[1] != 'I')
		return why = "not a little-endian TIFF", false;
	const uint16_t magic = uint16_t(hd[2] | (hd[3] << 8));
	const bool big = magic == 43;
	if (magic != 42 && !big)
		return why = "not a TIFF", false;
	const auto u16 = [](const uint8_t *p) { return uint16_t(p[0] | (p[1] << 8)); };
	const auto u32 = [](const uint8_t *p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); };
	const auto u64 = [&](const uint8_t *p) { return uint64_t(u32(p)) | (uint64_t(u32(p + 4)) << 32); };
	uint64_t ifd = big ? u64(hd + 8) : u32(hd + 4);
	for (int guard = 0; ifd != 0 && guard < 64; ++guard)
	{
		uint8_t cnt[8];
		if (!read(ifd, big ? 8 : 2, cnt))
			return why = "an image's directory is past the end", false;
		const uint64_t n = big ? u64(cnt) : u16(cnt);
		const size_t esz = big ? 20 : 12;
		if (n == 0 || n > 4096)
			return why = "a directory of no or too many entries", false;
		std::vector<uint8_t> ent(size_t(n) * esz + (big ? 8 : 4));
		if (!read(ifd + (big ? 8 : 2), ent.size(), ent.data()))
			return why = "an image's directory is cut off", false;
		TiffImage im;
		double scale[3] = { 0, 0, 0 }, tie[6] = { 0, 0, 0, 0, 0, 0 };
		bool has_scale = false, has_tie = false;
		for (uint64_t k = 0; k < n; ++k)
		{
			const uint8_t *e = ent.data() + size_t(k) * esz;
			const uint16_t tag = u16(e), type = u16(e + 2);
			const uint64_t count = big ? u64(e + 4) : u32(e + 4);
			const uint8_t *val = e + (big ? 12 : 8);
			const size_t tsz = type == 3 ? 2 : (type == 4 || type == 9 || type == 11) ? 4 : (type == 16 || type == 17 || type == 12 || type == 5 || type == 10) ? 8 : 1;
			// only the tags read here are read (another, an embedded profile say, may be large), and
			// a tag of no values says nothing
			const bool blocks = tag == 273 || tag == 324 || tag == 279 || tag == 325;
			const bool used = blocks || tag == 256 || tag == 257 || tag == 258 || tag == 259 || tag == 277 || tag == 278 || tag == 284 || tag == 317 ||
				tag == 322 || tag == 323 || tag == 33550 || tag == 33922;
			if (!used || count == 0)
				continue;
			// the count on its own before it is multiplied (a BigTIFF's is 64 bits: count * size
			// wrapped round to a few bytes, and the values were then read past them)
			if (count > (uint64_t(1) << 30) / tsz || (blocks && count > kTiffMostBlocks))
				return why = "a tag too large", false;
			const uint64_t bytes = count * tsz;
			std::vector<uint8_t> data;
			if (bytes <= (big ? 8u : 4u))
				data.assign(val, val + bytes);
			else
			{
				if (bytes > (uint64_t(1) << 30))
					return why = "a tag too large", false;
				data.resize(size_t(bytes));
				if (!read(big ? u64(val) : u32(val), data.size(), data.data()))
					return why = "a tag's values are past the end", false;
			}
			const auto num = [&](uint64_t i) -> uint64_t {
				const uint8_t *p = data.data() + size_t(i) * tsz;
				return type == 3 ? u16(p) : (type == 4 ? u32(p) : (type == 16 ? u64(p) : (type == 1 ? p[0] : 0)));
			};
			const auto dbl = [&](uint64_t i) { double d; memcpy(&d, data.data() + size_t(i) * 8, 8); return d; };
			switch (tag)
			{
			case 256: im.w = num(0); break;
			case 257: im.h = num(0); break;
			case 258: im.bits = uint16_t(num(0)); break;
			case 259: im.compression = uint16_t(num(0)); break;
			case 277: im.samples = uint16_t(num(0)); break;
			case 278: im.rows_per_strip = uint32_t(num(0)); break;
			case 284: im.planar = uint16_t(num(0)); break;
			case 317: im.predictor = uint16_t(num(0)); break;
			case 322: im.tile_w = uint32_t(num(0)); break;
			case 323: im.tile_h = uint32_t(num(0)); break;
			case 273: case 324:
				im.offsets.resize(size_t(count));
				for (uint64_t i = 0; i < count; ++i) im.offsets[size_t(i)] = num(i);
				break;
			case 279: case 325:
				im.counts.resize(size_t(count));
				for (uint64_t i = 0; i < count; ++i) im.counts[size_t(i)] = num(i);
				break;
			case 33550: if (type == 12 && count >= 3) { for (int i = 0; i < 3; ++i) scale[i] = dbl(uint64_t(i)); has_scale = true; } break;
			case 33922: if (type == 12 && count >= 6) { for (int i = 0; i < 6; ++i) tie[i] = dbl(uint64_t(i)); has_tie = true; } break;
			default: break;
			}
		}
		// its size and its blocks' before anything divides by them or makes a block of them
		if (im.w == 0 || im.h == 0 || im.w >= (uint64_t(1) << 32) || im.h >= (uint64_t(1) << 32))
			return why = "an image of no size, or too large", false;
		if (im.rows_per_strip == 0 || im.rows_per_strip > im.h)
			im.rows_per_strip = uint32_t(im.h);
		if (im.tile_w != 0 || im.tile_h != 0)
		{
			if (im.tile_w == 0 || im.tile_h == 0 || im.tile_w > 8192 || im.tile_h > 8192)
				return why = "tiles of no size, or too large", false;
		}
		else if (im.w * im.rows_per_strip > kTiffMostBlock)
			return why = "strips too large", false;
		if (has_scale && has_tie)
		{
			// the tie point (pixel tie[0], tie[1]) is at (tie[3], tie[4]); the pixels go east and south
			im.dlon = scale[0]; im.dlat = scale[1];
			im.lon0 = tie[3] - tie[0] * scale[0];
			im.lat0 = tie[4] + tie[1] * scale[1];
			im.geo = true;
		}
		images.push_back(std::move(im));
		const uint8_t *nx = ent.data() + size_t(n) * esz;
		ifd = big ? u64(nx) : u32(nx);
	}
	if (images.empty())
		return why = "no image", false;
	return true;
}

// TIFF's LZW (most significant bit first, codes widen one code early)
inline bool lzw_decode(const uint8_t *in, size_t n, std::vector<uint8_t> &out, size_t expect)
{
	out.clear();
	out.reserve(expect);
	// a string of the table is kept as where it lies in the output (start, length): each new
	// one is the string emitted just before plus the first byte of the one after it, and the
	// output holds exactly that, side by side
	std::vector<uint32_t> start(4096);
	std::vector<uint16_t> length(4096, 1);
	int width = 9, next = 258, prev = -1;
	uint64_t bitbuf = 0;
	int bits = 0;
	size_t pos = 0;
	const auto emit = [&](int code) {
		const size_t at = out.size();
		if (code < 256)
			out.push_back(uint8_t(code));
		else
			for (uint32_t k = 0; k < length[size_t(code)]; ++k)
				out.push_back(out[start[size_t(code)] + k]);
		return at;
	};
	while (out.size() < expect)
	{
		while (bits < width && pos < n)
		{
			bitbuf = (bitbuf << 8) | in[pos++];
			bits += 8;
		}
		if (bits < width)
			break;
		const int code = int((bitbuf >> (bits - width)) & ((1u << width) - 1));
		bits -= width;
		if (code == 256)
		{
			width = 9; next = 258; prev = -1;
			continue;
		}
		if (code == 257)
			break;
		if (prev < 0)
		{
			if (code > 255)
				return false;
			emit(code);
			prev = code;
			continue;
		}
		size_t at;
		if (code < next)
			at = emit(code);
		else if (code == next)
		{
			// the previous string and its own first byte
			at = emit(prev);
			out.push_back(out[at]);
		}
		else
			return false;
		if (next < 4096)
		{
			// the new string: the previous one (which ends where this one begins) and one more byte
			const uint32_t plen = length[size_t(prev)];
			start[size_t(next)] = uint32_t(at - plen);
			length[size_t(next)] = uint16_t(plen + 1);
			++next;
		}
		if (next >= (1 << width) - 1 && width < 12)
			++width;
		prev = code;
	}
	return out.size() >= expect;
}

// A block of an image, as bytes (one byte a pixel: the images read here are 8-bit, one sample).
inline bool tiff_block(const TiffImage &im, size_t index, const FileRead &read, std::vector<uint8_t> &out)
{
	if (index >= im.offsets.size() || index >= im.counts.size() || im.bits != 8 || im.samples != 1)
		return false;
	// (tiff_images turns down blocks of no size or too large; an image made otherwise is checked here)
	const uint64_t bw64 = im.block_w(), bh64 = im.block_h();
	if (bw64 == 0 || bh64 == 0 || bw64 * bh64 > kTiffMostBlock)
		return false;
	const size_t bw = size_t(bw64), bh = size_t(bh64), expect = bw * bh;
	const uint64_t cnt = im.counts[index];
	if (cnt == 0)
	{
		out.assign(expect, 0);
		return true;
	}
	if (cnt > (uint64_t(64) << 20))
		return false;
	std::vector<uint8_t> raw(static_cast<size_t>(cnt));
	if (!read(im.offsets[index], raw.size(), raw.data()))
		return false;
	bool ok = false;
	if (im.compression == 1)
	{
		out.swap(raw);
		ok = true;
	}
	else if (im.compression == 8 || im.compression == 32946)
		ok = inflate_any(raw.data(), raw.size(), out, expect + 65536);
	else if (im.compression == 5)
		ok = lzw_decode(raw.data(), raw.size(), out, expect);
	else if (im.compression == 32773)
	{
		// PackBits
		out.clear();
		for (size_t p = 0; p < raw.size() && out.size() < expect;)
		{
			const int8_t h = int8_t(raw[p++]);
			if (h >= 0)
			{
				const size_t k = std::min(size_t(h) + 1, raw.size() - p);
				out.insert(out.end(), raw.begin() + long(p), raw.begin() + long(p + k));
				p += k;
			}
			else if (h != -128 && p < raw.size())
				out.insert(out.end(), size_t(1 - h), raw[p++]);
		}
		ok = true;
	}
	if (!ok)
		return false;
	// the last strip may be shorter
	if (out.size() < expect)
		out.resize(expect, 0);
	if (im.predictor == 2)
		for (size_t y = 0; y < bh; ++y)
			for (size_t x = 1; x < bw; ++x)
				out[y * bw + x] = uint8_t(out[y * bw + x] + out[y * bw + x - 1]);
	return true;
}

// ---------------------------------------------------------------- the overview file
// "N3LC", u32 version 1, u32 levels; per level: u32 w, h, f64 lon0, lat0, degrees a pixel,
// u32 tiles across, down (tiles of 256 x 256), u64 offset of each tile and one past the last;
// a tile: per row of 256 pixels, (u8 run - 1, u8 class) pairs.
struct LcLevel
{
	uint32_t w = 0, h = 0, tx = 0, ty = 0;
	double lon0 = 0, lat0 = 0, deg = 0;
	std::vector<uint64_t> offsets;
};
constexpr uint32_t kLcTile = 256;

inline bool lc_overview_header(const FileRead &read, std::vector<LcLevel> &levels)
{
	levels.clear();
	uint8_t hd[12];
	if (!read(0, 12, hd) || memcmp(hd, "N3LC", 4) != 0)
		return false;
	uint32_t ver, n;
	memcpy(&ver, hd + 4, 4);
	memcpy(&n, hd + 8, 4);
	if (ver != 1 || n == 0 || n > 16)
		return false;
	uint64_t at = 12;
	for (uint32_t l = 0; l < n; ++l)
	{
		uint8_t b[40];
		if (!read(at, 40, b))
			return false;
		LcLevel L;
		memcpy(&L.w, b, 4); memcpy(&L.h, b + 4, 4);
		memcpy(&L.lon0, b + 8, 8); memcpy(&L.lat0, b + 16, 8); memcpy(&L.deg, b + 24, 8);
		memcpy(&L.tx, b + 32, 4); memcpy(&L.ty, b + 36, 4);
		at += 40;
		const size_t m = size_t(L.tx) * L.ty + 1;
		if (L.tx == 0 || L.ty == 0 || m > (size_t(1) << 22))
			return false;
		L.offsets.resize(m);
		if (!read(at, m * 8, reinterpret_cast<uint8_t *>(L.offsets.data())))
			return false;
		at += m * 8;
		levels.push_back(std::move(L));
	}
	return true;
}

inline bool lc_overview_tile(const LcLevel &L, size_t index, const FileRead &read, std::vector<uint8_t> &out)
{
	if (index + 1 >= L.offsets.size() || L.offsets[index + 1] < L.offsets[index] || L.offsets[index + 1] - L.offsets[index] > (uint64_t(1) << 20))
		return false;
	std::vector<uint8_t> raw(size_t(L.offsets[index + 1] - L.offsets[index]));
	if (!raw.empty() && !read(L.offsets[index], raw.size(), raw.data()))
		return false;
	out.assign(size_t(kLcTile) * kLcTile, 0);
	size_t o = 0;
	for (size_t p = 0; p + 1 < raw.size() && o < out.size(); p += 2)
	{
		const size_t k = std::min(size_t(raw[p]) + 1, out.size() - o);
		memset(out.data() + o, raw[p + 1], k);
		o += k;
	}
	return true;
}

// ---------------------------------------------------------------- the land's cover, looked up
class LandCover
{
public:
	// `full`: the 100 m GeoTIFF; `overview`: the file make_landcover wrote (either may be missing)
	bool open(FileRead full, FileRead overview, std::string &why)
	{
		full_ = std::move(full);
		over_ = std::move(overview);
		std::vector<TiffImage> ims;
		if (full_ && tiff_images(full_, ims, why) && ims[0].geo && ims[0].bits == 8 && ims[0].samples == 1)
			full_im_ = ims[0];
		else
			full_ = nullptr;
		if (over_ && !lc_overview_header(over_, levels_))
			over_ = nullptr;
		if (!full_ && !over_)
		{
			if (why.empty())
				why = "neither file could be read";
			return false;
		}
		return true;
	}
	bool ready() const { return full_ != nullptr || over_ != nullptr; }
	const TiffImage &full_image() const { return full_im_; }
	const std::vector<LcLevel> &levels() const { return levels_; }

	// A sampler for one part of the earth at one size of pixel (degrees): the finest level no
	// finer than that (the 100 m map itself when that is what fits).
	class Sampler
	{
	public:
		Sampler(LandCover &lc, double deg) : lc_(lc)
		{
			// the coarsest level whose pixels are not much larger than `deg` (larger, its squares
			// would show); finer than every level: the 100 m map, or failing that the finest level
			level_ = -2;
			for (int l = int(lc.levels_.size()) - 1; l >= 0; --l)
				if (lc.levels_[size_t(l)].deg <= deg * 1.5)
				{
					level_ = l;
					break;
				}
			if (level_ == -2)
				level_ = lc.full_ ? -1 : (lc.levels_.empty() ? -1 : 0);
			deg_ = level_ >= 0 ? lc.levels_[size_t(level_)].deg : lc.full_im_.dlon;
		}
		double pixel_deg() const { return deg_; }
		// the grid of its pixels: the outer corner of the first (west, north), and a pixel's size
		// (degrees; rows run south)
		void grid(double &lon0, double &lat0, double &dlon, double &dlat) const
		{
			uint64_t w, h;
			uint32_t bw, bh;
			layout(lon0, lat0, dlon, dlat, w, h, bw, bh);
		}
		// the class at a point (0: not known)
		uint8_t at(double lon, double lat)
		{
			double lon0, lat0, dlon, dlat;
			uint64_t w, h;
			uint32_t bw, bh;
			layout(lon0, lat0, dlon, dlat, w, h, bw, bh);
			const double fx = (lon - lon0) / dlon, fy = (lat0 - lat) / dlat;
			if (!(fx >= 0 && fy >= 0 && fx < double(w) && fy < double(h)))
				return 0;
			const uint64_t px = uint64_t(fx), py = uint64_t(fy);
			const uint64_t bx = px / bw, by = py / bh;
			const uint64_t key = (uint64_t(level_ + 1) << 56) | (by << 28) | bx;
			if (key != last_key_ || last_ == nullptr)
			{
				last_ = lc_.block(level_, bx, by, key);
				last_key_ = key;
			}
			if (last_ == nullptr || last_->empty())
				return 0;
			return (*last_)[size_t(py - by * bh) * bw + size_t(px - bx * bw)];
		}

	private:
		void layout(double &lon0, double &lat0, double &dlon, double &dlat, uint64_t &w, uint64_t &h, uint32_t &bw, uint32_t &bh) const
		{
			if (level_ < 0)
			{
				const TiffImage &im = lc_.full_im_;
				lon0 = im.lon0; lat0 = im.lat0; dlon = im.dlon; dlat = im.dlat; w = im.w; h = im.h; bw = im.block_w(); bh = im.block_h();
			}
			else
			{
				const LcLevel &L = lc_.levels_[size_t(level_)];
				lon0 = L.lon0; lat0 = L.lat0; dlon = dlat = L.deg; w = L.w; h = L.h; bw = bh = kLcTile;
			}
		}
		LandCover &lc_;
		int level_ = -1;
		double deg_ = 0;
		uint64_t last_key_ = ~uint64_t(0);
		std::shared_ptr<const std::vector<uint8_t>> last_;
	};

	size_t blocks_read() const { return reads_; }
	size_t blocks_failed() const { return fails_; }

private:
	FileRead full_, over_;
	TiffImage full_im_;
	std::vector<LcLevel> levels_;
	std::mutex mu_;
	std::unordered_map<uint64_t, std::pair<std::shared_ptr<const std::vector<uint8_t>>, std::list<uint64_t>::iterator>> cache_;
	std::list<uint64_t> lru_;
	size_t cached_bytes_ = 0, reads_ = 0, fails_ = 0;
	static constexpr size_t kCacheBytes = size_t(96) << 20;

	std::shared_ptr<const std::vector<uint8_t>> block(int level, uint64_t bx, uint64_t by, uint64_t key)
	{
		{
			std::lock_guard<std::mutex> g(mu_);
			auto it = cache_.find(key);
			if (it != cache_.end())
			{
				lru_.splice(lru_.begin(), lru_, it->second.second);
				return it->second.first;
			}
		}
		auto data = std::make_shared<std::vector<uint8_t>>();
		bool ok = false;
		// (this runs on the ground's reading threads: a block that cannot be read, out of memory for
		// it say, is a block failed, not an exception leaving the thread)
		try
		{
			if (level < 0)
				ok = tiff_block(full_im_, size_t(by * full_im_.blocks_across() + bx), full_, *data);
			else
			{
				const LcLevel &L = levels_[size_t(level)];
				ok = bx < L.tx && by < L.ty && lc_overview_tile(L, size_t(by * L.tx + bx), over_, *data);
			}
		}
		catch (...)
		{
			ok = false;
		}
		std::lock_guard<std::mutex> g(mu_);
		++reads_;
		if (!ok)
		{
			++fails_;
			std::vector<uint8_t>().swap(*data); // (what a failed read held is let go, not kept in the cache)
		}
		auto it = cache_.find(key);
		if (it != cache_.end())
			return it->second.first; // another thread was quicker
		lru_.push_front(key);
		cache_[key] = { data, lru_.begin() };
		cached_bytes_ += data->size();
		while (cached_bytes_ > kCacheBytes && lru_.size() > 1)
		{
			const uint64_t old = lru_.back();
			lru_.pop_back();
			auto o = cache_.find(old);
			if (o != cache_.end())
			{
				cached_bytes_ -= o->second.first->size();
				cache_.erase(o);
			}
		}
		return data;
	}
};
} // namespace n3d
