// The ground as the game's map draws it, drawn by the add-on itself into textures that are
// fixed to the world, the way a block game keeps its land in chunks.
//
// Before this the ground was the picture the game had just drawn for its 2D view, laid on the
// terrain, and around it patches remembered from earlier frames. What the game draws depends
// on its zoom (features fade in and out, lines keep a width in pixels), and the remembered
// patches were stamped at whatever zoom the player had at the time: the land looked different
// near and far, and different again after every move.
//
// Now the land is a quadtree of square chunks on the map's own tile grid, zoom 2 to 19. A
// chunk is 512 x 512 texels (and a margin of 8 all round, for filtering across its edge),
// drawn on a background thread from the same vector tiles (resources/maps/osm400.pmtiles)
// with the same style file (resources/styles/mod.txt) the game uses, read at one fixed zoom.
// A chunk is drawn once and looks the same from wherever it is seen; only how much detail is
// shown changes with distance, as mip levels do. The view picks the chunks it needs, nearest
// first, and keeps them while they are used: land loads in around the view and stays as it
// was. The terrain is a patch of grid per chunk, its heights taken at fixed points of the
// world, so hills keep their shape as the view moves.
//
// Pure C++ (no Direct3D) so all of it can be tested offline; addon.cpp uploads and draws.
#pragma once
#include <algorithm>
#include <atomic>
#include <functional>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "landcover.h"
#include "landmat.h"
#include "tiles.h"
#include "view3d.h"

namespace n3d
{
constexpr int kChunkTexels = 512;                                 // a chunk's own texels along a side
constexpr int kChunkMargin = 8;                                   // drawn beyond its edges, so filtering finds the neighbour
constexpr int kChunkSide = kChunkTexels + 2 * kChunkMargin;       // 528
constexpr int kChunkMips = 10;                                    // 528 down to 1
constexpr int kGroundMinZ = 2, kGroundMaxZ = 19, kGroundLevels = kGroundMaxZ - kGroundMinZ + 1;
constexpr int kGroundWindow = 64;                                 // chunks along a side of a level's page table
constexpr int kGroundCells = 32;                                  // grid cells along a side of a chunk's terrain
constexpr int kGroundHeightSide = kGroundCells + 3;               // its heights: 33 grid lines and one more all round
constexpr double kGroundRefZoom = 16.0;                           // the zoom at which the style's fades are read
constexpr float kGroundBackground[3] = { 214.f / 255.f, 215.f / 255.f, 205.f / 255.f }; // the game's land where nothing is mapped

// ---------------------------------------------------------------- the style file
struct GColor { float r = 0, g = 0, b = 0, a = 0; };

namespace gdetail
{
inline std::string trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
		++a;
	while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
		--b;
	return s.substr(a, b - a);
}
inline std::vector<std::string> split_list(const std::string &s)
{
	std::vector<std::string> out;
	size_t a = 0;
	for (;;)
	{
		const size_t c = s.find(',', a);
		const std::string part = trim(s.substr(a, c == std::string::npos ? std::string::npos : c - a));
		if (!part.empty())
			out.push_back(part);
		if (c == std::string::npos)
			break;
		a = c + 1;
	}
	return out;
}
inline bool number(const std::string &s, double &v)
{
	const std::string t = trim(s);
	if (t.empty())
		return false;
	char *end = nullptr;
	v = strtod(t.c_str(), &end);
	return end != t.c_str();
}
inline float hue(float p, float q, float t)
{
	if (t < 0) t += 1;
	if (t > 1) t -= 1;
	if (t < 1.f / 6) return p + (q - p) * 6 * t;
	if (t < 0.5f) return q;
	if (t < 2.f / 3) return p + (q - p) * (2.f / 3 - t) * 6;
	return p;
}
} // namespace gdetail

// hsl(h, s%, l%), rgb(r, g, b), #rrggbb or #rrggbbaa
inline bool parse_color(const std::string &text, GColor &c)
{
	const std::string s = gdetail::trim(text);
	if (!s.empty() && s[0] == '#')
	{
		if (s.size() != 7 && s.size() != 9)
			return false;
		unsigned v[4] = { 0, 0, 0, 255 };
		for (size_t i = 0; i * 2 + 1 < s.size(); ++i)
		{
			char hex[3] = { s[1 + i * 2], s[2 + i * 2], 0 };
			char *end = nullptr;
			v[i] = unsigned(strtoul(hex, &end, 16));
			if (end != hex + 2)
				return false;
		}
		c = { v[0] / 255.f, v[1] / 255.f, v[2] / 255.f, v[3] / 255.f };
		return true;
	}
	const size_t open = s.find('('), close = s.rfind(')');
	if (open == std::string::npos || close == std::string::npos || close < open)
		return false;
	const std::string fn = gdetail::trim(s.substr(0, open));
	const std::vector<std::string> args = gdetail::split_list(s.substr(open + 1, close - open - 1));
	double a[3];
	if (args.size() < 3 || !gdetail::number(args[0], a[0]) || !gdetail::number(args[1], a[1]) || !gdetail::number(args[2], a[2]))
		return false;
	if (fn == "rgb")
	{
		c = { float(a[0] / 255.0), float(a[1] / 255.0), float(a[2] / 255.0), 1.f };
		return true;
	}
	if (fn == "hsl")
	{
		const float h = float(a[0] / 360.0), sat = float(a[1] / 100.0), l = float(a[2] / 100.0);
		if (sat <= 0)
		{
			c = { l, l, l, 1.f };
			return true;
		}
		const float q = l < 0.5f ? l * (1 + sat) : l + sat - l * sat, p = 2 * l - q;
		c = { gdetail::hue(p, q, h + 1.f / 3), gdetail::hue(p, q, h), gdetail::hue(p, q, h - 1.f / 3), 1.f };
		return true;
	}
	return false;
}

// "9, 10%, 14, 100%": from 10% at zoom 9 to all of it at 14; or one share for every zoom
inline bool parse_opacity(const std::string &text, double zoom, float &out)
{
	const std::vector<std::string> v = gdetail::split_list(text);
	double n = 0;
	if (v.size() == 1)
	{
		if (!gdetail::number(v[0], n))
			return false;
		out = float(n / 100.0);
		return true;
	}
	if (v.size() < 2 || v.size() % 2 != 0)
		return false;
	std::vector<std::pair<double, double>> stops;
	for (size_t i = 0; i + 1 < v.size(); i += 2)
	{
		double z = 0, o = 0;
		if (!gdetail::number(v[i], z) || !gdetail::number(v[i + 1], o))
			return false;
		stops.emplace_back(z, o / 100.0);
	}
	if (zoom <= stops.front().first)
		out = float(stops.front().second);
	else if (zoom >= stops.back().first)
		out = float(stops.back().second);
	else
		for (size_t i = 0; i + 1 < stops.size(); ++i)
			if (zoom >= stops[i].first && zoom <= stops[i + 1].first)
			{
				const double t = (zoom - stops[i].first) / std::max(1e-9, stops[i + 1].first - stops[i].first);
				out = float(stops[i].second + (stops[i + 1].second - stops[i].second) * t);
				break;
			}
	return true;
}

// The mesh patterns (mesh/crpN.png) are light greys a few percent below white, multiplied
// into the fill: drawn here as their average.
inline float pattern_shade(const std::string &texture)
{
	static const float shade[17] = { 0.9951f, 0.9902f, 0.9804f, 0.95f, 0.9804f, 0.9804f, 0.9902f, 0.9902f, 0.9902f, 0.9951f, 0.975f, 0.975f, 0.9853f, 0.9828f, 0.9812f, 0.9812f, 0.95f };
	const size_t p = texture.find("crp");
	if (p == std::string::npos)
		return 1.f;
	const int n = atoi(texture.c_str() + p + 3);
	return n >= 0 && n < 17 ? shade[n] : 1.f;
}

struct GCond
{
	int op = 0; // 0 "and k = v, ...": one of them; 1 "and not k = v, ...": none of them; 2 "or k = v, ...": these "or" lines together, any one
	std::string key;
	std::vector<std::string> values;
};

struct GPass
{
	bool has_phys = false, has_px = false, has_color = false, has_texture = false;
	float phys_m = 0, px = 0;
	GColor color;
	bool dashed = false;
};

struct GRule
{
	bool line = false;
	std::string layer;
	std::vector<GCond> conds;
	// what this rule sets; of all the rules a feature matches, later ones override earlier ones
	bool has_color = false, has_opacity = false, has_texture = false, has_layer = false;
	GColor color;
	float opacity = 1, shade = 1;
	int gameplay_layer = 0;
	GPass pass[2];
};

struct GStyle
{
	std::vector<std::pair<std::string, int>> order; // [SourceLayerOrder]
	std::vector<GRule> rules;
	GColor building{ 202 / 255.f, 181 / 255.f, 140 / 255.f, 1.f };
	// built-up land drawn from a tile too coarse to hold buildings: the tone its buildings and
	// streets give it closer in (matched against chunks drawn from the finer tiles)
	GColor built_tint{ 184 / 255.f, 179 / 255.f, 135 / 255.f, 1.f };
	float built_share = 0.69f;

	int order_of(const std::string &layer) const
	{
		for (const auto &o : order)
			if (o.first == layer)
				return o.second;
		return -1;
	}

	bool parse(const char *text, size_t n)
	{
		order.clear();
		rules.clear();
		std::string section;
		GRule *rule = nullptr;
		size_t a = 0;
		while (a < n)
		{
			size_t b = a;
			while (b < n && text[b] != '\n')
				++b;
			std::string line = gdetail::trim(std::string(text + a, b - a));
			a = b + 1;
			if (line.empty() || line[0] == ';' || line[0] == '#')
				continue;
			if (line[0] == '[')
			{
				const size_t e = line.find(']');
				section = line.substr(1, e == std::string::npos ? std::string::npos : e - 1);
				rule = nullptr;
				if (section == "StyleMesh" || section == "StyleLine")
				{
					rules.emplace_back();
					rule = &rules.back();
					rule->line = section == "StyleLine";
				}
				continue;
			}
			const size_t eq = line.find('=');
			if (eq == std::string::npos)
				continue;
			std::string key = gdetail::trim(line.substr(0, eq));
			const std::string value = gdetail::trim(line.substr(eq + 1));
			if (section == "SourceLayerOrder")
			{
				order.emplace_back(key, atoi(value.c_str()));
				continue;
			}
			if (rule == nullptr)
				continue;
			// conditions: "and key", "and not key", "or key"
			int op = -1;
			if (key.compare(0, 8, "and not ") == 0) { op = 1; key = gdetail::trim(key.substr(8)); }
			else if (key.compare(0, 4, "and ") == 0) { op = 0; key = gdetail::trim(key.substr(4)); }
			else if (key.compare(0, 3, "or ") == 0) { op = 2; key = gdetail::trim(key.substr(3)); }
			if (op >= 0)
			{
				GCond c;
				c.op = op;
				c.key = key;
				c.values = gdetail::split_list(value);
				rule->conds.push_back(c);
				continue;
			}
			if (key == "source_layer")
				rule->layer = value;
			else if (key == "color")
				rule->has_color = parse_color(value, rule->color);
			else if (key == "opacity")
				rule->has_opacity = parse_opacity(value, kGroundRefZoom, rule->opacity);
			else if (key == "texture")
			{
				rule->has_texture = true;
				rule->shade = pattern_shade(value);
			}
			else if (key == "gameplay_layer")
			{
				rule->has_layer = true;
				rule->gameplay_layer = atoi(value.c_str());
			}
			else if ((key.compare(0, 5, "pass1") == 0 || key.compare(0, 5, "pass2") == 0) && key.size() > 6)
			{
				GPass &p = rule->pass[key[4] == '1' ? 0 : 1];
				const std::string what = key.substr(6);
				double v = 0;
				if (what == "half_stroke_phys_mm" && gdetail::number(value, v)) { p.has_phys = true; p.phys_m = float(v / 1000.0); }
				else if (what == "half_stroke_px_dec" && gdetail::number(value, v)) { p.has_px = true; p.px = float(v / 10.0); }
				else if (what == "color") p.has_color = parse_color(value, p.color);
				else if (what == "texture") { p.has_texture = true; p.dashed = value.find("dash") != std::string::npos; }
			}
		}
		for (const GRule &r : rules)
			if (!r.line && r.layer == "building" && r.has_color && r.conds.empty())
				building = r.color;
		return !order.empty() && !rules.empty();
	}
};

