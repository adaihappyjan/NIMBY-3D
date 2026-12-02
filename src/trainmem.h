// Every train the game has, from its memory: where it is, which way it runs, how fast, and its
// cars. Found by research against a running game (README, "研究：列车数据从哪里来"; tests/
// train_probe2.cpp .. train_probe4.cpp). The game keeps a record per train (the scripting API's
// Motion), copied into several buffers:
//   +0    the train's id (64 bits: type 5 << 48 | index << 16 | generation)
//   +8    its cars, a vector (begin, end, capacity): 32 bytes a car, in order from the train's
//         front: the unit's 64-bit hash, the train's id, the car's number (low 32 bits), and a
//         word whose fifth byte is 1 for a car standing the other way round (flip)
//   +184  where it is: a track (a node of the save's track: type 1 << 48 | index << 16 | gen)
//   +192  how far along the curve round that node (0 at the middle of its edge to neighbour A,
//         1 at the middle of its edge to B: the curve tracks.h draws)
//   +200  low byte the way it runs along that curve (0x01: towards 1, 0xff: towards 0), next
//         byte 1 while it is on the line
//   +208  its speed, metres a second
// From the save's track (tracks.bin, with each node's number in the game) a record becomes a
// place, and the train's cars are laid back from there along the track, each as long as its
// unit. Pure C++ (the memory is read by the caller).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "tracks.h"

