// Makes the overview of the global land cover map that the add-on reads for coarse chunks
// (src/landcover.h): each pixel of a level the class most of the pixels under it have, levels at
// 8, 32 and 128 times the source's pixel. Reads the source (a GeoTIFF, 8-bit classes in latitude
// and longitude) once, block row by block row.
// Usage: make_landcover <source.tif> <out overview.bin>
#include "../src/landcover.h"

#include <chrono>
#include <cstdio>

using namespace n3d;

// the class most of `n` values are (ties: the first of them met)
static uint8_t majority(const uint8_t *v, int n, uint16_t *cnt)
{
	uint8_t best = v[0];
	uint16_t most = 0;
	for (int i = 0; i < n; ++i)
		if (++cnt[v[i]] > most)
		{
			most = cnt[v[i]];
			best = v[i];
		}
	for (int i = 0; i < n; ++i)
		cnt[v[i]] = 0;
	return best;
}

struct Level
{
	uint32_t w = 0, h = 0;
	double lon0 = 0, lat0 = 0, deg = 0;
	std::vector<uint8_t> px;
};

// a level from the one below it, `f` times coarser
static Level coarser(const Level &src, uint32_t f)
{
	Level L;
	L.w = src.w / f; L.h = src.h / f; L.lon0 = src.lon0; L.lat0 = src.lat0; L.deg = src.deg * f;
	L.px.resize(size_t(L.w) * L.h);
	std::vector<uint8_t> v(size_t(f) * f);
	uint16_t cnt[256] = {};
	for (uint32_t y = 0; y < L.h; ++y)
		for (uint32_t x = 0; x < L.w; ++x)
		{
			for (uint32_t j = 0; j < f; ++j)
				memcpy(v.data() + size_t(j) * f, src.px.data() + size_t(y * f + j) * src.w + size_t(x) * f, f);
			L.px[size_t(y) * L.w + x] = majority(v.data(), int(f * f), cnt);
		}
	return L;
}