// ---------------------------------------------------------------- what a tile gives to draw
// One thing to draw from a feature of a tile: its fill, or one pass of its line.
struct GItem
{
	uint32_t feature = 0;
	uint16_t layer = 0;
	uint8_t order = 0;    // its source layer's place in [SourceLayerOrder]
	uint8_t phase = 0;    // 0 fills; lines after them, level by level, pass 1 of all, then pass 2 of all
	uint8_t dashed = 0, water = 0;
	float area = 0;       // of its bounding box: of fills in one layer group, larger ones are drawn first
	float r = 0, g = 0, b = 0, a = 0; // colour, opacity folded in
	float half_m = 0;     // lines: half the width, real metres
	int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0; // bounding box, tile units
};

// A decoded tile and its items.
struct GSource
{
	int z = 0;
	uint32_t x = 0, y = 0;
	std::vector<VtLayer> layers;
	std::vector<GItem> items;
};

namespace gdetail
{
// One condition of a rule, worked out for one layer of one tile.
struct Matcher
{
	int op = 0;
	const VtColumn *col = nullptr;
	std::vector<uint8_t> text_ok; // per entry of the column's dictionary
	std::vector<double> nums;
	bool hit(size_t f) const
	{
		if (col == nullptr)
			return false;
		if (col->kind == VtColumn::text)
		{
			if (f >= col->ref.size() || col->ref[f] < 0 || size_t(col->ref[f]) >= text_ok.size())
				return false;
			return text_ok[size_t(col->ref[f])] != 0;
		}
		if (f >= col->num.size() || std::isnan(col->num[f]))
			return false;
		for (double v : nums)
			if (std::fabs(col->num[f] - v) < 1e-9)
				return true;
		return false;
	}
};
} // namespace gdetail

inline void prepare_source(const GStyle &st, GSource &src)
{
	src.items.clear();
	for (size_t li = 0; li < src.layers.size(); ++li)
	{
		const VtLayer &L = src.layers[li];
		const int order = st.order_of(L.name);
		if (order < 0)
			continue;
		struct Bound { const GRule *rule; std::vector<gdetail::Matcher> m; };
		std::vector<Bound> rules;
		for (const GRule &r : st.rules)
		{
			if (r.layer != L.name)
				continue;
			Bound b;
			b.rule = &r;
			for (const GCond &c : r.conds)
			{
				gdetail::Matcher m;
				m.op = c.op;
				m.col = L.column(c.key.c_str());
				if (m.col != nullptr)
				{
					if (m.col->kind == VtColumn::text)
					{
						m.text_ok.assign(m.col->dict.size(), 0);
						for (size_t d = 0; d < m.col->dict.size(); ++d)
							for (const std::string &v : c.values)
								if (m.col->dict[d] == v)
									m.text_ok[d] = 1;
					}
					else
						for (const std::string &v : c.values)
						{
							double x = 0;
							if (gdetail::number(v, x))
								m.nums.push_back(x);
						}
				}
				b.m.push_back(std::move(m));
			}
			rules.push_back(std::move(b));
		}
		if (rules.empty())
			continue;
		// the land's own covers that get a colour of their own (landmat.h): per key, which
		// entries of its column's dictionary are its values
		struct KeyMatch { const LandKey *k; const VtColumn *col; std::vector<uint8_t> ok; };
		std::vector<KeyMatch> keys;
		for (const LandKey &k : kLandKeys)
		{
			if (L.name != k.layer)
				continue;
			const VtColumn *col = L.column(k.column);
			if (col == nullptr || col->kind != VtColumn::text)
				continue;
			KeyMatch km{ &k, col, std::vector<uint8_t>(col->dict.size(), 0) };
			for (size_t d = 0; d < col->dict.size(); ++d)
				km.ok[d] = land_key_has(k, col->dict[d].data(), col->dict[d].size()) ? 1 : 0;
			keys.push_back(std::move(km));
		}
		for (size_t f = 0; f < L.features.size(); ++f)
		{
			const VtFeature &F = L.features[f];
			const bool poly = F.type == 2 || F.type == 5, line = F.type == 1 || F.type == 4;
			if ((!poly && !line) || F.xy.size() < 4)
				continue;
			// what the matching rules set, later over earlier
			GColor color;
			bool has_color = false;
			float opacity = 1, shade = 1;
			int glayer = 0;
			GPass pass[2];
			bool any = false;
			for (const Bound &b : rules)
			{
				if (b.rule->line != line)
					continue;
				bool ok = true, any_or = false, or_hit = false;
				for (const gdetail::Matcher &m : b.m)
				{
					const bool h = m.hit(f);
					if (m.op == 0 && !h) ok = false;
					else if (m.op == 1 && h) ok = false;
					else if (m.op == 2) { any_or = true; or_hit = or_hit || h; }
					if (!ok)
						break;
				}
				if (!ok || (any_or && !or_hit))
					continue;
				any = true;
				const GRule &r = *b.rule;
				if (r.has_color) { color = r.color; has_color = true; }
				if (r.has_opacity) opacity = r.opacity;
				if (r.has_texture) shade = r.shade;
				if (r.has_layer) glayer = r.gameplay_layer;
				for (int p = 0; p < 2; ++p)
				{
					const GPass &q = r.pass[p];
					if (q.has_phys) { pass[p].has_phys = true; pass[p].phys_m = q.phys_m; }
					if (q.has_px) { pass[p].has_px = true; pass[p].px = q.px; }
					if (q.has_color) { pass[p].has_color = true; pass[p].color = q.color; }
					if (q.has_texture) { pass[p].has_texture = true; pass[p].dashed = q.dashed; }
				}
			}
			if (!any)
				continue;
			const LandKey *key = nullptr;
			for (const KeyMatch &km : keys)
				if (f < km.col->ref.size() && km.col->ref[f] >= 0 && size_t(km.col->ref[f]) < km.ok.size() && km.ok[size_t(km.col->ref[f])] != 0)
				{
					key = km.k;
					break;
				}
			GItem it;
			it.feature = uint32_t(f);
			it.layer = uint16_t(li);
			it.order = uint8_t(order);
			it.water = L.name == "water" || L.name == "waterway";
			int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
			for (size_t i = 0; i + 1 < F.xy.size(); i += 2)
			{
				x0 = std::min(x0, F.xy[i]); x1 = std::max(x1, F.xy[i]);
				y0 = std::min(y0, F.xy[i + 1]); y1 = std::max(y1, F.xy[i + 1]);
			}
			it.x0 = x0; it.y0 = y0; it.x1 = x1; it.y1 = y1;
			it.area = float(double(x1 - x0) * double(y1 - y0));
			if (poly)
			{
				const float a = color.a * opacity;
				if (!has_color || a <= 0.004f)
					continue;
				it.phase = 0;
				it.r = color.r * shade; it.g = color.g * shade; it.b = color.b * shade; it.a = a;
				if (key != nullptr)
				{
					it.r = key->r; it.g = key->g; it.b = key->b;
				}
				src.items.push_back(it);
				continue;
			}
			if (glayer >= 5)
				continue; // boundaries: the game draws them with the labels, not on the land
			const int lv = glayer < -1 ? 0 : (glayer > 1 ? 2 : glayer + 1);
			for (int p = 0; p < 2; ++p)
			{
				const GPass &q = pass[p];
				const float a = q.color.a * opacity;
				if (!q.has_color || a <= 0.004f || !q.has_phys || q.phys_m <= 0)
					continue; // drawn in pixels only (or not at all): nothing of it belongs to the land
				GItem li2 = it;
				li2.phase = uint8_t(1 + lv * 2 + p);
				li2.r = q.color.r; li2.g = q.color.g; li2.b = q.color.b; li2.a = a;
				if (key != nullptr && key->lines && p == 0)
				{
					li2.r = key->r; li2.g = key->g; li2.b = key->b;
				}
				li2.half_m = q.phys_m;
				li2.dashed = q.dashed ? 1 : 0;
				li2.area = 0;
				src.items.push_back(li2);
			}
		}
	}
}

// ---------------------------------------------------------------- drawing a chunk
// Exact antialiased coverage, by accumulating each edge's signed area into the texels it
// crosses and summing along the row (the method of font-rs). Shapes are drawn one after the
// other into the accumulator and laid onto the picture together: overlapping shapes of one
// thing (the pieces of a line, the polygons of a multipolygon) cover a texel once.
class GCanvas
{
public:
	static constexpr int S = kChunkSide, P = kChunkSide + 2;
	std::vector<float> rgb, wat, acc;
	std::vector<int> lo, hi;
	int ylo = S, yhi = -1;

	GCanvas() : rgb(size_t(S) * S * 3), wat(size_t(S) * S), acc(size_t(S) * P, 0.f), lo(S, P), hi(S, -1) {}

	void clear(float r, float g, float b)
	{
		for (size_t i = 0; i < size_t(S) * S; ++i)
		{
			rgb[i * 3] = r; rgb[i * 3 + 1] = g; rgb[i * 3 + 2] = b;
			wat[i] = 0;
		}
	}

	// One edge, texel coordinates (y down). Parts left or right of the picture still count, as
	// edges along its border: what lies to their right is inside.
	void edge(double ax, double ay, double bx, double by, float sign)
	{
		if (ay == by || (ay < 0 && by < 0) || (ay >= S && by >= S))
			return;
		double ts[4] = { 0, 1, 1, 1 };
		int nt = 1;
		for (double xb : { 0.0, double(S) })
			if ((ax < xb) != (bx < xb))
			{
				const double t = (xb - ax) / (bx - ax);
				if (t > 0 && t < 1)
					ts[nt++] = t;
			}
		ts[nt++] = 1;
		std::sort(ts, ts + nt);
		for (int i = 0; i + 1 < nt; ++i)
		{
			const double t0 = ts[i], t1 = ts[i + 1];
			if (t1 <= t0)
				continue;
			const double px0 = ax + (bx - ax) * t0, py0 = ay + (by - ay) * t0, px1 = ax + (bx - ax) * t1, py1 = ay + (by - ay) * t1;
			raw(float(std::clamp(px0, 0.0, double(S))), float(py0), float(std::clamp(px1, 0.0, double(S))), float(py1), sign);
		}
	}

	// A closed ring of points (x, y, x, y, ...), in the given turning sense.
	void ring(const std::vector<double> &p, float sign)
	{
		const size_t n = p.size() / 2;
		for (size_t i = 0; i < n; ++i)
		{
			const size_t j = i + 1 < n ? i + 1 : 0;
			edge(p[i * 2], p[i * 2 + 1], p[j * 2], p[j * 2 + 1], sign);
		}
	}

	// A stroke of half width `hw` along a run of points: a box per segment, and a disc at each
	// bend (and at the ends, if `caps`) where the line is wide enough for the bend to show.
	void stroke(const double *xy, size_t n, double hw, bool caps)
	{
		if (n < 2 || hw <= 0)
			return;
		const bool joins = hw >= 0.6;
		for (size_t i = 0; i + 1 < n; ++i)
		{
			const double ax = xy[i * 2], ay = xy[i * 2 + 1], bx = xy[i * 2 + 2], by = xy[i * 2 + 3];
			if (std::max(ax, bx) < -hw || std::min(ax, bx) > S + hw || std::max(ay, by) < -hw || std::min(ay, by) > S + hw)
				continue;
			const double dx = bx - ax, dy = by - ay, len = std::sqrt(dx * dx + dy * dy);
			if (len < 1e-9)
				continue;
			const double nx = -dy / len * hw, ny = dx / len * hw;
			edge(ax + nx, ay + ny, bx + nx, by + ny, 1.f);
			edge(bx + nx, by + ny, bx - nx, by - ny, 1.f);
			edge(bx - nx, by - ny, ax - nx, ay - ny, 1.f);
			edge(ax - nx, ay - ny, ax + nx, ay + ny, 1.f);
			if (joins && (i > 0 || caps))
				disc(ax, ay, hw);
		}
		if (joins && caps)
			disc(xy[n * 2 - 2], xy[n * 2 - 1], hw);
	}

