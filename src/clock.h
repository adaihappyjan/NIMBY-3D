// Reading the game's clock off its toolbar.
//
// The game's interface is drawn as textured rectangles: every glyph is four vertices with a
// rectangle of the glyph-cache texture. The clock is the only place where two digits, a
// colon and two digits of the large font stand side by side. This finds that group in the
// interface's vertex data and tells the digits apart by comparing their shapes in the glyph
// cache with the font's own digits (digit_shapes.h). Nothing is read from game memory.
// Pure C++, tested against captured frames.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "digit_shapes.h"

namespace n3d
{
struct GlyphQuad
{
	float x0, y0, x1, y1; // on screen, pixels
	float u0, v0, u1, v1; // in the texture, 0..1
	uint32_t colour;
};

// Rectangles as an immediate-mode interface writes them: four consecutive 20-byte vertices
// (x, y, u, v, colour) running top-left, top-right, bottom-right, bottom-left.
inline void find_glyph_quads(const uint8_t *v, size_t nbytes, std::vector<GlyphQuad> &out)
{
	out.clear();
	const size_t n = nbytes / 20;
	size_t i = 0;
	while (i + 4 <= n)
	{
		float p[4][4];
		uint32_t c[4];
		for (int k = 0; k < 4; ++k)
		{
			memcpy(p[k], v + (i + size_t(k)) * 20, 16);
			memcpy(&c[k], v + (i + size_t(k)) * 20 + 16, 4);
		}
		const bool rect = p[0][0] == p[3][0] && p[1][0] == p[2][0] && p[0][1] == p[1][1] && p[2][1] == p[3][1] &&
			p[0][2] == p[3][2] && p[1][2] == p[2][2] && p[0][3] == p[1][3] && p[2][3] == p[3][3] &&
			p[1][0] > p[0][0] && p[2][1] > p[0][1] && p[1][2] > p[0][2] && p[2][3] > p[0][3] &&
			c[0] == c[1] && c[1] == c[2] && c[2] == c[3] && std::isfinite(p[0][0]) && std::isfinite(p[2][1]);
		if (!rect)
		{
			++i;
			continue;
		}
		out.push_back({ p[0][0], p[0][1], p[2][0], p[2][1], p[0][2], p[0][3], p[2][2], p[2][3], c[0] });
		i += 4;
	}
}

// A place in the list of rectangles that is laid out like a clock: digit digit colon digit digit.
struct ClockSpot
{
	int digit[4] = { -1, -1, -1, -1 }; // indices into the rectangle list: hours, hours, minutes, minutes
	int second[2] = { -1, -1 };        // the smaller seconds after it, if found
	float height = 0;
};

inline void find_clock_spots(const std::vector<GlyphQuad> &q, std::vector<ClockSpot> &out)
{
	out.clear();
	const int n = int(q.size());
	for (int i = 0; i + 5 <= n; ++i)
	{
		const GlyphQuad &a = q[size_t(i)], &b = q[size_t(i + 1)], &c = q[size_t(i + 2)], &d = q[size_t(i + 3)], &e = q[size_t(i + 4)];
		const float H = a.y1 - a.y0;
		if (H < 12 || H > 200)
			continue;
		const GlyphQuad *digits[4] = { &a, &b, &d, &e };
		bool ok = true;
		float widest = 0;
		for (const GlyphQuad *g : digits)
		{
			ok = ok && std::fabs((g->y1 - g->y0) - H) <= 0.12f * H && std::fabs(g->y1 - a.y1) <= 0.10f * H && g->colour == a.colour;
			widest = std::fmax(widest, g->x1 - g->x0);
		}
		// the colon: narrow, shorter than a digit but taller than a comma, sitting within the digits' height
		const float cw = c.x1 - c.x0, ch = c.y1 - c.y0;
		ok = ok && c.colour == a.colour && cw < 0.5f * widest && ch > 0.45f * H && ch < 0.92f * H && c.y0 >= a.y0 - 0.05f * H && c.y1 <= a.y1 + 0.08f * H;
		// left to right, close together
		const GlyphQuad *row[5] = { &a, &b, &c, &d, &e };
		for (int k = 0; k + 1 < 5 && ok; ++k)
			ok = row[k + 1]->x0 >= row[k]->x0 && row[k + 1]->x0 - row[k]->x1 < 0.6f * H && row[k + 1]->x0 - row[k]->x1 > -0.3f * H;
		if (!ok)
			continue;
		ClockSpot s;
		s.digit[0] = i; s.digit[1] = i + 1; s.digit[2] = i + 3; s.digit[3] = i + 4;
		s.height = H;
		// seconds: within the next few rectangles, a narrow one followed by two equal smaller ones, up beside the top of the clock
		for (int j = i + 5; j + 3 <= n && j < i + 12; ++j)
		{
			const GlyphQuad &k0 = q[size_t(j)], &k1 = q[size_t(j + 1)], &k2 = q[size_t(j + 2)];
			const float h1 = k1.y1 - k1.y0, h2 = k2.y1 - k2.y0;
			if (k0.x0 >= e.x1 - 0.2f * H && k0.x1 - k0.x0 < 0.5f * (k1.x1 - k1.x0) + 0.1f * H && h1 > 0.3f * H && h1 < 0.75f * H && std::fabs(h1 - h2) <= 0.12f * h1 &&
				std::fabs(k1.y1 - k2.y1) <= 0.1f * h1 && k1.x0 >= k0.x0 && k2.x0 >= k1.x0 && k2.x0 - k1.x1 < 0.6f * h1 && k1.y1 < a.y0 + 0.75f * H &&
				k0.colour == a.colour && k1.colour == a.colour && k2.colour == a.colour)
			{
				s.second[0] = j + 1;
				s.second[1] = j + 2;
				break;
			}
		}
		out.push_back(s);
		i += 4;
	}
}

// Which digit a patch of coverage values shows (0..9), or -1. `score` is how well it matched
// (1 = identical in shape) after the mismatch in proportions is taken off.
inline int classify_digit(const uint8_t *cov, int w, int h, int pitch, float &score)
{
	score = 0;
	int x0 = w, y0 = h, x1 = -1, y1 = -1;
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x)
			if (cov[y * pitch + x] > 40)
			{
				x0 = x < x0 ? x : x0; x1 = x > x1 ? x : x1;
				y0 = y < y0 ? y : y0; y1 = y > y1 ? y : y1;
			}
	const int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
	if (x1 < 0 || bw < 2 || bh < 6)
		return -1;
	// the ink's bounding box averaged down (or stretched up) to the grid of the stored shapes
	float g[kDigitW * kDigitH];
	for (int gy = 0; gy < kDigitH; ++gy)
		for (int gx = 0; gx < kDigitW; ++gx)
		{
			const float fx0 = float(gx) * bw / kDigitW, fx1 = float(gx + 1) * bw / kDigitW, fy0 = float(gy) * bh / kDigitH, fy1 = float(gy + 1) * bh / kDigitH;
			float sum = 0, area = 0;
			for (int y = int(fy0); y < bh && float(y) < fy1; ++y)
				for (int x = int(fx0); x < bw && float(x) < fx1; ++x)
				{
					const float ax = std::fmin(fx1, float(x + 1)) - std::fmax(fx0, float(x)), ay = std::fmin(fy1, float(y + 1)) - std::fmax(fy0, float(y));
					if (ax <= 0 || ay <= 0)
						continue;
					sum += float(cov[(y0 + y) * pitch + x0 + x]) * ax * ay;
					area += ax * ay;
				}
			g[gy * kDigitW + gx] = area > 0 ? sum / area : 0;
		}
	float mean = 0;
	for (float v : g)
		mean += v;
	mean /= float(kDigitW * kDigitH);
	float norm = 0;
	for (float &v : g)
	{
		v -= mean;
		norm += v * v;
	}
	if (norm < 1e-3f)
		return -1;
	const float aspect = float(bw) / float(bh);
	int best = -1;
	float best_score = -1e9f, second = -1e9f;
	for (int d = 0; d < 10; ++d)
	{
		float tm = 0;
		for (int k = 0; k < kDigitW * kDigitH; ++k)
			tm += float(kDigitShape[d][k]);
		tm /= float(kDigitW * kDigitH);
		float dot = 0, tn = 0;
		for (int k = 0; k < kDigitW * kDigitH; ++k)
		{
			const float t = float(kDigitShape[d][k]) - tm;
			dot += t * g[k];
			tn += t * t;
		}
		// stretching every digit to the same box hides how narrow a "1" is: charge for the difference
		const float s = dot / std::sqrt(tn * norm) - 0.8f * std::fabs(aspect - kDigitAspect[d]);
		if (s > best_score)
		{
			second = best_score;
			best_score = s;
			best = d;
		}
		else if (s > second)
			second = s;
	}
	score = best_score;
	return best_score > 0.55f && best_score - second > 0.04f ? best : -1;
}

