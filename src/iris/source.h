// Reading a shader pack as it is: a ZIP file (stored or deflated entries) or a folder, never
// unpacked or edited. The pack's `shaders/` folder may be at the top or one level down (a
// GitHub download puts it under the repository's name). Paths inside the pack are '/'-separated
// and relative to `shaders/`; `resolve` turns an #include's path ("/lib/x.glsl" from the
// shaders folder, or relative to the including file) into one. Also a PNG reader for the
// pack's own textures (noise, custom textures).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#include "../tiles.h" // inflate_raw

namespace n3d::iris
{
// ---------------------------------------------------------------- sizes a pack states
// A pack is downloaded, not trusted. Every size it states (a ZIP entry's, a PNG's, a raw texture's,
// an image's or a storage buffer's, the noise texture's, a buffer's share of the screen) goes through
// these before anything is allocated for it: a wrong or hostile number is refused, never multiplied
// past 64 bits or turned into a request for gigabytes in the game's process.
constexpr uint64_t kMaxPackFile = uint64_t(512) << 20;    // a pack's ZIP, read whole
constexpr uint64_t kMaxPackEntry = uint64_t(256) << 20;   // one file of a pack, unpacked
// a picture a pack ships (PNG): packs do ship skies of 16384 x 6144 and moons of 8192 x 4096
constexpr uint64_t kMaxImagePixels = uint64_t(16384) * 8192;
constexpr uint64_t kMaxImageData = uint64_t(512) << 20; // ... and its rows unpacked (16-bit RGBA takes twice 8-bit's)

// The product of `factors` if every one is at least 1 and the product is at most `limit`; false
// (and `out` untouched) otherwise.
inline bool untrusted_size(std::initializer_list<uint64_t> factors, uint64_t limit, uint64_t &out)
{
	uint64_t p = 1;
	for (const uint64_t f : factors)
	{
		if (f == 0 || f > limit || p > limit / f)
			return false;
		p *= f;
	}
	out = p;
	return true;
}
// A number from the pack's text as an int within [lo, hi]: not a number gives `lo`, anything past
// either end that end (a C cast of such a double to int is undefined).
inline int saturate_int(double x, int lo, int hi)
{
	if (!(x >= double(lo)))
		return lo;
	if (x >= double(hi))
		return hi;
	return int(x);
}
// The integer at the start of `s` (after blanks and a sign), held to [lo, hi] instead of
// overflowing as atoi would.
inline int parse_int(const char *s, int lo, int hi)
{
	const long long v = strtoll(s, nullptr, 10);
	return v < lo ? lo : (v > hi ? hi : int(v));
}

inline std::wstring widen(const std::string &s)
{
	if (s.empty())
		return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
	std::wstring w(size_t(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
	return w;
}
inline std::string narrow(const std::wstring &w)
{
	if (w.empty())
		return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
	std::string s(size_t(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
	return s;
}
// a file's bytes; false (and nothing read) if it is larger than `limit`
inline bool read_whole_file(const std::string &path, std::vector<uint8_t> &out, uint64_t limit = kMaxPackFile)
{
	out.clear();
	FILE *f = _wfopen(widen(path).c_str(), L"rb");
	if (f == nullptr)
		return false;
	_fseeki64(f, 0, SEEK_END);
	const long long n = _ftelli64(f);
	_fseeki64(f, 0, SEEK_SET);
	if (n < 0 || uint64_t(n) > limit)
	{
		fclose(f);
		return false;
	}
	out.resize(size_t(n));
	const bool ok = out.empty() || fread(out.data(), 1, out.size(), f) == out.size();
	fclose(f);
	return ok;
}

// "a/./b/../c" -> "a/c"; false if it climbs out of the root
inline bool normalize_path(const std::string &in, std::string &out)
{
	std::vector<std::string> parts;
	size_t i = 0;
	while (i <= in.size())
	{
		size_t j = in.find_first_of("/\\", i);
		if (j == std::string::npos)
			j = in.size();
		const std::string p = in.substr(i, j - i);
		if (p == "..")
		{
			if (parts.empty())
				return false;
			parts.pop_back();
		}
		else if (!p.empty() && p != ".")
			parts.push_back(p);
		i = j + 1;
	}
	out.clear();
	for (size_t k = 0; k < parts.size(); ++k)
		out += (k ? "/" : "") + parts[k];
	return true;
}
// an #include's path: absolute ("/lib/a.glsl": from the shaders folder) or relative to the including file
inline bool resolve_include(const std::string &from_file, const std::string &path, std::string &out)
{
	if (!path.empty() && (path[0] == '/' || path[0] == '\\'))
		return normalize_path(path.substr(1), out);
	const size_t slash = from_file.find_last_of('/');
	return normalize_path((slash == std::string::npos ? std::string() : from_file.substr(0, slash + 1)) + path, out);
}

class PackSource
{
public:
	// `path`: a .zip, or a folder (the pack's own folder, or its shaders/ folder)
	bool open(const std::string &path, std::string &err)
	{
		reset(path);
		const DWORD attr = GetFileAttributesW(widen(path).c_str());
		if (attr == INVALID_FILE_ATTRIBUTES)
		{
			err = "no such file or folder: " + path;
			return false;
		}
		if (attr & FILE_ATTRIBUTE_DIRECTORY)
		{
			dir_ = path;
			while (!dir_.empty() && (dir_.back() == '/' || dir_.back() == '\\'))
				dir_.pop_back();
			list_dir(dir_, "", 0);
		}
		else
		{
			if (!read_whole_file(path, zip_, kMaxPackFile))
			{
				err = "could not read " + path + " (or it is over " + std::to_string(kMaxPackFile >> 20) + " MiB)";
				zip_.clear();
				return false;
			}
			if (!read_zip(err))
				return false;
		}
		return find_root(err);
	}
	// A ZIP already in memory (`name` for what is said about it): what open() does with a file
	bool open_zip_data(const std::string &name, std::vector<uint8_t> data, std::string &err)
	{
		reset(name);
		if (data.size() > kMaxPackFile)
		{
			err = name + " is over " + std::to_string(kMaxPackFile >> 20) + " MiB";
			return false;
		}
		zip_ = std::move(data);
		return read_zip(err) && find_root(err);
	}
	const std::string &path() const { return path_; }
	bool is_zip() const { return !zip_.empty(); }
	bool exists(const std::string &rel) const { return find(rel) != nullptr; }
	// the file's bytes (a path relative to the shaders folder); false for a file over kMaxPackEntry
	bool read(const std::string &rel, std::vector<uint8_t> &out) const
	{
		out.clear();
		const Entry *e = find(rel);
		if (e == nullptr)
			return false;
		if (!dir_.empty())
			return read_whole_file(dir_ + "/" + root_ + e->name, out, kMaxPackEntry);
		if (e->offset + 30 > zip_.size())
			return false;
		const uint8_t *h = zip_.data() + e->offset;
		if (rd32(h) != 0x04034b50u)
			return false;
		const size_t data = e->offset + 30 + rd16(h + 26) + rd16(h + 28);
		if (data + e->packed > zip_.size() || e->size > kMaxPackEntry)
			return false;
		if (e->method == 0)
		{
			if (e->packed > kMaxPackEntry)
				return false;
			out.assign(zip_.begin() + ptrdiff_t(data), zip_.begin() + ptrdiff_t(data + e->packed));
			return true;
		}
		if (e->method == 8)
		{
			// The size the central directory claims is a limit, not a reservation: deflate makes at
			// most about 1032 bytes of one, and the inflater stops at the claimed size.
			out.reserve(size_t(std::min<uint64_t>(e->size, uint64_t(e->packed) * 1032 + 64)));
			return n3d::inflate_raw(zip_.data() + data, e->packed, out, e->size) && out.size() == e->size;
		}
		return false;
	}
	bool read_text(const std::string &rel, std::string &out) const
	{
		std::vector<uint8_t> b;
		if (!read(rel, b))
			return false;
		size_t skip = (b.size() >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) ? 3 : 0; // a UTF-8 byte order mark
		out.assign(reinterpret_cast<const char *>(b.data()) + skip, b.size() - skip);
		return true;
	}
	// the files under a folder of the pack ("" for all), relative to the shaders folder
	std::vector<std::string> list(const std::string &prefix = "") const
	{
		std::vector<std::string> out;
		for (const auto &kv : files_)
			if (kv.first.compare(0, prefix.size(), prefix) == 0)
				out.push_back(kv.first);
		return out;
	}
	// the name the pack really has for a path (its case), or "" if there is none
	std::string real_name(const std::string &rel) const
	{
		const Entry *e = find(rel);
		return e != nullptr ? e->name : std::string();
	}
	size_t file_count() const { return files_.size(); }
	const std::string &root() const { return root_; }

private:
	struct Entry
	{
		std::string name; // relative to the shaders folder once opened
		size_t offset = 0, packed = 0, size = 0;
		int method = 0;
	};
	void reset(const std::string &path)
	{
		files_.clear();
		lower_.clear();
		zip_.clear();
		dir_.clear();
		root_.clear();
		path_ = path;
	}
	bool find_root(std::string &err)
	{
		// the shaders folder: the shallowest folder named "shaders" with a program in it
		std::string best;
		size_t best_depth = SIZE_MAX;
		for (const auto &kv : files_)
		{
			const std::string &n = kv.first;
			const size_t at = n.rfind("shaders/");
			if (at == std::string::npos || (at != 0 && n[at - 1] != '/'))
				continue;
			const std::string rest = n.substr(at + 8);
			const bool program = (rest.size() > 4 && (rest.compare(rest.size() - 4, 4, ".fsh") == 0 || rest.compare(rest.size() - 4, 4, ".vsh") == 0 || rest.compare(rest.size() - 4, 4, ".csh") == 0)) ||
				rest == "shaders.properties";
			if (!program)
				continue;
			const std::string root = n.substr(0, at + 8);
			const size_t depth = size_t(std::count(root.begin(), root.end(), '/'));
			if (depth < best_depth)
			{
				best_depth = depth;
				best = root;
			}
		}
		if (best_depth == SIZE_MAX)
		{
			// a folder that is itself the shaders folder
			bool any = false;
			for (const auto &kv : files_)
				any = any || (kv.first.find('/') == std::string::npos && kv.first.size() > 4 && kv.first.compare(kv.first.size() - 4, 4, ".fsh") == 0);
			if (!any)
			{
				err = "no shaders/ folder with programs in it";
				return false;
			}
			best.clear();
		}
		root_ = best;
		std::map<std::string, Entry> in_root;
		for (auto &kv : files_)
			if (kv.first.compare(0, root_.size(), root_) == 0)
			{
				Entry e = kv.second;
				e.name = kv.first.substr(root_.size());
				in_root[e.name] = e;
			}
		files_.swap(in_root);
		// names as Windows sees them: a pack written on Windows may differ in case from its #includes
		for (const auto &kv : files_)
			lower_[lower(kv.first)] = kv.first;
		return true;
	}
	static std::string lower(std::string s)
	{
		for (char &c : s)
			c = char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
		return s;
	}
	const Entry *find(const std::string &rel) const
	{
		auto it = files_.find(rel);
		if (it == files_.end())
		{
			const auto l = lower_.find(lower(rel));
			if (l == lower_.end())
				return nullptr;
			it = files_.find(l->second);
			if (it == files_.end())
				return nullptr;
		}
		return &it->second;
	}
	static uint16_t rd16(const uint8_t *p) { return uint16_t(p[0] | (p[1] << 8)); }
	static uint32_t rd32(const uint8_t *p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
	// the central directory of the ZIP in zip_
	bool read_zip(std::string &err)
	{
		const std::string &path = path_;
		if (zip_.size() < 22)
		{
			err = "not a ZIP file (too short): " + path;
			zip_.clear();
			return false;
		}
		// the end of the central directory, searched for from the back (a comment may follow it)
		size_t eocd = SIZE_MAX;
		for (size_t i = zip_.size() - 22 + 1; i-- > 0 && zip_.size() - i <= 65557;)
			if (rd32(zip_.data() + i) == 0x06054b50u)
			{
				eocd = i;
				break;
			}
		if (eocd == SIZE_MAX)
		{
			err = "not a ZIP file (no central directory): " + path;
			zip_.clear();
			return false;
		}
		const uint8_t *e = zip_.data() + eocd;
		const size_t count = rd16(e + 10), cd_size = rd32(e + 12), cd_off = rd32(e + 16);
		if (cd_off == 0xFFFFFFFFu || count == 0xFFFFu)
		{
			err = "ZIP64 archives are not supported: " + path;
			zip_.clear();
			return false;
		}
		if (cd_off + cd_size > zip_.size())
		{
			err = "the ZIP's central directory lies outside the file";
			zip_.clear();
			return false;
		}
		size_t p = cd_off;
		for (size_t k = 0; k < count; ++k)
		{
			if (p + 46 > zip_.size() || rd32(zip_.data() + p) != 0x02014b50u)
			{
				err = "a broken entry in the ZIP's central directory";
				zip_.clear();
				files_.clear();
				return false;
			}
			const uint8_t *c = zip_.data() + p;
			Entry en;
			en.method = rd16(c + 10);
			en.packed = rd32(c + 20);
			en.size = rd32(c + 24);
			const size_t nlen = rd16(c + 28), xlen = rd16(c + 30), clen = rd16(c + 32);
			en.offset = rd32(c + 42);
			if (p + 46 + nlen > zip_.size())
				break;
			en.name.assign(reinterpret_cast<const char *>(c + 46), nlen);
			std::replace(en.name.begin(), en.name.end(), '\\', '/');
			if (!en.name.empty() && en.name.back() != '/')
				files_[en.name] = en;
			p += 46 + nlen + xlen + clen;
		}
		return true;
	}
	// A folder's files, its subfolders' too. Links and junctions to folders are not followed (one
	// pointing up the tree would never end), nor is a tree deeper than 32 or of more than 100000 files
	// read: a pack is neither.
	void list_dir(const std::string &base, const std::string &rel, int depth)
	{
		if (depth > 32 || files_.size() > 100000)
			return;
		WIN32_FIND_DATAW fd;
		const std::string pattern = base + (rel.empty() ? "" : "/" + rel) + "/*";
		HANDLE h = FindFirstFileW(widen(pattern).c_str(), &fd);
		if (h == INVALID_HANDLE_VALUE)
			return;
		do
		{
			const std::string n = narrow(fd.cFileName);
			if (n == "." || n == ".." || n == ".git")
				continue;
			const std::string r = rel.empty() ? n : rel + "/" + n;
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			{
				// (dwReserved0 is the reparse tag; a cloud placeholder of a synced folder is no link)
				if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0))
					continue;
				list_dir(base, r, depth + 1);
			}
			else if (files_.size() <= 100000)
			{
				Entry en;
				en.name = r;
				en.size = size_t(fd.nFileSizeLow) | (size_t(fd.nFileSizeHigh) << 32);
				files_[r] = en;
			}
		} while (FindNextFileW(h, &fd));
		FindClose(h);
	}

	std::string path_, dir_, root_;
	std::vector<uint8_t> zip_;
	std::map<std::string, Entry> files_;
	std::map<std::string, std::string> lower_;
};

// ---------------------------------------------------------------- PNG (any colour type, 1–16 bits)
struct Image8
{
	int w = 0, h = 0;
	std::vector<uint8_t> rgba; // 8 bits a channel, rows top first
};
// a PNG's size from its header alone (false if it has none there)
inline bool png_size(const uint8_t *d, size_t n, uint32_t &w, uint32_t &h)
{
	static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
	if (d == nullptr || n < 24 || memcmp(d, sig, 8) != 0 || memcmp(d + 12, "IHDR", 4) != 0)
		return false;
	const auto be32 = [](const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]); };
	w = be32(d + 16);
	h = be32(d + 20);
	return true;
}
// A PNG's pixels as RGBA8. Refused (with why): not a PNG, interlaced, a broken stream, or more than
// `max_pixels` (or 16384 on a side): the size in its header is the pack's word, held to a limit
// before anything is allocated for it.
inline bool decode_png(const uint8_t *d, size_t n, Image8 &out, std::string &err, uint64_t max_pixels = kMaxImagePixels)
{
	out = Image8();
	static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
	if (d == nullptr || n < 8 || memcmp(d, sig, 8) != 0)
	{
		err = "not a PNG";
		return false;
	}
	const auto be32 = [](const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]); };
	uint32_t w = 0, h = 0;
	int depth = 0, ctype = 0, interlace = 0;
	std::vector<uint8_t> idat, palette, trns;
	size_t p = 8;
	while (p + 12 <= n)
	{
		const uint32_t len = be32(d + p);
		const uint8_t *type = d + p + 4, *body = d + p + 8;
		if (len > n - p - 12)
			break;
		if (memcmp(type, "IHDR", 4) == 0 && len >= 13)
		{
			w = be32(body);
			h = be32(body + 4);
			depth = body[8];
			ctype = body[9];
			interlace = body[12];
		}
		else if (memcmp(type, "PLTE", 4) == 0)
			palette.assign(body, body + len);
		else if (memcmp(type, "tRNS", 4) == 0)
			trns.assign(body, body + len);
		else if (memcmp(type, "IDAT", 4) == 0)
			idat.insert(idat.end(), body, body + len);
		else if (memcmp(type, "IEND", 4) == 0)
			break;
		p += 12 + size_t(len);
	}
	uint64_t pixels = 0;
	if (w == 0 || h == 0 || w > 16384 || h > 16384 || !untrusted_size({ w, h }, max_pixels, pixels))
	{
		err = w == 0 || h == 0 ? "a PNG without a usable size" : "a PNG of " + std::to_string(w) + "x" + std::to_string(h) + ", larger than a pack's picture may be";
		return false;
	}
	if (interlace != 0)
	{
		err = "interlaced PNG (not supported)";
		return false;
	}
	const int channels = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 6 ? 4 : 0;
	if (channels == 0 || (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16))
	{
		err = "a PNG colour type or bit depth that does not exist";
		return false;
	}
	// the filtered rows: a filter byte and `stride` bytes each, exactly; the inflater stops there
	const size_t bpp_bits = size_t(channels) * size_t(depth), stride = (size_t(w) * bpp_bits + 7) / 8, bpp = std::max<size_t>(1, bpp_bits / 8);
	const size_t need = (stride + 1) * size_t(h);
	if (need > kMaxImageData + h)
	{
		err = "a PNG of " + std::to_string(w) + "x" + std::to_string(h) + " at " + std::to_string(bpp_bits) + " bits a pixel, more than a pack's picture may hold";
		return false;
	}
	std::vector<uint8_t> raw;
	if (idat.size() < 2 || !n3d::inflate_raw(idat.data() + 2, idat.size() - 2, raw, need) || raw.size() < need)
	{
		err = raw.empty() ? "a PNG whose image data does not inflate" : "a PNG with too little image data";
		return false;
	}
	idat = std::vector<uint8_t>();
	// the filters undone in place: each row is left as its pixels, after its filter byte
	for (uint32_t y = 0; y < h; ++y)
	{
		const uint8_t f = raw[size_t(y) * (stride + 1)];
		uint8_t *row = raw.data() + size_t(y) * (stride + 1) + 1;
		const uint8_t *prev = y > 0 ? row - (stride + 1) : nullptr;
		for (size_t x = 0; x < stride; ++x)
		{
			const int a = x >= bpp ? row[x - bpp] : 0, b = prev != nullptr ? prev[x] : 0, c = (x >= bpp && prev != nullptr) ? prev[x - bpp] : 0;
			int v = row[x];
			switch (f)
			{
			case 1: v += a; break;
			case 2: v += b; break;
			case 3: v += (a + b) / 2; break;
			case 4:
			{
				const int pp = a + b - c, pa = std::abs(pp - a), pb = std::abs(pp - b), pc = std::abs(pp - c);
				v += (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
				break;
			}
			default: break;
			}
			row[x] = uint8_t(v);
		}
	}
	out.w = int(w);
	out.h = int(h);
	out.rgba.assign(size_t(pixels) * 4, 255);
	const auto sample = [&](const uint8_t *row, uint32_t x, int ch) -> int {
		// one channel of one pixel, scaled to 8 bits
		if (depth == 8)
			return row[size_t(x) * channels + ch];
		if (depth == 16)
			return row[(size_t(x) * channels + ch) * 2];
		const size_t bit = (size_t(x) * channels + ch) * depth;
		const int v = (row[bit / 8] >> (8 - depth - int(bit % 8))) & ((1 << depth) - 1);
		return ctype == 3 ? v : v * 255 / ((1 << depth) - 1);
	};
	for (uint32_t y = 0; y < h; ++y)
	{
		const uint8_t *row = raw.data() + size_t(y) * (stride + 1) + 1;
		uint8_t *o = out.rgba.data() + size_t(y) * w * 4;
		for (uint32_t x = 0; x < w; ++x, o += 4)
		{
			if (ctype == 3)
			{
				const int i = sample(row, x, 0);
				if (size_t(i) * 3 + 2 < palette.size())
				{
					o[0] = palette[size_t(i) * 3];
					o[1] = palette[size_t(i) * 3 + 1];
					o[2] = palette[size_t(i) * 3 + 2];
				}
				o[3] = size_t(i) < trns.size() ? trns[size_t(i)] : 255;
			}
			else if (channels <= 2)
			{
				o[0] = o[1] = o[2] = uint8_t(sample(row, x, 0));
				o[3] = channels == 2 ? uint8_t(sample(row, x, 1)) : 255;
			}
			else
			{
				for (int c = 0; c < 3; ++c)
					o[c] = uint8_t(sample(row, x, c));
				o[3] = channels == 4 ? uint8_t(sample(row, x, 3)) : 255;
			}
		}
	}
	return true;
}
} // namespace n3d::iris