	// The same, in dashes: on for half of every `period`, carried on from one run to the next
	// (`d` holds where the pattern is).
	struct Dash { bool on = true; double left = -1; };
	void dashed(const double *xy, size_t n, double hw, double period, Dash &d)
	{
		if (d.left < 0)
			d.left = period * 0.5;
		std::vector<double> piece;
		for (size_t i = 0; i + 1 < n; ++i)
		{
			const double ax = xy[i * 2], ay = xy[i * 2 + 1], bx = xy[i * 2 + 2], by = xy[i * 2 + 3];
			const double len = std::sqrt((bx - ax) * (bx - ax) + (by - ay) * (by - ay));
			if (len < 1e-9)
				continue;
			double at = 0, rest = len;
			while (rest > 1e-9)
			{
				const double step = std::min(rest, d.left);
				if (d.on)
				{
					const double t0 = at / len, t1 = std::min(1.0, (at + step) / len);
					if (piece.empty())
						piece.insert(piece.end(), { ax + (bx - ax) * t0, ay + (by - ay) * t0 });
					piece.insert(piece.end(), { ax + (bx - ax) * t1, ay + (by - ay) * t1 });
				}
				at += step;
				rest -= step;
				d.left -= step;
				if (d.left <= 1e-9)
				{
					// the end of a dash or of a gap
					if (d.on && piece.size() >= 4)
						stroke(piece.data(), piece.size() / 2, hw, false);
					piece.clear();
					d.on = !d.on;
					d.left = period * 0.5;
				}
			}
		}
		if (piece.size() >= 4)
			stroke(piece.data(), piece.size() / 2, hw, false);
	}

	void disc(double cx, double cy, double r)
	{
		if (cx < -r || cx > S + r || cy < -r || cy > S + r)
			return;
		const int k = std::clamp(int(r * 2) + 6, 6, 20);
		double px = cx + r, py = cy;
		for (int i = 1; i <= k; ++i)
		{
			const double a = -6.283185307179586 * i / k; // the same turning sense as the boxes
			const double qx = cx + r * std::cos(a), qy = cy + r * std::sin(a);
			edge(px, py, qx, qy, 1.f);
			px = qx; py = qy;
		}
	}

	bool empty() const { return yhi < ylo; }

	// Forgets whatever was accumulated and not yet laid (a chunk whose drawing was cut short by an
	// exception left it there, and the next chunk would have laid it as its own).
	void discard() noexcept
	{
		std::fill(acc.begin(), acc.end(), 0.f);
		std::fill(lo.begin(), lo.end(), P);
		std::fill(hi.begin(), hi.end(), -1);
		ylo = S;
		yhi = -1;
	}

	// Lays what was accumulated onto the picture in a colour (`a`: its opacity), within the
	// rectangle `clip` (x0, y0, x1, y1), and clears it.
	void lay(float r, float g, float b, float a, float water, const int clip[4])
	{
		for (int y = ylo; y <= yhi; ++y)
		{
			if (hi[y] < lo[y])
				continue;
			float *row = acc.data() + size_t(y) * P;
			float s = 0;
			const int x1 = std::min(hi[y], P - 1);
			const bool rows_in = y >= clip[1] && y < clip[3];
			for (int x = lo[y]; x <= x1; ++x)
			{
				s += row[x];
				row[x] = 0;
				if (x >= S || !rows_in || x < clip[0] || x >= clip[2])
					continue;
				const float cov = std::min(1.f, std::fabs(s)) * a;
				if (cov <= 1.f / 2048)
					continue;
				float *p = rgb.data() + (size_t(y) * S + size_t(x)) * 3;
				p[0] += (r - p[0]) * cov; p[1] += (g - p[1]) * cov; p[2] += (b - p[2]) * cov;
				float &q = wat[size_t(y) * S + size_t(x)];
				q += (water - q) * cov;
			}
			lo[y] = P;
			hi[y] = -1;
		}
		ylo = S;
		yhi = -1;
	}

private:
	void raw(float x0, float y0, float x1, float y1, float dir)
	{
		if (y0 == y1)
			return;
		if (y0 > y1)
		{
			std::swap(x0, x1);
			std::swap(y0, y1);
			dir = -dir;
		}
		const float dxdy = (x1 - x0) / (y1 - y0);
		float x = x0;
		int ys = 0;
		if (y0 < 0)
			x -= y0 * dxdy;
		else
			ys = int(y0);
		const int ye = std::min(S, int(std::ceil(y1)));
		const float fs = float(S);
		for (int y = ys; y < ye; ++y)
		{
			float *row = acc.data() + size_t(y) * P;
			const float dy = std::min(float(y + 1), y1) - std::max(float(y), y0);
			x = std::clamp(x, 0.f, fs);
			const float xn = std::clamp(x + dxdy * dy, 0.f, fs);
			const float d = dy * dir;
			const float xa = std::min(x, xn), xb = std::max(x, xn);
			const float xaf = std::floor(xa);
			const int xai = int(xaf);
			const float xbc = std::ceil(xb);
			const int xbi = int(xbc);
			if (xbi <= xai + 1)
			{
				const float xmf = 0.5f * (x + xn) - xaf;
				row[xai] += d - d * xmf;
				row[xai + 1] += d * xmf;
				lo[y] = std::min(lo[y], xai);
				hi[y] = std::max(hi[y], xai + 1);
			}
			else
			{
				const float s = 1.f / (xb - xa);
				const float x0f = xa - xaf;
				const float a0 = 0.5f * s * (1 - x0f) * (1 - x0f);
				const float x1f = xb - xbc + 1;
				const float am = 0.5f * s * x1f * x1f;
				row[xai] += d * a0;
				if (xbi == xai + 2)
					row[xai + 1] += d * (1 - a0 - am);
				else
				{
					const float a1 = s * (1.5f - x0f);
					row[xai + 1] += d * (a1 - a0);
					for (int xi = xai + 2; xi < xbi - 1; ++xi)
						row[xi] += d * s;
					const float a2 = a1 + float(xbi - xai - 3) * s;
					row[xbi - 1] += d * (1 - a2 - am);
				}
				row[xbi] += d * am;
				lo[y] = std::min(lo[y], xai);
				hi[y] = std::max(hi[y], xbi);
			}
			x = xn;
		}
		if (ye > ys)
		{
			ylo = std::min(ylo, ys);
			yhi = std::max(yhi, ye - 1);
		}
	}
};

// A grey mask of the map's built-up areas (resources/maps/built400.pmtiles, down to zoom 12):
// where a chunk is drawn from a tile too coarse to hold buildings, the built-up land is given
// the tone its buildings give it closer in.
struct GBuilt
{
	int z = -1;
	uint32_t x = 0, y = 0;
	int w = 0, h = 0;
	std::vector<uint8_t> px;
};

// 1, 2, 4 or 8-bit greyscale PNG, not interlaced, as bytes 0..255.
inline bool decode_png_gray8(const uint8_t *d, size_t n, std::vector<uint8_t> &out, int &w, int &h)
{
	static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
	if (n < 8 + 25 || memcmp(d, sig, 8) != 0)
		return false;
	const auto be32 = [](const uint8_t *p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; };
	std::vector<uint8_t> idat, raw;
	int depth = 0;
	w = h = 0;
	size_t p = 8;
	while (p + 12 <= n)
	{
		const uint32_t len = be32(d + p);
		const uint8_t *type = d + p + 4;
		if (p + 12 + size_t(len) > n)
			return false;
		const uint8_t *body = d + p + 8;
		if (memcmp(type, "IHDR", 4) == 0)
		{
			if (len < 13 || body[9] != 0 || body[12] != 0)
				return false;
			depth = body[8];
			w = int(be32(body));
			h = int(be32(body + 4));
			if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || (depth != 1 && depth != 2 && depth != 4 && depth != 8))
				return false;
		}
		else if (memcmp(type, "IDAT", 4) == 0)
			idat.insert(idat.end(), body, body + len);
		else if (memcmp(type, "IEND", 4) == 0)
			break;
		p += 12 + size_t(len);
	}
	if (depth == 0 || idat.empty())
		return false;
	const size_t stride = (size_t(w) * size_t(depth) + 7) / 8;
	if (!inflate_any(idat.data(), idat.size(), raw) || raw.size() < (stride + 1) * size_t(h))
		return false;
	out.resize(size_t(w) * h);
	std::vector<uint8_t> prev(stride, 0), cur(stride);
	const int bpp = 1; // bytes per pixel for the filters: 1 for every grey depth up to 8
	for (int y = 0; y < h; ++y)
	{
		const uint8_t *row = raw.data() + size_t(y) * (stride + 1);
		const uint8_t filter = row[0];
		++row;
		for (size_t i = 0; i < stride; ++i)
		{
			const int a = i >= size_t(bpp) ? cur[i - bpp] : 0, b = prev[i], c = i >= size_t(bpp) ? prev[i - bpp] : 0;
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
		const int maxv = (1 << depth) - 1;
		for (int x = 0; x < w; ++x)
		{
			const size_t bit = size_t(x) * size_t(depth);
			const int v = (cur[bit / 8] >> (8 - depth - int(bit % 8))) & maxv;
			out[size_t(y) * w + x] = uint8_t(v * 255 / maxv);
		}
		prev.swap(cur);
	}
	return true;
}

// A chunk's tile coordinates and zoom.
struct GroundChunk
{
	int z = 0;
	uint32_t x = 0, y = 0;
	uint64_t key() const { return (uint64_t(uint32_t(z)) << 58) | (uint64_t(x & 0x1fffffff) << 29) | uint64_t(y & 0x1fffffff); }
	static GroundChunk from_key(uint64_t k)
	{
		GroundChunk c;
		c.z = int(k >> 58);
		c.x = uint32_t((k >> 29) & 0x1fffffff);
		c.y = uint32_t(k & 0x1fffffff);
		return c;
	}
	double size() const { return kWorld / double(uint64_t(1) << z); }
};

// Repeats the texels `keep` texels into the margin outwards over the rest of it.
inline void fill_margin(GCanvas &cv, int keep)
{
	const int S = kChunkSide, a = kChunkMargin - keep, b = S - 1 - a;
	const auto copy = [&](int from, int to) {
		for (int c = 0; c < 3; ++c)
			cv.rgb[size_t(to) * 3 + c] = cv.rgb[size_t(from) * 3 + c];
		cv.wat[size_t(to)] = cv.wat[size_t(from)];
	};
	for (int y = 0; y < S; ++y)
		for (int x = 0; x < a; ++x)
		{
			copy(y * S + a, y * S + x);
			copy(y * S + b, y * S + (S - 1 - x));
		}
	for (int y = 0; y < a; ++y)
		for (int x = 0; x < S; ++x)
		{
			copy(a * S + x, y * S + x);
			copy(b * S + x, (S - 1 - y) * S + x);
		}
}

// A tile to draw a chunk from, and the part of the chunk it draws (texels: x0, y0, x1, y1).
// Tiles carry a margin of what lies beyond their edge; where several tiles make up a chunk,
// each draws only its own square, so nothing is drawn twice, except at the chunk's own edge,
// where the tile's margin fills the chunk's.
struct GSourceUse { const GSource *s; int clip[4]; };