// The game clock as last read, kept moving between readings.
struct GameClock
{
	bool valid = false;      // a reading has been taken recently
	double hours = 0;        // time of day, 0..24, moving smoothly
	double rate = 0;         // game hours per real second, as measured
	double last_read = 0;    // the last reading itself
	double since_read = 1e9; // real seconds since then
	int readings = 0;

	static double wrap(double d) { return d - 24.0 * std::floor((d + 12.0) / 24.0); } // to -12..12

	// A reading taken now; `dt_real` is the real time since the previous one.
	void read(int h, int m, int s, double dt_real)
	{
		const double now = h + m / 60.0 + (s >= 0 ? s : 30) / 3600.0;
		if (valid && dt_real > 0.02 && dt_real < 2.0)
		{
			const double inst = wrap(now - last_read) / dt_real;
			if (inst >= -0.01 && inst < 30.0) // the clock does not run backwards; a jump is a load or a time skip
				rate += (inst - rate) * 0.25;
		}
		const double err = wrap(now - hours);
		if (!valid || std::fabs(err) > 0.25)
			hours = now; // first reading, or a jump
		else
			hours += err * 0.3;
		hours -= 24.0 * std::floor(hours / 24.0);
		last_read = now;
		since_read = 0;
		valid = true;
		++readings;
	}
	// Every frame: keep the clock moving at the measured rate; give up on it after a few seconds without a reading.
	void advance(double dt)
	{
		since_read += dt;
		if (since_read > 3.0)
		{
			valid = false;
			rate = 0;
			return;
		}
		hours += rate * dt;
		hours -= 24.0 * std::floor(hours / 24.0);
	}
};
} // namespace n3d
