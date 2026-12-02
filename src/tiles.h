// Reading the map data the game ships in resources/maps: PMTiles archives of 16-bit PNG
// elevation tiles (dem400) and gzip-compressed vector tiles in the OpenMapTiles
// schema (osm400). Everything here is read-only and self-contained: a DEFLATE decoder, a PNG
// reader for 16-bit greyscale, a PMTiles v3 reader and a vector-tile decoder.
// Note that the archive marks its vector tiles as MapLibre Tiles (PMTiles tile type 6), a
// column-oriented format, not Mapbox vector tiles.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

namespace n3d
{
// ---------------------------------------------------------------- DEFLATE (RFC 1951)
namespace detail
{
struct Bits
{
	const uint8_t *p = nullptr;
	size_t n = 0, pos = 0;
	uint64_t buf = 0;
	int cnt = 0;
	bool bad = false;
	void fill()
	{
		while (cnt <= 56 && pos < n)
		{
			buf |= uint64_t(p[pos++]) << cnt;
			cnt += 8;
		}
	}
	uint32_t peek(int k)
	{
		if (cnt < k)
			fill();
		return uint32_t(buf & ((uint64_t(1) << k) - 1));
	}
	void drop(int k)
	{
		if (cnt < k)
		{
			bad = true;
			cnt = 0;
			buf = 0;
			return;
		}
		buf >>= k;
		cnt -= k;
	}
	uint32_t get(int k)
	{
		const uint32_t v = peek(k);
		drop(k);
		return v;
	}
};

// Canonical Huffman code as a flat table indexed by the next `bits` bits of input.
struct Huff
{
	std::vector<uint16_t> t; // (symbol << 4) | code length; 0 = no such code
	int bits = 0;
	bool build(const uint8_t *len, int n)
	{
		int count[16] = {}, next[16] = {};
		bits = 0;
		for (int i = 0; i < n; ++i)
		{
			if (len[i] > 15)
				return false;
			++count[len[i]];
			if (len[i] > bits)
				bits = len[i];
		}
		if (bits == 0)
		{
			bits = 1;
			t.assign(2, 0);
			return true; // no codes at all: legal for the distance tree of a literal-only block
		}
		count[0] = 0;
		int code = 0, left = 1;
		for (int b = 1; b <= 15; ++b)
		{
			left = (left << 1) - count[b];
			if (left < 0)
				return false; // over-subscribed
			code = (code + count[b - 1]) << 1;
			next[b] = code;
		}
		t.assign(size_t(1) << bits, 0);
		for (int i = 0; i < n; ++i)
		{
			const int l = len[i];
			if (l == 0)
				continue;
			const int c = next[l]++;
			int rev = 0;
			for (int b = 0; b < l; ++b)
				rev |= ((c >> b) & 1) << (l - 1 - b);
			for (size_t j = size_t(rev); j < t.size(); j += size_t(1) << l)
				t[j] = uint16_t((i << 4) | l);
		}
		return true;
	}
	int decode(Bits &b) const
	{
		const uint16_t e = t[b.peek(bits)];
		if ((e & 15) == 0)
		{
			b.bad = true;
			return -1;
		}
		b.drop(e & 15);
		return e >> 4;
	}
};
} // namespace detail

// Raw DEFLATE stream -> bytes. `limit` bounds the output so corrupt input cannot exhaust memory.
inline bool inflate_raw(const uint8_t *in, size_t n, std::vector<uint8_t> &out, size_t limit = size_t(512) << 20)
{
	static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const uint8_t lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	static const uint8_t dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
	static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };

	detail::Bits b;
	b.p = in;
	b.n = n;
	detail::Huff lit, dist, cl;
	size_t len = out.size();
	const size_t cap = limit > len ? limit : len, first = len + n * 3 < cap ? len + n * 3 : cap;
	if (out.capacity() < first)
		out.reserve(first);
	out.resize(out.capacity());
	const auto room = [&](size_t extra) {
		// (the limit first: the buffer may already be larger than it)
		if (len + extra > limit)
			return false;
		if (len + extra <= out.size())
			return true;
		size_t want = out.size() * 2;
		if (want < len + extra)
			want = len + extra;
		if (want > limit)
			want = limit;
		out.resize(want);
		return true;
	};
	bool ok = true, last = false;
	while (ok && !last)
	{
		last = b.get(1) != 0;
		const uint32_t type = b.get(2);
		if (b.bad)
		{
			ok = false;
			break;
		}
		if (type == 0)
		{
			b.drop(b.cnt & 7);
			const uint32_t l = b.get(16), nl = b.get(16);
			if (b.bad || (l ^ 0xFFFFu) != nl)
			{
				ok = false;
				break;
			}
			b.pos -= size_t(b.cnt / 8); // hand back whole bytes that were read ahead
			b.cnt = 0;
			b.buf = 0;
			if (b.pos + l > n || !room(l))
			{
				ok = false;
				break;
			}
			memcpy(out.data() + len, in + b.pos, l);
			len += l;
			b.pos += l;
			continue;
		}
		if (type == 1)
		{
			uint8_t l[288], d[30];
			for (int i = 0; i < 288; ++i)
				l[i] = uint8_t(i < 144 ? 8 : (i < 256 ? 9 : (i < 280 ? 7 : 8)));
			for (int i = 0; i < 30; ++i)
				d[i] = 5;
			ok = lit.build(l, 288) && dist.build(d, 30);
		}
		else if (type == 2)
		{
			const int hlit = int(b.get(5)) + 257, hdist = int(b.get(5)) + 1, hclen = int(b.get(4)) + 4;
			uint8_t cll[19] = {}, l[320] = {};
			for (int i = 0; i < hclen; ++i)
				cll[order[i]] = uint8_t(b.get(3));
			if (b.bad || hlit > 286 || hdist > 30 || !cl.build(cll, 19))
			{
				ok = false;
				break;
			}
			int i = 0;
			while (i < hlit + hdist && !b.bad)
			{
				const int s = cl.decode(b);
				if (s < 0)
					break;
				if (s < 16)
					l[i++] = uint8_t(s);
				else
				{
					int rep = 0;
					uint8_t v = 0;
					if (s == 16)
					{
						if (i == 0)
						{
							b.bad = true;
							break;
						}
						v = l[i - 1];
						rep = 3 + int(b.get(2));
					}
					else if (s == 17)
						rep = 3 + int(b.get(3));
					else
						rep = 11 + int(b.get(7));
					if (i + rep > hlit + hdist)
					{
						b.bad = true;
						break;
					}
					while (rep-- > 0)
						l[i++] = v;
				}
			}
			ok = !b.bad && i == hlit + hdist && lit.build(l, hlit) && dist.build(l + hlit, hdist);
		}
		else
			ok = false;
		while (ok)
		{
			const int s = lit.decode(b);
			if (s < 0 || b.bad)
			{
				ok = false;
				break;
			}
			if (s < 256)
			{
				if (!room(1))
				{
					ok = false;
					break;
				}
				out[len++] = uint8_t(s);
				continue;
			}
			if (s == 256)
				break;
			if (s > 285)
			{
				ok = false;
				break;
			}
			const size_t l = lbase[s - 257] + b.get(lext[s - 257]);
			const int ds = dist.decode(b);
			if (ds < 0 || ds > 29)
			{
				ok = false;
				break;
			}
			const size_t d = dbase[ds] + b.get(dext[ds]);
			if (b.bad || d > len || !room(l))
			{
				ok = false;
				break;
			}
			uint8_t *o = out.data() + len;
			const uint8_t *src = o - d;
			for (size_t k = 0; k < l; ++k)
				o[k] = src[k]; // may overlap: byte by byte on purpose
			len += l;
		}
	}
	out.resize(ok ? len : 0);
	return ok;
}

// zlib (RFC 1950), gzip (RFC 1952) or raw DEFLATE, told apart by their headers. `limit`: as
// inflate_raw's (a caller that knows how much there should be passes that).
inline bool inflate_any(const uint8_t *in, size_t n, std::vector<uint8_t> &out, size_t limit = size_t(512) << 20)
{
	out.clear();
	if (n >= 18 && in[0] == 0x1f && in[1] == 0x8b && in[2] == 8)
	{
		const uint8_t flags = in[3];
		size_t p = 10;
		if (flags & 4)
		{
			if (p + 2 > n)
				return false;
			p += 2 + (size_t(in[p]) | (size_t(in[p + 1]) << 8));
		}
		if (flags & 8)
		{
			while (p < n && in[p] != 0)
				++p;
			++p;
		}
		if (flags & 16)
		{
			while (p < n && in[p] != 0)
				++p;
			++p;
		}
		if (flags & 2)
			p += 2;
		if (p >= n)
			return false;
		return inflate_raw(in + p, n - p, out, limit);
	}
	if (n >= 2 && (in[0] & 0x0f) == 8 && ((unsigned(in[0]) << 8) | in[1]) % 31 == 0 && (in[1] & 0x20) == 0)
		return inflate_raw(in + 2, n - 2, out, limit);
	return inflate_raw(in, n, out, limit);
}