// The value of lattice_noise at a point of its lattice, 0..1.
inline double lattice_value(int64_t i, int64_t j, uint32_t seed)
{
	uint64_t k = (uint64_t(i) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(j) * 0xC2B2AE3D27D4EB4Full) ^ (uint64_t(seed) * 0x165667B19E3779F9ull);
	k ^= k >> 31; k *= 0x94D049BB133111EBull; k ^= k >> 29;
	return double(k >> 11) / 9007199254740992.0;
}
// A smooth noise of the plane, 0..1, the same wherever it is asked for (lattice of 1).
inline double lattice_noise(double x, double y, uint32_t seed)
{
	const double fx = std::floor(x), fy = std::floor(y);
	const int64_t ix = int64_t(fx), iy = int64_t(fy);
	const auto h = [&](int64_t i, int64_t j) { return lattice_value(i, j, seed); };
	double u = x - fx, v = y - fy;
	u = u * u * (3 - 2 * u); v = v * v * (3 - 2 * v);
	return (h(ix, iy) * (1 - u) + h(ix + 1, iy) * u) * (1 - v) + (h(ix, iy + 1) * (1 - u) + h(ix + 1, iy + 1) * u) * v;
}

// The chunk's base where the map says nothing (landcover.h): every texel in the colour of the
// class the global land cover map has there. Where a pixel of that map is no larger than a texel
// or so, as it is. Where it is larger (closer views) its square pixels must not show: each class's
// share of a point is weighed from the four pixels around it (bilinearly, so a class keeps about
// the area the map gives it) and the class with the largest share wins, give or take a noise of
// its own (two scales, fixed to the world), at the point displaced by a smoother noise. So the
// edges between covers run in curves that wander, not along the squares, and nowhere is a class
// the map does not have beside it.
inline void base_cover(LandCover &lc, const GroundChunk &c, GCanvas &cv)
{
	const double size = c.size();
	const double texel_deg = 360.0 / std::ldexp(1.0, c.z) / kChunkTexels;
	LandCover::Sampler smp(lc, texel_deg);
	const double pd = smp.pixel_deg();
	if (pd <= 0)
		return;
	const auto lon_at = [&](double x) { return ((double(c.x) + (x + 0.5 - kChunkMargin) / kChunkTexels) * size - kWorld * 0.5) / kWorld * 360.0; };
	const auto lat_at = [&](double y) {
		const double my = kWorld * 0.5 - (double(c.y) + (y + 0.5 - kChunkMargin) / kChunkTexels) * size;
		return (2.0 * std::atan(std::exp(my / kEarthRadius)) - 1.5707963267948966) * 57.29577951308232;
	};
	std::vector<double> lat_of(static_cast<size_t>(kChunkSide)), lon_of(static_cast<size_t>(kChunkSide));
	for (int i = 0; i < kChunkSide; ++i)
	{
		lon_of[size_t(i)] = lon_at(i);
		lat_of[size_t(i)] = lat_at(i);
	}
	const auto put = [&](int x, int y, uint8_t cls) {
		float r, g, b;
		if (!land_class_colour(cls, r, g, b))
			return;
		float *p = cv.rgb.data() + (size_t(y) * kChunkSide + x) * 3;
		p[0] = r; p[1] = g; p[2] = b;
	};
	if (pd / texel_deg < 1.5)
	{
		for (int y = 0; y < kChunkSide; ++y)
			for (int x = 0; x < kChunkSide; ++x)
				put(x, y, smp.at(lon_of[size_t(x)], lat_of[size_t(y)]));
		return;
	}
	// the map's pixels under the chunk (and a few beyond, for the displacement), read once; a
	// point's place on them in pixels (their centres at whole numbers), counted from the world's grid
	double glon0, glat0, dlon, dlat;
	smp.grid(glon0, glat0, dlon, dlat);
	if (!(dlon > 0 && dlat > 0))
		return;
	const auto fx_of = [&](double lon) { return (lon - glon0) / dlon - 0.5; };
	const auto fy_of = [&](double lat) { return (glat0 - lat) / dlat - 0.5; };
	const int64_t px0 = int64_t(std::floor(fx_of(lon_of.front()))) - 3, px1 = int64_t(std::ceil(fx_of(lon_of.back()))) + 3;
	const int64_t py0 = int64_t(std::floor(fy_of(lat_of.front()))) - 3, py1 = int64_t(std::ceil(fy_of(lat_of.back()))) + 3;
	const int64_t gw = px1 - px0 + 1, gh = py1 - py0 + 1;
	if (gw <= 0 || gh <= 0 || gw * gh > int64_t(1) << 20)
		return;
	std::vector<uint8_t> cls(size_t(gw * gh));
	for (int64_t j = 0; j < gh; ++j)
		for (int64_t i = 0; i < gw; ++i)
			cls[size_t(j * gw + i)] = smp.at(glon0 + (double(px0 + i) + 0.5) * dlon, glat0 - (double(py0 + j) + 0.5) * dlat);
	// the displacement (pixels; changes over about two pixels of the map), worked out every few texels
	// (a power of two: the grids of neighbouring chunks meet, and so do their edges)
	const double per_px = dlon / texel_deg;
	int step = 1;
	while (step < 16 && step * 2 <= per_px)
		step *= 2;
	const int gn = (kChunkSide + step - 1) / step + 1;
	std::vector<float> jx(size_t(gn) * gn), jy(size_t(gn) * gn);
	std::vector<double> gu(static_cast<size_t>(gn)), gv(static_cast<size_t>(gn));
	for (int g = 0; g < gn; ++g)
	{
		gu[size_t(g)] = fx_of(lon_at(g * step)) * 0.5;
		gv[size_t(g)] = fy_of(lat_at(g * step)) * 0.5;
	}
	for (int gy = 0; gy < gn; ++gy)
		for (int gx = 0; gx < gn; ++gx)
		{
			jx[size_t(gy) * gn + gx] = float((lattice_noise(gu[size_t(gx)], gv[size_t(gy)], 11) - 0.5) * 1.3);
			jy[size_t(gy) * gn + gx] = float((lattice_noise(gu[size_t(gx)], gv[size_t(gy)], 23) - 0.5) * 1.3);
		}
	// each class's own noise, a smooth noise on a lattice of the map's pixels (shifted off their
	// centres), its lattice values worked out once for the classes there
	int8_t slot[256];
	memset(slot, -1, sizeof(slot));
	int slots = 0;
	for (uint8_t k : cls)
		if (slot[k] < 0 && slots < 64)
			slot[k] = int8_t(slots++);
	const int64_t lw = gw + 1, lh = gh + 1;
	std::vector<float> lattice(size_t(slots) * size_t(lw * lh));
	for (int k = 0; k < 256; ++k)
		if (slot[k] >= 0)
			for (int64_t j = 0; j < lh; ++j)
				for (int64_t i = 0; i < lw; ++i)
					lattice[size_t(slot[k]) * size_t(lw * lh) + size_t(j * lw + i)] = float(lattice_value(px0 + i, py0 + j, 101u + 17u * uint32_t(k)));
	const auto class_noise = [&](uint8_t k, double fx, double fy) {
		const double qx = fx + 0.37 - double(px0), qy = fy + 0.61 - double(py0);
		const double ix = std::floor(qx), iy = std::floor(qy);
		const int64_t i = int64_t(ix), j = int64_t(iy);
		if (slot[k] < 0 || i < 0 || j < 0 || i + 1 >= lw || j + 1 >= lh)
			return 0.5;
		double u = qx - ix, v = qy - iy;
		u = u * u * (3 - 2 * u); v = v * v * (3 - 2 * v);
		const float *L = lattice.data() + size_t(slot[k]) * size_t(lw * lh) + size_t(j * lw + i);
		return (L[0] * (1 - u) + L[1] * u) * (1 - v) + (L[lw] * (1 - u) + L[lw + 1] * u) * v;
	};
	std::vector<double> fx_col(static_cast<size_t>(kChunkSide));
	for (int x = 0; x < kChunkSide; ++x)
		fx_col[size_t(x)] = fx_of(lon_of[size_t(x)]);
	const bool fine = per_px >= 8.0;                    // a quarter of a pixel is two texels or more
	const double noise_span = fine ? 0.64 : 0.44;       // shares further apart than the noise can bridge
	for (int y = 0; y < kChunkSide; ++y)
	{
		const int gy = y / step;
		const float ty = float(y - gy * step) / float(step);
		const double fy_here = fy_of(lat_of[size_t(y)]);
		for (int x = 0; x < kChunkSide; ++x)
		{
			const int gx = x / step;
			const float tx = float(x - gx * step) / float(step);
			const size_t g0 = size_t(gy) * gn + gx;
			const float dx = (jx[g0] * (1 - tx) + jx[g0 + 1] * tx) * (1 - ty) + (jx[g0 + gn] * (1 - tx) + jx[g0 + gn + 1] * tx) * ty;
			const float dy = (jy[g0] * (1 - tx) + jy[g0 + 1] * tx) * (1 - ty) + (jy[g0 + gn] * (1 - tx) + jy[g0 + gn + 1] * tx) * ty;
			const double fx = fx_col[size_t(x)] + dx, fy = fy_here + dy;
			const double fi = std::floor(fx), fj = std::floor(fy);
			const int64_t i = int64_t(fi) - px0, j = int64_t(fj) - py0;
			if (i < 0 || j < 0 || i + 1 >= gw || j + 1 >= gh)
				continue;
			const double u = fx - fi, v = fy - fj;
			const uint8_t k[4] = { cls[size_t(j * gw + i)], cls[size_t(j * gw + i + 1)], cls[size_t((j + 1) * gw + i)], cls[size_t((j + 1) * gw + i + 1)] };
			if (k[0] == k[1] && k[0] == k[2] && k[0] == k[3])
			{
				put(x, y, k[0]);
				continue;
			}
			const double w[4] = { (1 - u) * (1 - v), u * (1 - v), (1 - u) * v, u * v };
			// the classes there and their shares, largest first
			uint8_t kc[4];
			double share[4];
			int nk = 0;
			for (int a = 0; a < 4; ++a)
			{
				int at = 0;
				while (at < nk && kc[at] != k[a])
					++at;
				if (at == nk) { kc[nk] = k[a]; share[nk] = 0; ++nk; }
				share[at] += w[a];
			}
			for (int a = 1; a < nk; ++a)
				for (int b = a; b > 0 && share[b] > share[b - 1]; --b)
				{
					std::swap(share[b], share[b - 1]);
					std::swap(kc[b], kc[b - 1]);
				}
			// each class's own noise (about a pixel across, and a quarter of one where a texel is
			// small enough to show it) decides between those whose shares are near enough
			uint8_t best = kc[0];
			double best_score = -1e9;
			for (int a = 0; a < nk && share[0] - share[a] < noise_span; ++a)
			{
				const uint32_t seed = 101u + 17u * kc[a];
				double n = (class_noise(kc[a], fx, fy) - 0.5) * 0.44;
				if (fine)
					n += (lattice_noise(fx * 4.0, fy * 4.0, seed + 7u) - 0.5) * 0.2;
				if (share[a] + n > best_score)
				{
					best_score = share[a] + n;
					best = kc[a];
				}
			}
			put(x, y, best);
		}
	}
}

