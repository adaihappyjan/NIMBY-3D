// Station boards are baked on the region worker. Both renderers use the same
// opaque RGBA image, including its lettering, contrast tiles and border.
#pragma once
#include "tracks.h"
#include <windows.h>

namespace n3d::board
{
constexpr int width = 512, height = 128, cols = 4, stride = cols * width;
static_assert(kNameSlots == 64 && stride == 2048);

struct Atlas
{
	int rows = 0;
	std::vector<uint8_t> pixels; // mip levels, largest first
	std::vector<uint8_t> pack;   // 256 x 32 per board in the bottom half of the pack atlas
};

inline void badge(uint8_t *cell, const StationIcon &icon, int left, int top, int size)
{
	// White artwork gets a dark tile and dark artwork a light one. Transparent
	// padding stays centred, so rectangular wordmarks keep their proportions.
	unsigned light = 0, weight = 0;
	for (int i = 0; i < StationIcon::side * StationIcon::side * 4; i += 4)
	{
		const uint8_t *p = icon.rgba + i;
		light += ((p[0] + 2 * p[1] + p[2]) / 4) * p[3];
		weight += p[3];
	}
	const int paper = light > weight * 160 ? 26 : 250;
	const int inside = size - 6;
	for (int y = 0; y < size; ++y)
		for (int x = 0; x < size; ++x)
		{
			const int dx = std::max(0, 5 - std::min(x, size - 1 - x));
			const int dy = std::max(0, 5 - std::min(y, size - 1 - y));
			if (dx * dx + dy * dy > 25)
				continue;
			uint8_t *dst = cell + ((top + y) * stride + left + x) * 4;
			const int u = x - 3, v = y - 3;
			if (u < 0 || u >= inside || v < 0 || v >= inside)
			{
				dst[0] = dst[1] = dst[2] = uint8_t(paper);
				continue;
			}
			const int x0 = u * StationIcon::side / inside, y0 = v * StationIcon::side / inside;
			const int x1 = std::max(x0 + 1, (u + 1) * StationIcon::side / inside);
			const int y1 = std::max(y0 + 1, (v + 1) * StationIcon::side / inside);
			int rgb[3] = {};
			for (int sy = y0; sy < y1; ++sy)
				for (int sx = x0; sx < x1; ++sx)
				{
					const uint8_t *p = icon.rgba + (sy * StationIcon::side + sx) * 4;
					for (int c = 0; c < 3; ++c)
						rgb[c] += p[c] * p[3] + paper * (255 - p[3]);
				}
			const int divisor = (x1 - x0) * (y1 - y0) * 255;
			for (int c = 0; c < 3; ++c)
				dst[c] = uint8_t((rgb[c] + divisor / 2) / divisor);
		}
}

// Where a name may go on to a new line: after a space (which is not drawn), after a hyphen, a
// dash or a slash, and between ideographs, but not before a mark that closes or after one that
// opens. (The system's own word breaking is not used: where the system's code page is a
// double-byte one it breaks after any letter that code page has, "Montré" / "al-Nord" on a
// Chinese Windows.)
inline bool breaks_after(wchar_t a, wchar_t b)
{
	const auto ideograph = [](wchar_t c) { return (c >= 0x2E80 && c < 0xD800) || (c >= 0xF900 && c < 0xFB00) || (c >= 0xFF00 && c < 0xFFF0); };
	const auto among = [](wchar_t c, const wchar_t *set) { return c != 0 && wcschr(set, c) != nullptr; };
	if (b == L' ' || among(b, L")]}\x3001\x3002\x3009\x300B\x300D\x300F\x3011\xFF09\xFF0C\xFF0E\xFF1A\xFF1B\xFF01\xFF1F") ||
		among(a, L"([{\x3008\x300A\x300C\x300E\x3010\xFF08"))
		return false;
	if (a == L' ' || among(a, L"-/\x2010\x2013\x2014"))
		return true;
	return ideograph(a) || ideograph(b);
}

struct Line
{
	int from = 0, n = 0; // the letters of the name on it (the spaces at its ends left out)
};

// A name on lines no wider than `room`, each as long as fits (`wide`: how wide letters come out
// in the font). What cannot be broken and does not fit is a line of its own, too wide.
template <typename Wide>
inline std::vector<Line> lines_of(const wchar_t *text, int n, int room, Wide &&wide)
{
	std::vector<Line> out;
	const auto trimmed = [&](int from, int end) {
		while (end > from && text[end - 1] == L' ')
			--end;
		return end - from;
	};
	for (int from = 0; from < n;)
	{
		if (text[from] == L' ')
		{
			++from;
			continue;
		}
		int end = -1; // where the line ends: the last break it fits up to, or the first there is
		for (int e = from + 1; e <= n; ++e)
		{
			if (e < n && !breaks_after(text[e - 1], text[e]))
				continue;
			const bool fits = wide(text + from, trimmed(from, e)) <= room;
			if (fits || end < 0)
				end = e;
			if (!fits)
				break;
		}
		out.push_back({ from, trimmed(from, end) });
		from = end;
	}
	return out;
}

inline void draw(HDC dc, uint8_t *bits, uint8_t *cell, const TrackStation &station, const std::vector<StationIcon> &images)
{
	const int count = int(std::min<size_t>(station.badges.size(), 9));
	const bool below = count >= 3;
	const int size = below ? 46 : (count == 2 ? 66 : 78);
	RECT rect = { 20, 6, width - 20, height - 6 };
	if (below)
		rect.bottom = 69;
	else
		rect.left += count * (size + 8);
	memset(bits, 0, width * height * 4);
	wchar_t text[513];
	const int n = MultiByteToWideChar(CP_UTF8, 0, station.name.data(), int(station.name.size()), text, 512);
	if (n > 0)
	{
		// As large as the board has room for, on one line; a name too long for one line at 28 pixels
		// goes on several, and smaller still while they do not fit. At 20 what has no room is cut
		// short with an ellipsis.
		const int room_w = rect.right - rect.left, room_h = rect.bottom - rect.top;
		for (int h = below ? 48 : 88; h >= 20; h -= 4)
		{
			HFONT font = CreateFontW(-h, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
				CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
			if (!font)
				break;
			const HGDIOBJ previous = SelectObject(dc, font);
			const auto wide = [&](const wchar_t *s, int len) {
				SIZE extent = {};
				GetTextExtentPoint32W(dc, s, len, &extent);
				return int(extent.cx);
			};
			TEXTMETRICW tm = {};
			GetTextMetricsW(dc, &tm);
			const int line = std::max(1, int(tm.tmHeight));
			std::vector<Line> lines = { { 0, n } };
			bool fits = wide(text, n) <= room_w && line <= room_h;
			if (!fits && h <= 28)
			{
				lines = lines_of(text, n, room_w, wide);
				fits = int(lines.size()) * line <= room_h;
				for (const Line &l : lines)
					fits = fits && wide(text + l.from, l.n) <= room_w;
			}
			if (fits || h == 20)
			{
				const int shown = std::min(int(lines.size()), std::max(1, room_h / line));
				const int top = rect.top + (room_h - shown * line) / 2;
				for (int i = 0; i < shown; ++i)
				{
					// (the last line with room takes all that is left of the name, for the ellipsis to say there was more)
					const int len = i + 1 == shown ? n - lines[i].from : lines[i].n;
					RECT r = { rect.left, LONG(top + i * line), rect.right, LONG(top + (i + 1) * line) };
					DrawTextW(dc, text + lines[i].from, len, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
				}
			}
			SelectObject(dc, previous);
			DeleteObject(font);
			if (fits || h == 20)
				break;
		}
		GdiFlush();
	}
	for (int y = 0; y < height; ++y)
		for (int x = 0; x < width; ++x)
		{
			const bool rim = x < 6 || x >= width - 6 || y < 6 || y >= height - 6;
			const int ink = rim ? 255 : bits[(y * width + x) * 4 + 1];
			uint8_t *p = cell + (y * stride + x) * 4;
			p[0] = uint8_t(18 + (224 * ink + 127) / 255);
			p[1] = uint8_t(48 + (194 * ink + 127) / 255);
			p[2] = uint8_t(107 + (130 * ink + 127) / 255);
			p[3] = 255;
		}
	const int first = below ? (width - count * (size + 6) + 6) / 2 : 18;
	for (int i = 0; i < count; ++i)
		if (station.badges[i] < images.size())
			badge(cell, images[station.badges[i]], first + i * (size + 6), below ? 71 : (height - size) / 2, size);
}

inline void render(const TrackGraph &graph, const std::vector<int32_t> &stations, Atlas &out)
{
	out = {};
	if (stations.empty())
		return;
	// Only allocate rows in use. Stop before any mip combines neighbouring signs.
	const int count = int(std::min(stations.size(), kNameSlots));
	int rows = 1;
	while (rows * cols < count)
		rows *= 2;
	out.rows = rows;
	const size_t bytes = size_t(stride) * height * rows * 4;
	out.pixels.reserve(bytes * 4 / 3);
	out.pixels.resize(bytes);
	BITMAPINFO bi = {};
	bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bi.bmiHeader.biWidth = width;
	bi.bmiHeader.biHeight = -height;
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	HDC dc = CreateCompatibleDC(nullptr);
	void *bits = nullptr;
	HBITMAP bitmap = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
	if (bitmap && bits)
	{
		const HGDIOBJ old = SelectObject(dc, bitmap);
		SetBkMode(dc, TRANSPARENT);
		SetTextColor(dc, RGB(255, 255, 255));
		for (int slot = 0; slot < count; ++slot)
		{
			const int32_t id = stations[slot];
			if (id < 0 || size_t(id) >= graph.stations.size())
				continue;
			const size_t at = (slot / cols * height * stride + slot % cols * width) * 4;
			draw(dc, static_cast<uint8_t *>(bits), out.pixels.data() + at, graph.stations[id], graph.station_icons);
		}
		SelectObject(dc, old);
	}
	if (bitmap)
		DeleteObject(bitmap);
	if (dc)
		DeleteDC(dc);
	if (!bits)
	{
		out = {};
		return;
	}
	size_t from = 0;
	for (int w = stride, h = height * rows; w > cols * 8; w /= 2, h /= 2)
	{
		const size_t to = out.pixels.size();
		out.pixels.resize(to + size_t(w) * h);
		for (int y = 0; y < h / 2; ++y)
			for (int x = 0; x < w / 2; ++x)
			{
				const uint8_t *p = out.pixels.data() + from + (y * w + x) * 8;
				uint8_t *q = out.pixels.data() + to + (y * (w / 2) + x) * 4;
				for (int c = 0; c < 4; ++c)
					q[c] = uint8_t((p[c] + p[c+4] + p[c+4*w] + p[c+4*w+4] + 2) / 4);
			}
		from = to;
	}
	// The pack has 1024 x 512 texels free. Halve mip one's vertical resolution.
	out.pack.resize(bytes / 8);
	const uint8_t *half = out.pixels.data() + bytes;
	for (int y = 0; y < rows * 32; ++y)
		for (int x = 0; x < 1024 * 4; ++x)
		{
			const size_t i = size_t(y) * 2 * 4096 + x;
			out.pack[size_t(y) * 4096 + x] = uint8_t((half[i] + half[i + 4096] + 1) / 2);
		}
}
} // namespace n3d::board