// ---------------------------------------------------------------- PNG, 16-bit greyscale
// The only kind the elevation archive contains. Returns false for anything else.
inline bool decode_png_gray16(const uint8_t *d, size_t n, std::vector<uint16_t> &out, int &w, int &h)
{
	static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
	if (n < 8 + 25 || memcmp(d, sig, 8) != 0)
		return false;
	const auto be32 = [](const uint8_t *p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; };
	std::vector<uint8_t> idat, raw;
	w = h = 0;
	size_t p = 8;
	bool header = false;
	while (p + 12 <= n)
	{
		const uint32_t len = be32(d + p);
		const uint8_t *type = d + p + 4;
		if (p + 12 + size_t(len) > n)
			return false;
		const uint8_t *body = d + p + 8;
		if (memcmp(type, "IHDR", 4) == 0)
		{
			if (len < 13 || body[8] != 16 || body[9] != 0 || body[12] != 0)
				return false; // not 16-bit grey, or interlaced
			w = int(be32(body));
			h = int(be32(body + 4));
			if (w <= 0 || h <= 0 || w > 8192 || h > 8192)
				return false;
			header = true;
		}
		else if (memcmp(type, "IDAT", 4) == 0)
			idat.insert(idat.end(), body, body + len);
		else if (memcmp(type, "IEND", 4) == 0)
			break;
		p += 12 + size_t(len);
	}
	if (!header || idat.empty())
		return false;
	const size_t stride = size_t(w) * 2;
	raw.reserve((stride + 1) * size_t(h) + 64);
	if (!inflate_any(idat.data(), idat.size(), raw) || raw.size() < (stride + 1) * size_t(h))
		return false;
	out.resize(size_t(w) * h);
	std::vector<uint8_t> prev(stride, 0), cur(stride);
	for (int y = 0; y < h; ++y)
	{
		const uint8_t *row = raw.data() + size_t(y) * (stride + 1);
		const uint8_t filter = row[0];
		++row;
		for (size_t i = 0; i < stride; ++i)
		{
			const int a = i >= 2 ? cur[i - 2] : 0, b = prev[i], c = i >= 2 ? prev[i - 2] : 0;
			int pred = 0;
			switch (filter)
			{
			case 0: pred = 0; break;
			case 1: pred = a; break;
			case 2: pred = b; break;
			case 3: pred = (a + b) >> 1; break;
			case 4:
			{
				const int q = a + b - c, pa = std::abs(q - a), pb = std::abs(q - b), pc = std::abs(q - c);
				pred = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
				break;
			}
			default: return false;
			}
			cur[i] = uint8_t(row[i] + pred);
		}
		for (int x = 0; x < w; ++x)
			out[size_t(y) * w + x] = uint16_t((uint16_t(cur[size_t(x) * 2]) << 8) | cur[size_t(x) * 2 + 1]);
		prev.swap(cur);
	}
	return true;
}

// ---------------------------------------------------------------- PMTiles v3
// Position of a tile along the Hilbert curve that orders a PMTiles archive.
inline uint64_t pm_tile_id(int z, uint32_t x, uint32_t y)
{
	uint64_t acc = 0;
	for (int i = 0; i < z; ++i)
		acc += uint64_t(1) << (2 * i);
	uint64_t d = 0;
	for (uint32_t s = (uint32_t(1) << z) >> 1; s > 0; s >>= 1)
	{
		const uint32_t rx = (x & s) ? 1 : 0, ry = (y & s) ? 1 : 0;
		d += uint64_t(s) * s * ((3 * rx) ^ ry);
		if (ry == 0)
		{
			if (rx == 1)
			{
				x = s - 1 - x;
				y = s - 1 - y;
			}
			const uint32_t t = x;
			x = y;
			y = t;
		}
	}
	return acc + d;
}

struct PmEntry
{
	uint64_t id = 0, off = 0;
	uint32_t run = 0, len = 0;
};

inline bool pm_parse_dir(const uint8_t *d, size_t n, std::vector<PmEntry> &out)
{
	size_t p = 0;
	bool bad = false;
	const auto varint = [&]() -> uint64_t {
		uint64_t r = 0;
		for (int s = 0; s < 64; s += 7)
		{
			if (p >= n)
			{
				bad = true;
				return 0;
			}
			const uint8_t c = d[p++];
			r |= uint64_t(c & 0x7f) << s;
			if (!(c & 0x80))
				return r;
		}
		bad = true;
		return 0;
	};
	// each entry takes at least four bytes (a varint of its id, run, length and offset): no more of
	// them than the bytes left hold (a count of millions was taken on its word, and that many entries
	// made before the bytes ran out)
	const uint64_t count = varint();
	if (bad || count > 50000000 || count > (n - p) / 4)
		return false;
	out.assign(size_t(count), PmEntry());
	uint64_t last = 0;
	for (PmEntry &e : out)
	{
		last += varint();
		e.id = last;
	}
	for (PmEntry &e : out)
		e.run = uint32_t(varint());
	for (PmEntry &e : out)
		e.len = uint32_t(varint());
	for (size_t i = 0; i < out.size(); ++i)
	{
		const uint64_t v = varint();
		out[i].off = (v == 0 && i > 0) ? out[i - 1].off + out[i - 1].len : v - 1;
	}
	return !bad;
}