// Draws chunk `c` from `sources` (tiles of any zoom that cover it) into `cv`, on the land cover
// map's base where there is one.
inline void draw_chunk(const GStyle &st, const std::vector<GSourceUse> &sources, const GBuilt *built, const GroundChunk &c, GCanvas &cv, LandCover *cover = nullptr)
{
	cv.clear(kGroundBackground[0], kGroundBackground[1], kGroundBackground[2]);
	if (cover != nullptr && cover->ready())
		base_cover(*cover, c, cv);
	const double size = c.size(), texel = size / kChunkTexels;
	const double yc = kWorld * 0.5 - (double(c.y) + 0.5) * size;
	const double lat = 2.0 * std::atan(std::exp(yc / kEarthRadius)) - 1.5707963267948966;
	const double m2t = 1.0 / (std::cos(lat) * texel); // texels per real metre
	struct Use { const GSource *s; const GItem *it; double k, ox, oy; const int *clip; };
	std::vector<Use> uses;
	for (const GSourceUse &su : sources)
	{
		const GSource *s = su.s;
		const double scale = std::ldexp(1.0, c.z - s->z); // this chunk's tiles per source tile
		for (const GItem &it : s->items)
		{
			const VtLayer &L = s->layers[it.layer];
			const double k = kChunkTexels * scale / double(L.extent ? L.extent : 4096);
			const double ox = (double(s->x) * scale - double(c.x)) * kChunkTexels + kChunkMargin;
			const double oy = (double(s->y) * scale - double(c.y)) * kChunkTexels + kChunkMargin;
			const double grow = it.phase ? it.half_m * m2t + 2.0 : 1.0;
			if (ox + it.x1 * k < -grow || ox + it.x0 * k > kChunkSide + grow || oy + it.y1 * k < -grow || oy + it.y0 * k > kChunkSide + grow)
				continue;
			uses.push_back({ s, &it, k, ox, oy, su.clip });
		}
	}
	std::stable_sort(uses.begin(), uses.end(), [](const Use &a, const Use &b) {
		if (a.it->order != b.it->order) return a.it->order < b.it->order;
		if (a.it->phase != b.it->phase) return a.it->phase < b.it->phase;
		return a.it->area * a.k * a.k > b.it->area * b.k * b.k;
	});
	bool tinted = built == nullptr;
	const auto tint = [&]() {
		// built-up land in the tone of its buildings
		tinted = true;
		const double n = std::ldexp(1.0, c.z - built->z);
		for (int y = 0; y < kChunkSide; ++y)
			for (int x = 0; x < kChunkSide; ++x)
			{
				const double u = (double(c.x) + (x + 0.5 - kChunkMargin) / kChunkTexels) / n - built->x;
				const double v = (double(c.y) + (y + 0.5 - kChunkMargin) / kChunkTexels) / n - built->y;
				const double fx = u * built->w - 0.5, fy = v * built->h - 0.5;
				const int ix = int(std::floor(fx)), iy = int(std::floor(fy));
				const float ax = float(fx - ix), ay = float(fy - iy);
				const auto at = [&](int i, int j) { i = std::clamp(i, 0, built->w - 1); j = std::clamp(j, 0, built->h - 1); return built->px[size_t(j) * built->w + i] / 255.f; };
				const float m = (at(ix, iy) * (1 - ax) + at(ix + 1, iy) * ax) * (1 - ay) + (at(ix, iy + 1) * (1 - ax) + at(ix + 1, iy + 1) * ax) * ay;
				const size_t i = size_t(y) * kChunkSide + x;
				const float cov = m * st.built_share * (1.f - cv.wat[i]);
				if (cov <= 0)
					continue;
				float *p = cv.rgb.data() + i * 3;
				p[0] += (st.built_tint.r - p[0]) * cov; p[1] += (st.built_tint.g - p[1]) * cov; p[2] += (st.built_tint.b - p[2]) * cov;
			}
	};
	std::vector<double> pts;
	for (const Use &u : uses)
	{
		const GItem &it = *u.it;
		if (!tinted && it.order >= 5)
			tint();
		const VtFeature &F = u.s->layers[it.layer].features[it.feature];
		const size_t nparts = F.part.size(), npts = F.xy.size() / 2;
		const auto part_end = [&](size_t r) { return r + 1 < nparts ? size_t(F.part[r + 1]) : npts; };
		if (it.phase == 0)
		{
			size_t ring = 0;
			for (size_t pg = 0; pg < F.poly.size(); ++pg)
			{
				const size_t nr = F.poly[pg];
				if (ring + nr > nparts)
					break;
				// a polygon wholly off the chunk is passed over by its outer ring's box
				{
					const size_t a = F.part[ring], b = part_end(ring);
					double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
					for (size_t i = a; i < b; ++i)
					{
						const double X = u.ox + F.xy[i * 2] * u.k, Y = u.oy + F.xy[i * 2 + 1] * u.k;
						x0 = std::min(x0, X); x1 = std::max(x1, X); y0 = std::min(y0, Y); y1 = std::max(y1, Y);
					}
					if (x1 < 0 || y1 < 0 || x0 > kChunkSide || y0 > kChunkSide)
					{
						ring += nr;
						continue;
					}
				}
				for (size_t r = ring; r < ring + nr; ++r)
				{
					const size_t a = F.part[r], b = part_end(r);
					if (b < a + 3)
						continue;
					pts.clear();
					double area = 0;
					for (size_t i = a; i < b; ++i)
						pts.insert(pts.end(), { u.ox + F.xy[i * 2] * u.k, u.oy + F.xy[i * 2 + 1] * u.k });
					const size_t n = pts.size() / 2;
					for (size_t i = 0; i < n; ++i)
					{
						const size_t j = i + 1 < n ? i + 1 : 0;
						area += pts[i * 2] * pts[j * 2 + 1] - pts[j * 2] * pts[i * 2 + 1];
					}
					// every outer ring one way round, every hole the other, whatever the data says
					const bool outer = r == ring;
					const float sign = outer ? (area > 0 ? -1.f : 1.f) : (area < 0 ? -1.f : 1.f);
					cv.ring(pts, sign);
				}
				ring += nr;
			}
		}
		else
		{
			const double hw = it.half_m * m2t;
			GCanvas::Dash dash;
			for (size_t r = 0; r < nparts; ++r)
			{
				const size_t a = F.part[r], b = part_end(r);
				if (b < a + 2)
					continue;
				pts.clear();
				for (size_t i = a; i < b; ++i)
					pts.insert(pts.end(), { u.ox + F.xy[i * 2] * u.k, u.oy + F.xy[i * 2 + 1] * u.k });
				if (it.dashed)
					cv.dashed(pts.data(), pts.size() / 2, hw, std::max(8.0 * hw, 1.0), dash);
				else
					cv.stroke(pts.data(), pts.size() / 2, hw, true);
			}
		}
		if (!cv.empty())
			cv.lay(it.r, it.g, it.b, it.a, it.water ? 1.f : 0.f, u.clip);
	}
	if (!tinted)
		tint();
	// A tile carries what lies 64 units (of 4096) beyond its edge. Drawn from zoom-14 tiles, a
	// chunk of zoom 12 or 13 gets only part of its margin from them: the rest repeats the
	// outermost texels that were drawn.
	if (c.z == 12 || c.z == 13)
		fill_margin(cv, 8 << (c.z - 12) >> 2);
}

// The picture as texels, RGBA (alpha: how much is water), all its mip levels one after the other.
inline size_t chunk_mip_offset(int level)
{
	size_t off = 0;
	int s = kChunkSide;
	for (int m = 0; m < level; ++m)
	{
		off += size_t(s) * s * 4;
		s = std::max(1, s / 2);
	}
	return off;
}
inline int chunk_mip_size(int level) { return std::max(1, kChunkSide >> level); }

inline void chunk_texels(const GCanvas &cv, std::vector<uint8_t> &out)
{
	out.resize(chunk_mip_offset(kChunkMips));
	const auto byte = [](float v) { return uint8_t(std::clamp(int(v * 255.f + 0.5f), 0, 255)); };
	for (size_t i = 0; i < size_t(kChunkSide) * kChunkSide; ++i)
	{
		out[i * 4] = byte(cv.rgb[i * 3]);
		out[i * 4 + 1] = byte(cv.rgb[i * 3 + 1]);
		out[i * 4 + 2] = byte(cv.rgb[i * 3 + 2]);
		out[i * 4 + 3] = byte(cv.wat[i]);
	}
	for (int m = 1; m < kChunkMips; ++m)
	{
		const int ps = chunk_mip_size(m - 1), s = chunk_mip_size(m);
		const uint8_t *src = out.data() + chunk_mip_offset(m - 1);
		uint8_t *dst = out.data() + chunk_mip_offset(m);
		for (int y = 0; y < s; ++y)
			for (int x = 0; x < s; ++x)
				for (int ch = 0; ch < 4; ++ch)
				{
					const int x0 = std::min(x * 2, ps - 1), x1 = std::min(x * 2 + 1, ps - 1), y0 = std::min(y * 2, ps - 1), y1 = std::min(y * 2 + 1, ps - 1);
					const int sum = src[(size_t(y0) * ps + x0) * 4 + ch] + src[(size_t(y0) * ps + x1) * 4 + ch] + src[(size_t(y1) * ps + x0) * 4 + ch] + src[(size_t(y1) * ps + x1) * 4 + ch];
					dst[(size_t(y) * s + x) * 4 + ch] = uint8_t((sum + 2) / 4);
				}
	}
}

// ---------------------------------------------------------------- the background thread
struct GroundResult
{
	GroundChunk id;
	int status = -1; // 1 drawn, -1 failed
	std::vector<uint8_t> texels;
	double ms = 0;
};

// Reads tiles, keeps the last few decoded, and draws chunks from them.
class GroundPainter
{
public:
	static const char *const *layers(int &count)
	{
		static const char *const wanted[] = { "landcover", "landuse", "park", "water", "waterway", "aeroway", "building", "transportation" };
		count = 8;
		return wanted;
	}

	bool open(const std::wstring &maps_dir, std::shared_ptr<const GStyle> style, std::shared_ptr<LandCover> cover = nullptr)
	{
		style_ = std::move(style);
		cover_ = std::move(cover);
		const bool ok = osm_.open((maps_dir + L"\\osm400.pmtiles").c_str());
		built_.open((maps_dir + L"\\built400.pmtiles").c_str());
		return ok && style_ != nullptr;
	}

	// Which tiles a chunk is drawn from: its own zoom-14 tile (or the part of it), all the
	// zoom-14 tiles in it down to zoom 12, its own tile further out. A tile the archive does
	// not have is stood in for by the nearest coarser one it has.
	bool paint(const GroundChunk &c, GroundResult &r)
	{
		r = GroundResult();
		r.id = c;
		std::vector<std::shared_ptr<GSource>> keep;
		std::vector<GSourceUse> srcs;
		const auto add = [&](int z, uint32_t x, uint32_t y) {
			// the square of tile (z, x, y) in the chunk's texels, out to the picture's edge where it reaches the chunk's
			const double scale = std::ldexp(1.0, c.z - z);
			const double x0 = (double(x) * scale - double(c.x)) * kChunkTexels + kChunkMargin, y0 = (double(y) * scale - double(c.y)) * kChunkTexels + kChunkMargin;
			const double x1 = x0 + kChunkTexels * scale, y1 = y0 + kChunkTexels * scale;
			GSourceUse u;
			u.clip[0] = x0 <= kChunkMargin + 0.5 ? 0 : int(std::lround(x0));
			u.clip[1] = y0 <= kChunkMargin + 0.5 ? 0 : int(std::lround(y0));
			u.clip[2] = x1 >= kChunkMargin + kChunkTexels - 0.5 ? kChunkSide : int(std::lround(x1));
			u.clip[3] = y1 >= kChunkMargin + kChunkTexels - 0.5 ? kChunkSide : int(std::lround(y1));
			for (int zz = z; zz >= 0; --zz)
			{
				const int up = z - zz;
				std::shared_ptr<GSource> s;
				const int st = source(zz, x >> up, y >> up, s);
				if (st < 0)
					return false;
				if (st == 0)
					continue; // not in the archive: the coarser tile stands in for it, over its square only
				u.s = s.get();
				srcs.push_back(u);
				keep.push_back(s);
				return true;
			}
			return true;
		};
		bool ok = true;
		if (c.z >= 14)
			ok = add(14, c.x >> (c.z - 14), c.y >> (c.z - 14));
		else if (c.z >= 12)
		{
			const int n = 1 << (14 - c.z);
			for (int j = 0; j < n && ok; ++j)
				for (int i = 0; i < n && ok; ++i)
					ok = add(14, c.x * n + uint32_t(i), c.y * n + uint32_t(j));
		}
		else
			ok = add(c.z, c.x, c.y);
		if (!ok)
			return false;
		const GBuilt *built = nullptr;
		if (c.z <= 11 && built_.is_open())
			built = built_tile(c.z, c.x, c.y);
		draw_chunk(*style_, srcs, built, c, canvas_, cover_.get());
		chunk_texels(canvas_, r.texels);
		r.status = 1;
		return true;
	}