int main(int argc, char **argv)
{
	if (argc < 3)
	{
		printf("usage: make_landcover <source.tif> <out overview.bin>\n");
		return 2;
	}
	setvbuf(stdout, nullptr, _IONBF, 0);
	FILE *f = fopen(argv[1], "rb");
	if (f == nullptr)
	{
		printf("cannot open %s\n", argv[1]);
		return 1;
	}
	const FileRead read = [&](uint64_t at, size_t n, uint8_t *out) {
		return _fseeki64(f, int64_t(at), SEEK_SET) == 0 && fread(out, 1, n, f) == n;
	};
	std::vector<TiffImage> ims;
	std::string why;
	if (!tiff_images(read, ims, why))
	{
		printf("not readable: %s\n", why.c_str());
		return 1;
	}
	for (size_t i = 0; i < ims.size(); ++i)
		printf("image %zu: %llu x %llu, %s %u x %u, %u bits, compression %u, predictor %u, %zu blocks%s, top-left %.6f %.6f, %.9f deg a pixel\n", i,
			(unsigned long long)ims[i].w, (unsigned long long)ims[i].h, ims[i].tile_w ? "tiles" : "strips", ims[i].block_w(), ims[i].block_h(), ims[i].bits,
			ims[i].compression, ims[i].predictor, ims[i].offsets.size(), ims[i].geo ? "" : " (no place on the earth)", ims[i].lon0, ims[i].lat0, ims[i].dlon);
	const TiffImage &im = ims[0];
	if (!im.geo || im.bits != 8 || im.samples != 1)
	{
		printf("not an 8-bit one-band GeoTIFF\n");
		return 1;
	}
	// level 1: 8 x 8 source pixels a pixel, made block row by block row
	const uint32_t F = 8;
	Level l1;
	l1.w = uint32_t(im.w / F); l1.h = uint32_t(im.h / F); l1.lon0 = im.lon0; l1.lat0 = im.lat0; l1.deg = im.dlon * F;
	l1.px.assign(size_t(l1.w) * l1.h, 0);
	const uint32_t bw = im.block_w(), bh = im.block_h();
	const uint64_t across = im.blocks_across(), down = (im.h + bh - 1) / bh;
	std::vector<uint8_t> band(size_t(im.w) * F), block;
	uint32_t band_rows = 0, out_row = 0;
	uint16_t cnt[256] = {};
	std::vector<uint8_t> v(F * F);
	std::vector<uint8_t> rows(size_t(im.w) * bh);
	const auto t0 = std::chrono::steady_clock::now();
	size_t failed = 0, classes[256] = {};
	for (uint64_t by = 0; by < down; ++by)
	{
		const uint32_t nrows = uint32_t(std::min<uint64_t>(bh, im.h - by * bh));
		for (uint64_t bx = 0; bx < across; ++bx)
		{
			const size_t index = size_t(by * across + bx);
			if (!tiff_block(im, index, read, block))
			{
				++failed;
				block.assign(size_t(bw) * bh, 0);
			}
			const uint64_t x0 = bx * bw, nx = std::min<uint64_t>(bw, im.w - x0);
			for (uint32_t r = 0; r < nrows; ++r)
				memcpy(rows.data() + size_t(r) * im.w + x0, block.data() + size_t(r) * bw, size_t(nx));
		}
		for (uint32_t r = 0; r < nrows; ++r)
		{
			memcpy(band.data() + size_t(band_rows) * im.w, rows.data() + size_t(r) * im.w, size_t(im.w));
			if (++band_rows == F)
			{
				band_rows = 0;
				if (out_row < l1.h)
				{
					uint8_t *dst = l1.px.data() + size_t(out_row) * l1.w;
					for (uint32_t x = 0; x < l1.w; ++x)
					{
						for (uint32_t j = 0; j < F; ++j)
							memcpy(v.data() + j * F, band.data() + size_t(j) * im.w + size_t(x) * F, F);
						dst[x] = majority(v.data(), int(F * F), cnt);
						++classes[dst[x]];
					}
				}
				++out_row;
			}
		}
		if (by % 16 == 0)
			printf("  block row %llu of %llu, %.0f s\n", (unsigned long long)by, (unsigned long long)down, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
	}
	printf("level 1: %u x %u, %zu blocks could not be read\n", l1.w, l1.h, failed);
	for (int k = 0; k < 256; ++k)
		if (classes[k])
			printf("  class %3d: %5.2f%%\n", k, 100.0 * double(classes[k]) / double(size_t(l1.w) * l1.h));
	std::vector<Level> levels;
	levels.push_back(std::move(l1));
	levels.push_back(coarser(levels[0], 4));
	levels.push_back(coarser(levels[1], 4));
	fclose(f);

	// written out: the header, each level's tile offsets, the tiles (rows of runs)
	FILE *o = fopen(argv[2], "wb");
	if (o == nullptr)
	{
		printf("cannot write %s\n", argv[2]);
		return 1;
	}
	const uint32_t version = 1, n = uint32_t(levels.size());
	fwrite("N3LC", 1, 4, o);
	fwrite(&version, 4, 1, o);
	fwrite(&n, 4, 1, o);
	std::vector<std::vector<uint64_t>> offs(levels.size());
	std::vector<long long> table_at(levels.size());
	for (size_t l = 0; l < levels.size(); ++l)
	{
		const Level &L = levels[l];
		const uint32_t tx = (L.w + kLcTile - 1) / kLcTile, ty = (L.h + kLcTile - 1) / kLcTile;
		fwrite(&L.w, 4, 1, o); fwrite(&L.h, 4, 1, o);
		fwrite(&L.lon0, 8, 1, o); fwrite(&L.lat0, 8, 1, o); fwrite(&L.deg, 8, 1, o);
		fwrite(&tx, 4, 1, o); fwrite(&ty, 4, 1, o);
		table_at[l] = _ftelli64(o);
		offs[l].assign(size_t(tx) * ty + 1, 0);
		fwrite(offs[l].data(), 8, offs[l].size(), o);
	}
	for (size_t l = 0; l < levels.size(); ++l)
	{
		const Level &L = levels[l];
		const uint32_t tx = (L.w + kLcTile - 1) / kLcTile, ty = (L.h + kLcTile - 1) / kLcTile;
		std::vector<uint8_t> runs;
		for (uint32_t j = 0; j < ty; ++j)
			for (uint32_t i = 0; i < tx; ++i)
			{
				offs[l][size_t(j) * tx + i] = uint64_t(_ftelli64(o));
				runs.clear();
				for (uint32_t r = 0; r < kLcTile; ++r)
				{
					const uint32_t y = j * kLcTile + r;
					uint32_t x = 0;
					while (x < kLcTile)
					{
						const uint32_t gx = i * kLcTile + x;
						const uint8_t c = (y < L.h && gx < L.w) ? L.px[size_t(y) * L.w + gx] : 0;
						uint32_t run = 1;
						while (x + run < kLcTile && run < 256)
						{
							const uint32_t g2 = gx + run;
							const uint8_t c2 = (y < L.h && g2 < L.w) ? L.px[size_t(y) * L.w + g2] : 0;
							if (c2 != c)
								break;
							++run;
						}
						runs.push_back(uint8_t(run - 1));
						runs.push_back(c);
						x += run;
					}
				}
				fwrite(runs.data(), 1, runs.size(), o);
			}
		offs[l].back() = uint64_t(_ftelli64(o));
		printf("level %zu: %u x %u, %.6f deg a pixel, %u x %u tiles\n", l + 1, L.w, L.h, L.deg, tx, ty);
	}
	for (size_t l = 0; l < levels.size(); ++l)
	{
		_fseeki64(o, table_at[l], SEEK_SET);
		fwrite(offs[l].data(), 8, offs[l].size(), o);
	}
	_fseeki64(o, 0, SEEK_END);
	printf("written %s: %.1f MB in %.0f s\n", argv[2], double(_ftelli64(o)) / 1048576.0, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
	fclose(o);
	return 0;
}