class PmReader
{
public:
	int min_zoom = 0, max_zoom = 0, tile_type = 0, tile_comp = 0;

	~PmReader() { close(); }
	void close()
	{
		if (h_ != INVALID_HANDLE_VALUE)
			CloseHandle(h_);
		h_ = INVALID_HANDLE_VALUE;
	}
	bool is_open() const { return h_ != INVALID_HANDLE_VALUE; }

	bool open(const wchar_t *path)
	{
		close();
		h_ = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h_ == INVALID_HANDLE_VALUE)
			return false;
		uint8_t hd[127];
		if (!read_at(0, hd, sizeof(hd)) || memcmp(hd, "PMTiles", 7) != 0 || hd[7] != 3)
		{
			close();
			return false;
		}
		uint64_t f[8];
		memcpy(f, hd + 8, sizeof(f));
		const uint64_t root_off = f[0], root_len = f[1];
		leaf_off_ = f[4];
		data_off_ = f[6];
		internal_comp_ = hd[97];
		tile_comp = hd[98];
		tile_type = hd[99];
		min_zoom = hd[100];
		max_zoom = hd[101];
		std::vector<uint8_t> raw;
		if (root_len == 0 || root_len > (64u << 20) || !read_dir(root_off, uint32_t(root_len), root_))
		{
			close();
			return false;
		}
		return true;
	}

	// 1: `data` holds the tile (already decompressed if the archive compresses tiles);
	// 0: the archive has no such tile; -1: read or format error (running out of memory for it too:
	// this runs on the map's reading threads, and no exception may leave them).
	int tile(int z, uint32_t x, uint32_t y, std::vector<uint8_t> &data)
	{
		try
		{
			return tile_read(z, x, y, data);
		}
		catch (...)
		{
			data.clear();
			return -1;
		}
	}

private:
	int tile_read(int z, uint32_t x, uint32_t y, std::vector<uint8_t> &data)
	{
		data.clear();
		if (!is_open() || z < 0 || z > 30)
			return -1;
		const uint64_t id = pm_tile_id(z, x, y);
		const std::vector<PmEntry> *dir = &root_;
		std::shared_ptr<std::vector<PmEntry>> hold;
		for (int depth = 0; depth < 5; ++depth)
		{
			// last entry whose id is not above the one asked for
			size_t lo = 0, hi = dir->size();
			while (lo < hi)
			{
				const size_t mid = (lo + hi) / 2;
				if ((*dir)[mid].id <= id)
					lo = mid + 1;
				else
					hi = mid;
			}
			if (lo == 0)
				return 0;
			const PmEntry &e = (*dir)[lo - 1];
			if (e.run == 0)
			{
				hold = leaf(e.off, e.len);
				if (!hold)
					return -1;
				dir = hold.get();
				continue;
			}
			if (id >= e.id + e.run)
				return 0;
			if (e.len == 0 || e.len > (256u << 20))
				return -1;
			if (tile_comp == 2)
			{
				std::vector<uint8_t> packed(e.len);
				if (!read_at(data_off_ + e.off, packed.data(), e.len) || !inflate_any(packed.data(), packed.size(), data))
					return -1;
			}
			else
			{
				data.resize(e.len);
				if (!read_at(data_off_ + e.off, data.data(), e.len))
					return -1;
			}
			return 1;
		}
		return -1;
	}