	size_t cached() const { return cache_.size(); }

	// After paint() was left by an exception: what it had half drawn is not carried into the next
	// chunk. (The tile cache and the built-up mask stay usable: each entry goes in whole or not at all.)
	void recover() noexcept { canvas_.discard(); }

private:
	struct Cached { std::shared_ptr<GSource> s; uint64_t used = 0; bool absent = false; };
	std::shared_ptr<const GStyle> style_;
	std::shared_ptr<LandCover> cover_; // the land's cover where the map has none (shared by the threads)
	PmReader osm_, built_;
	std::unordered_map<uint64_t, Cached> cache_;
	uint64_t tick_ = 0;
	GCanvas canvas_;
	GBuilt built_cache_;

	// 1 found, 0 not in the archive, -1 failed
	int source(int z, uint32_t x, uint32_t y, std::shared_ptr<GSource> &out)
	{
		const uint64_t k = GroundChunk{ z, x, y }.key();
		++tick_;
		const auto it = cache_.find(k);
		if (it != cache_.end())
		{
			it->second.used = tick_;
			out = it->second.s;
			return it->second.absent ? 0 : 1;
		}
		std::vector<uint8_t> bytes;
		const int st = osm_.tile(z, x, y, bytes);
		if (st < 0)
			return -1;
		Cached c;
		c.used = tick_;
		if (st == 0)
			c.absent = true;
		else
		{
			auto s = std::make_shared<GSource>();
			s->z = z; s->x = x; s->y = y;
			int count = 0;
			const char *const *wanted = layers(count);
			if (!mlt_decode(bytes.data(), bytes.size(), wanted, count, s->layers))
				return -1;
			prepare_source(*style_, *s);
			c.s = s;
		}
		if (cache_.size() >= 28)
		{
			auto oldest = cache_.begin();
			for (auto i = cache_.begin(); i != cache_.end(); ++i)
				if (i->second.used < oldest->second.used)
					oldest = i;
			cache_.erase(oldest);
		}
		cache_[k] = c;
		out = c.s;
		return c.absent ? 0 : 1;
	}

	const GBuilt *built_tile(int z, uint32_t x, uint32_t y)
	{
		const int bz = std::min(z, 12);
		x >>= (z - bz);
		y >>= (z - bz);
		if (built_cache_.z == bz && built_cache_.x == x && built_cache_.y == y)
			return built_cache_.w > 0 ? &built_cache_ : nullptr;
		built_cache_ = GBuilt();
		built_cache_.z = bz; built_cache_.x = x; built_cache_.y = y;
		// decoded aside and taken only whole: a decode left by an exception (out of memory) had set the
		// mask's size before its pixels, and the next chunk of this tile read pixels that were not there
		std::vector<uint8_t> bytes, px;
		int w = 0, h = 0;
		if (built_.tile(bz, x, y, bytes) != 1 || !decode_png_gray8(bytes.data(), bytes.size(), px, w, h) || w <= 0 || h <= 0 || px.size() < size_t(w) * size_t(h))
			return nullptr; // (built_cache_.w stays 0: this tile has no mask)
		built_cache_.px = std::move(px);
		built_cache_.w = w;
		built_cache_.h = h;
		return &built_cache_;
	}
};

// Threads drawing chunks: the render thread says every frame which chunks it wants (the most
// needed first); the freshest, most needed requests are done first and requests nobody repeats
// are forgotten.
class GroundLoader
{
public:
	std::atomic<int> painted{ 0 }, failed{ 0 };
	std::atomic<int64_t> total_us{ 0 };

	bool running() const { return !threads_.empty(); }

	bool start(const std::wstring &maps_dir, std::shared_ptr<const GStyle> style, int count, std::shared_ptr<LandCover> cover = nullptr)
	{
		if (!threads_.empty())
			return true;
		// (the lock and the condition variable are made ready where they are declared, and are not
		// made so again: a thread left behind by stop() may still be using them)
		uint32_t gen = 0;
		{
			Hold hold(lock_);
			quit_ = false;
			gen = generation_;
		}
		// No exception leaves here for the caller (the game's own thread). Room for every worker is
		// made first, so that a thread that has started is always taken into threads_: had that thrown,
		// its worker would have been freed under the running thread.
		try
		{
			threads_.reserve(size_t(std::max(count, 0)));
		}
		catch (...)
		{
			return false;
		}
		for (int i = 0; i < count; ++i)
		{
			std::unique_ptr<Worker> w;
			try
			{
				w = std::make_unique<Worker>();
				w->self = this;
				w->gen = gen;
				if (!w->painter.open(maps_dir, style, cover))
					break;
			}
			catch (...)
			{
				break; // (out of memory, or a reader that threw: the threads there are paint)
			}
			w->thread = CreateThread(nullptr, 0, &GroundLoader::entry, w.get(), 0, nullptr);
			if (w->thread == nullptr)
				break;
			threads_.push_back(std::move(w)); // (into the room reserved above: does not throw)
		}
		return !threads_.empty();
	}

	// The threads are told to end, and waited for (each finishes the chunk it is painting first). One
	// that has not ended after some seconds (a read that hangs) is left to itself: its worker, with the
	// painter it paints with, is never freed while it may still be running (destroyed under it, the
	// thread went on into freed memory), and as its turn (generation) is over it ends at its next look
	// at the queue even if the loader is started again.
	void stop()
	{
		if (threads_.empty())
			return;
		{
			Hold hold(lock_);
			quit_ = true;
			++generation_;
		}
		WakeAllConditionVariable(&cv_);
		for (auto &w : threads_)
		{
			const bool ended = WaitForSingleObject(w->thread, 5000) == WAIT_OBJECT_0;
			CloseHandle(w->thread);
			w->thread = nullptr;
			if (!ended)
				w.release(); // (deliberately not freed: the thread still has it)
		}
		threads_.clear();
	}

	void set_frame(uint32_t frame) { frame_.store(frame); }

	// `rank`: smaller is done sooner among chunks wanted in the same frame
	void want(const GroundChunk &c, uint32_t frame, float rank)
	{
		const uint64_t k = c.key();
		{
			Hold hold(lock_);
			bool taken = busy_.find(k) != busy_.end();
			for (const GroundResult &d : done_)
				taken = taken || d.id.key() == k;
			if (!taken)
			{
				try
				{
					Pending &p = pending_[k];
					p.id = c;
					p.frame = frame;
					p.rank = rank;
				}
				catch (...)
				{
					return; // (out of memory: not asked this frame; it is asked again the next)
				}
			}
		}
		WakeConditionVariable(&cv_);
	}

	bool poll(GroundResult &out)
	{
		bool got = false;
		{
			Hold hold(lock_);
			if (!done_.empty())
			{
				out = std::move(done_.front());
				done_.pop_front();
				got = true;
			}
		}
		if (got)
			WakeAllConditionVariable(&cv_); // room in the queue again
		return got;
	}

	bool idle()
	{
		Hold hold(lock_, true);
		return pending_.empty() && busy_.empty() && done_.empty();
	}

private:
	struct Pending { GroundChunk id; uint32_t frame = 0; float rank = 0; };
	struct Worker { GroundLoader *self = nullptr; HANDLE thread = nullptr; uint32_t gen = 0; GroundPainter painter; };
	std::vector<std::unique_ptr<Worker>> threads_;
	SRWLOCK lock_ = SRWLOCK_INIT;
	CONDITION_VARIABLE cv_ = CONDITION_VARIABLE_INIT;
	bool quit_ = false;
	uint32_t generation_ = 0; // (under lock_) moved on by every stop(): a worker of an earlier one ends
	std::unordered_map<uint64_t, Pending> pending_;
	std::unordered_map<uint64_t, int> busy_;
	std::deque<GroundResult> done_;
	std::atomic<uint32_t> frame_{ 0 };

	// The loader's lock, held for as long as one of these lives: an exception cannot leave it held.
	struct Hold
	{
		SRWLOCK &lock;
		const bool shared;
		explicit Hold(SRWLOCK &l, bool sh = false) : lock(l), shared(sh)
		{
			if (shared) AcquireSRWLockShared(&lock); else AcquireSRWLockExclusive(&lock);
		}
		~Hold()
		{
			if (shared) ReleaseSRWLockShared(&lock); else ReleaseSRWLockExclusive(&lock);
		}
		Hold(const Hold &) = delete;
		Hold &operator=(const Hold &) = delete;
	};

	// Nothing may leave a thread's function: an exception that did would end the game. (run() catches
	// what painting a chunk or keeping the queue can throw; this is the last net under it. A worker
	// that ends here leaves its share of the work to the others.)
	static DWORD WINAPI entry(void *p)
	{
		try
		{
			Worker *w = static_cast<Worker *>(p);
			w->self->run(*w);
		}
		catch (...)
		{
		}
		return 0;
	}

	void run(Worker &w)
	{
		for (;;)
		{
			GroundChunk id;
			try
			{
				Hold hold(lock_);
				for (;;)
				{
					if (quit_ || w.gen != generation_)
						return;
					const uint32_t now = frame_.load();
					const Pending *best = nullptr;
					for (auto it = pending_.begin(); it != pending_.end();)
					{
						if (now > it->second.frame + 90)
						{
							it = pending_.erase(it);
							continue;
						}
						if (best == nullptr || it->second.frame > best->frame || (it->second.frame == best->frame && it->second.rank < best->rank))
							best = &it->second;
						++it;
					}
					if (best != nullptr && done_.size() < 6)
					{
						id = best->id;
						busy_[id.key()] = 1; // (may throw: then nothing has been taken yet)
						pending_.erase(id.key());
						break;
					}
					SleepConditionVariableSRW(&cv_, &lock_, 50, 0); // (the lock is held again when it returns)
				}
			}
			catch (...)
			{
				Sleep(50); // out of memory taking a request: the request stays where it was; again in a while
				continue;
			}

			LARGE_INTEGER t0, t1, f;
			QueryPerformanceCounter(&t0);
			GroundResult r;
			try
			{
				if (!w.painter.paint(id, r))
				{
					r.id = id;
					r.status = -1;
				}
			}
			catch (...)
			{
				// whatever painting threw: the chunk is reported failed, and nothing it had half drawn
				// is carried into the next one
				w.painter.recover();
				r = GroundResult();
				r.id = id;
				r.status = -1;
			}
			QueryPerformanceCounter(&t1);
			QueryPerformanceFrequency(&f);
			r.ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart);
			total_us += int64_t(r.ms * 1000.0);
			++(r.status == 1 ? painted : failed);

			{
				Hold hold(lock_);
				busy_.erase(id.key());
				try
				{
					done_.push_back(std::move(r));
				}
				catch (...)
				{
					// (out of memory: the result is dropped; the chunk is no longer busy, so it is asked
					// for again)
				}
			}
		}
	}
};

// ---------------------------------------------------------------- choosing the chunks
// What the view needs this frame: the terrain patches to draw (leaves of the quadtree, none
// overlapping, together covering the ground out to `reach`), and the pictures to have, the
// most needed first. A chunk is split into its four quarters while its texels, at its point
// nearest the eye, would show larger than `threshold` pixels.
struct GroundView
{
	double Xc = 0, Yc = 0;   // the camera's origin on the map
	double tx = 0, ty = 0;   // the point looked at, relative to it
	Vec3 eye{};              // relative to it, heights scaled
	double zscale = 1;       // scaled height per metre
	double target_z = 0;
	double pixel = 1e-3;     // the angle one pixel spans, radians
	double reach = 0;        // the ground reaches this far from the origin, in a square
	double threshold = 1.5;
	const View3D *view = nullptr;
	uint64_t frame = 0;
	int build_budget = 64;   // terrain patches that may be made this frame
};

struct GroundInstance { float x0, y0, size, slot, skirt, level, pad0, pad1; };