namespace n3d
{
namespace motion
{
constexpr size_t kTrainId = 0, kCarsBegin = 8, kCarsEnd = 16, kTrack = 184, kAlong = 192, kWay = 200, kSpeed = 208;
constexpr size_t kRecordBytes = 216; // what is read of a record
constexpr size_t kCarBytes = 32;
inline bool is_id(uint64_t v, unsigned type)
{
	const uint64_t index = (v >> 16) & 0xFFFFFFFFull, gen = v & 0xFFFF;
	return (v >> 48) == type && index < (1u << 22) && gen > 0 && gen < 4096;
}
inline uint32_t index_of(uint64_t id) { return uint32_t((id >> 16) & 0xFFFFFFFFull); }
} // namespace motion

struct MotionCar
{
	uint64_t unit_hash = 0;
	uint32_t number = 0;
	bool flip = false;
};

struct MotionTrain
{
	uint64_t id = 0;        // the train's id
	uint32_t track = 0;     // the game's number of the node it is at
	double along = 0;       // 0..1 along the curve round that node
	int way = 1;            // +1: running towards 1, -1: towards 0
	double speed = 0;       // m/s
	uint64_t cars_at = 0, cars_end = 0; // where its cars are (read separately)
	std::vector<MotionCar> cars;
};

// A record at `p` (kRecordBytes of it): a train on the line, or false.
inline bool parse_motion(const uint8_t *p, MotionTrain &m)
{
	uint64_t id, track, way, cb, ce;
	double along, speed;
	memcpy(&id, p + motion::kTrainId, 8);
	memcpy(&track, p + motion::kTrack, 8);
	memcpy(&along, p + motion::kAlong, 8);
	memcpy(&way, p + motion::kWay, 8);
	memcpy(&speed, p + motion::kSpeed, 8);
	memcpy(&cb, p + motion::kCarsBegin, 8);
	memcpy(&ce, p + motion::kCarsEnd, 8);
	if (!motion::is_id(id, 5) || !motion::is_id(track, 1) || !(along >= 0.0 && along <= 1.0) || !(speed >= 0.0 && speed < 200.0))
		return false;
	const uint8_t w0 = uint8_t(way & 0xFF), w1 = uint8_t((way >> 8) & 0xFF);
	if (w1 != 1 || (w0 != 0x01 && w0 != 0xFF))
		return false;
	m.id = id;
	m.track = motion::index_of(track);
	m.along = along;
	m.way = w0 == 0x01 ? 1 : -1;
	m.speed = speed;
	m.cars_at = cb;
	m.cars_end = ce;
	return true;
}

// The cars of a train from the bytes of its car vector.
inline bool parse_cars(const uint8_t *p, size_t bytes, uint64_t train_id, std::vector<MotionCar> &out)
{
	out.clear();
	if (bytes % motion::kCarBytes != 0 || bytes == 0 || bytes > 64 * motion::kCarBytes)
		return false;
	for (size_t k = 0; k < bytes / motion::kCarBytes; ++k)
	{
		const uint8_t *c = p + k * motion::kCarBytes;
		uint64_t hash, tid, num, flags;
		memcpy(&hash, c, 8);
		memcpy(&tid, c + 8, 8);
		memcpy(&num, c + 16, 8);
		memcpy(&flags, c + 24, 8);
		if (tid != train_id || uint32_t(num) != k)
			return false;
		out.push_back({ hash, uint32_t(num), ((flags >> 32) & 0xFF) == 1 });
	}
	return true;
}

// Records in a block of memory (at `base` in the game): where each starts.
inline void scan_motion(const uint8_t *data, size_t n, uint64_t base, std::vector<uint64_t> &out)
{
	if (n < motion::kRecordBytes)
		return;
	MotionTrain m;
	for (size_t i = 0; i + motion::kRecordBytes <= n; i += 8)
	{
		uint64_t v;
		memcpy(&v, data + i, 8);
		if ((v >> 48) != 5)
			continue;
		if (parse_motion(data + i, m))
			out.push_back(base + i);
	}
}

// A buffer of records: `count` of them, `stride` bytes apart, the first at `first`.
struct MotionRun
{
	uint64_t first = 0;
	uint32_t count = 0, stride = 0;
};

// The buffers the records found lie in: records the same distance apart one after another (the
// distance most of them are apart), at least `min_count` of them. A buffer has slots that are
// not records of a train on the line (a train in a depot, say): records a few strides apart are
// in one buffer too, and `count` is its slots.
inline std::vector<MotionRun> motion_runs(std::vector<uint64_t> found, size_t min_count = 4, uint64_t max_gap_slots = 64)
{
	std::vector<MotionRun> out;
	std::sort(found.begin(), found.end());
	found.erase(std::unique(found.begin(), found.end()), found.end());
	if (found.size() < 2)
		return out;
	std::unordered_map<uint64_t, int> gaps;
	for (size_t i = 1; i < found.size(); ++i)
		if (found[i] - found[i - 1] <= 8192)
			++gaps[found[i] - found[i - 1]];
	uint64_t stride = 0;
	int most = 0;
	for (const auto &g : gaps)
		if (g.second > most || (g.second == most && g.first < stride)) { most = g.second; stride = g.first; }
	if (stride < motion::kRecordBytes)
		return out;
	for (size_t i = 0; i < found.size();)
	{
		size_t j = i + 1;
		while (j < found.size() && (found[j] - found[j - 1]) % stride == 0 && found[j] - found[j - 1] <= stride * max_gap_slots)
			++j;
		if (j - i >= min_count)
			out.push_back({ found[i], uint32_t((found[j - 1] - found[i]) / stride + 1), uint32_t(stride) });
		i = j;
	}
	return out;
}

// Which buffers to read, from the trains of each read twice a moment apart (`before`, `after`).
// The game keeps a train's record in several buffers, each with some of the trains; a buffer may
// also be one it no longer keeps. A buffer is good if its trains moved (unless none moved
// anywhere: the game paused) and are where most copies of them are (on the same track, within
// `tol` along it). Of the good buffers, as few as hold every train: the one with most trains not
// yet held first. `moving`: how many buffers moved; `trains`: how many trains there are in all;
// `held`: how many of them the buffers chosen hold.
inline std::vector<size_t> cover_runs(const std::vector<MotionRun> &runs, const std::vector<std::vector<MotionTrain>> &before, const std::vector<std::vector<MotionTrain>> &after,
	size_t &moving, size_t &trains, size_t &held, double tol = 0.05)
{
	const size_t n = std::min(runs.size(), std::min(before.size(), after.size()));
	std::vector<int> changed(n, 0);
	moving = 0;
	for (size_t r = 0; r < n; ++r)
	{
		std::unordered_map<uint64_t, const MotionTrain *> was;
		for (const MotionTrain &m : before[r])
			was[m.id] = &m;
		for (const MotionTrain &m : after[r])
		{
			const auto it = was.find(m.id);
			if (it != was.end() && (it->second->track != m.track || it->second->along != m.along))
				++changed[r];
		}
		moving += changed[r] > 0 ? 1 : 0;
	}
	// where each train is: the track most of its copies are on, and the middle of them along it
	std::unordered_map<uint64_t, std::vector<const MotionTrain *>> copies;
	for (size_t r = 0; r < n; ++r)
		for (const MotionTrain &m : after[r])
			copies[m.id].push_back(&m);
	trains = copies.size();
	std::unordered_map<uint64_t, std::pair<uint32_t, double>> where;
	for (const auto &kv : copies)
	{
		std::unordered_map<uint32_t, int> on;
		uint32_t track = kv.second[0]->track;
		for (const MotionTrain *m : kv.second)
			if (++on[m->track] > on[track])
				track = m->track;
		std::vector<double> along;
		for (const MotionTrain *m : kv.second)
			if (m->track == track)
				along.push_back(m->along);
		std::nth_element(along.begin(), along.begin() + along.size() / 2, along.end());
		where[kv.first] = { track, along[along.size() / 2] };
	}
	std::vector<char> good(n, 0);
	for (size_t r = 0; r < n; ++r)
	{
		if (after[r].empty() || (moving > 0 && changed[r] == 0))
			continue;
		size_t agree = 0;
		for (const MotionTrain &m : after[r])
		{
			const auto &w = where[m.id];
			agree += m.track == w.first && std::fabs(m.along - w.second) <= tol ? 1 : 0;
		}
		good[r] = agree * 10 >= after[r].size() * 9;
	}
	std::vector<size_t> out;
	std::unordered_map<uint64_t, char> have;
	for (;;)
	{
		size_t best = SIZE_MAX, best_new = 0;
		for (size_t r = 0; r < n; ++r)
		{
			if (!good[r])
				continue;
			size_t fresh = 0;
			for (const MotionTrain &m : after[r])
				fresh += have.count(m.id) ? 0 : 1;
			if (fresh > best_new || (fresh == best_new && fresh > 0 && runs[r].count < runs[best].count))
			{
				best = r;
				best_new = fresh;
			}
		}
		if (best == SIZE_MAX)
			break;
		out.push_back(best);
		good[best] = 0;
		for (const MotionTrain &m : after[best])
			have[m.id] = 1;
	}
	held = have.size();
	return out;
}

// The save's track as the game's memory names it: each node's curve, and walking along them.
// It keeps the graph by reference and the game's numbers of its nodes as they were when it was made:
// should the graph change under it (the track read again), every node number it gives or is given
// is checked against the graph as it is now, and a placer made for another graph gives none (its
// caller makes a new one for the new track).
class TrainPlacer
{
public:
	explicit TrainPlacer(const TrackGraph &g) : g_(g), nodes_(g.nodes.size()), games_(g.game_index.size())
	{
		for (size_t i = 0; i < g.game_index.size() && i < g.nodes.size(); ++i)
			by_game_[g.game_index[i]] = int32_t(i);
	}
	// made for the graph as it is (not one read again since, of another size)
	bool current() const { return g_.nodes.size() == nodes_ && g_.game_index.size() == games_; }
	bool ready() const { return !by_game_.empty() && current(); }
	bool valid(int32_t i) const { return i >= 0 && size_t(i) < g_.nodes.size(); }
	int32_t node_of(uint32_t game_index) const
	{
		if (!current())
			return -1;
		const auto it = by_game_.find(game_index);
		return it == by_game_.end() || !valid(it->second) ? -1 : it->second;
	}
	// a point of node i's curve and its direction (towards t = 1), Mercator metres; false (the origin,
	// facing east) for a node the graph does not have
	bool at(int32_t i, double t, double &x, double &y, double &dx, double &dy) const
	{
		if (!valid(i))
		{
			x = y = dy = 0;
			dx = 1;
			return false;
		}
		double ax, ay, px, py, bx, by;
		ends(i, ax, ay, px, py, bx, by);
		const double u = 1.0 - t;
		x = u * u * ax + 2 * u * t * px + t * t * bx;
		y = u * u * ay + 2 * u * t * py + t * t * by;
		dx = 2 * u * (px - ax) + 2 * t * (bx - px);
		dy = 2 * u * (py - ay) + 2 * t * (by - py);
		const double l = std::hypot(dx, dy);
		if (l > 1e-9) { dx /= l; dy /= l; }
		else { dx = bx - ax; dy = by - ay; const double l2 = std::hypot(dx, dy); if (l2 > 1e-9) { dx /= l2; dy /= l2; } else { dx = 1; dy = 0; } }
		return true;
	}
	// the curve's length, Mercator metres (0 for a node the graph does not have)
	double length(int32_t i) const
	{
		if (!valid(i))
			return 0;
		double ax, ay, px, py, bx, by;
		ends(i, ax, ay, px, py, bx, by);
		double len = 0, lx = ax, ly = ay;
		for (int k = 1; k <= 8; ++k)
		{
			const double t = k / 8.0, u = 1 - t;
			const double x = u * u * ax + 2 * u * t * px + t * t * bx, y = u * u * ay + 2 * u * t * py + t * t * by;
			len += std::hypot(x - lx, y - ly);
			lx = x; ly = y;
		}
		return len;
	}
	// From (node i, t), `dist` Mercator metres along the track in the direction `way` (+1
	// towards t = 1). False where the track ends first (or a node is not in the graph: `i` is then
	// left at the last node that is).
	bool walk(int32_t &i, double &t, int &way, double dist) const
	{
		if (!valid(i))
			return false;
		for (int guard = 0; guard < 4096 && dist > 0; ++guard)
		{
			const double L = std::max(length(i), 1e-6);
			const double room = way > 0 ? (1.0 - t) * L : t * L;
			if (dist <= room)
			{
				t += way * dist / L;
				return true;
			}
			dist -= room;
			// on into the neighbour at that end: entering it at the end that meets this node
			const int32_t next = way > 0 ? g_.nodes[size_t(i)].b : g_.nodes[size_t(i)].a;
			if (!valid(next))
			{
				t = way > 0 ? 1.0 : 0.0;
				return false;
			}
			const TrackNode &nn = g_.nodes[size_t(next)];
			if (nn.a == i) { t = 0.0; way = 1; }
			else if (nn.b == i) { t = 1.0; way = -1; }
			else return false;
			i = next;
		}
		return dist <= 0;
	}
	uint8_t level(int32_t i) const { return valid(i) ? g_.nodes[size_t(i)].level : 0; }

private:
	const TrackGraph &g_;
	size_t nodes_ = 0, games_ = 0; // the graph's size when this was made
	std::unordered_map<uint32_t, int32_t> by_game_;
	// (i is a node of the graph: the callers check)
	void ends(int32_t i, double &ax, double &ay, double &px, double &py, double &bx, double &by) const
	{
		const TrackNode &n = g_.nodes[size_t(i)];
		px = n.x; py = n.y;
		ax = px; ay = py; bx = px; by = py;
		if (valid(n.a)) { ax = (px + g_.nodes[size_t(n.a)].x) * 0.5; ay = (py + g_.nodes[size_t(n.a)].y) * 0.5; }
		if (valid(n.b)) { bx = (px + g_.nodes[size_t(n.b)].x) * 0.5; by = (py + g_.nodes[size_t(n.b)].y) * 0.5; }
	}
};

// One car of a train laid on the track: its two ends (Mercator metres; front is the end
// towards the train's head) and the level of the track under its middle.
struct LaidCar
{
	double fx, fy, bx, by;
	uint8_t level = 0;
	bool flip = false;
	uint32_t number = 0;
	uint64_t unit_hash = 0;
};

// Lays a train's cars back from its place along the track: `lengths` Mercator metres each
// (from the head), `head_first`: the place is the train's head (else its tail: laid forward).
// Fewer cars where the track ends.
inline size_t lay_train(const TrainPlacer &tp, const MotionTrain &m, const std::vector<double> &lengths, bool head_first, std::vector<LaidCar> &out)
{
	out.clear();
	int32_t i = tp.node_of(m.track);
	if (i < 0)
		return 0;
	double t = m.along;
	// back along the train: against the way it runs (from its tail: with it)
	int way = head_first ? -m.way : m.way;
	double x, y, dx, dy;
	if (!tp.at(i, t, x, y, dx, dy))
		return 0;
	for (size_t k = 0; k < lengths.size(); ++k)
	{
		const double fx = x, fy = y;
		int32_t mi = i;
		double mt = t;
		int mw = way;
		if (!tp.walk(mi, mt, mw, lengths[k] * 0.5))
			break;
		const uint8_t lv = tp.level(mi);
		if (!tp.walk(i, t, way, lengths[k]))
			break;
		tp.at(i, t, x, y, dx, dy);
		LaidCar c;
		if (head_first) { c.fx = fx; c.fy = fy; c.bx = x; c.by = y; }
		else { c.fx = x; c.fy = y; c.bx = fx; c.by = fy; }
		c.level = lv;
		c.number = uint32_t(k);
		out.push_back(c);
	}
	return out.size();
}

// Which of a record's cars the cars of its drawn train are: `n` cars in the record, `cnt` drawn,
// the drawn ones in order from the end the train runs towards. With that end in view (and the
// record's head matched there), the first drawn is the record's head car and the rest follow one
// by one; else, with the end behind in view, they are the record's last `cnt`; else (a long train
// seen close) by where the record's cars lie: `nearest[k]`, the laid car nearest drawn car k (from
// the head; -1 none near), less k, the same for at least 4 in 5 of them. Returns how (1 from the
// end ahead, 2 from the end behind, 3 by place, 0 not told) and sets `first`, the record's car
// (counted from the head) the first drawn car is.
inline int cars_of_record(size_t n, size_t cnt, bool front_in, bool head_matched, bool rear_in, const std::vector<long> &nearest, long &first)
{
	first = -1;
	if (cnt == 0 || cnt > n)
		return 0;
	if (front_in && head_matched)
	{
		first = 0;
		return 1;
	}
	if (rear_in)
	{
		first = long(n - cnt);
		return 2;
	}
	std::vector<long> offs;
	for (size_t k = 0; k < nearest.size() && k < cnt; ++k)
		if (nearest[k] >= 0)
			offs.push_back(nearest[k] - long(k));
	long top = 0;
	size_t top_n = 0;
	for (size_t i = 0; i < offs.size(); ++i)
	{
		const size_t c = size_t(std::count(offs.begin(), offs.end(), offs[i]));
		if (c > top_n) { top_n = c; top = offs[i]; }
	}
	if (top_n * 5 >= cnt * 4 && top >= 0 && top + long(cnt) <= long(n))
	{
		first = top;
		return 3;
	}
	return 0;
}
} // namespace n3d