private:
	HANDLE h_ = INVALID_HANDLE_VALUE;
	uint64_t leaf_off_ = 0, data_off_ = 0;
	int internal_comp_ = 1;
	std::vector<PmEntry> root_;
	std::unordered_map<uint64_t, std::shared_ptr<std::vector<PmEntry>>> leaves_;
	std::vector<uint64_t> leaf_order_;

	bool read_at(uint64_t off, void *dst, uint32_t n)
	{
		uint8_t *p = static_cast<uint8_t *>(dst);
		while (n > 0)
		{
			OVERLAPPED ov = {};
			ov.Offset = DWORD(off & 0xffffffffu);
			ov.OffsetHigh = DWORD(off >> 32);
			DWORD got = 0;
			if (!ReadFile(h_, p, n, &got, &ov) || got == 0)
				return false;
			p += got;
			off += got;
			n -= got;
		}
		return true;
	}
	bool read_dir(uint64_t off, uint32_t len, std::vector<PmEntry> &out)
	{
		std::vector<uint8_t> raw(len), plain;
		if (!read_at(off, raw.data(), len))
			return false;
		if (internal_comp_ == 2)
		{
			if (!inflate_any(raw.data(), raw.size(), plain))
				return false;
			return pm_parse_dir(plain.data(), plain.size(), out);
		}
		return pm_parse_dir(raw.data(), raw.size(), out);
	}
	std::shared_ptr<std::vector<PmEntry>> leaf(uint64_t off, uint32_t len)
	{
		const auto it = leaves_.find(off);
		if (it != leaves_.end())
			return it->second;
		auto dir = std::make_shared<std::vector<PmEntry>>();
		if (len == 0 || len > (64u << 20) || !read_dir(leaf_off_ + off, len, *dir))
			return nullptr;
		if (leaf_order_.size() >= 64) // keep the most recently loaded leaves only
		{
			leaves_.erase(leaf_order_.front());
			leaf_order_.erase(leaf_order_.begin());
		}
		leaves_[off] = dir;
		leaf_order_.push_back(off);
		return dir;
	}
};

// ---------------------------------------------------------------- MapLibre vector tiles (MLT)
// The layout was worked out from the archive itself and checked against a second,
// independent decoder (tools/mlt_ref.py), which documents it in full. In short: a tile is a
// run of layers; a layer names its columns and then stores each column as one or more
// streams; a stream says how its integers are coded. Only the encodings the archive uses are
// implemented, and anything else makes the decode fail rather than guess.
struct VtFeature
{
	int type = 0;               // 0 point, 1 line, 2 polygon, 3 multipoint, 4 multiline, 5 multipolygon
	std::vector<int32_t> xy;    // x0, y0, x1, y1, ... in tile units, y down
	std::vector<uint32_t> part; // index of the first point of each line or ring
	std::vector<uint32_t> poly; // rings per polygon (outer ring first); rings are not closed
};

struct VtColumn
{
	std::string name;
	enum Kind { number, text } kind = number;
	std::vector<double> num;   // per feature; NaN where absent (booleans are 0 or 1)
	std::vector<int32_t> ref;  // per feature: index into `dict`, -1 where absent
	std::vector<std::string> dict;
};

struct VtLayer
{
	std::string name;
	uint32_t extent = 4096;
	std::vector<VtFeature> features;
	std::vector<VtColumn> columns;

	const VtColumn *column(const char *key) const
	{
		for (const VtColumn &c : columns)
			if (c.name == key)
				return &c;
		return nullptr;
	}
	double number(size_t feature, const char *key, double fallback) const
	{
		const VtColumn *c = column(key);
		if (c == nullptr || c->kind != VtColumn::number || feature >= c->num.size() || std::isnan(c->num[feature]))
			return fallback;
		return c->num[feature];
	}
	const char *text(size_t feature, const char *key) const
	{
		const VtColumn *c = column(key);
		if (c == nullptr || c->kind != VtColumn::text || feature >= c->ref.size() || c->ref[feature] < 0 || size_t(c->ref[feature]) >= c->dict.size())
			return "";
		return c->dict[size_t(c->ref[feature])].c_str();
	}
};

namespace detail
{
struct Rd
{
	const uint8_t *p, *end;
	bool bad = false;
	uint64_t varint()
	{
		uint64_t r = 0;
		for (int s = 0; s < 70; s += 7)
		{
			if (p >= end)
			{
				bad = true;
				return 0;
			}
			const uint8_t c = *p++;
			if (s < 64)
				r |= uint64_t(c & 0x7f) << s;
			if (!(c & 0x80))
				return r;
		}
		bad = true;
		return 0;
	}
	bool string(std::string &out)
	{
		const uint64_t n = varint();
		if (bad || n > uint64_t(end - p))
		{
			bad = true;
			return false;
		}
		out.assign(reinterpret_cast<const char *>(p), size_t(n));
		p += n;
		return true;
	}
};

inline int64_t unzig(uint64_t v) { return int64_t(v >> 1) ^ -int64_t(v & 1); }

struct MltStream
{
	int kind = 0, sub = 0;       // kind: 0 present, 1 data, 2 offset, 3 length
	int l1 = 0, l2 = 0, phys = 0; // logical: 0 none, 1 delta, 2 component-wise delta, 3 run-length, 4 Morton; physical: 0 none, 2 varint
	uint64_t count = 0, runs = 0, decoded = 0, bits = 0, shift = 0;
	const uint8_t *data = nullptr;
	size_t nbytes = 0;