// ---- what the elevation data cannot hold ----------------------------------------------------
// The elevation has a point every quarter kilometre or so: laid between them on a smooth spline,
// mountains were smooth domes, with none of the ridges, gullies and crags real ones have. Added
// to the land that is seen: a fractal noise fixed to the world (ridged, for crests; warped, so it
// runs in no rows), as strong as the land around is rugged (flat land, where towns and most
// railways are, gets none), its finer layers only where the terrain patch's grid (`cell`,
// Mercator metres) can hold them. Metres. What the railway, roads and buildings are built on stays
// the land as the elevation has it: the detail is the seen land's only (scene_hlsl.h,
// ground_edit_w makes their banks and cuttings between the two).
inline float smooth_value(double x, double y, uint32_t seed)
{
	const double fx = std::floor(x), fy = std::floor(y);
	const int64_t ix = int64_t(fx), iy = int64_t(fy);
	double u = x - fx, v = y - fy;
	u = u * u * (3 - 2 * u); v = v * v * (3 - 2 * v);
	return (lattice_value(ix, iy, seed) * (1 - u) + lattice_value(ix + 1, iy, seed) * u) * (1 - v) + (lattice_value(ix, iy + 1, seed) * (1 - u) + lattice_value(ix + 1, iy + 1, seed) * u) * v;
}
// How rugged the land is at a spot: how much the elevation changes over some 600 m around it.
inline float terrain_relief(const Dem &dem, double X, double Y, int from)
{
	const double d = 600.0;
	const float c = dem.sample(X, Y, from);
	const float e = dem.sample(X + d, Y, from), w = dem.sample(X - d, Y, from), n = dem.sample(X, Y + d, from), s = dem.sample(X, Y - d, from);
	// across the spot either way, and how far it stands out of what is around (a summit, a valley floor)
	return std::max({ std::fabs(e - w), std::fabs(n - s), 2.f * std::fabs(c - 0.25f * (e + w + n + s)) });
}
// Gradient noise of the plane (Perlin's), about -0.7..0.7, with its slope along x and y (per unit
// of the lattice).
struct NoiseD { double v, dx, dy; };
inline NoiseD gradient_noise(double x, double y, uint32_t seed)
{
	const double fx0 = std::floor(x), fy0 = std::floor(y);
	const int64_t ix = int64_t(fx0), iy = int64_t(fy0);
	const double fx = x - fx0, fy = y - fy0;
	// (64 directions round the circle, worked out once)
	static const auto dirs = [] {
		std::array<double, 128> d{};
		for (int k = 0; k < 64; ++k)
		{
			d[size_t(k) * 2] = std::cos(k * 6.283185307179586 / 64.0);
			d[size_t(k) * 2 + 1] = std::sin(k * 6.283185307179586 / 64.0);
		}
		return d;
	}();
	const auto grad = [&](int64_t i, int64_t j, double &gx, double &gy) {
		const size_t k = size_t(lattice_value(i, j, seed) * 64.0) & 63u;
		gx = dirs[k * 2]; gy = dirs[k * 2 + 1];
	};
	double g00x, g00y, g10x, g10y, g01x, g01y, g11x, g11y;
	grad(ix, iy, g00x, g00y); grad(ix + 1, iy, g10x, g10y); grad(ix, iy + 1, g01x, g01y); grad(ix + 1, iy + 1, g11x, g11y);
	const double va = g00x * fx + g00y * fy, vb = g10x * (fx - 1) + g10y * fy;
	const double vc = g01x * fx + g01y * (fy - 1), vd = g11x * (fx - 1) + g11y * (fy - 1);
	const double ux = fx * fx * fx * (fx * (fx * 6 - 15) + 10), uy = fy * fy * fy * (fy * (fy * 6 - 15) + 10);
	const double dux = 30 * fx * fx * (fx * (fx - 2) + 1), duy = 30 * fy * fy * (fy * (fy - 2) + 1);
	const double k = va - vb - vc + vd;
	NoiseD n;
	n.v = va + ux * (vb - va) + uy * (vc - va) + ux * uy * k;
	n.dx = g00x + ux * (g10x - g00x) + uy * (g01x - g00x) + ux * uy * (g00x - g10x - g01x + g11x) + dux * (uy * k + (vb - va));
	n.dy = g00y + ux * (g10y - g00y) + uy * (g01y - g00y) + ux * uy * (g00y - g10y - g01y + g11y) + duy * (ux * k + (vc - va));
	return n;
}
inline float terrain_detail(double X, double Y, float relief, double cell)
{
	const float amp = std::clamp((relief - 25.f) / 400.f, 0.f, 1.f) * std::min(0.14f * relief + 4.f, 80.f);
	if (amp < 0.05f)
		return 0.f;
	// Layers from 1.6 km down to some 12 m, each turned by a third of a right angle against the
	// last (no rows), each less where the layers above it are steep: an eroded land's look, where
	// the slopes are smooth and runnels and crags gather on the crests and in the valleys.
	const double wx = (smooth_value(X / 3000.0, Y / 3000.0, 911) - 0.5) * 700.0, wy = (smooth_value(X / 3000.0, Y / 3000.0, 912) - 0.5) * 700.0;
	double x = (X + wx) / 1600.0, y = (Y + wy) / 1600.0;
	double sum = 0, weight = 1, sx = 0, sy = 0, wl = 1600.0;
	const double c = std::cos(0.5236), s = std::sin(0.5236);
	for (uint32_t o = 0; o < 8; ++o)
	{
		const double fade = std::clamp((wl - 2.5 * cell) / (1.5 * cell), 0.0, 1.0);
		if (fade <= 0)
			break;
		const NoiseD n = gradient_noise(x, y, 930 + o);
		sx += n.dx; sy += n.dy;
		sum += weight * n.v / (1.0 + sx * sx + sy * sy) * fade;
		weight *= 0.5;
		wl *= 0.5;
		const double nx = (c * x - s * y) * 2.0, ny = (s * x + c * y) * 2.0;
		x = nx + 17.31; y = ny - 9.47;
	}
	return float(sum * 2.6 * amp);
}

class GroundSet
{
public:
	struct Height { int slot = -1; uint64_t used = 0, dem_gen = 0; bool complete = false; float lo = 0, hi = 0, skirt = 0; };
	struct Colour { int slot = -1; uint64_t used = 0; float need = 0; };
	struct Want { GroundChunk id; float need; };
	struct Upload { int slot; std::vector<float> h; };

	int colour_slots = 0, height_slots = 0;
	std::unordered_map<uint64_t, Height> heights;
	std::unordered_map<uint64_t, Colour> colours;
	std::vector<int> free_heights, free_colours;
	std::unordered_map<uint64_t, float> need; // last frame's need of every chunk it looked at

	// this frame
	std::vector<GroundInstance> leaves;
	std::vector<Want> wanted;
	std::vector<Upload> uploads;
	int64_t win_x[kGroundLevels] = {}, win_y[kGroundLevels] = {};
	std::vector<uint32_t> table; // kGroundWindow x (kGroundWindow * kGroundLevels): colour slot | height slot << 16
	int leaf_lo = kGroundLevels - 1, leaf_hi = 0; // the coarsest and finest levels with leaves
	int built = 0, rebuilt = 0, visited = 0;

	void init(int colours_n, int heights_n)
	{
		colour_slots = colours_n;
		height_slots = heights_n;
		heights.clear();
		colours.clear();
		need.clear();
		free_heights.clear();
		free_colours.clear();
		for (int i = heights_n - 1; i >= 0; --i)
			free_heights.push_back(i);
		for (int i = colours_n - 1; i >= 0; --i)
			free_colours.push_back(i);
		table.assign(size_t(kGroundWindow) * kGroundWindow * kGroundLevels, 0xFFFFFFFFu);
	}

	void select(const GroundView &v, const Dem &dem)
	{
		leaves.clear();
		wanted.clear();
		uploads.clear();
		leaf_keys_.clear();
		leaf_lo = kGroundLevels - 1;
		leaf_hi = 0;
		built = rebuilt = visited = 0;
		budget_ = v.build_budget;
		v_ = &v;
		dem_ = &dem;
		std::unordered_map<uint64_t, float> seen;
		seen_ = &seen;
		for (int k = 0; k < kGroundLevels; ++k)
		{
			const double S = GroundChunk{ kGroundMinZ + k, 0, 0 }.size();
			win_x[k] = int64_t(std::floor((v.Xc + v.tx + kWorld * 0.5) / S)) - kGroundWindow / 2;
			win_y[k] = int64_t(std::floor((kWorld * 0.5 - (v.Yc + v.ty)) / S)) - kGroundWindow / 2;
		}
		// the coarsest chunks: a few across the square the ground is drawn in
		const int zr = std::clamp(int(std::floor(std::log2(3.0 * kWorld / std::max(v.reach, 1.0)))), kGroundMinZ, kGroundMaxZ);
		const double S = GroundChunk{ zr, 0, 0 }.size();
		const int64_t n = int64_t(1) << zr;
		const int64_t x0 = std::max<int64_t>(0, int64_t(std::floor((v.Xc - v.reach + kWorld * 0.5) / S)));
		const int64_t x1 = std::min<int64_t>(n - 1, int64_t(std::floor((v.Xc + v.reach + kWorld * 0.5) / S)));
		const int64_t y0 = std::max<int64_t>(0, int64_t(std::floor((kWorld * 0.5 - (v.Yc + v.reach)) / S)));
		const int64_t y1 = std::min<int64_t>(n - 1, int64_t(std::floor((kWorld * 0.5 - (v.Yc - v.reach)) / S)));
		for (int64_t y = y0; y <= y1; ++y)
			for (int64_t x = x0; x <= x1; ++x)
				visit(GroundChunk{ zr, uint32_t(x), uint32_t(y) }, float(v.target_z / std::max(v.zscale, 1e-9) - 3000.0), float(v.target_z / std::max(v.zscale, 1e-9) + 3000.0), true);
		// The pictures: of all the chunks looked at, as many as there are slots for, the most
		// needed first. What falls below that is not asked for (it would only push out a picture
		// that is needed more, and be asked for again, over and over).
		float cut = 0.f;
		if (seen.size() > size_t(colour_slots) && colour_slots > 0)
		{
			std::vector<float> all;
			all.reserve(seen.size());
			for (const auto &kv : seen)
				all.push_back(kv.second);
			std::nth_element(all.begin(), all.begin() + (colour_slots - 1), all.end(), std::greater<float>());
			cut = all[size_t(colour_slots - 1)];
		}
		for (const auto &kv : seen)
		{
			const auto c = colours.find(kv.first);
			if (c != colours.end())
			{
				c->second.used = v.frame;
				c->second.need = kv.second;
			}
			else if (kv.second >= cut)
				wanted.push_back({ GroundChunk::from_key(kv.first), kv.second });
		}
		std::sort(wanted.begin(), wanted.end(), [](const Want &a, const Want &b) { return a.need > b.need; });
		need.swap(seen);
		seen_ = nullptr;
		fill_table();
	}

	// A picture arrived: the slot to put it in (taken from the least needed if none is free), or -1.
	int place(const GroundChunk &c, uint64_t frame)
	{
		const uint64_t k = c.key();
		const auto have = colours.find(k);
		if (have != colours.end())
			return have->second.slot;
		const auto nd = need.find(k);
		const float mine = nd == need.end() ? 0.f : nd->second;
		int slot = -1;
		if (!free_colours.empty())
		{
			slot = free_colours.back();
			free_colours.pop_back();
		}
		else
		{
			// the one not looked at for longest, else the least needed of this frame's
			auto victim = colours.end();
			for (auto it = colours.begin(); it != colours.end(); ++it)
			{
				if (victim == colours.end())
				{
					victim = it;
					continue;
				}
				const bool a_old = it->second.used < frame, b_old = victim->second.used < frame;
				if (a_old != b_old ? a_old : (a_old ? it->second.used < victim->second.used : it->second.need < victim->second.need))
					victim = it;
			}
			if (victim == colours.end() || (victim->second.used >= frame && victim->second.need >= mine))
				return -1;
			slot = victim->second.slot;
			colours.erase(victim);
		}
		Colour col;
		col.slot = slot;
		col.used = frame;
		col.need = mine;
		colours[k] = col;
		return slot;
	}

	void fill_table()
	{
		table.assign(size_t(kGroundWindow) * kGroundWindow * kGroundLevels, 0xFFFFFFFFu);
		for (const auto &kv : colours)
		{
			const GroundChunk c = GroundChunk::from_key(kv.first);
			uint32_t *cell = cell_of(c);
			if (cell != nullptr)
				*cell = (*cell & 0xFFFF0000u) | uint32_t(kv.second.slot & 0xFFFF);
		}
		for (const auto &lk : leaf_keys_)
		{
			uint32_t *cell = cell_of(GroundChunk::from_key(lk.first));
			if (cell != nullptr)
				*cell = (*cell & 0x0000FFFFu) | (uint32_t(lk.second & 0xFFFF) << 16);
		}
	}

	// Heights of a chunk's terrain: (33 + 2)^2 samples, a grid line apart, the outer ring
	// beyond the chunk's edge (for the slope at its edge). Raw metres, two a sample: the land as
	// the elevation has it, and the detail it cannot hold (terrain_detail; the seen land is their
	// sum). The elevation level is fixed for a chunk (the finest there is, zoom 8, from zoom 8 on),
	// so its shape never depends on the view; `complete` is false while that level is not loaded
	// there yet.
	static void sample_heights(const Dem &dem, const GroundChunk &c, std::vector<float> &out, bool &complete, float &lo, float &hi, float &skirt)
	{
		const int from = std::min(8, c.z);
		const double S = c.size(), step = S / kGroundCells;
		const double X0 = -kWorld * 0.5 + double(c.x) * S, Y0 = kWorld * 0.5 - double(c.y) * S;
		out.resize(size_t(kGroundHeightSide) * kGroundHeightSide * 2);
		complete = true;
		lo = 1e30f;
		hi = -1e30f;
		// how rugged the land is, every fourth grid line (it changes over kilometres), in between bilinear
		const int rn = kGroundHeightSide / 4 + 2;
		std::vector<float> rugged(size_t(rn) * rn);
		for (int j = 0; j < rn; ++j)
			for (int i = 0; i < rn; ++i)
				rugged[size_t(j) * rn + i] = terrain_relief(dem, X0 + (i * 4 - 1) * step, Y0 - (j * 4 - 1) * step, from);
		for (int j = 0; j < kGroundHeightSide; ++j)
			for (int i = 0; i < kGroundHeightSide; ++i)
			{
				int used = -1;
				const double X = X0 + (i - 1) * step, Y = Y0 - (j - 1) * step;
				const float h = dem.sample(X, Y, from, &used);
				if (dem.px != 0 && used != from)
					complete = false;
				const int ri = i / 4, rj = j / 4;
				const float fi = float(i % 4) / 4.f, fj = float(j % 4) / 4.f;
				const float r = (rugged[size_t(rj) * rn + ri] * (1 - fi) + rugged[size_t(rj) * rn + ri + 1] * fi) * (1 - fj) +
					(rugged[size_t(rj + 1) * rn + ri] * (1 - fi) + rugged[size_t(rj + 1) * rn + ri + 1] * fi) * fj;
				const float d = (dem.px != 0 && used >= 0) ? terrain_detail(X, Y, r, step) : 0.f;
				out[(size_t(j) * kGroundHeightSide + i) * 2] = h;
				out[(size_t(j) * kGroundHeightSide + i) * 2 + 1] = d;
				if (i >= 1 && j >= 1 && i <= kGroundCells + 1 && j <= kGroundCells + 1)
				{
					lo = std::min({ lo, h, h + d });
					hi = std::max({ hi, h, h + d });
				}
			}
		// Along its edges a chunk meets coarser chunks whose edges are straight between fewer
		// points: the skirt hanging from its edge reaches as far below as the edge strays from
		// those straight lines, so no gap opens between them.
		float dev = 0;
		const auto at = [&](int i, int j) { const size_t k = (size_t(j + 1) * kGroundHeightSide + size_t(i + 1)) * 2; return out[k] + out[k + 1]; };
		for (int side = 0; side < 4; ++side)
			for (int stride = 2; stride <= kGroundCells; stride *= 2)
				for (int i = 0; i <= kGroundCells; ++i)
				{
					const int a = (i / stride) * stride, b = std::min(a + stride, kGroundCells);
					if (a == i || b == a)
						continue;
					const float t = float(i - a) / float(b - a);
					float hv = 0, ha = 0, hb = 0;
					switch (side)
					{
					case 0: hv = at(i, 0); ha = at(a, 0); hb = at(b, 0); break;
					case 1: hv = at(i, kGroundCells); ha = at(a, kGroundCells); hb = at(b, kGroundCells); break;
					case 2: hv = at(0, i); ha = at(0, a); hb = at(0, b); break;
					default: hv = at(kGroundCells, i); ha = at(kGroundCells, a); hb = at(kGroundCells, b); break;
					}
					dev = std::max(dev, std::fabs(hv - (ha + (hb - ha) * t)));
				}
		skirt = dev + 1.0f;
	}

private:
	int budget_ = 0;
	const GroundView *v_ = nullptr;
	const Dem *dem_ = nullptr;
	std::unordered_map<uint64_t, float> *seen_ = nullptr;
	std::unordered_map<uint64_t, int> leaf_keys_;

	uint32_t *cell_of(const GroundChunk &c)
	{
		const int k = c.z - kGroundMinZ;
		if (k < 0 || k >= kGroundLevels)
			return nullptr;
		const int64_t cx = int64_t(c.x) - win_x[k], cy = int64_t(c.y) - win_y[k];
		if (cx < 0 || cy < 0 || cx >= kGroundWindow || cy >= kGroundWindow)
			return nullptr;
		return &table[(size_t(k) * kGroundWindow + size_t(cy)) * kGroundWindow + size_t(cx)];
	}

	bool in_window(const GroundChunk &c) const
	{
		const int k = c.z - kGroundMinZ;
		if (k < 0 || k >= kGroundLevels)
			return false;
		const int64_t cx = int64_t(c.x) - win_x[k], cy = int64_t(c.y) - win_y[k];
		return cx >= 0 && cy >= 0 && cx < kGroundWindow && cy < kGroundWindow;
	}

	// The chunk's square, relative to the camera's origin: west, south, east, north.
	void box(const GroundChunk &c, double &w, double &s, double &e, double &n) const
	{
		const double S = c.size();
		w = -kWorld * 0.5 + double(c.x) * S - v_->Xc;
		n = kWorld * 0.5 - double(c.y) * S - v_->Yc;
		e = w + S;
		s = n - S;
	}

	bool in_region(const GroundChunk &c) const
	{
		double w, s, e, n;
		box(c, w, s, e, n);
		return e > -v_->reach && w < v_->reach && n > -v_->reach && s < v_->reach;
	}

	bool visible(const GroundChunk &c, float lo, float hi) const
	{
		if (v_->view == nullptr)
			return true;
		double w, s, e, n;
		box(c, w, s, e, n);
		int off[5] = { 0, 0, 0, 0, 0 };
		for (int k = 0; k < 8; ++k)
		{
			const Vec3 p{ (k & 1) ? e : w, (k & 2) ? n : s, double((k & 4) ? hi : lo) * v_->zscale };
			double q[4];
			v_->view->clip(p, q);
			off[0] += q[0] < -q[3]; off[1] += q[0] > q[3]; off[2] += q[1] < -q[3]; off[3] += q[1] > q[3]; off[4] += q[3] <= 1e-6;
		}
		return !(off[0] == 8 || off[1] == 8 || off[2] == 8 || off[3] == 8 || off[4] == 8);
	}

	// How large the chunk's texels look at its point nearest the eye, in pixels.
	float need_of(const GroundChunk &c, float lo, float hi) const
	{
		double w, s, e, n;
		box(c, w, s, e, n);
		const Vec3 &E = v_->eye;
		const double dx = std::max({ 0.0, w - E.x, E.x - e }), dy = std::max({ 0.0, s - E.y, E.y - n });
		const double dz = std::max({ 0.0, double(lo) * v_->zscale - E.z, E.z - double(hi) * v_->zscale });
		const double d = std::max(std::sqrt(dx * dx + dy * dy + dz * dz), 1e-3);
		return float(c.size() / kChunkTexels / (d * v_->pixel));
	}

	Height *ensure(const GroundChunk &c, bool force)
	{
		const uint64_t k = c.key();
		auto it = heights.find(k);
		if (it != heights.end())
		{
			Height &h = it->second;
			h.used = v_->frame;
			if (!h.complete && h.dem_gen != dem_->generation && (budget_ > 0 || force))
			{
				--budget_;
				++rebuilt;
				make(c, h);
			}
			return &h;
		}
		if (budget_ <= 0 && !force)
			return nullptr;
		int slot = -1;
		if (!free_heights.empty())
		{
			slot = free_heights.back();
			free_heights.pop_back();
		}
		else
		{
			auto victim = heights.end();
			for (auto i = heights.begin(); i != heights.end(); ++i)
				if (i->second.used < v_->frame && (victim == heights.end() || i->second.used < victim->second.used))
					victim = i;
			if (victim == heights.end())
				return nullptr;
			slot = victim->second.slot;
			heights.erase(victim);
		}
		--budget_;
		++built;
		Height &h = heights[k];
		h.slot = slot;
		h.used = v_->frame;
		make(c, h);
		return &h;
	}

	void make(const GroundChunk &c, Height &h)
	{
		Upload u;
		u.slot = h.slot;
		sample_heights(*dem_, c, u.h, h.complete, h.lo, h.hi, h.skirt);
		h.dem_gen = dem_->generation;
		uploads.push_back(std::move(u));
	}

	void visit(const GroundChunk &c, float lo, float hi, bool root)
	{
		if (!in_region(c))
			return;
		Height *h = root ? ensure(c, true) : nullptr;
		if (!root)
		{
			const auto it = heights.find(c.key());
			h = it == heights.end() ? nullptr : &it->second;
		}
		if (h != nullptr)
		{
			lo = h->lo;
			hi = h->hi;
		}
		if (!visible(c, lo - 2.f, hi + 2.f))
			return;
		++visited;
		const float nd = need_of(c, lo, hi);
		(*seen_)[c.key()] = std::max(nd, (*seen_)[c.key()]);
		bool split = nd > v_->threshold && c.z < kGroundMaxZ;
		GroundChunk kids[4];
		bool use[4] = { false, false, false, false };
		if (split)
		{
			for (int q = 0; q < 4 && split; ++q)
			{
				kids[q] = GroundChunk{ c.z + 1, c.x * 2 + uint32_t(q & 1), c.y * 2 + uint32_t(q >> 1) };
				if (!in_window(kids[q]))
					split = false;
				else if (in_region(kids[q]))
					use[q] = visible(kids[q], lo - 2.f, hi + 2.f);
			}
			// split only when every quarter that shows has its terrain (made now, within the budget)
			for (int q = 0; q < 4 && split; ++q)
				if (use[q] && ensure(kids[q], false) == nullptr)
					split = false;
		}
		if (split)
		{
			for (int q = 0; q < 4; ++q)
				if (use[q])
					visit(kids[q], lo, hi, false);
			return;
		}
		if (h == nullptr)
			h = ensure(c, true);
		if (h == nullptr)
			return;
		h->used = v_->frame;
		double w, s, e, n;
		box(c, w, s, e, n);
		leaves.push_back({ float(w), float(n), float(c.size()), float(h->slot), h->skirt, float(c.z - kGroundMinZ), 0.f, 0.f });
		leaf_keys_[c.key()] = h->slot;
		const int k = c.z - kGroundMinZ;
		leaf_lo = std::min(leaf_lo, k);
		leaf_hi = std::max(leaf_hi, k);
	}
};
} // namespace n3d