	bool read(Rd &r)
	{
		if (r.end - r.p < 2)
			return false;
		const uint8_t t = r.p[0], e = r.p[1];
		r.p += 2;
		kind = t >> 4; sub = t & 15;
		l1 = e >> 5; l2 = (e >> 2) & 7; phys = e & 3;
		count = r.varint();
		const uint64_t len = r.varint();
		if ((l1 == 3 || l2 == 3) && phys != 0)
		{
			runs = r.varint();
			decoded = r.varint();
		}
		if (l1 == 4 || l2 == 4)
		{
			bits = r.varint();
			shift = r.varint();
		}
		if (r.bad || kind > 3 || len > uint64_t(r.end - r.p))
			return false;
		data = r.p;
		nbytes = size_t(len);
		r.p += len;
		return true;
	}

	bool varints(std::vector<uint64_t> &out) const
	{
		Rd r{ data, data + nbytes };
		out.clear();
		out.reserve(nbytes);
		while (r.p < r.end)
			out.push_back(r.varint());
		return !r.bad;
	}

	// integers of a length, offset or number stream
	bool ints(bool is_signed, std::vector<int64_t> &out) const
	{
		out.clear();
		std::vector<uint64_t> v;
		if (phys != 2 || !varints(v))
			return false;
		if (l1 == 3 || l2 == 3)
		{
			// (put as a division and a subtraction: a count near 2^64 doubled, or added to, wrapped round
			// and passed, and was then read or made past the end)
			constexpr size_t kMost = size_t(1) << 26;
			if (runs > v.size() / 2 || decoded > kMost)
				return false;
			out.reserve(size_t(decoded));
			int64_t acc = 0;
			for (uint64_t i = 0; i < runs; ++i)
			{
				const uint64_t n = v[size_t(i)], x = v[size_t(runs + i)];
				if (n > kMost - out.size())
					return false;
				if (l1 == 1) // delta of run-length: each run repeats one zigzag difference
					for (uint64_t k = 0; k < n; ++k)
						out.push_back(acc += unzig(x));
				else
					out.insert(out.end(), size_t(n), is_signed ? unzig(x) : int64_t(x));
			}
			return l1 == 1 || l1 == 3;
		}
		out.reserve(v.size());
		if (l1 == 1)
		{
			int64_t acc = 0;
			for (uint64_t d : v)
				out.push_back(acc += unzig(d));
			return true;
		}
		if (l1 != 0)
			return false;
		for (uint64_t x : v)
			out.push_back(is_signed ? unzig(x) : int64_t(x));
		return true;
	}

	bool vertices(std::vector<int32_t> &out) const
	{
		out.clear();
		std::vector<uint64_t> v;
		if (phys != 2 || !varints(v))
			return false;
		if (l1 == 2) // component-wise zigzag delta
		{
			out.reserve(v.size());
			int64_t x = 0, y = 0;
			for (size_t k = 0; k + 1 < v.size(); k += 2)
			{
				x += unzig(v[k]);
				y += unzig(v[k + 1]);
				out.push_back(int32_t(x));
				out.push_back(int32_t(y));
			}
			return true;
		}
		if (l1 == 4 && bits <= 31) // Morton codes in ascending order, stored as differences
		{
			out.reserve(v.size() * 2);
			uint64_t code = 0;
			for (uint64_t d : v)
			{
				code += d;
				uint32_t x = 0, y = 0;
				for (uint64_t b = 0; b < bits; ++b)
				{
					x |= uint32_t((code >> (2 * b)) & 1) << b;
					y |= uint32_t((code >> (2 * b + 1)) & 1) << b;
				}
				out.push_back(int32_t(int64_t(x) - int64_t(shift)));
				out.push_back(int32_t(int64_t(y) - int64_t(shift)));
			}
			return true;
		}
		return false;
	}

	// n booleans from a byte-RLE coded bitmap, least significant bit first
	bool bitmap(size_t n, std::vector<uint8_t> &out) const
	{
		std::vector<uint8_t> raw;
		size_t i = 0;
		while (i < nbytes)
		{
			const uint8_t c = data[i++];
			if (c < 128)
			{
				if (i >= nbytes)
					return false;
				raw.insert(raw.end(), size_t(c) + 3, data[i++]);
			}
			else
			{
				const size_t k = 256 - size_t(c);
				if (i + k > nbytes)
					return false;
				raw.insert(raw.end(), data + i, data + i + k);
				i += k;
			}
		}
		out.assign(n, 0);
		for (size_t k = 0; k < n && (k >> 3) < raw.size(); ++k)
			out[k] = uint8_t((raw[k >> 3] >> (k & 7)) & 1);
		return true;
	}
};

inline bool mlt_geometry(const std::vector<MltStream> &streams, std::vector<VtFeature> &out)
{
	if (streams.empty())
		return false;
	std::vector<int64_t> types, geoms, parts, rings, offsets;
	std::vector<int32_t> verts;
	bool have_geoms = false, have_parts = false, have_rings = false, have_offsets = false;
	if (!streams[0].ints(false, types))
		return false;
	for (size_t s = 1; s < streams.size(); ++s)
	{
		const MltStream &st = streams[s];
		bool ok = true;
		if (st.kind == 3 && st.sub == 1) { ok = st.ints(false, geoms); have_geoms = true; }
		else if (st.kind == 3 && st.sub == 2) { ok = st.ints(false, parts); have_parts = true; }
		else if (st.kind == 3 && st.sub == 3) { ok = st.ints(false, rings); have_rings = true; }
		else if (st.kind == 2) { ok = st.ints(false, offsets); have_offsets = true; }
		else if (st.kind == 1) ok = st.vertices(verts);
		else ok = false;
		if (!ok)
			return false;
	}
	bool has_poly = false;
	for (int64_t t : types)
		has_poly = has_poly || t == 2 || t == 5;
	const size_t nverts = verts.size() / 2, total = have_offsets ? offsets.size() : nverts;
	size_t gi = 0, pi = 0, ri = 0, vi = 0;
	bool bad = false;
	const auto next = [&](const std::vector<int64_t> &v, size_t &i) -> size_t {
		if (i >= v.size() || v[i] < 0)
		{
			bad = true;
			return 0;
		}
		return size_t(v[i++]);
	};
	out.assign(types.size(), VtFeature());
	for (size_t f = 0; f < types.size() && !bad; ++f)
	{
		VtFeature &F = out[f];
		F.type = int(types[f]);
		const auto take = [&](size_t n) {
			if (vi + n > total)
			{
				bad = true;
				return;
			}
			F.part.push_back(uint32_t(F.xy.size() / 2));
			for (size_t k = 0; k < n; ++k)
			{
				size_t idx = vi + k;
				if (have_offsets)
				{
					if (offsets[idx] < 0 || size_t(offsets[idx]) >= nverts)
					{
						bad = true;
						return;
					}
					idx = size_t(offsets[idx]);
				}
				F.xy.push_back(verts[idx * 2]);
				F.xy.push_back(verts[idx * 2 + 1]);
			}
			vi += n;
		};
		switch (F.type)
		{
		case 0: take(1); break;
		case 3: take(next(geoms, gi)); break;
		case 1:
		case 4:
		{
			const size_t n = F.type == 4 ? next(geoms, gi) : 1;
			// in a layer that also holds polygons, line lengths live in the ring stream
			for (size_t k = 0; k < n && !bad; ++k)
				take(has_poly ? next(rings, ri) : next(parts, pi));
			break;
		}
		case 2:
		case 5:
		{
			const size_t n = F.type == 5 ? next(geoms, gi) : 1;
			for (size_t k = 0; k < n && !bad; ++k)
			{
				const size_t nr = next(parts, pi);
				F.poly.push_back(uint32_t(nr));
				for (size_t r = 0; r < nr && !bad; ++r)
					take(next(rings, ri));
			}
			break;
		}
		default: bad = true;
		}
	}
	// every stream must be used up exactly: anything else means the layout was misread
	return !bad && vi == total && (!have_geoms || gi == geoms.size()) && (!have_parts || pi == parts.size()) && (!have_rings || ri == rings.size());
}
} // namespace detail

namespace detail
{
inline bool mlt_decode_layers(const uint8_t *d, size_t n, const char *const *wanted, int count, std::vector<VtLayer> &out);
}
// Decodes the layers named in `wanted` (all layers if `count` is 0). Returns false if any of
// them does not decode cleanly (or there is not the memory to: this runs on the map's reading
// threads, and no exception may leave them).
inline bool mlt_decode(const uint8_t *d, size_t n, const char *const *wanted, int count, std::vector<VtLayer> &out)
{
	try
	{
		return detail::mlt_decode_layers(d, n, wanted, count, out);
	}
	catch (...)
	{
		out.clear();
		return false;
	}
}
inline bool detail::mlt_decode_layers(const uint8_t *d, size_t n, const char *const *wanted, int count, std::vector<VtLayer> &out)
{
	out.clear();
	detail::Rd tile{ d, d + n };
	while (tile.p < tile.end)
	{
		const uint64_t size = tile.varint();
		if (tile.bad || size > uint64_t(tile.end - tile.p))
			return false;
		detail::Rd r{ tile.p, tile.p + size };
		tile.p += size;
		if (r.varint() != 1)
			continue; // not a layer of the kind understood here
		VtLayer L;
		if (!r.string(L.name))
			return false;
		bool take = count == 0;
		for (int i = 0; i < count && !take; ++i)
			take = L.name == wanted[i];
		if (!take)
			continue;
		L.extent = uint32_t(r.varint());
		const uint64_t ncol = r.varint();
		if (r.bad || ncol > 4096)
			return false;
		struct Col { int type; std::string name; };
		std::vector<Col> cols{ size_t(ncol) };
		for (Col &c : cols)
		{
			c.type = int(r.varint());
			if (c.type >= 10 && !r.string(c.name))
				return false;
		}
		if (r.bad)
			return false;
		std::vector<detail::MltStream> streams;
		std::vector<uint8_t> present, bits;
		std::vector<int64_t> vals, lens, offs;
		for (const Col &c : cols)
		{
			const bool counted = c.type == 4 || c.type >= 28;
			const uint64_t ns = counted ? r.varint() : ((c.type & 1) ? 2 : 1);
			if (r.bad || ns > 64)
				return false;
			streams.assign(size_t(ns), detail::MltStream());
			for (detail::MltStream &s : streams)
				if (!s.read(r))
					return false;
			if (c.type == 4)
			{
				if (!detail::mlt_geometry(streams, L.features))
					return false;
				continue;
			}
			const size_t nf = L.features.size();
			size_t first = 0;
			present.assign(nf, 1);
			if (!streams.empty() && streams[0].kind == 0)
			{
				if (!streams[0].bitmap(nf, present))
					return false;
				first = 1;
			}
			size_t np = 0;
			for (uint8_t b : present)
				np += b;
			VtColumn C;
			C.name = c.name;
			if (c.type == 10 || c.type == 11 || (c.type >= 12 && c.type <= 23))
			{
				if (first >= streams.size())
					return false;
				C.kind = VtColumn::number;
				C.num.assign(nf, std::nan(""));
				if (c.type <= 11)
				{
					if (!streams[first].bitmap(np, bits))
						return false;
					size_t k = 0;
					for (size_t f = 0; f < nf; ++f)
						if (present[f])
							C.num[f] = bits[k++];
				}
				else
				{
					const bool is_signed = c.type == 12 || c.type == 13 || c.type == 16 || c.type == 17 || c.type == 20 || c.type == 21;
					if (!streams[first].ints(is_signed, vals) || vals.size() < np)
						return false;
					size_t k = 0;
					for (size_t f = 0; f < nf; ++f)
						if (present[f])
							C.num[f] = double(vals[k++]);
				}
			}
			else if (c.type == 28 || c.type == 29)
			{
				C.kind = VtColumn::text;
				const uint8_t *bytes = nullptr;
				size_t nbytes = 0;
				bool dictionary = false, have_offs = false;
				lens.clear();
				for (size_t s = first; s < streams.size(); ++s)
				{
					const detail::MltStream &st = streams[s];
					if (st.kind == 3)
					{
						if (!st.ints(false, lens))
							return false;
						dictionary = dictionary || st.sub == 6;
					}
					else if (st.kind == 2)
					{
						if (!st.ints(false, offs))
							return false;
						have_offs = true;
					}
					else if (st.kind == 1)
					{
						if (st.sub > 1)
							return false; // shared or compressed dictionaries: not in this archive
						bytes = st.data;
						nbytes = st.nbytes;
						dictionary = dictionary || st.sub == 1;
					}
				}
				size_t at = 0;
				for (int64_t len : lens)
				{
					if (len < 0 || at + size_t(len) > nbytes)
						return false;
					C.dict.emplace_back(reinterpret_cast<const char *>(bytes + at), size_t(len));
					at += size_t(len);
				}
				C.ref.assign(nf, -1);
				size_t k = 0;
				for (size_t f = 0; f < nf; ++f)
				{
					if (!present[f])
						continue;
					int64_t idx = int64_t(k);
					if (dictionary)
					{
						if (!have_offs || k >= offs.size())
							return false;
						idx = offs[k];
					}
					if (idx < 0 || size_t(idx) >= C.dict.size())
						return false;
					C.ref[f] = int32_t(idx);
					++k;
				}
			}
			else
				return false; // ids, floats and nested columns do not occur in this archive
			L.columns.push_back(std::move(C));
		}
		if (r.bad || r.p != r.end)
			return false;
		out.push_back(std::move(L));
	}
	return !tile.bad;
}
} // namespace n3d
